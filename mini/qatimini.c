/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "dderror.h"
#include "devioctl.h"
#include "miniport.h"
#include "ntddvdeo.h"
#include "video.h"

#include "qati.h"

#define QATI_MMIO_MIN_LENGTH        0x4000
#define QATI_MIN_VRAM_LENGTH        (4 * 1024 * 1024)
#define QATI_MAX_ACCESS_RANGES      3

typedef struct _QATI_MODE {
    ULONG Width;
    ULONG Height;
} QATI_MODE, *PQATI_MODE;

typedef struct _QATI_DEVICE_EXTENSION {
    PHYSICAL_ADDRESS FrameBufferPhysical;
    PHYSICAL_ADDRESS MmioPhysical;
    ULONG FrameBufferApertureLength;
    ULONG MmioLength;
    ULONG VramLength;
    PUCHAR FrameBuffer;
    PUCHAR Mmio;
    ULONG CurrentMode;
    ULONG CurrentWidth;
    ULONG CurrentHeight;
    ULONG CurrentStride;
    ULONG CursorOffset;
    BOOLEAN CursorShapeValid;
    QATI_STATS Stats;
} QATI_DEVICE_EXTENSION, *PQATI_DEVICE_EXTENSION;

static const QATI_MODE g_QatiModes[QATI_MODE_COUNT] = {
    {  640,  480 },
    {  800,  600 },
    { 1024,  768 },
    { 1280, 1024 }
};

static VOID
QatiWriteRegister(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG Register,
    ULONG Value
    )
{
    VideoPortWriteRegisterUlong(
        (PULONG)(DeviceExtension->Mmio + Register),
        Value);
}

static ULONG
QatiReadRegister(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG Register
    )
{
    return VideoPortReadRegisterUlong(
        (PULONG)(DeviceExtension->Mmio + Register));
}

static VOID
QatiFillModeInformation(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG ModeIndex,
    PVIDEO_MODE_INFORMATION ModeInformation
    )
{
    ULONG stride;

    stride = g_QatiModes[ModeIndex].Width * (QATI_BITS_PER_PIXEL / 8);
    VideoPortZeroMemory(ModeInformation, sizeof(*ModeInformation));
    ModeInformation->Length = sizeof(*ModeInformation);
    ModeInformation->ModeIndex = ModeIndex;
    ModeInformation->VisScreenWidth = g_QatiModes[ModeIndex].Width;
    ModeInformation->VisScreenHeight = g_QatiModes[ModeIndex].Height;
    ModeInformation->ScreenStride = stride;
    ModeInformation->NumberOfPlanes = 1;
    ModeInformation->BitsPerPlane = QATI_BITS_PER_PIXEL;
    ModeInformation->Frequency = 60;
    ModeInformation->XMillimeter = 320;
    ModeInformation->YMillimeter = 240;
    ModeInformation->NumberRedBits = 8;
    ModeInformation->NumberGreenBits = 8;
    ModeInformation->NumberBlueBits = 8;
    ModeInformation->RedMask = 0x00ff0000;
    ModeInformation->GreenMask = 0x0000ff00;
    ModeInformation->BlueMask = 0x000000ff;
    ModeInformation->AttributeFlags =
        VIDEO_MODE_COLOR |
        VIDEO_MODE_GRAPHICS |
        VIDEO_MODE_LINEAR |
        VIDEO_MODE_NO_OFF_SCREEN;
    ModeInformation->VideoMemoryBitmapWidth =
        g_QatiModes[ModeIndex].Width;
    ModeInformation->VideoMemoryBitmapHeight =
        g_QatiModes[ModeIndex].Height;
    ModeInformation->DriverSpecificAttributeFlags = 0;

    UNREFERENCED_PARAMETER(DeviceExtension);
}

static VP_STATUS
QatiSetMode(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG RequestedMode
    )
{
    ULONG modeIndex;
    ULONG width;
    ULONG height;
    ULONG stride;
    ULONG clearLength;

    modeIndex = RequestedMode &
        ~(VIDEO_MODE_NO_ZERO_MEMORY | VIDEO_MODE_MAP_MEM_LINEAR);
    if (modeIndex >= QATI_MODE_COUNT) {
        return ERROR_INVALID_PARAMETER;
    }

    width = g_QatiModes[modeIndex].Width;
    height = g_QatiModes[modeIndex].Height;
    stride = width * (QATI_BITS_PER_PIXEL / 8);
    clearLength = stride * height;
    if (clearLength > DeviceExtension->VramLength - QATI_CURSOR_BYTES) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_EXT_CNTL,
                      QATI_CRTC_DISPLAY_DISABLE);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_CNFG_CNTL, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_H_TOTAL_DISP,
                      ((width / 8) - 1) << 16);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_V_TOTAL_DISP,
                      (height - 1) << 16);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_OFFSET, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_OFFSET_CNTL, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_PITCH, width / 8);

    QatiWriteRegister(DeviceExtension, QATI_REG_DEFAULT_OFFSET, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_DEFAULT_PITCH, width / 8);
    QatiWriteRegister(DeviceExtension, QATI_REG_DEFAULT_SC_BOTTOM_RIGHT,
                      ((height - 1) << 16) | (width - 1));

    DeviceExtension->CurrentMode = modeIndex;
    DeviceExtension->CurrentWidth = width;
    DeviceExtension->CurrentHeight = height;
    DeviceExtension->CurrentStride = stride;
    DeviceExtension->CursorOffset =
        (DeviceExtension->VramLength - QATI_CURSOR_BYTES) & ~15UL;
    DeviceExtension->CursorShapeValid = FALSE;

    if (!(RequestedMode & VIDEO_MODE_NO_ZERO_MEMORY)) {
        VideoPortZeroDeviceMemory(DeviceExtension->FrameBuffer, clearLength);
    }

    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL,
                      QATI_CRTC_EXT_DISP_EN |
                      QATI_CRTC_EN |
                      QATI_CRTC_PIX_WIDTH_32BPP);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_EXT_CNTL, 0);

    DeviceExtension->Stats.ModeSets++;
    return NO_ERROR;
}

static BOOLEAN
QatiValidDestination(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    PQATI_ACCEL_COMMAND Command
    )
{
    if (Command->DstX < 0 || Command->DstY < 0 ||
        Command->Width == 0 || Command->Height == 0) {
        return FALSE;
    }
    if ((ULONG)Command->DstX >= DeviceExtension->CurrentWidth ||
        (ULONG)Command->DstY >= DeviceExtension->CurrentHeight) {
        return FALSE;
    }
    if (Command->Width >
        DeviceExtension->CurrentWidth - (ULONG)Command->DstX ||
        Command->Height >
        DeviceExtension->CurrentHeight - (ULONG)Command->DstY) {
        return FALSE;
    }
    return TRUE;
}

static VP_STATUS
QatiAccelerate(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    PQATI_ACCEL_COMMAND Command
    )
{
    ULONG master;
    ULONG direction;
    LONG srcX;
    LONG srcY;
    LONG dstX;
    LONG dstY;

    if (!QatiValidDestination(DeviceExtension, Command)) {
        return ERROR_INVALID_PARAMETER;
    }

    master = QATI_GMC_DST_32BPP |
             QATI_GMC_SRC_DSTCOLOR |
             QATI_GMC_DP_SRC_RECT;
    direction = QATI_DP_X_LEFT_TO_RIGHT | QATI_DP_Y_TOP_TO_BOTTOM;
    srcX = Command->SrcX;
    srcY = Command->SrcY;
    dstX = Command->DstX;
    dstY = Command->DstY;

    if (Command->Operation == QATI_ACCEL_FILL) {
        master |= QATI_GMC_BRUSH_SOLIDCOLOR | QATI_GMC_ROP3_PATCOPY;
        QatiWriteRegister(DeviceExtension, QATI_REG_DP_BRUSH_FRGD_CLR,
                          Command->Color);
        DeviceExtension->Stats.FillCommands++;
    } else if (Command->Operation == QATI_ACCEL_COPY) {
        if (srcX < 0 || srcY < 0 ||
            (ULONG)srcX >= DeviceExtension->CurrentWidth ||
            (ULONG)srcY >= DeviceExtension->CurrentHeight ||
            Command->Width >
                DeviceExtension->CurrentWidth - (ULONG)srcX ||
            Command->Height >
                DeviceExtension->CurrentHeight - (ULONG)srcY) {
            return ERROR_INVALID_PARAMETER;
        }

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
        DeviceExtension->Stats.CopyCommands++;
    } else {
        return ERROR_INVALID_PARAMETER;
    }

    QatiWriteRegister(DeviceExtension, QATI_REG_DP_GUI_MASTER_CNTL, master);
    QatiWriteRegister(DeviceExtension, QATI_REG_DP_CNTL, direction);
    if (Command->Operation == QATI_ACCEL_COPY) {
        QatiWriteRegister(DeviceExtension, QATI_REG_SRC_Y_X,
                          ((ULONG)srcY << 16) | (ULONG)srcX);
    }
    QatiWriteRegister(DeviceExtension, QATI_REG_DST_Y_X,
                      ((ULONG)dstY << 16) | (ULONG)dstX);
    QatiWriteRegister(DeviceExtension, QATI_REG_DST_HEIGHT_WIDTH,
                      (Command->Height << 16) | Command->Width);

    return NO_ERROR;
}

static VP_STATUS
QatiSetCursorShape(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    PQATI_CURSOR_SHAPE Shape
    )
{
    ULONG crtc;

    if (Shape->Width == 0 || Shape->Width > QATI_CURSOR_WIDTH ||
        Shape->Height == 0 || Shape->Height > QATI_CURSOR_HEIGHT ||
        DeviceExtension->CursorOffset >
            DeviceExtension->VramLength - QATI_CURSOR_BYTES) {
        return ERROR_INVALID_PARAMETER;
    }

    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      DeviceExtension->CursorOffset | 0x80000000);
    VideoPortMoveMemory(
        DeviceExtension->FrameBuffer + DeviceExtension->CursorOffset,
        Shape->Bits,
        QATI_CURSOR_BYTES);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_HORZ_VERT_OFF, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_CLR0, 0x00000000);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_CLR1, 0x00ffffff);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      DeviceExtension->CursorOffset);

    crtc = QatiReadRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL,
                      crtc | QATI_CRTC_CUR_EN);
    DeviceExtension->CursorShapeValid = TRUE;
    DeviceExtension->Stats.CursorShapes++;
    return NO_ERROR;
}

static VP_STATUS
QatiMoveCursor(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    PQATI_CURSOR_MOVE Move
    )
{
    ULONG crtc;
    LONG x;
    LONG y;

    crtc = QatiReadRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL);
    if (!(Move->Flags & QATI_CURSOR_SHOW) ||
        !DeviceExtension->CursorShapeValid) {
        QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL,
                          crtc & ~QATI_CRTC_CUR_EN);
        DeviceExtension->Stats.CursorMoves++;
        return NO_ERROR;
    }

    x = Move->X;
    y = Move->Y;
    if (x >= (LONG)DeviceExtension->CurrentWidth ||
        y >= (LONG)DeviceExtension->CurrentHeight ||
        x <= -(LONG)QATI_CURSOR_WIDTH ||
        y <= -(LONG)QATI_CURSOR_HEIGHT) {
        QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL,
                          crtc & ~QATI_CRTC_CUR_EN);
        DeviceExtension->Stats.CursorMoves++;
        return NO_ERROR;
    }

    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_HORZ_VERT_OFF, 0);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      DeviceExtension->CursorOffset);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_HORZ_VERT_POSN,
                      ((ULONG)x << 16) | (ULONG)y);
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL,
                      crtc | QATI_CRTC_CUR_EN);
    DeviceExtension->Stats.CursorMoves++;
    return NO_ERROR;
}

VP_STATUS
QatiFindAdapter(
    PVOID HwDeviceExtension,
    PVOID HwContext,
    PWSTR ArgumentString,
    PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    PUCHAR Again
    )
{
    PQATI_DEVICE_EXTENSION deviceExtension;
    VIDEO_ACCESS_RANGE accessRanges[QATI_MAX_ACCESS_RANGES];
    ULONG vendorId;
    ULONG deviceId;
    ULONG slot;
    ULONG i;
    VP_STATUS status;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    VideoPortDebugPrint(0, "QATI: HwFindAdapter entered\n");
    if (ConfigInfo->Length < SIZE_OF_NT4_VIDEO_PORT_CONFIG_INFO) {
        VideoPortDebugPrint(
            0,
            "QATI: config info too small: %lu\n",
            ConfigInfo->Length);
        return ERROR_INVALID_PARAMETER;
    }

    deviceExtension = (PQATI_DEVICE_EXTENSION)HwDeviceExtension;
    VideoPortZeroMemory(deviceExtension, sizeof(*deviceExtension));
    VideoPortZeroMemory(accessRanges, sizeof(accessRanges));
    vendorId = QATI_VENDOR_ID;
    deviceId = QATI_DEVICE_ID_RAGE128_PF;
    slot = 0;
    *Again = 0;

    status = VideoPortGetAccessRanges(
        HwDeviceExtension,
        0,
        NULL,
        QATI_MAX_ACCESS_RANGES,
        accessRanges,
        &vendorId,
        &deviceId,
        &slot);
    if (status != NO_ERROR) {
        VideoPortDebugPrint(
            0,
            "QATI: VideoPortGetAccessRanges failed: %lu\n",
            status);
        return status;
    }

    for (i = 0; i < QATI_MAX_ACCESS_RANGES; i++) {
        VideoPortDebugPrint(
            0,
            "QATI: range %lu start=%08lx:%08lx length=%08lx io=%u\n",
            i,
            accessRanges[i].RangeStart.HighPart,
            accessRanges[i].RangeStart.LowPart,
            accessRanges[i].RangeLength,
            accessRanges[i].RangeInIoSpace);
        if (accessRanges[i].RangeInIoSpace) {
            continue;
        }
        if (accessRanges[i].RangeLength >= QATI_MIN_VRAM_LENGTH &&
            accessRanges[i].RangeLength >
                deviceExtension->FrameBufferApertureLength) {
            deviceExtension->FrameBufferPhysical =
                accessRanges[i].RangeStart;
            deviceExtension->FrameBufferApertureLength =
                accessRanges[i].RangeLength;
        } else if (accessRanges[i].RangeLength >= QATI_MMIO_MIN_LENGTH) {
            deviceExtension->MmioPhysical = accessRanges[i].RangeStart;
            deviceExtension->MmioLength = accessRanges[i].RangeLength;
        }
    }

    if (deviceExtension->FrameBufferApertureLength < QATI_MIN_VRAM_LENGTH ||
        deviceExtension->MmioLength < QATI_MMIO_MIN_LENGTH) {
        VideoPortDebugPrint(
            0,
            "QATI: required BARs not found: fb=%lu mmio=%lu\n",
            deviceExtension->FrameBufferApertureLength,
            deviceExtension->MmioLength);
        return ERROR_DEV_NOT_EXIST;
    }

    deviceExtension->Mmio = (PUCHAR)VideoPortGetDeviceBase(
        HwDeviceExtension,
        deviceExtension->MmioPhysical,
        deviceExtension->MmioLength,
        VIDEO_MEMORY_SPACE_MEMORY);
    if (deviceExtension->Mmio == NULL) {
        VideoPortDebugPrint(0, "QATI: MMIO mapping failed\n");
        return ERROR_INVALID_PARAMETER;
    }

    deviceExtension->VramLength =
        QatiReadRegister(deviceExtension, QATI_REG_CNFG_MEMSIZE);
    if (deviceExtension->VramLength < QATI_MIN_VRAM_LENGTH ||
        deviceExtension->VramLength >
            deviceExtension->FrameBufferApertureLength) {
        deviceExtension->VramLength =
            deviceExtension->FrameBufferApertureLength;
    }

    deviceExtension->FrameBuffer = (PUCHAR)VideoPortGetDeviceBase(
        HwDeviceExtension,
        deviceExtension->FrameBufferPhysical,
        deviceExtension->VramLength,
        VIDEO_MEMORY_SPACE_MEMORY);
    if (deviceExtension->FrameBuffer == NULL) {
        VideoPortDebugPrint(0, "QATI: framebuffer mapping failed\n");
        return ERROR_INVALID_PARAMETER;
    }

    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->HardwareStateSize = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;

    deviceExtension->Stats.Version = QATI_STATS_VERSION;
    VideoPortDebugPrint(
        0,
        "QATI: HwFindAdapter succeeded: vram=%lu\n",
        deviceExtension->VramLength);
    return NO_ERROR;
}

BOOLEAN
QatiInitialize(
    PVOID HwDeviceExtension
    )
{
    PQATI_DEVICE_EXTENSION deviceExtension;

    deviceExtension = (PQATI_DEVICE_EXTENSION)HwDeviceExtension;
    VideoPortDebugPrint(0, "QATI: HwInitialize entered\n");
    return QatiSetMode(deviceExtension, 0) == NO_ERROR;
}

BOOLEAN
QatiStartIO(
    PVOID HwDeviceExtension,
    PVIDEO_REQUEST_PACKET RequestPacket
    )
{
    PQATI_DEVICE_EXTENSION deviceExtension;
    VP_STATUS status;
    ULONG information;

    deviceExtension = (PQATI_DEVICE_EXTENSION)HwDeviceExtension;
    status = ERROR_INVALID_FUNCTION;
    information = 0;

    switch (RequestPacket->IoControlCode) {
    case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
        if (RequestPacket->OutputBufferLength < sizeof(VIDEO_NUM_MODES)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information = sizeof(VIDEO_NUM_MODES);
        } else {
            PVIDEO_NUM_MODES numberModes;
            numberModes = (PVIDEO_NUM_MODES)RequestPacket->OutputBuffer;
            numberModes->NumModes = QATI_MODE_COUNT;
            numberModes->ModeInformationLength =
                sizeof(VIDEO_MODE_INFORMATION);
            status = NO_ERROR;
            information = sizeof(VIDEO_NUM_MODES);
        }
        break;

    case IOCTL_VIDEO_QUERY_AVAIL_MODES:
        if (RequestPacket->OutputBufferLength <
            QATI_MODE_COUNT * sizeof(VIDEO_MODE_INFORMATION)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information =
                QATI_MODE_COUNT * sizeof(VIDEO_MODE_INFORMATION);
        } else {
            PVIDEO_MODE_INFORMATION modeInformation;
            ULONG i;
            modeInformation =
                (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer;
            for (i = 0; i < QATI_MODE_COUNT; i++) {
                QatiFillModeInformation(
                    deviceExtension, i, &modeInformation[i]);
            }
            status = NO_ERROR;
            information =
                QATI_MODE_COUNT * sizeof(VIDEO_MODE_INFORMATION);
        }
        break;

    case IOCTL_VIDEO_QUERY_CURRENT_MODE:
        if (RequestPacket->OutputBufferLength <
            sizeof(VIDEO_MODE_INFORMATION)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information = sizeof(VIDEO_MODE_INFORMATION);
        } else {
            QatiFillModeInformation(
                deviceExtension,
                deviceExtension->CurrentMode,
                (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer);
            status = NO_ERROR;
            information = sizeof(VIDEO_MODE_INFORMATION);
        }
        break;

    case IOCTL_VIDEO_SET_CURRENT_MODE:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MODE)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            status = QatiSetMode(
                deviceExtension,
                ((PVIDEO_MODE)RequestPacket->InputBuffer)->RequestedMode);
        }
        break;

    case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY) ||
            RequestPacket->OutputBufferLength <
                sizeof(VIDEO_MEMORY_INFORMATION)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information = sizeof(VIDEO_MEMORY_INFORMATION);
        } else {
            PVIDEO_MEMORY videoMemory;
            PVIDEO_MEMORY_INFORMATION memoryInformation;
            PVOID virtualAddress;
            ULONG length;
            ULONG inIoSpace;

            videoMemory = (PVIDEO_MEMORY)RequestPacket->InputBuffer;
            memoryInformation =
                (PVIDEO_MEMORY_INFORMATION)RequestPacket->OutputBuffer;
            virtualAddress = videoMemory->RequestedVirtualAddress;
            length = deviceExtension->VramLength;
            inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
            status = VideoPortMapMemory(
                HwDeviceExtension,
                deviceExtension->FrameBufferPhysical,
                &length,
                &inIoSpace,
                &virtualAddress);
            if (status == NO_ERROR) {
                memoryInformation->VideoRamBase = virtualAddress;
                memoryInformation->VideoRamLength = length;
                memoryInformation->FrameBufferBase = virtualAddress;
                memoryInformation->FrameBufferLength =
                    deviceExtension->CurrentStride *
                    deviceExtension->CurrentHeight;
                information = sizeof(VIDEO_MEMORY_INFORMATION);
            }
        }
        break;

    case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            status = VideoPortUnmapMemory(
                HwDeviceExtension,
                ((PVIDEO_MEMORY)RequestPacket->InputBuffer)->
                    RequestedVirtualAddress,
                NULL);
        }
        break;

    case IOCTL_VIDEO_RESET_DEVICE:
        status = QatiSetMode(deviceExtension, 0);
        break;

    case IOCTL_QATI_ACCEL:
        if (RequestPacket->InputBufferLength <
            sizeof(QATI_ACCEL_COMMAND)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            status = QatiAccelerate(
                deviceExtension,
                (PQATI_ACCEL_COMMAND)RequestPacket->InputBuffer);
        }
        break;

    case IOCTL_QATI_CURSOR_SHAPE:
        if (RequestPacket->InputBufferLength <
            sizeof(QATI_CURSOR_SHAPE)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            status = QatiSetCursorShape(
                deviceExtension,
                (PQATI_CURSOR_SHAPE)RequestPacket->InputBuffer);
        }
        break;

    case IOCTL_QATI_CURSOR_MOVE:
        if (RequestPacket->InputBufferLength <
            sizeof(QATI_CURSOR_MOVE)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            status = QatiMoveCursor(
                deviceExtension,
                (PQATI_CURSOR_MOVE)RequestPacket->InputBuffer);
        }
        break;

    case IOCTL_QATI_QUERY_STATS:
        if (RequestPacket->OutputBufferLength < sizeof(QATI_STATS)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information = sizeof(QATI_STATS);
        } else {
            VideoPortMoveMemory(
                RequestPacket->OutputBuffer,
                &deviceExtension->Stats,
                sizeof(QATI_STATS));
            status = NO_ERROR;
            information = sizeof(QATI_STATS);
        }
        break;

    case IOCTL_QATI_DIAGNOSTIC_STAGE:
        if (RequestPacket->InputBufferLength < sizeof(ULONG)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            QatiWriteRegister(
                deviceExtension,
                QATI_REG_BIOS_0_SCRATCH,
                *(PULONG)RequestPacket->InputBuffer);
            status = NO_ERROR;
        }
        break;

    case IOCTL_QATI_MAP_MMIO:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY) ||
            RequestPacket->OutputBufferLength <
                sizeof(VIDEO_MEMORY_INFORMATION)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information = sizeof(VIDEO_MEMORY_INFORMATION);
        } else {
            PVIDEO_MEMORY videoMemory;
            PVIDEO_MEMORY_INFORMATION memoryInformation;
            PVOID virtualAddress;
            ULONG length;
            ULONG inIoSpace;

            videoMemory =
                (PVIDEO_MEMORY)RequestPacket->InputBuffer;
            memoryInformation =
                (PVIDEO_MEMORY_INFORMATION)RequestPacket->OutputBuffer;
            virtualAddress = videoMemory->RequestedVirtualAddress;
            length = deviceExtension->MmioLength;
            inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
            status = VideoPortMapMemory(
                HwDeviceExtension,
                deviceExtension->MmioPhysical,
                &length,
                &inIoSpace,
                &virtualAddress);
            if (status == NO_ERROR) {
                memoryInformation->VideoRamBase = virtualAddress;
                memoryInformation->VideoRamLength = length;
                memoryInformation->FrameBufferBase =
                    virtualAddress;
                memoryInformation->FrameBufferLength = length;
                information = sizeof(VIDEO_MEMORY_INFORMATION);
            }
        }
        break;
    }

    RequestPacket->StatusBlock->Status = status;
    RequestPacket->StatusBlock->Information = information;
    return TRUE;
}

BOOLEAN
QatiResetHw(
    PVOID HwDeviceExtension,
    ULONG Columns,
    ULONG Rows
    )
{
    PQATI_DEVICE_EXTENSION deviceExtension;

    UNREFERENCED_PARAMETER(Columns);
    UNREFERENCED_PARAMETER(Rows);

    deviceExtension = (PQATI_DEVICE_EXTENSION)HwDeviceExtension;
    QatiWriteRegister(deviceExtension, QATI_REG_CRTC_GEN_CNTL, 0);
    QatiWriteRegister(deviceExtension, QATI_REG_CRTC_EXT_CNTL, 0);
    return TRUE;
}

VP_STATUS
QatiSetPowerState(
    PVOID HwDeviceExtension,
    ULONG HwId,
    PVIDEO_POWER_MANAGEMENT VideoPowerControl
    )
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(HwId);
    UNREFERENCED_PARAMETER(VideoPowerControl);
    return NO_ERROR;
}

VP_STATUS
QatiGetPowerState(
    PVOID HwDeviceExtension,
    ULONG HwId,
    PVIDEO_POWER_MANAGEMENT VideoPowerControl
    )
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(HwId);
    UNREFERENCED_PARAMETER(VideoPowerControl);
    return NO_ERROR;
}

VP_STATUS
QatiGetVideoChildDescriptor(
    PVOID HwDeviceExtension,
    PVIDEO_CHILD_ENUM_INFO ChildEnumInfo,
    PVIDEO_CHILD_TYPE ChildType,
    PVOID ChildDescriptor,
    PULONG ChildId,
    PULONG Unused
    )
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(ChildEnumInfo);
    UNREFERENCED_PARAMETER(ChildType);
    UNREFERENCED_PARAMETER(ChildDescriptor);
    UNREFERENCED_PARAMETER(ChildId);
    UNREFERENCED_PARAMETER(Unused);
    return ERROR_NO_MORE_DEVICES;
}

ULONG
DriverEntry(
    PVOID Context1,
    PVOID Context2
    )
{
    VIDEO_HW_INITIALIZATION_DATA initializationData;
    ULONG status;

    VideoPortDebugPrint(0, "QATI: DriverEntry entered\n");
    VideoPortZeroMemory(&initializationData, sizeof(initializationData));
    initializationData.HwInitDataSize = sizeof(initializationData);
    initializationData.AdapterInterfaceType = PCIBus;
    initializationData.HwFindAdapter = QatiFindAdapter;
    initializationData.HwInitialize = QatiInitialize;
    initializationData.HwStartIO = QatiStartIO;
    initializationData.HwResetHw = QatiResetHw;
    initializationData.HwSetPowerState = QatiSetPowerState;
    initializationData.HwGetPowerState = QatiGetPowerState;
    initializationData.HwGetVideoChildDescriptor =
        QatiGetVideoChildDescriptor;
    initializationData.HwDeviceExtensionSize =
        sizeof(QATI_DEVICE_EXTENSION);

    status = VideoPortInitialize(
        Context1,
        Context2,
        &initializationData,
        NULL);
    VideoPortDebugPrint(
        0,
        "QATI: VideoPortInitialize returned %lu\n",
        status);
    return status;
}
