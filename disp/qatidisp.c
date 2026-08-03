/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "stddef.h"
#include "windef.h"
#include "wingdi.h"
#include "winddi.h"
#include "winerror.h"
#include "devioctl.h"
#include "ntddvdeo.h"

#include "qati.h"

#define QATI_ALLOC_TAG             'ITAQ'
#define QATI_DRIVER_NAME           L"QEMU ATI Rage128"
#define QATI_DEFAULT_DPI           96
#define QATI_SOLID_COLOR_INVALID   0xffffffff

#define QATI_ROP4_BLACKNESS        0x0000
#define QATI_ROP4_SRCCOPY          0xcccc
#define QATI_ROP4_PATCOPY          0xf0f0
#define QATI_ROP4_WHITENESS        0xffff

typedef struct _QATI_PDEV {
    HANDLE DriverHandle;
    HDEV EngineDevice;
    HSURF EngineSurface;
    HPALETTE DefaultPalette;
    PVOID FrameBuffer;
    ULONG FrameBufferLength;
    ULONG VideoRamLength;
    PVOID Mmio;
    ULONG MmioLength;
    HSEMAPHORE AccelSemaphore;
    QATI_STATS DirectStats;
    ULONG ModeIndex;
    ULONG Width;
    ULONG Height;
    LONG Stride;
    ULONG BitsPerPixel;
    LONG CursorHotX;
    LONG CursorHotY;
} QATI_PDEV, *PQATI_PDEV;

static const DEVINFO g_QatiDefaultDevInfo = {
    GCAPS_OPAQUERECT | GCAPS_WINDINGFILL | GCAPS_GEOMETRICWIDE,
    { 16, 7, 0, 0, 700, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS,
      CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, VARIABLE_PITCH | FF_DONTCARE,
      L"System" },
    { 12, 9, 0, 0, 400, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS,
      CLIP_STROKE_PRECIS, PROOF_QUALITY, VARIABLE_PITCH | FF_DONTCARE,
      L"MS Sans Serif" },
    { 12, 9, 0, 0, 400, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS,
      CLIP_STROKE_PRECIS, PROOF_QUALITY, FIXED_PITCH | FF_DONTCARE,
      L"Courier" },
    0,
    BMF_32BPP,
    8,
    8,
    0,
    0
};

static BOOL QatiInitializePdev(
    PQATI_PDEV Pdev,
    PDEVMODEW DevMode,
    PGDIINFO GdiInfo,
    PDEVINFO DevInfo);
static DWORD QatiGetAvailableModes(
    HANDLE DriverHandle,
    PVIDEO_MODE_INFORMATION *Modes,
    PULONG ModeCount);
static BOOL QatiIsScreenSurface(
    SURFOBJ *Surface,
    PQATI_PDEV Pdev);
static BOOL QatiClipDestination(
    CLIPOBJ *Clip,
    const RECTL *Destination,
    PRECTL Clipped);
static BOOL QatiSubmitAcceleration(
    PQATI_PDEV Pdev,
    PQATI_ACCEL_COMMAND Command);
static VOID QatiWriteMmio(
    PQATI_PDEV Pdev,
    ULONG Register,
    ULONG Value);
static VOID QatiSynchronizeDevice(
    PQATI_PDEV Pdev);
static VOID QatiSetDiagnosticHandle(
    HANDLE DriverHandle,
    ULONG Stage);
static VOID QatiSetDiagnostic(
    PQATI_PDEV Pdev,
    ULONG Stage);
static VOID QatiMovePointerInternal(
    PQATI_PDEV Pdev,
    LONG X,
    LONG Y,
    BOOL Show);

static DRVFN g_QatiDriverFunctions[] = {
    { INDEX_DrvEnablePDEV,       (PFN)DrvEnablePDEV },
    { INDEX_DrvCompletePDEV,     (PFN)DrvCompletePDEV },
    { INDEX_DrvDisablePDEV,      (PFN)DrvDisablePDEV },
    { INDEX_DrvEnableSurface,    (PFN)DrvEnableSurface },
    { INDEX_DrvDisableSurface,   (PFN)DrvDisableSurface },
    { INDEX_DrvAssertMode,       (PFN)DrvAssertMode },
    { INDEX_DrvGetModes,         (PFN)DrvGetModes },
    { INDEX_DrvBitBlt,           (PFN)DrvBitBlt },
    { INDEX_DrvCopyBits,         (PFN)DrvCopyBits },
    { INDEX_DrvSetPointerShape,  (PFN)DrvSetPointerShape },
    { INDEX_DrvMovePointer,      (PFN)DrvMovePointer },
    { INDEX_DrvSynchronize,      (PFN)DrvSynchronize },
    { INDEX_DrvEscape,           (PFN)DrvEscape }
};

static VOID
QatiSetDiagnosticHandle(
    HANDLE DriverHandle,
    ULONG Stage
    )
{
    DWORD returnedLength;

    returnedLength = 0;
    EngDeviceIoControl(
        DriverHandle,
        IOCTL_QATI_DIAGNOSTIC_STAGE,
        &Stage,
        sizeof(Stage),
        NULL,
        0,
        &returnedLength);
}

static VOID
QatiSetDiagnostic(
    PQATI_PDEV Pdev,
    ULONG Stage
    )
{
    QatiSetDiagnosticHandle(Pdev->DriverHandle, Stage);
}

BOOL
DrvEnableDriver(
    ULONG EngineVersion,
    ULONG DataSize,
    PDRVENABLEDATA EnableData
    )
{
    UNREFERENCED_PARAMETER(EngineVersion);

    if (DataSize >= sizeof(ULONG)) {
        EnableData->iDriverVersion = DDI_DRIVER_VERSION_NT4;
    }
    if (DataSize >= sizeof(ULONG) * 2) {
        EnableData->c =
            sizeof(g_QatiDriverFunctions) /
            sizeof(g_QatiDriverFunctions[0]);
    }
    if (DataSize >= sizeof(DRVENABLEDATA)) {
        EnableData->pdrvfn = g_QatiDriverFunctions;
    }
    return TRUE;
}

static DWORD
QatiGetAvailableModes(
    HANDLE DriverHandle,
    PVIDEO_MODE_INFORMATION *Modes,
    PULONG ModeCount
    )
{
    VIDEO_NUM_MODES numberModes;
    DWORD returnedLength;
    DWORD status;
    ULONG allocationSize;
    PVIDEO_MODE_INFORMATION modes;

    *Modes = NULL;
    *ModeCount = 0;
    returnedLength = 0;
    status = EngDeviceIoControl(
        DriverHandle,
        IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES,
        NULL,
        0,
        &numberModes,
        sizeof(numberModes),
        &returnedLength);
    if (status != NO_ERROR ||
        returnedLength < sizeof(numberModes) ||
        numberModes.NumModes == 0 ||
        numberModes.ModeInformationLength <
            sizeof(VIDEO_MODE_INFORMATION) ||
        numberModes.NumModes >
            0xffffffffUL / numberModes.ModeInformationLength) {
        return status == NO_ERROR ? ERROR_INVALID_DATA : status;
    }

    allocationSize =
        numberModes.NumModes * numberModes.ModeInformationLength;
    modes = (PVIDEO_MODE_INFORMATION)EngAllocMem(
        FL_ZERO_MEMORY,
        allocationSize,
        QATI_ALLOC_TAG);
    if (modes == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    returnedLength = 0;
    status = EngDeviceIoControl(
        DriverHandle,
        IOCTL_VIDEO_QUERY_AVAIL_MODES,
        NULL,
        0,
        modes,
        allocationSize,
        &returnedLength);
    if (status != NO_ERROR || returnedLength < allocationSize) {
        EngFreeMem(modes);
        return status == NO_ERROR ? ERROR_INVALID_DATA : status;
    }

    *Modes = modes;
    *ModeCount = numberModes.NumModes;
    return NO_ERROR;
}

ULONG
DrvGetModes(
    HANDLE DriverHandle,
    ULONG DataSize,
    PDEVMODEW DevModes
    )
{
    PVIDEO_MODE_INFORMATION modes;
    PVIDEO_MODE_INFORMATION mode;
    ULONG modeCount;
    ULONG modeNumber;
    ULONG bytesWritten;
    ULONG nameIndex;

    QatiSetDiagnosticHandle(DriverHandle, 0xd1000100);
    if (QatiGetAvailableModes(
            DriverHandle, &modes, &modeCount) != NO_ERROR) {
        QatiSetDiagnosticHandle(DriverHandle, 0xd1ee0101);
        return 0;
    }

    if (DevModes == NULL) {
        QatiSetDiagnosticHandle(DriverHandle, 0xd1000101);
        EngFreeMem(modes);
        return modeCount * sizeof(DEVMODEW);
    }

    bytesWritten = 0;
    mode = modes;
    for (modeNumber = 0;
         modeNumber < modeCount && DataSize >= sizeof(DEVMODEW);
         modeNumber++) {
        RtlZeroMemory(DevModes, sizeof(*DevModes));
        for (nameIndex = 0;
             nameIndex < CCHDEVICENAME - 1 &&
                 QATI_DRIVER_NAME[nameIndex] != L'\0';
             nameIndex++) {
            DevModes->dmDeviceName[nameIndex] =
                QATI_DRIVER_NAME[nameIndex];
        }
        DevModes->dmDeviceName[nameIndex] = L'\0';
        DevModes->dmSpecVersion = DM_SPECVERSION;
        DevModes->dmDriverVersion = DM_SPECVERSION;
        DevModes->dmSize = sizeof(DEVMODEW);
        DevModes->dmDriverExtra = 0;
        DevModes->dmBitsPerPel =
            mode->NumberOfPlanes * mode->BitsPerPlane;
        DevModes->dmPelsWidth = mode->VisScreenWidth;
        DevModes->dmPelsHeight = mode->VisScreenHeight;
        DevModes->dmDisplayFlags = 0;
        DevModes->dmDisplayFrequency = mode->Frequency;
        DevModes->dmFields =
            DM_BITSPERPEL |
            DM_PELSWIDTH |
            DM_PELSHEIGHT |
            DM_DISPLAYFLAGS |
            DM_DISPLAYFREQUENCY;

        DevModes++;
        bytesWritten += sizeof(DEVMODEW);
        DataSize -= sizeof(DEVMODEW);
        mode = (PVIDEO_MODE_INFORMATION)(
            (PUCHAR)mode + mode->Length);
    }

    EngFreeMem(modes);
    QatiSetDiagnosticHandle(DriverHandle, 0xd10001ff);
    return bytesWritten;
}

static BOOL
QatiInitializePdev(
    PQATI_PDEV Pdev,
    PDEVMODEW DevMode,
    PGDIINFO GdiInfo,
    PDEVINFO DevInfo
    )
{
    PVIDEO_MODE_INFORMATION modes;
    PVIDEO_MODE_INFORMATION mode;
    PVIDEO_MODE_INFORMATION selectedMode;
    ULONG modeCount;
    ULONG modeNumber;
    ULONG requestedWidth;
    ULONG requestedHeight;
    ULONG requestedBits;
    ULONG requestedFrequency;
    ULONG dpi;

    QatiSetDiagnostic(Pdev, 0xd1000210);
    if (QatiGetAvailableModes(
            Pdev->DriverHandle, &modes, &modeCount) != NO_ERROR) {
        QatiSetDiagnostic(Pdev, 0xd1ee0211);
        return FALSE;
    }

    requestedWidth = DevMode->dmPelsWidth;
    requestedHeight = DevMode->dmPelsHeight;
    requestedBits = DevMode->dmBitsPerPel;
    requestedFrequency = DevMode->dmDisplayFrequency;
    selectedMode = NULL;
    mode = modes;

    for (modeNumber = 0; modeNumber < modeCount; modeNumber++) {
        ULONG bitsPerPixel;
        bitsPerPixel = mode->NumberOfPlanes * mode->BitsPerPlane;

        if ((requestedWidth == 0 ||
             requestedWidth == mode->VisScreenWidth) &&
            (requestedHeight == 0 ||
             requestedHeight == mode->VisScreenHeight) &&
            (requestedBits == 0 ||
             requestedBits == bitsPerPixel) &&
            (requestedFrequency == 0 ||
             requestedFrequency == mode->Frequency)) {
            selectedMode = mode;
            break;
        }
        mode = (PVIDEO_MODE_INFORMATION)(
            (PUCHAR)mode + mode->Length);
    }

    if (selectedMode == NULL) {
        QatiSetDiagnostic(Pdev, 0xd1ee0212);
        EngFreeMem(modes);
        return FALSE;
    }

    Pdev->ModeIndex = selectedMode->ModeIndex;
    Pdev->Width = selectedMode->VisScreenWidth;
    Pdev->Height = selectedMode->VisScreenHeight;
    Pdev->Stride = (LONG)selectedMode->ScreenStride;
    Pdev->BitsPerPixel =
        selectedMode->NumberOfPlanes * selectedMode->BitsPerPlane;

    RtlZeroMemory(GdiInfo, sizeof(*GdiInfo));
    GdiInfo->ulVersion = GDI_DRIVER_VERSION;
    GdiInfo->ulTechnology = DT_RASDISPLAY;
    GdiInfo->ulHorzSize = selectedMode->XMillimeter;
    GdiInfo->ulVertSize = selectedMode->YMillimeter;
    GdiInfo->ulHorzRes = Pdev->Width;
    GdiInfo->ulVertRes = Pdev->Height;
    GdiInfo->cBitsPixel = Pdev->BitsPerPixel;
    GdiInfo->cPlanes = 1;
    GdiInfo->ulNumColors = (ULONG)-1;
    GdiInfo->flRaster = 0;
    dpi = DevMode->dmLogPixels == 0 ?
        QATI_DEFAULT_DPI : DevMode->dmLogPixels;
    GdiInfo->ulLogPixelsX = dpi;
    GdiInfo->ulLogPixelsY = dpi;
    GdiInfo->flTextCaps = TC_RA_ABLE;
    GdiInfo->ulDACRed = selectedMode->NumberRedBits;
    GdiInfo->ulDACGreen = selectedMode->NumberGreenBits;
    GdiInfo->ulDACBlue = selectedMode->NumberBlueBits;
    GdiInfo->ulAspectX = 0x24;
    GdiInfo->ulAspectY = 0x24;
    GdiInfo->ulAspectXY = 0x33;
    GdiInfo->xStyleStep = 1;
    GdiInfo->yStyleStep = 1;
    GdiInfo->denStyleStep = 3;
    GdiInfo->ulPrimaryOrder = PRIMARY_ORDER_CBA;
    GdiInfo->ulHTPatternSize = HT_PATSIZE_4x4_M;
    GdiInfo->ulHTOutputFormat = HT_FORMAT_32BPP;
    GdiInfo->flHTFlags = HT_FLAG_ADDITIVE_PRIMS;
    GdiInfo->ulVRefresh = selectedMode->Frequency;
    GdiInfo->ulBltAlignment = 1;

    GdiInfo->ciDevice.Red.x = 6700;
    GdiInfo->ciDevice.Red.y = 3300;
    GdiInfo->ciDevice.Green.x = 2100;
    GdiInfo->ciDevice.Green.y = 7100;
    GdiInfo->ciDevice.Blue.x = 1400;
    GdiInfo->ciDevice.Blue.y = 800;
    GdiInfo->ciDevice.AlignmentWhite.x = 3127;
    GdiInfo->ciDevice.AlignmentWhite.y = 3290;
    GdiInfo->ciDevice.RedGamma = 20000;
    GdiInfo->ciDevice.GreenGamma = 20000;
    GdiInfo->ciDevice.BlueGamma = 20000;

    *DevInfo = g_QatiDefaultDevInfo;
    Pdev->DefaultPalette = EngCreatePalette(
        PAL_BITFIELDS,
        0,
        NULL,
        selectedMode->RedMask,
        selectedMode->GreenMask,
        selectedMode->BlueMask);
    if (Pdev->DefaultPalette == NULL) {
        QatiSetDiagnostic(Pdev, 0xd1ee0213);
        EngFreeMem(modes);
        return FALSE;
    }
    DevInfo->hpalDefault = Pdev->DefaultPalette;

    EngFreeMem(modes);
    QatiSetDiagnostic(Pdev, 0xd10002ff);
    return TRUE;
}

DHPDEV
DrvEnablePDEV(
    DEVMODEW *DevMode,
    PWSTR LogicalAddress,
    ULONG PatternCount,
    HSURF *Patterns,
    ULONG GdiInfoSize,
    ULONG *GdiInfoBuffer,
    ULONG DevInfoSize,
    DEVINFO *DevInfoBuffer,
    HDEV EngineDevice,
    PWSTR DeviceName,
    HANDLE DriverHandle
    )
{
    PQATI_PDEV pdev;
    GDIINFO gdiInfo;
    DEVINFO devInfo;

    UNREFERENCED_PARAMETER(LogicalAddress);
    UNREFERENCED_PARAMETER(PatternCount);
    UNREFERENCED_PARAMETER(Patterns);
    UNREFERENCED_PARAMETER(EngineDevice);
    UNREFERENCED_PARAMETER(DeviceName);

    if (GdiInfoSize < sizeof(GDIINFO) ||
        DevInfoSize < sizeof(DEVINFO)) {
        return (DHPDEV)0;
    }

    pdev = (PQATI_PDEV)EngAllocMem(
        FL_ZERO_MEMORY,
        sizeof(*pdev),
        QATI_ALLOC_TAG);
    if (pdev == NULL) {
        return (DHPDEV)0;
    }
    pdev->DriverHandle = DriverHandle;
    pdev->AccelSemaphore = EngCreateSemaphore();
    if (pdev->AccelSemaphore == NULL) {
        EngFreeMem(pdev);
        return (DHPDEV)0;
    }
    QatiSetDiagnostic(pdev, 0xd1000200);

    if (!QatiInitializePdev(pdev, DevMode, &gdiInfo, &devInfo)) {
        EngDeleteSemaphore(pdev->AccelSemaphore);
        EngFreeMem(pdev);
        return (DHPDEV)0;
    }

    RtlCopyMemory(GdiInfoBuffer, &gdiInfo, sizeof(gdiInfo));
    RtlCopyMemory(DevInfoBuffer, &devInfo, sizeof(devInfo));
    QatiSetDiagnostic(pdev, 0xd10002fe);
    return (DHPDEV)pdev;
}

VOID
DrvCompletePDEV(
    DHPDEV DeviceHandle,
    HDEV EngineDevice
    )
{
    PQATI_PDEV pdev;

    pdev = (PQATI_PDEV)DeviceHandle;
    pdev->EngineDevice = EngineDevice;
    QatiSetDiagnostic(pdev, 0xd1000300);
}

VOID
DrvDisablePDEV(
    DHPDEV DeviceHandle
    )
{
    PQATI_PDEV pdev;

    pdev = (PQATI_PDEV)DeviceHandle;
    if (pdev->DefaultPalette != NULL) {
        EngDeletePalette(pdev->DefaultPalette);
    }
    if (pdev->AccelSemaphore != NULL) {
        EngDeleteSemaphore(pdev->AccelSemaphore);
    }
    EngFreeMem(pdev);
}

HSURF
DrvEnableSurface(
    DHPDEV DeviceHandle
    )
{
    PQATI_PDEV pdev;
    VIDEO_MODE requestedMode;
    VIDEO_MEMORY requestedMemory;
    VIDEO_MEMORY_INFORMATION memoryInformation;
    VIDEO_MEMORY_INFORMATION mmioInformation;
    DWORD returnedLength;
    DWORD status;
    SIZEL size;
    HSURF surface;

    pdev = (PQATI_PDEV)DeviceHandle;
    QatiSetDiagnostic(pdev, 0xd1000400);
    requestedMode.RequestedMode = pdev->ModeIndex;
    returnedLength = 0;
    status = EngDeviceIoControl(
        pdev->DriverHandle,
        IOCTL_VIDEO_SET_CURRENT_MODE,
        &requestedMode,
        sizeof(requestedMode),
        NULL,
        0,
        &returnedLength);
    if (status != NO_ERROR) {
        QatiSetDiagnostic(pdev, 0xd1ee0401);
        return (HSURF)0;
    }
    QatiSetDiagnostic(pdev, 0xd1000410);

    requestedMemory.RequestedVirtualAddress = NULL;
    RtlZeroMemory(&memoryInformation, sizeof(memoryInformation));
    returnedLength = 0;
    status = EngDeviceIoControl(
        pdev->DriverHandle,
        IOCTL_VIDEO_MAP_VIDEO_MEMORY,
        &requestedMemory,
        sizeof(requestedMemory),
        &memoryInformation,
        sizeof(memoryInformation),
        &returnedLength);
    if (status != NO_ERROR ||
        returnedLength < sizeof(memoryInformation) ||
        memoryInformation.FrameBufferBase == NULL) {
        QatiSetDiagnostic(pdev, 0xd1ee0402);
        return (HSURF)0;
    }
    QatiSetDiagnostic(pdev, 0xd1000420);

    pdev->FrameBuffer = memoryInformation.FrameBufferBase;
    pdev->FrameBufferLength = memoryInformation.FrameBufferLength;
    pdev->VideoRamLength = memoryInformation.VideoRamLength;
    requestedMemory.RequestedVirtualAddress = NULL;
    RtlZeroMemory(&mmioInformation, sizeof(mmioInformation));
    returnedLength = 0;
    status = EngDeviceIoControl(
        pdev->DriverHandle,
        IOCTL_QATI_MAP_MMIO,
        &requestedMemory,
        sizeof(requestedMemory),
        &mmioInformation,
        sizeof(mmioInformation),
        &returnedLength);
    if (status != NO_ERROR ||
        returnedLength < sizeof(mmioInformation) ||
        mmioInformation.FrameBufferBase == NULL) {
        QatiSetDiagnostic(pdev, 0xd1ee0405);
        DrvDisableSurface(DeviceHandle);
        return (HSURF)0;
    }
    pdev->Mmio = mmioInformation.FrameBufferBase;
    pdev->MmioLength = mmioInformation.FrameBufferLength;
    QatiSetDiagnostic(pdev, 0xd1000428);

    size.cx = (LONG)pdev->Width;
    size.cy = (LONG)pdev->Height;
    surface = (HSURF)EngCreateBitmap(
        size,
        pdev->Stride,
        BMF_32BPP,
        BMF_TOPDOWN | BMF_NOZEROINIT,
        pdev->FrameBuffer);
    if (surface == (HSURF)0) {
        QatiSetDiagnostic(pdev, 0xd1ee0403);
        DrvDisableSurface(DeviceHandle);
        return (HSURF)0;
    }
    QatiSetDiagnostic(pdev, 0xd1000430);

    if (!EngAssociateSurface(
            surface,
            pdev->EngineDevice,
            HOOK_BITBLT | HOOK_COPYBITS | HOOK_SYNCHRONIZE)) {
        QatiSetDiagnostic(pdev, 0xd1ee0404);
        EngDeleteSurface(surface);
        pdev->EngineSurface = (HSURF)0;
        DrvDisableSurface(DeviceHandle);
        return (HSURF)0;
    }

    pdev->EngineSurface = surface;
    QatiSetDiagnostic(pdev, 0xd10004ff);
    return surface;
}

VOID
DrvDisableSurface(
    DHPDEV DeviceHandle
    )
{
    PQATI_PDEV pdev;
    VIDEO_MEMORY memory;
    DWORD returnedLength;

    pdev = (PQATI_PDEV)DeviceHandle;
    if (pdev->EngineSurface != (HSURF)0) {
        EngDeleteSurface(pdev->EngineSurface);
        pdev->EngineSurface = (HSURF)0;
    }
    if (pdev->Mmio != NULL) {
        memory.RequestedVirtualAddress = pdev->Mmio;
        returnedLength = 0;
        EngDeviceIoControl(
            pdev->DriverHandle,
            IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
            &memory,
            sizeof(memory),
            NULL,
            0,
            &returnedLength);
        pdev->Mmio = NULL;
        pdev->MmioLength = 0;
    }
    if (pdev->FrameBuffer != NULL) {
        memory.RequestedVirtualAddress = pdev->FrameBuffer;
        returnedLength = 0;
        EngDeviceIoControl(
            pdev->DriverHandle,
            IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
            &memory,
            sizeof(memory),
            NULL,
            0,
            &returnedLength);
        pdev->FrameBuffer = NULL;
    }
}

BOOL
DrvAssertMode(
    DHPDEV DeviceHandle,
    BOOL Enable
    )
{
    PQATI_PDEV pdev;
    VIDEO_MODE requestedMode;
    QATI_CURSOR_MOVE move;
    DWORD returnedLength;

    pdev = (PQATI_PDEV)DeviceHandle;
    returnedLength = 0;
    if (Enable) {
        requestedMode.RequestedMode =
            pdev->ModeIndex | VIDEO_MODE_NO_ZERO_MEMORY;
        return EngDeviceIoControl(
            pdev->DriverHandle,
            IOCTL_VIDEO_SET_CURRENT_MODE,
            &requestedMode,
            sizeof(requestedMode),
            NULL,
            0,
            &returnedLength) == NO_ERROR;
    }

    RtlZeroMemory(&move, sizeof(move));
    EngDeviceIoControl(
        pdev->DriverHandle,
        IOCTL_QATI_CURSOR_MOVE,
        &move,
        sizeof(move),
        NULL,
        0,
        &returnedLength);
    return TRUE;
}

static BOOL
QatiIsScreenSurface(
    SURFOBJ *Surface,
    PQATI_PDEV Pdev
    )
{
    return Surface != NULL &&
           Surface->dhpdev == (DHPDEV)Pdev &&
           Surface->pvScan0 == Pdev->FrameBuffer;
}

static BOOL
QatiClipDestination(
    CLIPOBJ *Clip,
    const RECTL *Destination,
    PRECTL Clipped
    )
{
    *Clipped = *Destination;
    if (Clip == NULL || Clip->iDComplexity == DC_TRIVIAL) {
        return Destination->right > Destination->left &&
               Destination->bottom > Destination->top;
    }
    if (Clip->iDComplexity != DC_RECT) {
        return FALSE;
    }

    if (Clipped->left < Clip->rclBounds.left) {
        Clipped->left = Clip->rclBounds.left;
    }
    if (Clipped->top < Clip->rclBounds.top) {
        Clipped->top = Clip->rclBounds.top;
    }
    if (Clipped->right > Clip->rclBounds.right) {
        Clipped->right = Clip->rclBounds.right;
    }
    if (Clipped->bottom > Clip->rclBounds.bottom) {
        Clipped->bottom = Clip->rclBounds.bottom;
    }
    return Clipped->right > Clipped->left &&
           Clipped->bottom > Clipped->top;
}

static BOOL
QatiSubmitAcceleration(
    PQATI_PDEV Pdev,
    PQATI_ACCEL_COMMAND Command
    )
{
    DWORD returnedLength;
    ULONG master;
    ULONG direction;
    LONG srcX;
    LONG srcY;
    LONG dstX;
    LONG dstY;

    if (Command->Operation != QATI_ACCEL_FILL &&
        Command->Operation != QATI_ACCEL_COPY) {
        return FALSE;
    }
    if (Command->DstX < 0 ||
        Command->DstY < 0 ||
        Command->Width == 0 ||
        Command->Height == 0 ||
        (ULONG)Command->DstX >= Pdev->Width ||
        (ULONG)Command->DstY >= Pdev->Height ||
        Command->Width >
            Pdev->Width - (ULONG)Command->DstX ||
        Command->Height >
            Pdev->Height - (ULONG)Command->DstY) {
        return FALSE;
    }
    if (Command->Operation == QATI_ACCEL_COPY &&
        (Command->SrcX < 0 ||
         Command->SrcY < 0 ||
         (ULONG)Command->SrcX >= Pdev->Width ||
         (ULONG)Command->SrcY >= Pdev->Height ||
         Command->Width >
             Pdev->Width - (ULONG)Command->SrcX ||
         Command->Height >
             Pdev->Height - (ULONG)Command->SrcY)) {
        return FALSE;
    }

    if (Pdev->Mmio != NULL &&
        Pdev->MmioLength >= QATI_REG_DP_CNTL + sizeof(ULONG)) {
        EngAcquireSemaphore(Pdev->AccelSemaphore);
        master =
            QATI_GMC_DST_32BPP |
            QATI_GMC_SRC_DSTCOLOR |
            QATI_GMC_DP_SRC_RECT;
        direction =
            QATI_DP_X_LEFT_TO_RIGHT |
            QATI_DP_Y_TOP_TO_BOTTOM;
        srcX = Command->SrcX;
        srcY = Command->SrcY;
        dstX = Command->DstX;
        dstY = Command->DstY;

        if (Command->Operation == QATI_ACCEL_FILL) {
            master |=
                QATI_GMC_BRUSH_SOLIDCOLOR |
                QATI_GMC_ROP3_PATCOPY;
            QatiWriteMmio(
                Pdev,
                QATI_REG_DP_BRUSH_FRGD_CLR,
                Command->Color);
            Pdev->DirectStats.FillCommands++;
        } else {
            master |= QATI_GMC_ROP3_SRCCOPY;
            if (dstX > srcX) {
                direction &= ~QATI_DP_X_LEFT_TO_RIGHT;
                srcX += (LONG)Command->Width - 1;
                dstX += (LONG)Command->Width - 1;
            }
            if (dstY > srcY) {
                direction &= ~QATI_DP_Y_TOP_TO_BOTTOM;
                srcY += (LONG)Command->Height - 1;
                dstY += (LONG)Command->Height - 1;
            }
            Pdev->DirectStats.CopyCommands++;
        }

        QatiWriteMmio(
            Pdev, QATI_REG_DP_GUI_MASTER_CNTL, master);
        QatiWriteMmio(Pdev, QATI_REG_DP_CNTL, direction);
        if (Command->Operation == QATI_ACCEL_COPY) {
            QatiWriteMmio(
                Pdev,
                QATI_REG_SRC_Y_X,
                ((ULONG)srcY << 16) | (ULONG)srcX);
        }
        QatiWriteMmio(
            Pdev,
            QATI_REG_DST_Y_X,
            ((ULONG)dstY << 16) | (ULONG)dstX);
        QatiWriteMmio(
            Pdev,
            QATI_REG_DST_HEIGHT_WIDTH,
            (Command->Height << 16) | Command->Width);
        EngReleaseSemaphore(Pdev->AccelSemaphore);
        return TRUE;
    }

    returnedLength = 0;
    return EngDeviceIoControl(
        Pdev->DriverHandle,
        IOCTL_QATI_ACCEL,
        Command,
        sizeof(*Command),
        NULL,
        0,
        &returnedLength) == NO_ERROR;
}

static VOID
QatiWriteMmio(
    PQATI_PDEV Pdev,
    ULONG Register,
    ULONG Value
    )
{
    *(volatile ULONG *)((PUCHAR)Pdev->Mmio + Register) = Value;
}

static VOID
QatiSynchronizeDevice(
    PQATI_PDEV Pdev
    )
{
    volatile ULONG status;

    if (Pdev == NULL ||
        Pdev->Mmio == NULL ||
        Pdev->MmioLength <
            QATI_REG_GUI_STAT + sizeof(ULONG)) {
        return;
    }

    EngAcquireSemaphore(Pdev->AccelSemaphore);
    status = *(volatile ULONG *)(
        (PUCHAR)Pdev->Mmio + QATI_REG_GUI_STAT);
    EngReleaseSemaphore(Pdev->AccelSemaphore);
    UNREFERENCED_PARAMETER(status);
}

VOID
DrvSynchronize(
    DHPDEV DeviceHandle,
    RECTL *Rectangle
    )
{
    UNREFERENCED_PARAMETER(Rectangle);
    QatiSynchronizeDevice((PQATI_PDEV)DeviceHandle);
}

BOOL
DrvBitBlt(
    SURFOBJ *DestinationSurface,
    SURFOBJ *SourceSurface,
    SURFOBJ *MaskSurface,
    CLIPOBJ *Clip,
    XLATEOBJ *Translation,
    RECTL *Destination,
    POINTL *Source,
    POINTL *Mask,
    BRUSHOBJ *Brush,
    POINTL *BrushOrigin,
    ROP4 RasterOperation
    )
{
    PQATI_PDEV pdev;
    QATI_ACCEL_COMMAND command;
    RECTL clipped;
    ULONG rop4;

    pdev = DestinationSurface == NULL ?
        NULL : (PQATI_PDEV)DestinationSurface->dhpdev;
    if (pdev == NULL && SourceSurface != NULL) {
        pdev = (PQATI_PDEV)SourceSurface->dhpdev;
    }
    rop4 = (ULONG)RasterOperation & 0xffff;
    if (pdev != NULL &&
        QatiIsScreenSurface(DestinationSurface, pdev) &&
        MaskSurface == NULL &&
        QatiClipDestination(Clip, Destination, &clipped)) {
        RtlZeroMemory(&command, sizeof(command));
        command.DstX = clipped.left;
        command.DstY = clipped.top;
        command.Width = (ULONG)(clipped.right - clipped.left);
        command.Height = (ULONG)(clipped.bottom - clipped.top);

        if ((rop4 == QATI_ROP4_PATCOPY &&
             Brush != NULL &&
             Brush->iSolidColor != QATI_SOLID_COLOR_INVALID) ||
            rop4 == QATI_ROP4_BLACKNESS ||
            rop4 == QATI_ROP4_WHITENESS) {
            command.Operation = QATI_ACCEL_FILL;
            if (rop4 == QATI_ROP4_BLACKNESS) {
                command.Color = 0;
            } else if (rop4 == QATI_ROP4_WHITENESS) {
                command.Color = 0x00ffffff;
            } else {
                command.Color = Brush->iSolidColor;
            }
            if (QatiSubmitAcceleration(pdev, &command)) {
                return TRUE;
            }
        } else if (rop4 == QATI_ROP4_SRCCOPY &&
                   Source != NULL &&
                   QatiIsScreenSurface(SourceSurface, pdev) &&
                   (Translation == NULL ||
                    (Translation->flXlate & XO_TRIVIAL))) {
            command.Operation = QATI_ACCEL_COPY;
            command.SrcX =
                Source->x + clipped.left - Destination->left;
            command.SrcY =
                Source->y + clipped.top - Destination->top;
            if (QatiSubmitAcceleration(pdev, &command)) {
                return TRUE;
            }
        }
    }

    if (pdev != NULL &&
        (QatiIsScreenSurface(DestinationSurface, pdev) ||
         QatiIsScreenSurface(SourceSurface, pdev))) {
        QatiSynchronizeDevice(pdev);
    }

    return EngBitBlt(
        DestinationSurface,
        SourceSurface,
        MaskSurface,
        Clip,
        Translation,
        Destination,
        Source,
        Mask,
        Brush,
        BrushOrigin,
        RasterOperation);
}

BOOL
DrvCopyBits(
    SURFOBJ *DestinationSurface,
    SURFOBJ *SourceSurface,
    CLIPOBJ *Clip,
    XLATEOBJ *Translation,
    RECTL *Destination,
    POINTL *Source
    )
{
    PQATI_PDEV pdev;
    QATI_ACCEL_COMMAND command;
    RECTL clipped;

    pdev = DestinationSurface == NULL ?
        NULL : (PQATI_PDEV)DestinationSurface->dhpdev;
    if (pdev == NULL && SourceSurface != NULL) {
        pdev = (PQATI_PDEV)SourceSurface->dhpdev;
    }
    if (pdev != NULL &&
        QatiIsScreenSurface(DestinationSurface, pdev) &&
        QatiIsScreenSurface(SourceSurface, pdev) &&
        Source != NULL &&
        (Translation == NULL ||
         (Translation->flXlate & XO_TRIVIAL)) &&
        QatiClipDestination(Clip, Destination, &clipped)) {
        RtlZeroMemory(&command, sizeof(command));
        command.Operation = QATI_ACCEL_COPY;
        command.DstX = clipped.left;
        command.DstY = clipped.top;
        command.Width = (ULONG)(clipped.right - clipped.left);
        command.Height = (ULONG)(clipped.bottom - clipped.top);
        command.SrcX =
            Source->x + clipped.left - Destination->left;
        command.SrcY =
            Source->y + clipped.top - Destination->top;
        if (QatiSubmitAcceleration(pdev, &command)) {
            return TRUE;
        }
    }

    if (pdev != NULL &&
        (QatiIsScreenSurface(DestinationSurface, pdev) ||
         QatiIsScreenSurface(SourceSurface, pdev))) {
        QatiSynchronizeDevice(pdev);
    }

    return EngCopyBits(
        DestinationSurface,
        SourceSurface,
        Clip,
        Translation,
        Destination,
        Source);
}

static VOID
QatiMovePointerInternal(
    PQATI_PDEV Pdev,
    LONG X,
    LONG Y,
    BOOL Show
    )
{
    QATI_CURSOR_MOVE move;
    DWORD returnedLength;

    move.X = X - Pdev->CursorHotX;
    move.Y = Y - Pdev->CursorHotY;
    move.Flags = Show ? QATI_CURSOR_SHOW : 0;
    returnedLength = 0;
    EngDeviceIoControl(
        Pdev->DriverHandle,
        IOCTL_QATI_CURSOR_MOVE,
        &move,
        sizeof(move),
        NULL,
        0,
        &returnedLength);
}

ULONG
DrvSetPointerShape(
    SURFOBJ *Surface,
    SURFOBJ *MaskSurface,
    SURFOBJ *ColorSurface,
    XLATEOBJ *Translation,
    LONG HotX,
    LONG HotY,
    LONG X,
    LONG Y,
    RECTL *Exclusion,
    FLONG Flags
    )
{
    PQATI_PDEV pdev;
    PQATI_CURSOR_SHAPE shape;
    PUCHAR sourceAnd;
    PUCHAR sourceXor;
    PUCHAR destinationAnd;
    PUCHAR destinationXor;
    ULONG width;
    ULONG height;
    ULONG row;
    ULONG byte;
    ULONG bytesPerSourceRow;
    ULONG validBits;
    UCHAR validMask;
    DWORD returnedLength;
    DWORD status;

    UNREFERENCED_PARAMETER(Translation);

    if (Surface == NULL || Surface->dhpdev == (DHPDEV)0 ||
        MaskSurface == NULL || ColorSurface != NULL ||
        MaskSurface->iBitmapFormat != BMF_1BPP ||
        (Flags & SPS_ALPHA)) {
        return SPS_DECLINE;
    }

    width = (ULONG)MaskSurface->sizlBitmap.cx;
    height = (ULONG)MaskSurface->sizlBitmap.cy / 2;
    if (width == 0 || width > QATI_CURSOR_WIDTH ||
        height == 0 || height > QATI_CURSOR_HEIGHT ||
        MaskSurface->sizlBitmap.cy != (LONG)(height * 2)) {
        return SPS_DECLINE;
    }

    pdev = (PQATI_PDEV)Surface->dhpdev;
    shape = (PQATI_CURSOR_SHAPE)EngAllocMem(
        FL_ZERO_MEMORY,
        sizeof(*shape),
        QATI_ALLOC_TAG);
    if (shape == NULL) {
        return SPS_ERROR;
    }
    shape->Width = width;
    shape->Height = height;

    for (row = 0; row < QATI_CURSOR_HEIGHT; row++) {
        destinationAnd =
            &shape->Bits[row * QATI_CURSOR_BYTES_PER_ROW];
        for (byte = 0; byte < QATI_CURSOR_WIDTH / 8; byte++) {
            destinationAnd[byte] = 0xff;
        }
    }

    bytesPerSourceRow = (width + 7) / 8;
    validBits = width & 7;
    validMask = validBits == 0 ?
        0xff : (UCHAR)(0xff << (8 - validBits));
    for (row = 0; row < height; row++) {
        sourceAnd = (PUCHAR)MaskSurface->pvScan0 +
            (LONG)row * MaskSurface->lDelta;
        sourceXor = (PUCHAR)MaskSurface->pvScan0 +
            (LONG)(row + height) * MaskSurface->lDelta;
        destinationAnd =
            &shape->Bits[row * QATI_CURSOR_BYTES_PER_ROW];
        destinationXor = destinationAnd + (QATI_CURSOR_WIDTH / 8);
        RtlCopyMemory(destinationAnd, sourceAnd, bytesPerSourceRow);
        RtlCopyMemory(destinationXor, sourceXor, bytesPerSourceRow);
        destinationAnd[bytesPerSourceRow - 1] |=
            (UCHAR)~validMask;
        destinationXor[bytesPerSourceRow - 1] &= validMask;
    }

    returnedLength = 0;
    status = EngDeviceIoControl(
        pdev->DriverHandle,
        IOCTL_QATI_CURSOR_SHAPE,
        shape,
        sizeof(*shape),
        NULL,
        0,
        &returnedLength);
    EngFreeMem(shape);
    if (status != NO_ERROR) {
        return SPS_DECLINE;
    }

    pdev->CursorHotX = HotX;
    pdev->CursorHotY = HotY;
    QatiMovePointerInternal(pdev, X, Y, X != -1);
    if (Exclusion != NULL) {
        Exclusion->left = 0;
        Exclusion->top = 0;
        Exclusion->right = 0;
        Exclusion->bottom = 0;
    }
    return SPS_ACCEPT_NOEXCLUDE;
}

VOID
DrvMovePointer(
    SURFOBJ *Surface,
    LONG X,
    LONG Y,
    RECTL *Exclusion
    )
{
    PQATI_PDEV pdev;

    UNREFERENCED_PARAMETER(Exclusion);
    if (Surface == NULL || Surface->dhpdev == (DHPDEV)0) {
        return;
    }
    pdev = (PQATI_PDEV)Surface->dhpdev;
    QatiMovePointerInternal(pdev, X, Y, X != -1);
}

ULONG
DrvEscape(
    SURFOBJ *Surface,
    ULONG Escape,
    ULONG InputSize,
    PVOID Input,
    ULONG OutputSize,
    PVOID Output
    )
{
    PQATI_PDEV pdev;
    DWORD returnedLength;
    DWORD status;

    if (Escape == QUERYESCSUPPORT) {
        if (InputSize < sizeof(ULONG) || Input == NULL) {
            return 0;
        }
        return *(PULONG)Input == QATI_ESCAPE_QUERY_STATS ? 1 : 0;
    }

    if (Escape != QATI_ESCAPE_QUERY_STATS ||
        Surface == NULL ||
        Surface->dhpdev == (DHPDEV)0 ||
        OutputSize < sizeof(QATI_STATS) ||
        Output == NULL) {
        return 0;
    }

    pdev = (PQATI_PDEV)Surface->dhpdev;
    returnedLength = 0;
    status = EngDeviceIoControl(
        pdev->DriverHandle,
        IOCTL_QATI_QUERY_STATS,
        NULL,
        0,
        Output,
        sizeof(QATI_STATS),
        &returnedLength);
    if (status != NO_ERROR ||
        returnedLength < sizeof(QATI_STATS)) {
        return 0;
    }
    ((PQATI_STATS)Output)->FillCommands +=
        pdev->DirectStats.FillCommands;
    ((PQATI_STATS)Output)->CopyCommands +=
        pdev->DirectStats.CopyCommands;
    return sizeof(QATI_STATS);
}
