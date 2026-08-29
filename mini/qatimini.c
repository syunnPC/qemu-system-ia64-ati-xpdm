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
#define QATI_MAX_CRTC_WIDTH         4088

/* Rage128 MONID(1-2) GPIO layout used by QEMU's ati_i2c(). */
#define QATI_R128_DDC_DATA_OUT      0x00000002UL
#define QATI_R128_DDC_CLOCK_OUT     0x00000004UL
#define QATI_R128_DDC_DATA_IN       0x00000200UL
#define QATI_R128_DDC_DATA_ENABLE   0x00020000UL
#define QATI_R128_DDC_CLOCK_ENABLE  0x00040000UL
#define QATI_R128_DDC_MONID_ENABLE  0x02000000UL

/* Radeon VGA_DDC GPIO layout. */
#define QATI_R100_DDC_DATA_OUT      0x00000001UL
#define QATI_R100_DDC_CLOCK_OUT     0x00000002UL
#define QATI_R100_DDC_DATA_IN       0x00000100UL
#define QATI_R100_DDC_DATA_ENABLE   0x00010000UL
#define QATI_R100_DDC_CLOCK_ENABLE  0x00020000UL
#define QATI_DDC_ADDRESS            0x50

typedef struct _QATI_MODE {
    ULONG Width;
    ULONG Height;
    ULONG Frequency;
} QATI_MODE, *PQATI_MODE;

typedef struct _QATI_DEVICE_EXTENSION {
    ULONG DeviceId;
    ULONG Capabilities;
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
    ULONG CursorFormat;
    ULONG CursorStride;
    BOOLEAN CursorShapeValid;
    BOOLEAN EdidValid;
    UCHAR Edid[QATI_EDID_BLOCK_SIZE];
    ULONG ModeCount;
    QATI_MODE Modes[QATI_MAX_MODE_COUNT];
    ULONG MonitorWidthMillimeter;
    ULONG MonitorHeightMillimeter;
    QATI_STATS Stats;
} QATI_DEVICE_EXTENSION, *PQATI_DEVICE_EXTENSION;

static const QATI_MODE g_QatiSafeModes[] = {
    {  640,  480, 60 },
    {  800,  600, 60 },
    { 1024,  768, 60 },
    { 1280, 1024, 60 }
};

static const ULONG g_QatiSupportedDeviceIds[] = {
    QATI_DEVICE_ID_RAGE128_PF,
    QATI_DEVICE_ID_RADEON_QY,
    QATI_DEVICE_ID_ES1000
};

typedef struct _QATI_EDID_BIT_MODE {
    UCHAR Byte;
    UCHAR Mask;
    USHORT Width;
    USHORT Height;
    UCHAR Frequency;
} QATI_EDID_BIT_MODE, *PQATI_EDID_BIT_MODE;

static const QATI_EDID_BIT_MODE g_QatiEstablishedModes[] = {
    { 35, 0x80,  720,  400, 70 },
    { 35, 0x40,  720,  400, 88 },
    { 35, 0x20,  640,  480, 60 },
    { 35, 0x10,  640,  480, 67 },
    { 35, 0x08,  640,  480, 72 },
    { 35, 0x04,  640,  480, 75 },
    { 35, 0x02,  800,  600, 56 },
    { 35, 0x01,  800,  600, 60 },
    { 36, 0x80,  800,  600, 72 },
    { 36, 0x40,  800,  600, 75 },
    { 36, 0x20,  832,  624, 75 },
    { 36, 0x08, 1024,  768, 60 },
    { 36, 0x04, 1024,  768, 70 },
    { 36, 0x02, 1024,  768, 75 },
    { 36, 0x01, 1280, 1024, 75 },
    { 37, 0x80, 1152,  870, 75 }
};

/* EDID additional standard timings descriptor, matching QEMU's generator. */
static const QATI_EDID_BIT_MODE g_QatiAdditionalModes[] = {
    { 10, 0x01, 1920, 1200, 60 },
    {  9, 0x04, 1600, 1200, 60 },
    {  9, 0x20, 1680, 1050, 60 },
    {  8, 0x20, 1440,  900, 60 },
    {  7, 0x02, 1280, 1024, 60 },
    {  7, 0x08, 1280,  960, 60 },
    {  7, 0x40, 1280,  768, 60 },
    { 11, 0x20, 1920, 1440, 60 },
    { 10, 0x08, 1856, 1392, 60 },
    { 10, 0x20, 1792, 1344, 60 },
    {  8, 0x02, 1440, 1050, 60 },
    {  8, 0x80, 1360,  768, 60 }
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

static BOOLEAN
QatiIsRadeon(
    PQATI_DEVICE_EXTENSION DeviceExtension
    )
{
    return DeviceExtension->DeviceId == QATI_DEVICE_ID_RADEON_QY ||
           DeviceExtension->DeviceId == QATI_DEVICE_ID_ES1000;
}

static ULONG
QatiCapabilitiesForDevice(
    ULONG DeviceId
    )
{
    if (DeviceId == QATI_DEVICE_ID_RADEON_QY) {
        return QATI_CAP_RADEON_2D |
               QATI_CAP_ARGB_CURSOR;
    }
    if (DeviceId == QATI_DEVICE_ID_ES1000) {
        return QATI_CAP_RADEON_2D |
               QATI_CAP_ARGB_CURSOR;
    }
    return 0;
}

static BOOLEAN
QatiDeviceIdSupported(
    ULONG DeviceId
    )
{
    ULONG i;

    for (i = 0;
         i < sizeof(g_QatiSupportedDeviceIds) /
             sizeof(g_QatiSupportedDeviceIds[0]);
         i++) {
        if (g_QatiSupportedDeviceIds[i] == DeviceId) {
            return TRUE;
        }
    }
    return FALSE;
}

static ULONG
QatiDdcSetLines(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    BOOLEAN ClockHigh,
    BOOLEAN DataHigh
    )
{
    ULONG registerOffset;
    ULONG dataOut;
    ULONG clockOut;
    ULONG value;

    if (QatiIsRadeon(DeviceExtension)) {
        registerOffset = QATI_REG_GPIO_VGA_DDC;
        dataOut = QATI_R100_DDC_DATA_OUT;
        clockOut = QATI_R100_DDC_CLOCK_OUT;
        value = QATI_R100_DDC_DATA_ENABLE |
                QATI_R100_DDC_CLOCK_ENABLE;
    } else {
        registerOffset = QATI_REG_GPIO_MONID;
        dataOut = QATI_R128_DDC_DATA_OUT;
        clockOut = QATI_R128_DDC_CLOCK_OUT;
        value = QATI_R128_DDC_MONID_ENABLE |
                QATI_R128_DDC_DATA_ENABLE |
                QATI_R128_DDC_CLOCK_ENABLE;
    }
    if (ClockHigh) {
        value |= clockOut;
    }
    if (DataHigh) {
        value |= dataOut;
    }
    QatiWriteRegister(DeviceExtension, registerOffset, value);
    return QatiReadRegister(DeviceExtension, registerOffset);
}

static VOID
QatiDdcStart(
    PQATI_DEVICE_EXTENSION DeviceExtension
    )
{
    QatiDdcSetLines(DeviceExtension, TRUE, TRUE);
    QatiDdcSetLines(DeviceExtension, TRUE, FALSE);
    QatiDdcSetLines(DeviceExtension, FALSE, FALSE);
}

static VOID
QatiDdcStop(
    PQATI_DEVICE_EXTENSION DeviceExtension
    )
{
    QatiDdcSetLines(DeviceExtension, FALSE, FALSE);
    QatiDdcSetLines(DeviceExtension, TRUE, FALSE);
    QatiDdcSetLines(DeviceExtension, TRUE, TRUE);
}

static VOID
QatiDdcWriteBit(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    BOOLEAN Bit
    )
{
    QatiDdcSetLines(DeviceExtension, FALSE, Bit);
    QatiDdcSetLines(DeviceExtension, TRUE, Bit);
    QatiDdcSetLines(DeviceExtension, FALSE, Bit);
}

static BOOLEAN
QatiDdcReadBit(
    PQATI_DEVICE_EXTENSION DeviceExtension
    )
{
    ULONG value;

    QatiDdcSetLines(DeviceExtension, FALSE, TRUE);
    value = QatiDdcSetLines(DeviceExtension, TRUE, TRUE);
    QatiDdcSetLines(DeviceExtension, FALSE, TRUE);
    return (value & (QatiIsRadeon(DeviceExtension) ?
                     QATI_R100_DDC_DATA_IN :
                     QATI_R128_DDC_DATA_IN)) != 0;
}

static BOOLEAN
QatiDdcWriteByte(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    UCHAR Value
    )
{
    UCHAR mask;

    for (mask = 0x80; mask != 0; mask >>= 1) {
        QatiDdcWriteBit(DeviceExtension, (Value & mask) != 0);
    }
    return !QatiDdcReadBit(DeviceExtension);
}

static UCHAR
QatiDdcReadByte(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    BOOLEAN Acknowledge
    )
{
    UCHAR value;
    ULONG bit;

    value = 0;
    for (bit = 0; bit < 8; bit++) {
        value = (UCHAR)(value << 1);
        if (QatiDdcReadBit(DeviceExtension)) {
            value |= 1;
        }
    }
    QatiDdcWriteBit(DeviceExtension, !Acknowledge);
    return value;
}

static BOOLEAN
QatiEdidChecksumValid(
    const UCHAR *Edid
    )
{
    static const UCHAR header[8] = {
        0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00
    };
    UCHAR checksum;
    ULONG i;

    if (VideoPortCompareMemory((PVOID)Edid, (PVOID)header, sizeof(header)) !=
        sizeof(header)) {
        return FALSE;
    }

    checksum = 0;
    for (i = 0; i < QATI_EDID_BLOCK_SIZE; i++) {
        checksum = (UCHAR)(checksum + Edid[i]);
    }
    return checksum == 0;
}

static BOOLEAN
QatiReadEdid(
    PQATI_DEVICE_EXTENSION DeviceExtension
    )
{
    ULONG i;
    BOOLEAN success;

    /* Recover the DDC bus before reading EDID. */
    QatiDdcSetLines(DeviceExtension, TRUE, TRUE);
    for (i = 0; i < 9; i++) {
        QatiDdcSetLines(DeviceExtension, FALSE, TRUE);
        QatiDdcSetLines(DeviceExtension, TRUE, TRUE);
    }
    QatiDdcStop(DeviceExtension);

    success = FALSE;
    QatiDdcStart(DeviceExtension);
    if (!QatiDdcWriteByte(
            DeviceExtension, (UCHAR)(QATI_DDC_ADDRESS << 1)) ||
        !QatiDdcWriteByte(DeviceExtension, 0)) {
        goto Finished;
    }

    QatiDdcStart(DeviceExtension);
    if (!QatiDdcWriteByte(
            DeviceExtension,
            (UCHAR)((QATI_DDC_ADDRESS << 1) | 1))) {
        goto Finished;
    }

    for (i = 0; i < QATI_EDID_BLOCK_SIZE; i++) {
        DeviceExtension->Edid[i] = QatiDdcReadByte(
            DeviceExtension, i + 1 < QATI_EDID_BLOCK_SIZE);
    }
    success = QatiEdidChecksumValid(DeviceExtension->Edid);

Finished:
    QatiDdcStop(DeviceExtension);
    if (!success) {
        VideoPortZeroMemory(
            DeviceExtension->Edid, sizeof(DeviceExtension->Edid));
    }
    DeviceExtension->EdidValid = success;
    return success;
}

static BOOLEAN
QatiModeFits(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG Width,
    ULONG Height
    )
{
    ULONGLONG required;
    ULONG usableVram;

    /* CRTC pitch uses 11 bits in eight-pixel units. Radeon 2D pitch
     * requires 64-byte alignment. */
    if (Width < 320 || Height < 200 ||
        (Width & 7) != 0 || Width > QATI_MAX_CRTC_WIDTH ||
        Height > 4096 ||
        (QatiIsRadeon(DeviceExtension) && (Width & 15) != 0)) {
        return FALSE;
    }
    if (DeviceExtension->VramLength <= QATI_CURSOR_RESERVE_BYTES) {
        return FALSE;
    }

    usableVram = DeviceExtension->VramLength - QATI_CURSOR_RESERVE_BYTES;
    required = (ULONGLONG)Width * Height *
               (QATI_BITS_PER_PIXEL / 8);
    return required <= usableVram;
}

static BOOLEAN
QatiAddMode(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG Width,
    ULONG Height,
    ULONG Frequency
    )
{
    ULONG i;
    PQATI_MODE mode;

    if (Frequency == 0 || Frequency > 1000) {
        Frequency = 60;
    }
    if (!QatiModeFits(DeviceExtension, Width, Height)) {
        return FALSE;
    }
    for (i = 0; i < DeviceExtension->ModeCount; i++) {
        mode = &DeviceExtension->Modes[i];
        if (mode->Width == Width && mode->Height == Height &&
            mode->Frequency == Frequency) {
            return TRUE;
        }
    }
    if (DeviceExtension->ModeCount >= QATI_MAX_MODE_COUNT) {
        return FALSE;
    }

    mode = &DeviceExtension->Modes[DeviceExtension->ModeCount++];
    mode->Width = Width;
    mode->Height = Height;
    mode->Frequency = Frequency;
    return TRUE;
}

static BOOLEAN
QatiAddDetailedTiming(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    const UCHAR *Descriptor
    )
{
    ULONG pixelClock;
    ULONG width;
    ULONG height;
    ULONG horizontalBlank;
    ULONG verticalBlank;
    ULONG frequency;
    ULONG widthMillimeter;
    ULONG heightMillimeter;
    ULONGLONG totalPixels;

    pixelClock = Descriptor[0] | ((ULONG)Descriptor[1] << 8);
    if (pixelClock == 0) {
        return FALSE;
    }

    width = Descriptor[2] | ((ULONG)(Descriptor[4] & 0xf0) << 4);
    horizontalBlank =
        Descriptor[3] | ((ULONG)(Descriptor[4] & 0x0f) << 8);
    height = Descriptor[5] | ((ULONG)(Descriptor[7] & 0xf0) << 4);
    verticalBlank =
        Descriptor[6] | ((ULONG)(Descriptor[7] & 0x0f) << 8);
    if (width == 0 || height == 0) {
        return FALSE;
    }

    totalPixels = (ULONGLONG)(width + horizontalBlank) *
                  (height + verticalBlank);
    if (totalPixels == 0) {
        return FALSE;
    }
    frequency = (ULONG)(((ULONGLONG)pixelClock * 10000 +
                         totalPixels / 2) / totalPixels);

    widthMillimeter =
        Descriptor[12] | ((ULONG)(Descriptor[14] & 0xf0) << 4);
    heightMillimeter =
        Descriptor[13] | ((ULONG)(Descriptor[14] & 0x0f) << 8);
    if (widthMillimeter != 0 && heightMillimeter != 0) {
        DeviceExtension->MonitorWidthMillimeter = widthMillimeter;
        DeviceExtension->MonitorHeightMillimeter = heightMillimeter;
    }
    return QatiAddMode(
        DeviceExtension, width, height, frequency);
}

static VOID
QatiAddStandardTiming(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    const UCHAR *Timing
    )
{
    ULONG width;
    ULONG height;
    ULONG frequency;

    if (Timing[0] == 0x01 && Timing[1] == 0x01) {
        return;
    }

    width = ((ULONG)Timing[0] + 31) * 8;
    switch (Timing[1] >> 6) {
    case 0:
        height = width * 10 / 16;
        break;
    case 1:
        height = width * 3 / 4;
        break;
    case 2:
        height = width * 4 / 5;
        break;
    default:
        height = width * 9 / 16;
        break;
    }
    frequency = (Timing[1] & 0x3f) + 60;
    QatiAddMode(DeviceExtension, width, height, frequency);
}

static VOID
QatiBuildModeList(
    PQATI_DEVICE_EXTENSION DeviceExtension
    )
{
    ULONG i;
    ULONG descriptorOffset;

    DeviceExtension->ModeCount = 0;
    DeviceExtension->MonitorWidthMillimeter = 320;
    DeviceExtension->MonitorHeightMillimeter = 240;

    if (DeviceExtension->EdidValid) {
        if (DeviceExtension->Edid[21] != 0 &&
            DeviceExtension->Edid[22] != 0) {
            DeviceExtension->MonitorWidthMillimeter =
                DeviceExtension->Edid[21] * 10;
            DeviceExtension->MonitorHeightMillimeter =
                DeviceExtension->Edid[22] * 10;
        }

        /* Add detailed timings before other EDID modes. */
        for (descriptorOffset = 54;
             descriptorOffset + 18 <= 126;
             descriptorOffset += 18) {
            QatiAddDetailedTiming(
                DeviceExtension,
                &DeviceExtension->Edid[descriptorOffset]);
        }
        for (i = 38; i < 54; i += 2) {
            QatiAddStandardTiming(
                DeviceExtension, &DeviceExtension->Edid[i]);
        }
        for (i = 0;
             i < sizeof(g_QatiEstablishedModes) /
                 sizeof(g_QatiEstablishedModes[0]);
             i++) {
            const QATI_EDID_BIT_MODE *bitMode;

            bitMode = &g_QatiEstablishedModes[i];
            if (DeviceExtension->Edid[bitMode->Byte] & bitMode->Mask) {
                QatiAddMode(
                    DeviceExtension,
                    bitMode->Width,
                    bitMode->Height,
                    bitMode->Frequency);
            }
        }

        for (descriptorOffset = 54;
             descriptorOffset + 18 <= 126;
             descriptorOffset += 18) {
            const UCHAR *descriptor;

            descriptor = &DeviceExtension->Edid[descriptorOffset];
            if (descriptor[0] != 0 || descriptor[1] != 0 ||
                descriptor[2] != 0 || descriptor[3] != 0xf7) {
                continue;
            }
            for (i = 0;
                 i < sizeof(g_QatiAdditionalModes) /
                     sizeof(g_QatiAdditionalModes[0]);
                 i++) {
                const QATI_EDID_BIT_MODE *bitMode;

                bitMode = &g_QatiAdditionalModes[i];
                if (descriptor[bitMode->Byte] & bitMode->Mask) {
                    QatiAddMode(
                        DeviceExtension,
                        bitMode->Width,
                        bitMode->Height,
                        bitMode->Frequency);
                }
            }
        }
    }

    for (i = 0;
         i < sizeof(g_QatiSafeModes) / sizeof(g_QatiSafeModes[0]);
         i++) {
        QatiAddMode(
            DeviceExtension,
            g_QatiSafeModes[i].Width,
            g_QatiSafeModes[i].Height,
            g_QatiSafeModes[i].Frequency);
    }
}

static VOID
QatiFillModeInformation(
    PQATI_DEVICE_EXTENSION DeviceExtension,
    ULONG ModeIndex,
    PVIDEO_MODE_INFORMATION ModeInformation
    )
{
    ULONG stride;
    PQATI_MODE mode;

    mode = &DeviceExtension->Modes[ModeIndex];
    stride = mode->Width * (QATI_BITS_PER_PIXEL / 8);
    VideoPortZeroMemory(ModeInformation, sizeof(*ModeInformation));
    ModeInformation->Length = sizeof(*ModeInformation);
    ModeInformation->ModeIndex = ModeIndex;
    ModeInformation->VisScreenWidth = mode->Width;
    ModeInformation->VisScreenHeight = mode->Height;
    ModeInformation->ScreenStride = stride;
    ModeInformation->NumberOfPlanes = 1;
    ModeInformation->BitsPerPlane = QATI_BITS_PER_PIXEL;
    ModeInformation->Frequency = mode->Frequency;
    ModeInformation->XMillimeter =
        DeviceExtension->MonitorWidthMillimeter;
    ModeInformation->YMillimeter =
        DeviceExtension->MonitorHeightMillimeter;
    ModeInformation->NumberRedBits = 8;
    ModeInformation->NumberGreenBits = 8;
    ModeInformation->NumberBlueBits = 8;
    ModeInformation->RedMask = 0x00ff0000;
    ModeInformation->GreenMask = 0x0000ff00;
    ModeInformation->BlueMask = 0x000000ff;
    ModeInformation->AttributeFlags =
        VIDEO_MODE_COLOR |
        VIDEO_MODE_GRAPHICS |
        VIDEO_MODE_LINEAR;
    ModeInformation->VideoMemoryBitmapWidth =
        mode->Width;
    ModeInformation->VideoMemoryBitmapHeight =
        DeviceExtension->VramLength / ModeInformation->ScreenStride;
    ModeInformation->DriverSpecificAttributeFlags = 0;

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
    if (modeIndex >= DeviceExtension->ModeCount) {
        return ERROR_INVALID_PARAMETER;
    }

    width = DeviceExtension->Modes[modeIndex].Width;
    height = DeviceExtension->Modes[modeIndex].Height;
    stride = width * (QATI_BITS_PER_PIXEL / 8);
    clearLength = stride * height;
    if (clearLength >
        DeviceExtension->VramLength - QATI_CURSOR_RESERVE_BYTES) {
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

    if (QatiIsRadeon(DeviceExtension)) {
        /* Radeon decodes DEFAULT_OFFSET as DEFAULT_PITCH_OFFSET;
         * pitch is in bytes and scissor bounds are exclusive. */
        QatiWriteRegister(DeviceExtension, QATI_REG_DEFAULT_OFFSET,
                          stride << 16);
        QatiWriteRegister(DeviceExtension,
                          QATI_REG_DEFAULT_SC_BOTTOM_RIGHT,
                          (height << 16) | width);
    } else {
        QatiWriteRegister(DeviceExtension, QATI_REG_DEFAULT_OFFSET, 0);
        QatiWriteRegister(DeviceExtension, QATI_REG_DEFAULT_PITCH,
                          width / 8);
        QatiWriteRegister(DeviceExtension,
                          QATI_REG_DEFAULT_SC_BOTTOM_RIGHT,
                          ((height - 1) << 16) | (width - 1));
    }

    DeviceExtension->CurrentMode = modeIndex;
    DeviceExtension->CurrentWidth = width;
    DeviceExtension->CurrentHeight = height;
    DeviceExtension->CurrentStride = stride;
    DeviceExtension->CursorOffset =
        (DeviceExtension->VramLength - QATI_CURSOR_RESERVE_BYTES) & ~15UL;
    DeviceExtension->CursorFormat = 0;
    DeviceExtension->CursorStride = 0;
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
             QATI_GMC_DP_SRC_RECT |
             QATI_GMC_CLR_CMP_DISABLE |
             QATI_GMC_WRITE_MASK_SET;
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
    ULONG cursorBytes;
    ULONG cursorMode;
    ULONG cursorStride;

    if (Shape->Width == 0 || Shape->Width > QATI_CURSOR_WIDTH ||
        Shape->Height == 0 || Shape->Height > QATI_CURSOR_HEIGHT ||
        DeviceExtension->CursorOffset >
            DeviceExtension->VramLength - QATI_CURSOR_RESERVE_BYTES) {
        return ERROR_INVALID_PARAMETER;
    }

    if (Shape->Format == QATI_CURSOR_FORMAT_MONO) {
        cursorBytes = QATI_MONO_CURSOR_BYTES;
        cursorStride = QATI_MONO_CURSOR_BYTES_PER_ROW;
        cursorMode = QATI_R100_CRTC_CUR_MODE_MONO;
    } else if (Shape->Format == QATI_CURSOR_FORMAT_ARGB &&
               (DeviceExtension->Capabilities & QATI_CAP_ARGB_CURSOR)) {
        cursorBytes = QATI_ARGB_CURSOR_BYTES;
        cursorStride = QATI_ARGB_CURSOR_BYTES_PER_ROW;
        cursorMode = QATI_R100_CRTC_CUR_MODE_ARGB;
    } else {
        return ERROR_INVALID_PARAMETER;
    }

    crtc = QatiReadRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL);
    crtc &= ~(QATI_CRTC_CUR_EN | QATI_R100_CRTC_CUR_MODE_MASK);
    crtc |= cursorMode;
    QatiWriteRegister(DeviceExtension, QATI_REG_CRTC_GEN_CNTL, crtc);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      DeviceExtension->CursorOffset | 0x80000000);
    VideoPortMoveMemory(
        DeviceExtension->FrameBuffer + DeviceExtension->CursorOffset,
        Shape->Bits,
        cursorBytes);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_HORZ_VERT_OFF,
                      0x80000000);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_CLR0, 0x00000000);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_CLR1, 0x00ffffff);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      DeviceExtension->CursorOffset);

    DeviceExtension->CursorFormat = Shape->Format;
    DeviceExtension->CursorStride = cursorStride;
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
    ULONG cursorOffset;
    ULONG xOffset;
    ULONG yOffset;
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

    xOffset = 0;
    yOffset = 0;
    if (x < 0) {
        xOffset = (ULONG)-x;
        x = 0;
    }
    if (y < 0) {
        yOffset = (ULONG)-y;
        y = 0;
    }

    cursorOffset = DeviceExtension->CursorOffset +
                   yOffset * DeviceExtension->CursorStride;
    /* CUR_LOCK groups the cursor register writes into one update. */
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      cursorOffset | 0x80000000);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_HORZ_VERT_OFF,
                      0x80000000 | (xOffset << 16) | yOffset);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_HORZ_VERT_POSN,
                      0x80000000 | ((ULONG)x << 16) | (ULONG)y);
    QatiWriteRegister(DeviceExtension, QATI_REG_CUR_OFFSET,
                      cursorOffset);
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
    ULONG pciIdentity;
    ULONG bytesRead;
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
    *Again = 0;

    /* NT 5 PnP may return translated resources without filtering PCI IDs. */
    deviceId = 0;
    for (slot = 0; slot < 256; slot++) {
        pciIdentity = 0xffffffffUL;
        bytesRead = VideoPortGetBusData(
            HwDeviceExtension,
            PCIConfiguration,
            slot,
            &pciIdentity,
            0,
            sizeof(pciIdentity));
        vendorId = pciIdentity & 0xffffUL;
        deviceId = (pciIdentity >> 16) & 0xffffUL;
        if (bytesRead == sizeof(pciIdentity) &&
            vendorId == QATI_VENDOR_ID &&
            QatiDeviceIdSupported(deviceId)) {
            break;
        }
    }
    if (slot == 256) {
        VideoPortDebugPrint(0, "QATI: supported PCI identity not found\n");
        return ERROR_DEV_NOT_EXIST;
    }

    VideoPortZeroMemory(accessRanges, sizeof(accessRanges));
    vendorId = QATI_VENDOR_ID;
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
    deviceExtension->DeviceId = deviceId;
    deviceExtension->Capabilities = QatiCapabilitiesForDevice(deviceId);
    VideoPortDebugPrint(
        0,
        "QATI: PCI 1002:%04lx capabilities=%08lx\n",
        deviceExtension->DeviceId,
        deviceExtension->Capabilities);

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

    if (QatiReadEdid(deviceExtension)) {
        VideoPortDebugPrint(
            0,
            "QATI: DDC EDID read succeeded, preferred descriptor "
            "%02x%02x\n",
            deviceExtension->Edid[55],
            deviceExtension->Edid[54]);
    } else {
        VideoPortDebugPrint(
            0,
            "QATI: DDC EDID unavailable, using safe modes\n");
    }
    QatiBuildModeList(deviceExtension);
    if (deviceExtension->ModeCount == 0) {
        VideoPortDebugPrint(0, "QATI: no mode fits available VRAM\n");
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->HardwareStateSize = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;

    deviceExtension->Stats.Version = QATI_STATS_VERSION;
    deviceExtension->Stats.EdidValid = deviceExtension->EdidValid;
    deviceExtension->Stats.ModeCount = deviceExtension->ModeCount;
    deviceExtension->Stats.PreferredWidth =
        deviceExtension->Modes[0].Width;
    deviceExtension->Stats.PreferredHeight =
        deviceExtension->Modes[0].Height;
    deviceExtension->Stats.PreferredFrequency =
        deviceExtension->Modes[0].Frequency;
    deviceExtension->Stats.DeviceId = deviceExtension->DeviceId;
    deviceExtension->Stats.Capabilities = deviceExtension->Capabilities;
    VideoPortDebugPrint(
        0,
        "QATI: HwFindAdapter succeeded: vram=%lu modes=%lu "
        "preferred=%lux%lu@%lu\n",
        deviceExtension->VramLength,
        deviceExtension->ModeCount,
        deviceExtension->Modes[0].Width,
        deviceExtension->Modes[0].Height,
        deviceExtension->Modes[0].Frequency);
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
            numberModes->NumModes = deviceExtension->ModeCount;
            numberModes->ModeInformationLength =
                sizeof(VIDEO_MODE_INFORMATION);
            status = NO_ERROR;
            information = sizeof(VIDEO_NUM_MODES);
        }
        break;

    case IOCTL_VIDEO_QUERY_AVAIL_MODES:
        if (RequestPacket->OutputBufferLength <
            deviceExtension->ModeCount * sizeof(VIDEO_MODE_INFORMATION)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information =
                deviceExtension->ModeCount *
                sizeof(VIDEO_MODE_INFORMATION);
        } else {
            PVIDEO_MODE_INFORMATION modeInformation;
            ULONG i;
            modeInformation =
                (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer;
            for (i = 0; i < deviceExtension->ModeCount; i++) {
                QatiFillModeInformation(
                    deviceExtension, i, &modeInformation[i]);
            }
            status = NO_ERROR;
            information =
                deviceExtension->ModeCount *
                sizeof(VIDEO_MODE_INFORMATION);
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
                ULONG videoRamLength;

                videoRamLength =
                    (deviceExtension->VramLength /
                     deviceExtension->CurrentStride) *
                    deviceExtension->CurrentStride;
                memoryInformation->VideoRamBase = virtualAddress;
                memoryInformation->VideoRamLength = videoRamLength;
                memoryInformation->FrameBufferBase = virtualAddress;
                memoryInformation->FrameBufferLength =
                    deviceExtension->CurrentStride *
                    deviceExtension->CurrentHeight;
                information = sizeof(VIDEO_MEMORY_INFORMATION);
            }
        }
        break;

    case IOCTL_VIDEO_SHARE_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength <
                sizeof(VIDEO_SHARE_MEMORY) ||
            RequestPacket->OutputBufferLength <
                sizeof(VIDEO_SHARE_MEMORY_INFORMATION)) {
            status = ERROR_INSUFFICIENT_BUFFER;
            information = sizeof(VIDEO_SHARE_MEMORY_INFORMATION);
        } else {
            PVIDEO_SHARE_MEMORY shareMemory;
            PVIDEO_SHARE_MEMORY_INFORMATION shareInformation;
            PHYSICAL_ADDRESS physicalAddress;
            PVOID virtualAddress;
            ULONG viewOffset;
            ULONG viewSize;
            ULONG usableVideoRam;
            ULONG inIoSpace;

            shareMemory =
                (PVIDEO_SHARE_MEMORY)RequestPacket->InputBuffer;
            shareInformation =
                (PVIDEO_SHARE_MEMORY_INFORMATION)
                    RequestPacket->OutputBuffer;
            viewOffset = shareMemory->ViewOffset;
            viewSize = shareMemory->ViewSize;
            usableVideoRam =
                deviceExtension->VramLength > QATI_CURSOR_RESERVE_BYTES ?
                deviceExtension->VramLength - QATI_CURSOR_RESERVE_BYTES : 0;
            virtualAddress = shareMemory->ProcessHandle;
            if (viewSize == 0 ||
                viewOffset >= usableVideoRam ||
                viewSize > usableVideoRam - viewOffset) {
                status = ERROR_INVALID_PARAMETER;
                break;
            }

            physicalAddress = deviceExtension->FrameBufferPhysical;
            physicalAddress.QuadPart += viewOffset;
            inIoSpace =
                VIDEO_MEMORY_SPACE_MEMORY |
                VIDEO_MEMORY_SPACE_USER_MODE;
            status = VideoPortMapMemory(
                HwDeviceExtension,
                physicalAddress,
                &viewSize,
                &inIoSpace,
                &virtualAddress);
            if (status == NO_ERROR) {
                shareInformation->SharedViewOffset = viewOffset;
                shareInformation->SharedViewSize = viewSize;
                shareInformation->VirtualAddress = virtualAddress;
                information = sizeof(*shareInformation);
            }
        }
        break;

    case IOCTL_VIDEO_UNSHARE_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength <
                sizeof(VIDEO_SHARE_MEMORY)) {
            status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_SHARE_MEMORY shareMemory;

            shareMemory =
                (PVIDEO_SHARE_MEMORY)RequestPacket->InputBuffer;
            if (shareMemory->RequestedVirtualAddress == NULL) {
                status = ERROR_INVALID_PARAMETER;
            } else {
                status = VideoPortUnmapMemory(
                    HwDeviceExtension,
                    shareMemory->RequestedVirtualAddress,
                    shareMemory->ProcessHandle);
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
    PQATI_DEVICE_EXTENSION deviceExtension;

    deviceExtension = (PQATI_DEVICE_EXTENSION)HwDeviceExtension;
    *Unused = 0;

    if (ChildEnumInfo->ChildIndex == DISPLAY_ADAPTER_HW_ID) {
        *ChildType = VideoChip;
        *ChildId = DISPLAY_ADAPTER_HW_ID;
        return VIDEO_ENUM_MORE_DEVICES;
    }
    if (ChildEnumInfo->ChildIndex != 1) {
        return VIDEO_ENUM_NO_MORE_DEVICES;
    }

    *ChildType = Monitor;
    *ChildId = 1;
    if (deviceExtension->EdidValid) {
        if (ChildDescriptor == NULL ||
            ChildEnumInfo->ChildDescriptorSize < QATI_EDID_BLOCK_SIZE) {
            return VIDEO_ENUM_INVALID_DEVICE;
        }
        VideoPortMoveMemory(
            ChildDescriptor,
            deviceExtension->Edid,
            QATI_EDID_BLOCK_SIZE);
    }
    return VIDEO_ENUM_MORE_DEVICES;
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
