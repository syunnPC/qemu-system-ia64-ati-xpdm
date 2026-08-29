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
#define QATI_DRIVER_NAME           L"QEMU ATI VGA"
#define QATI_DEFAULT_DPI           96
#define QATI_SOLID_COLOR_INVALID   0xffffffff
#define QATI_CLIP_BATCH            32
#define QATI_VRAM_ALIGNMENT        32
#define QATI_VRAM_SHARE_ALIGNMENT  0x10000UL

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
    ULONG DeviceId;
    ULONG Capabilities;
    ULONG CachedMaster;
    ULONG CachedDirection;
    ULONG CachedColor;
    BOOL AccelStateValid;
    LONG CursorHotX;
    LONG CursorHotY;
} QATI_PDEV, *PQATI_PDEV;

typedef struct _QATI_ENUM_RECTS {
    ULONG Count;
    RECTL Rects[QATI_CLIP_BATCH];
} QATI_ENUM_RECTS, *PQATI_ENUM_RECTS;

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
static BOOL QatiSubmitAcceleration(
    PQATI_PDEV Pdev,
    PQATI_ACCEL_COMMAND Command);
static BOOL QatiSubmitClippedAcceleration(
    PQATI_PDEV Pdev,
    const QATI_ACCEL_COMMAND *Command,
    CLIPOBJ *Clip,
    const RECTL *Destination);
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
static BOOL QatiQueryMiniportStats(
    HANDLE DriverHandle,
    PQATI_STATS Stats);
static DWORD APIENTRY QatiDirectDrawBlt(
    PDD_BLTDATA Data);
static DWORD APIENTRY QatiDirectDrawGetBltStatus(
    PDD_GETBLTSTATUSDATA Data);
static DWORD APIENTRY QatiDirectDrawMapMemory(
    PDD_MAPMEMORYDATA Data);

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
    { INDEX_DrvEscape,           (PFN)DrvEscape },
    { INDEX_DrvGetDirectDrawInfo, (PFN)DrvGetDirectDrawInfo },
    { INDEX_DrvEnableDirectDraw,  (PFN)DrvEnableDirectDraw },
    { INDEX_DrvDisableDirectDraw, (PFN)DrvDisableDirectDraw }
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

static BOOL
QatiQueryMiniportStats(
    HANDLE DriverHandle,
    PQATI_STATS Stats
    )
{
    DWORD returnedLength;
    DWORD status;

    RtlZeroMemory(Stats, sizeof(*Stats));
    returnedLength = 0;
    status = EngDeviceIoControl(
        DriverHandle,
        IOCTL_QATI_QUERY_STATS,
        NULL,
        0,
        Stats,
        sizeof(*Stats),
        &returnedLength);
    return status == NO_ERROR &&
           returnedLength >= sizeof(*Stats) &&
           Stats->Version == QATI_STATS_VERSION;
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
    QATI_STATS hardwareStats;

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
    if (QatiQueryMiniportStats(Pdev->DriverHandle, &hardwareStats)) {
        Pdev->DeviceId = hardwareStats.DeviceId;
        Pdev->Capabilities = hardwareStats.Capabilities;
    } else {
        Pdev->DeviceId = QATI_DEVICE_ID_RAGE128_PF;
        Pdev->Capabilities = 0;
    }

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
    pdev->AccelStateValid = FALSE;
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
        pdev->AccelStateValid = FALSE;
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
        pdev->AccelStateValid = FALSE;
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
QatiIntersectRectangle(
    const RECTL *First,
    const RECTL *Second,
    PRECTL Intersection
    )
{
    Intersection->left = First->left > Second->left ?
        First->left : Second->left;
    Intersection->top = First->top > Second->top ?
        First->top : Second->top;
    Intersection->right = First->right < Second->right ?
        First->right : Second->right;
    Intersection->bottom = First->bottom < Second->bottom ?
        First->bottom : Second->bottom;
    return Intersection->right > Intersection->left &&
           Intersection->bottom > Intersection->top;
}

static BOOL
QatiValidateAcceleration(
    PQATI_PDEV Pdev,
    const QATI_ACCEL_COMMAND *Command
    )
{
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
    return TRUE;
}

static VOID
QatiSubmitAccelerationLocked(
    PQATI_PDEV Pdev,
    const QATI_ACCEL_COMMAND *Command
    )
{
    ULONG master;
    ULONG direction;
    LONG srcX;
    LONG srcY;
    LONG dstX;
    LONG dstY;

    master =
        QATI_GMC_DST_32BPP |
        QATI_GMC_SRC_DSTCOLOR |
        QATI_GMC_DP_SRC_RECT |
        QATI_GMC_CLR_CMP_DISABLE |
        QATI_GMC_WRITE_MASK_SET;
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
        if (!Pdev->AccelStateValid ||
            Pdev->CachedColor != Command->Color) {
            QatiWriteMmio(
                Pdev,
                QATI_REG_DP_BRUSH_FRGD_CLR,
                Command->Color);
            Pdev->CachedColor = Command->Color;
        }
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

    if (!Pdev->AccelStateValid || Pdev->CachedMaster != master) {
        QatiWriteMmio(
            Pdev, QATI_REG_DP_GUI_MASTER_CNTL, master);
        Pdev->CachedMaster = master;
    }
    if (!Pdev->AccelStateValid ||
        Pdev->CachedDirection != direction) {
        QatiWriteMmio(Pdev, QATI_REG_DP_CNTL, direction);
        Pdev->CachedDirection = direction;
    }
    Pdev->AccelStateValid = TRUE;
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

    /* Order state writes before the command-triggering register on IA-64. */
    MemoryBarrier();
    QatiWriteMmio(
        Pdev,
        QATI_REG_DST_HEIGHT_WIDTH,
        (Command->Height << 16) | Command->Width);
}

static BOOL
QatiSubmitAcceleration(
    PQATI_PDEV Pdev,
    PQATI_ACCEL_COMMAND Command
    )
{
    DWORD returnedLength;

    if (!QatiValidateAcceleration(Pdev, Command)) {
        return FALSE;
    }

    if (Pdev->Mmio != NULL &&
        Pdev->MmioLength >= QATI_REG_DP_CNTL + sizeof(ULONG)) {
        EngAcquireSemaphore(Pdev->AccelSemaphore);
        QatiSubmitAccelerationLocked(Pdev, Command);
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

static BOOL
QatiBuildClippedCommand(
    const QATI_ACCEL_COMMAND *Command,
    const RECTL *Destination,
    const RECTL *ClipRectangle,
    PQATI_ACCEL_COMMAND ClippedCommand
    )
{
    RECTL clipped;

    if (!QatiIntersectRectangle(
            Destination, ClipRectangle, &clipped)) {
        return FALSE;
    }
    *ClippedCommand = *Command;
    ClippedCommand->DstX = clipped.left;
    ClippedCommand->DstY = clipped.top;
    ClippedCommand->Width =
        (ULONG)(clipped.right - clipped.left);
    ClippedCommand->Height =
        (ULONG)(clipped.bottom - clipped.top);
    if (Command->Operation == QATI_ACCEL_COPY) {
        ClippedCommand->SrcX =
            Command->SrcX + clipped.left - Destination->left;
        ClippedCommand->SrcY =
            Command->SrcY + clipped.top - Destination->top;
    }
    return TRUE;
}

static BOOL
QatiSubmitClippedAcceleration(
    PQATI_PDEV Pdev,
    const QATI_ACCEL_COMMAND *Command,
    CLIPOBJ *Clip,
    const RECTL *Destination
    )
{
    QATI_ACCEL_COMMAND clippedCommand;
    QATI_ENUM_RECTS rectangles;
    ULONG direction;
    ULONG i;
    BOOL more;
    BOOL success;

    if (Clip == NULL || Clip->iDComplexity == DC_TRIVIAL) {
        clippedCommand = *Command;
        return QatiSubmitAcceleration(Pdev, &clippedCommand);
    }
    if (Clip->iDComplexity == DC_RECT) {
        if (!QatiBuildClippedCommand(
                Command,
                Destination,
                &Clip->rclBounds,
                &clippedCommand)) {
            return TRUE;
        }
        return QatiSubmitAcceleration(Pdev, &clippedCommand);
    }
    if (Clip->iDComplexity != DC_COMPLEX ||
        Pdev->Mmio == NULL ||
        Pdev->MmioLength < QATI_REG_DP_CNTL + sizeof(ULONG)) {
        return FALSE;
    }

    direction = CD_RIGHTDOWN;
    if (Command->Operation == QATI_ACCEL_COPY) {
        if (Command->DstX > Command->SrcX) {
            direction |= CD_LEFTWARDS;
        }
        if (Command->DstY > Command->SrcY) {
            direction |= CD_UPWARDS;
        }
    }
    CLIPOBJ_cEnumStart(
        Clip, FALSE, CT_RECTANGLES, direction, 0);

    success = TRUE;
    more = TRUE;
    EngAcquireSemaphore(Pdev->AccelSemaphore);
    while (more && success) {
        rectangles.Count = 0;
        more = CLIPOBJ_bEnum(
            Clip, sizeof(rectangles), (PULONG)&rectangles);
        for (i = 0; i < rectangles.Count; i++) {
            if (!QatiBuildClippedCommand(
                    Command,
                    Destination,
                    &rectangles.Rects[i],
                    &clippedCommand)) {
                continue;
            }
            if (!QatiValidateAcceleration(Pdev, &clippedCommand)) {
                success = FALSE;
                break;
            }
            QatiSubmitAccelerationLocked(Pdev, &clippedCommand);
        }
    }
    EngReleaseSemaphore(Pdev->AccelSemaphore);
    return success;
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

static ULONG
QatiUsableVideoRam(
    PQATI_PDEV Pdev
    )
{
    if (Pdev->VideoRamLength <= QATI_CURSOR_RESERVE_BYTES) {
        return 0;
    }
    return (Pdev->VideoRamLength - QATI_CURSOR_RESERVE_BYTES) &
        ~(QATI_VRAM_SHARE_ALIGNMENT - 1);
}

static BOOL
QatiUsesRadeonPitch(
    PQATI_PDEV Pdev
    )
{
    return (Pdev->Capabilities & QATI_CAP_RADEON_2D) != 0;
}

static ULONG
QatiEncode2dPitch(
    PQATI_PDEV Pdev,
    ULONG Pitch
    )
{
    return QatiUsesRadeonPitch(Pdev) ?
        Pitch : Pitch / QATI_BITS_PER_PIXEL;
}

static BOOL
QatiGetDirectDrawSurface(
    PQATI_PDEV Pdev,
    PDD_SURFACE_LOCAL Surface,
    const RECTL *Rectangle,
    PULONG Offset,
    PULONG Pitch
    )
{
    PDD_SURFACE_GLOBAL global;
    ULONG usableVideoRam;
    ULONG offset;
    ULONG pitch;
    ULONG rowOffset;
    ULONG rowBytes;

    if (Pdev == NULL || Surface == NULL || Surface->lpGbl == NULL ||
        Rectangle == NULL || Rectangle->left < 0 ||
        Rectangle->top < 0 ||
        Rectangle->right <= Rectangle->left ||
        Rectangle->bottom <= Rectangle->top) {
        return FALSE;
    }

    global = Surface->lpGbl;
    if ((ULONG_PTR)global->fpVidMem > 0xffffffffUL ||
        global->lPitch <= 0 ||
        (ULONG)global->lPitch %
            (QatiUsesRadeonPitch(Pdev) ? 64 : QATI_VRAM_ALIGNMENT) != 0 ||
        QatiEncode2dPitch(Pdev, (ULONG)global->lPitch) > 0x3fff ||
        global->wWidth == 0 || global->wHeight == 0 ||
        Rectangle->right > (LONG)global->wWidth ||
        Rectangle->bottom > (LONG)global->wHeight ||
        Rectangle->right > 0x2000 || Rectangle->bottom > 0x2000 ||
        ((global->ddpfSurface.dwFlags & DDPF_RGB) &&
         global->ddpfSurface.dwRGBBitCount != 0 &&
         global->ddpfSurface.dwRGBBitCount != QATI_BITS_PER_PIXEL)) {
        return FALSE;
    }

    offset = (ULONG)(ULONG_PTR)global->fpVidMem;
    pitch = (ULONG)global->lPitch;
    usableVideoRam = QatiUsableVideoRam(Pdev);
    if ((offset & 15) != 0 || offset >= usableVideoRam) {
        return FALSE;
    }

    if ((ULONG)(Rectangle->bottom - 1) >
        (usableVideoRam - offset) / pitch) {
        return FALSE;
    }
    rowOffset = (ULONG)(Rectangle->bottom - 1) * pitch;
    rowBytes = (ULONG)Rectangle->right *
        (QATI_BITS_PER_PIXEL / 8);
    if (rowBytes > pitch ||
        rowOffset > usableVideoRam - offset ||
        rowBytes > usableVideoRam - offset - rowOffset) {
        return FALSE;
    }

    *Offset = offset;
    *Pitch = pitch;
    return TRUE;
}

static ULONGLONG
QatiDirectDrawRectangleStart(
    ULONG Offset,
    ULONG Pitch,
    const RECTL *Rectangle
    )
{
    return (ULONGLONG)Offset +
        (ULONGLONG)(ULONG)Rectangle->top * Pitch +
        (ULONG)Rectangle->left * (QATI_BITS_PER_PIXEL / 8);
}

static ULONGLONG
QatiDirectDrawRectangleEnd(
    ULONG Offset,
    ULONG Pitch,
    const RECTL *Rectangle
    )
{
    return (ULONGLONG)Offset +
        (ULONGLONG)(ULONG)(Rectangle->bottom - 1) * Pitch +
        (ULONG)Rectangle->right * (QATI_BITS_PER_PIXEL / 8);
}

static BOOL
QatiDirectDrawCopyCanTile(
    ULONG DestinationOffset,
    ULONG DestinationPitch,
    const RECTL *Destination,
    ULONG SourceOffset,
    ULONG SourcePitch,
    const RECTL *Source
    )
{
    ULONGLONG destinationStart;
    ULONGLONG destinationEnd;
    ULONGLONG sourceStart;
    ULONGLONG sourceEnd;

    destinationStart = QatiDirectDrawRectangleStart(
        DestinationOffset, DestinationPitch, Destination);
    destinationEnd = QatiDirectDrawRectangleEnd(
        DestinationOffset, DestinationPitch, Destination);
    sourceStart = QatiDirectDrawRectangleStart(
        SourceOffset, SourcePitch, Source);
    sourceEnd = QatiDirectDrawRectangleEnd(
        SourceOffset, SourcePitch, Source);

    if (destinationEnd <= sourceStart || sourceEnd <= destinationStart) {
        return TRUE;
    }

    /* Overlapping surfaces can be tiled only when their layouts match. */
    return DestinationOffset == SourceOffset &&
        DestinationPitch == SourcePitch;
}

static VOID
QatiSubmitDirectDrawLocked(
    PQATI_PDEV Pdev,
    ULONG Operation,
    ULONG DestinationOffset,
    ULONG DestinationPitch,
    const RECTL *Destination,
    ULONG SourceOffset,
    ULONG SourcePitch,
    const RECTL *Source,
    ULONG Color
    )
{
    ULONG master;
    ULONG direction;
    LONG srcX;
    LONG srcY;
    LONG dstX;
    LONG dstY;
    ULONG width;
    ULONG height;
    ULONG maxRows;
    ULONG remaining;
    ULONG tileHeight;
    ULONG tileOffset;
    ULONG scissorBottomRight;
    BOOL bottomUp;
    BOOL rightToLeft;

    master =
        QATI_GMC_DST_32BPP |
        QATI_GMC_DST_PITCH_OFFSET_CNTL |
        QATI_GMC_SRC_DSTCOLOR |
        QATI_GMC_DP_SRC_RECT |
        QATI_GMC_CLR_CMP_DISABLE |
        QATI_GMC_WRITE_MASK_SET;
    direction =
        QATI_DP_X_LEFT_TO_RIGHT |
        QATI_DP_Y_TOP_TO_BOTTOM;
    dstX = Destination->left;
    dstY = Destination->top;
    width = (ULONG)(Destination->right - Destination->left);
    height = (ULONG)(Destination->bottom - Destination->top);
    maxRows = QATI_MAX_COMMAND_PIXELS / width;
    srcX = 0;
    srcY = 0;
    bottomUp = FALSE;
    rightToLeft = FALSE;
    scissorBottomRight =
        QatiUsesRadeonPitch(Pdev) ? 0x20002000UL : 0x1fff1fffUL;

    if (Operation == QATI_ACCEL_FILL) {
        master |=
            QATI_GMC_BRUSH_SOLIDCOLOR |
            QATI_GMC_ROP3_PATCOPY;
        if (!Pdev->AccelStateValid || Pdev->CachedColor != Color) {
            QatiWriteMmio(
                Pdev, QATI_REG_DP_BRUSH_FRGD_CLR, Color);
            Pdev->CachedColor = Color;
        }
        Pdev->DirectStats.FillCommands++;
    } else {
        master |=
            QATI_GMC_SRC_PITCH_OFFSET_CNTL |
            QATI_GMC_ROP3_SRCCOPY;
        srcX = Source->left;
        srcY = Source->top;
        if (DestinationOffset == SourceOffset &&
            DestinationPitch == SourcePitch) {
            if (dstX > srcX) {
                direction &= ~QATI_DP_X_LEFT_TO_RIGHT;
                rightToLeft = TRUE;
            }
            if (dstY > srcY) {
                direction &= ~QATI_DP_Y_TOP_TO_BOTTOM;
                bottomUp = TRUE;
            }
        }
        Pdev->DirectStats.CopyCommands++;
    }

    /* Use the full 2D scissor range for DirectDraw surfaces. */
    QatiWriteMmio(
        Pdev,
        QATI_REG_DEFAULT_SC_BOTTOM_RIGHT,
        scissorBottomRight);
    QatiWriteMmio(Pdev, QATI_REG_SC_TOP_LEFT, 0);
    QatiWriteMmio(
        Pdev, QATI_REG_SC_BOTTOM_RIGHT, scissorBottomRight);
    QatiWriteMmio(
        Pdev, QATI_REG_SRC_SC_BOTTOM_RIGHT, scissorBottomRight);
    if (!Pdev->AccelStateValid || Pdev->CachedMaster != master) {
        QatiWriteMmio(
            Pdev, QATI_REG_DP_GUI_MASTER_CNTL, master);
        Pdev->CachedMaster = master;
    }
    QatiWriteMmio(Pdev, QATI_REG_DST_OFFSET, DestinationOffset);
    QatiWriteMmio(
        Pdev,
        QATI_REG_DST_PITCH,
        QatiEncode2dPitch(Pdev, DestinationPitch));
    if (Operation == QATI_ACCEL_COPY) {
        QatiWriteMmio(Pdev, QATI_REG_SRC_OFFSET, SourceOffset);
        QatiWriteMmio(
            Pdev,
            QATI_REG_SRC_PITCH,
            QatiEncode2dPitch(Pdev, SourcePitch));
    }
    if (!Pdev->AccelStateValid ||
        Pdev->CachedDirection != direction) {
        QatiWriteMmio(Pdev, QATI_REG_DP_CNTL, direction);
        Pdev->CachedDirection = direction;
    }
    Pdev->AccelStateValid = TRUE;

    remaining = height;
    tileOffset = 0;
    while (remaining != 0) {
        tileHeight = remaining < maxRows ? remaining : maxRows;
        if (bottomUp) {
            tileOffset = remaining - tileHeight;
        }

        dstX = Destination->left;
        dstY = Destination->top + (LONG)tileOffset;
        if (Operation == QATI_ACCEL_COPY) {
            srcX = Source->left;
            srcY = Source->top + (LONG)tileOffset;
            if (rightToLeft) {
                srcX += (LONG)width - 1;
                dstX += (LONG)width - 1;
            }
            if (bottomUp) {
                srcY += (LONG)tileHeight - 1;
                dstY += (LONG)tileHeight - 1;
            }
            QatiWriteMmio(
                Pdev,
                QATI_REG_SRC_Y_X,
                ((ULONG)srcY << 16) | (ULONG)srcX);
        }
        QatiWriteMmio(
            Pdev,
            QATI_REG_DST_Y_X,
            ((ULONG)dstY << 16) | (ULONG)dstX);
        MemoryBarrier();
        QatiWriteMmio(
            Pdev,
            QATI_REG_DST_HEIGHT_WIDTH,
            (tileHeight << 16) | width);

        remaining -= tileHeight;
        if (!bottomUp) {
            tileOffset += tileHeight;
        }
    }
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
DrvGetDirectDrawInfo(
    DHPDEV DeviceHandle,
    DD_HALINFO *HalInfo,
    DWORD *HeapCount,
    VIDEOMEMORY *HeapList,
    DWORD *FourCcCount,
    DWORD *FourCcList
    )
{
    PQATI_PDEV pdev;
    ULONG heapStart;
    ULONG heapEnd;
    ULONG heapLength;

    UNREFERENCED_PARAMETER(FourCcList);

    pdev = (PQATI_PDEV)DeviceHandle;
    if (pdev == NULL || HalInfo == NULL || HeapCount == NULL ||
        FourCcCount == NULL || pdev->FrameBuffer == NULL ||
        pdev->Mmio == NULL || pdev->BitsPerPixel != QATI_BITS_PER_PIXEL) {
        return FALSE;
    }

    heapStart = (pdev->FrameBufferLength +
        QATI_VRAM_ALIGNMENT - 1) & ~(QATI_VRAM_ALIGNMENT - 1);
    heapEnd = QatiUsableVideoRam(pdev);
    heapLength = heapEnd > heapStart ? heapEnd - heapStart : 0;

    *HeapCount = heapLength == 0 ? 0 : 1;
    *FourCcCount = 0;
    RtlZeroMemory(HalInfo, sizeof(*HalInfo));
    HalInfo->dwSize = sizeof(*HalInfo);
    HalInfo->vmiData.fpPrimary = 0;
    HalInfo->vmiData.dwFlags = 0;
    HalInfo->vmiData.dwDisplayWidth = pdev->Width;
    HalInfo->vmiData.dwDisplayHeight = pdev->Height;
    HalInfo->vmiData.lDisplayPitch = pdev->Stride;
    HalInfo->vmiData.ddpfDisplay.dwSize = sizeof(DDPIXELFORMAT);
    HalInfo->vmiData.ddpfDisplay.dwFlags = DDPF_RGB;
    HalInfo->vmiData.ddpfDisplay.dwRGBBitCount = QATI_BITS_PER_PIXEL;
    HalInfo->vmiData.ddpfDisplay.dwRBitMask = 0x00ff0000;
    HalInfo->vmiData.ddpfDisplay.dwGBitMask = 0x0000ff00;
    HalInfo->vmiData.ddpfDisplay.dwBBitMask = 0x000000ff;
    HalInfo->vmiData.dwOffscreenAlign = QATI_VRAM_ALIGNMENT;
    HalInfo->vmiData.dwOverlayAlign = QATI_VRAM_ALIGNMENT;
    HalInfo->vmiData.dwTextureAlign = QATI_VRAM_ALIGNMENT;
    HalInfo->vmiData.dwZBufferAlign = QATI_VRAM_ALIGNMENT;
    HalInfo->vmiData.dwAlphaAlign = QATI_VRAM_ALIGNMENT;
    HalInfo->vmiData.pvPrimary = pdev->FrameBuffer;

    HalInfo->ddCaps.dwSize = sizeof(HalInfo->ddCaps);
    HalInfo->ddCaps.dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL;
    HalInfo->ddCaps.dwVidMemTotal = heapEnd;
    HalInfo->ddCaps.dwVidMemFree = heapLength;
    HalInfo->ddCaps.dwAlignStrideAlign =
        QatiUsesRadeonPitch(pdev) ? 64 : QATI_VRAM_ALIGNMENT;
    HalInfo->ddCaps.dwRops[0xcc >> 5] |= 1UL << (0xcc & 31);
    HalInfo->ddCaps.dwRops[0xf0 >> 5] |= 1UL << (0xf0 & 31);
    HalInfo->ddCaps.ddsCaps.dwCaps =
        DDSCAPS_PRIMARYSURFACE |
        DDSCAPS_OFFSCREENPLAIN |
        DDSCAPS_VIDEOMEMORY |
        DDSCAPS_LOCALVIDMEM;

    if (HeapList != NULL && heapLength != 0) {
        RtlZeroMemory(HeapList, sizeof(*HeapList));
        HeapList->dwFlags = VIDMEM_ISLINEAR;
        HeapList->fpStart = heapStart;
        HeapList->fpEnd = heapEnd - 1;
        HeapList->ddsCaps.dwCaps =
            DDSCAPS_PRIMARYSURFACE |
            DDSCAPS_OVERLAY |
            DDSCAPS_TEXTURE |
            DDSCAPS_ZBUFFER;
        HeapList->ddsCapsAlt = HeapList->ddsCaps;
    }
    return TRUE;
}

BOOL
DrvEnableDirectDraw(
    DHPDEV DeviceHandle,
    DD_CALLBACKS *Callbacks,
    DD_SURFACECALLBACKS *SurfaceCallbacks,
    DD_PALETTECALLBACKS *PaletteCallbacks
    )
{
    PQATI_PDEV pdev;

    pdev = (PQATI_PDEV)DeviceHandle;
    if (pdev == NULL || Callbacks == NULL ||
        SurfaceCallbacks == NULL || PaletteCallbacks == NULL ||
        pdev->FrameBuffer == NULL || pdev->Mmio == NULL) {
        return FALSE;
    }

    RtlZeroMemory(Callbacks, sizeof(*Callbacks));
    Callbacks->dwSize = sizeof(*Callbacks);
    Callbacks->dwFlags = DDHAL_CB32_MAPMEMORY;
    Callbacks->MapMemory = QatiDirectDrawMapMemory;
    RtlZeroMemory(SurfaceCallbacks, sizeof(*SurfaceCallbacks));
    SurfaceCallbacks->dwSize = sizeof(*SurfaceCallbacks);
    SurfaceCallbacks->dwFlags =
        DDHAL_SURFCB32_BLT |
        DDHAL_SURFCB32_GETBLTSTATUS;
    SurfaceCallbacks->Blt = QatiDirectDrawBlt;
    SurfaceCallbacks->GetBltStatus = QatiDirectDrawGetBltStatus;
    RtlZeroMemory(PaletteCallbacks, sizeof(*PaletteCallbacks));
    PaletteCallbacks->dwSize = sizeof(*PaletteCallbacks);
    return TRUE;
}

static DWORD APIENTRY
QatiDirectDrawMapMemory(
    PDD_MAPMEMORYDATA Data
    )
{
    PQATI_PDEV pdev;
    VIDEO_SHARE_MEMORY shareMemory;
    VIDEO_SHARE_MEMORY_INFORMATION shareInformation;
    DWORD returnedLength;
    DWORD status;

    if (Data == NULL || Data->lpDD == NULL) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    pdev = (PQATI_PDEV)Data->lpDD->dhpdev;
    if (pdev == NULL || pdev->DriverHandle == NULL) {
        Data->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }

    RtlZeroMemory(&shareMemory, sizeof(shareMemory));
    shareMemory.ProcessHandle = Data->hProcess;
    shareMemory.ViewOffset = 0;
    shareMemory.ViewSize = QatiUsableVideoRam(pdev);
    returnedLength = 0;

    if (Data->bMap) {
        if (shareMemory.ViewSize == 0) {
            Data->ddRVal = DDERR_OUTOFVIDEOMEMORY;
            return DDHAL_DRIVER_HANDLED;
        }
        RtlZeroMemory(&shareInformation, sizeof(shareInformation));
        status = EngDeviceIoControl(
            pdev->DriverHandle,
            IOCTL_VIDEO_SHARE_VIDEO_MEMORY,
            &shareMemory,
            sizeof(shareMemory),
            &shareInformation,
            sizeof(shareInformation),
            &returnedLength);
        if (status != NO_ERROR ||
            returnedLength < sizeof(shareInformation) ||
            shareInformation.VirtualAddress == NULL ||
            shareInformation.SharedViewOffset != 0 ||
            shareInformation.SharedViewSize < shareMemory.ViewSize) {
            Data->ddRVal = DDERR_GENERIC;
            return DDHAL_DRIVER_HANDLED;
        }
        Data->fpProcess =
            (FLATPTR)(ULONG_PTR)shareInformation.VirtualAddress;
    } else {
        if (Data->fpProcess == 0) {
            Data->ddRVal = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        shareMemory.RequestedVirtualAddress =
            (PVOID)(ULONG_PTR)Data->fpProcess;
        status = EngDeviceIoControl(
            pdev->DriverHandle,
            IOCTL_VIDEO_UNSHARE_VIDEO_MEMORY,
            &shareMemory,
            sizeof(shareMemory),
            NULL,
            0,
            &returnedLength);
        if (status != NO_ERROR) {
            Data->ddRVal = DDERR_GENERIC;
            return DDHAL_DRIVER_HANDLED;
        }
        Data->fpProcess = 0;
    }

    Data->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

VOID
DrvDisableDirectDraw(
    DHPDEV DeviceHandle
    )
{
    PQATI_PDEV pdev;

    pdev = (PQATI_PDEV)DeviceHandle;
    if (pdev != NULL) {
        QatiSynchronizeDevice(pdev);
        pdev->AccelStateValid = FALSE;
    }
}

static DWORD APIENTRY
QatiDirectDrawBlt(
    PDD_BLTDATA Data
    )
{
    PQATI_PDEV pdev;
    ULONG destinationOffset;
    ULONG destinationPitch;
    ULONG sourceOffset;
    ULONG sourcePitch;
    ULONG allowedFlags;
    ULONG operation;
    ULONG color;

    if (Data == NULL || Data->lpDD == NULL ||
        Data->lpDDDestSurface == NULL) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    pdev = (PQATI_PDEV)Data->lpDD->dhpdev;
    if (pdev == NULL || pdev->Mmio == NULL ||
        pdev->MmioLength < QATI_REG_DP_CNTL + sizeof(ULONG)) {
        return DDHAL_DRIVER_NOTHANDLED;
    }

    allowedFlags =
        DDBLT_ASYNC |
        DDBLT_COLORFILL |
        DDBLT_ROP |
        DDBLT_WAIT |
        DDBLT_DONOTWAIT |
        DDBLT_PRESENTATION |
        DDBLT_LAST_PRESENTATION;
    if (Data->dwFlags & ~allowedFlags) {
        pdev->DirectStats.SoftwareFallbacks++;
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (!QatiGetDirectDrawSurface(
            pdev,
            Data->lpDDDestSurface,
            &Data->rDest,
            &destinationOffset,
            &destinationPitch)) {
        pdev->DirectStats.SoftwareFallbacks++;
        return DDHAL_DRIVER_NOTHANDLED;
    }

    sourceOffset = 0;
    sourcePitch = 0;
    color = 0;
    if (Data->dwFlags & DDBLT_COLORFILL) {
        if (Data->lpDDSrcSurface != NULL ||
            ((Data->dwFlags & DDBLT_ROP) &&
             ((Data->bltFX.dwROP >> 16) & 0xff) != 0xf0)) {
            pdev->DirectStats.SoftwareFallbacks++;
            return DDHAL_DRIVER_NOTHANDLED;
        }
        operation = QATI_ACCEL_FILL;
        color = Data->bltFX.dwFillColor;
    } else {
        if (Data->lpDDSrcSurface == NULL ||
            (Data->dwFlags & DDBLT_ROP) &&
            ((Data->bltFX.dwROP >> 16) & 0xff) != 0xcc ||
            Data->rSrc.right - Data->rSrc.left !=
                Data->rDest.right - Data->rDest.left ||
            Data->rSrc.bottom - Data->rSrc.top !=
                Data->rDest.bottom - Data->rDest.top ||
            !QatiGetDirectDrawSurface(
                pdev,
                Data->lpDDSrcSurface,
                &Data->rSrc,
                &sourceOffset,
                &sourcePitch)) {
            pdev->DirectStats.SoftwareFallbacks++;
            return DDHAL_DRIVER_NOTHANDLED;
        }
        operation = QATI_ACCEL_COPY;
        if (!QatiDirectDrawCopyCanTile(
                destinationOffset,
                destinationPitch,
                &Data->rDest,
                sourceOffset,
                sourcePitch,
                &Data->rSrc)) {
            pdev->DirectStats.SoftwareFallbacks++;
            return DDHAL_DRIVER_NOTHANDLED;
        }
    }

    EngAcquireSemaphore(pdev->AccelSemaphore);
    QatiSubmitDirectDrawLocked(
        pdev,
        operation,
        destinationOffset,
        destinationPitch,
        &Data->rDest,
        sourceOffset,
        sourcePitch,
        &Data->rSrc,
        color);
    EngReleaseSemaphore(pdev->AccelSemaphore);
    Data->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY
QatiDirectDrawGetBltStatus(
    PDD_GETBLTSTATUSDATA Data
    )
{
    PQATI_PDEV pdev;

    if (Data == NULL || Data->lpDD == NULL) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    pdev = (PQATI_PDEV)Data->lpDD->dhpdev;
    if (pdev == NULL ||
        !(Data->dwFlags & (DDGBS_CANBLT | DDGBS_ISBLTDONE))) {
        Data->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }

    /* QEMU completes register-triggered ATI 2D blits inline. */
    QatiSynchronizeDevice(pdev);
    Data->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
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
        Destination != NULL &&
        Destination->right > Destination->left &&
        Destination->bottom > Destination->top) {
        RtlZeroMemory(&command, sizeof(command));
        command.DstX = Destination->left;
        command.DstY = Destination->top;
        command.Width =
            (ULONG)(Destination->right - Destination->left);
        command.Height =
            (ULONG)(Destination->bottom - Destination->top);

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
            if (QatiSubmitClippedAcceleration(
                    pdev, &command, Clip, Destination)) {
                return TRUE;
            }
        } else if (rop4 == QATI_ROP4_SRCCOPY &&
                   Source != NULL &&
                   QatiIsScreenSurface(SourceSurface, pdev) &&
                   (Translation == NULL ||
                    (Translation->flXlate & XO_TRIVIAL))) {
            command.Operation = QATI_ACCEL_COPY;
            command.SrcX = Source->x;
            command.SrcY = Source->y;
            if (QatiSubmitClippedAcceleration(
                    pdev, &command, Clip, Destination)) {
                return TRUE;
            }
        }
    }

    if (pdev != NULL &&
        (QatiIsScreenSurface(DestinationSurface, pdev) ||
         QatiIsScreenSurface(SourceSurface, pdev))) {
        pdev->DirectStats.SoftwareFallbacks++;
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
        Destination != NULL &&
        Destination->right > Destination->left &&
        Destination->bottom > Destination->top) {
        RtlZeroMemory(&command, sizeof(command));
        command.Operation = QATI_ACCEL_COPY;
        command.DstX = Destination->left;
        command.DstY = Destination->top;
        command.Width =
            (ULONG)(Destination->right - Destination->left);
        command.Height =
            (ULONG)(Destination->bottom - Destination->top);
        command.SrcX = Source->x;
        command.SrcY = Source->y;
        if (QatiSubmitClippedAcceleration(
                pdev, &command, Clip, Destination)) {
            return TRUE;
        }
    }

    if (pdev != NULL &&
        (QatiIsScreenSurface(DestinationSurface, pdev) ||
         QatiIsScreenSurface(SourceSurface, pdev))) {
        pdev->DirectStats.SoftwareFallbacks++;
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
    PUCHAR sourceColor;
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

    if (Surface == NULL || Surface->dhpdev == (DHPDEV)0) {
        return SPS_DECLINE;
    }

    pdev = (PQATI_PDEV)Surface->dhpdev;
    if (Flags & SPS_ALPHA) {
        if (!(pdev->Capabilities & QATI_CAP_ARGB_CURSOR) ||
            ColorSurface == NULL ||
            ColorSurface->pvScan0 == NULL ||
            ColorSurface->iBitmapFormat != BMF_32BPP) {
            return SPS_DECLINE;
        }
        width = (ULONG)ColorSurface->sizlBitmap.cx;
        height = (ULONG)ColorSurface->sizlBitmap.cy;
    } else {
        if (MaskSurface == NULL || MaskSurface->pvScan0 == NULL ||
            ColorSurface != NULL ||
            MaskSurface->iBitmapFormat != BMF_1BPP) {
            return SPS_DECLINE;
        }
        width = (ULONG)MaskSurface->sizlBitmap.cx;
        height = (ULONG)MaskSurface->sizlBitmap.cy / 2;
        if (MaskSurface->sizlBitmap.cy != (LONG)(height * 2)) {
            return SPS_DECLINE;
        }
    }
    if (width == 0 || width > QATI_CURSOR_WIDTH ||
        height == 0 || height > QATI_CURSOR_HEIGHT) {
        return SPS_DECLINE;
    }

    shape = (PQATI_CURSOR_SHAPE)EngAllocMem(
        FL_ZERO_MEMORY,
        sizeof(*shape),
        QATI_ALLOC_TAG);
    if (shape == NULL) {
        return SPS_ERROR;
    }
    shape->Width = width;
    shape->Height = height;

    if (Flags & SPS_ALPHA) {
        shape->Format = QATI_CURSOR_FORMAT_ARGB;
        for (row = 0; row < height; row++) {
            sourceColor = (PUCHAR)ColorSurface->pvScan0 +
                (LONG)row * ColorSurface->lDelta;
            RtlCopyMemory(
                &shape->Bits[row * QATI_ARGB_CURSOR_BYTES_PER_ROW],
                sourceColor,
                width * sizeof(ULONG));
        }
    } else {
        shape->Format = QATI_CURSOR_FORMAT_MONO;
        for (row = 0; row < QATI_CURSOR_HEIGHT; row++) {
            destinationAnd = &shape->Bits[
                row * QATI_MONO_CURSOR_BYTES_PER_ROW];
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
            destinationAnd = &shape->Bits[
                row * QATI_MONO_CURSOR_BYTES_PER_ROW];
            destinationXor = destinationAnd + (QATI_CURSOR_WIDTH / 8);
            RtlCopyMemory(destinationAnd, sourceAnd, bytesPerSourceRow);
            RtlCopyMemory(destinationXor, sourceXor, bytesPerSourceRow);
            destinationAnd[bytesPerSourceRow - 1] |=
                (UCHAR)~validMask;
            destinationXor[bytesPerSourceRow - 1] &= validMask;
        }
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
    ((PQATI_STATS)Output)->SoftwareFallbacks +=
        pdev->DirectStats.SoftwareFallbacks;
    return sizeof(QATI_STATS);
}
