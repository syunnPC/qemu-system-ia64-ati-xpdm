/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * The ATI Rage128 register definitions below are based on QEMU's
 * hw/display/ati_regs.h, which in turn attributes the Linux aty128
 * definitions to Anthony Tong (1999) and Brad Douglas (2000).
 */

#ifndef _QATI_H_
#define _QATI_H_

#define QATI_VENDOR_ID                 0x1002
#define QATI_DEVICE_ID_RAGE128_PF      0x5046

#define QATI_MAX_MODE_COUNT            32
#define QATI_BITS_PER_PIXEL            32
#define QATI_EDID_BLOCK_SIZE           128
#define QATI_CURSOR_WIDTH              64
#define QATI_CURSOR_HEIGHT             64
#define QATI_CURSOR_BYTES_PER_ROW      16
#define QATI_CURSOR_BYTES              \
    (QATI_CURSOR_HEIGHT * QATI_CURSOR_BYTES_PER_ROW)

#define QATI_IOCTL_BASE                0x800

#define IOCTL_QATI_ACCEL \
    CTL_CODE(FILE_DEVICE_VIDEO, QATI_IOCTL_BASE + 0, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_QATI_CURSOR_SHAPE \
    CTL_CODE(FILE_DEVICE_VIDEO, QATI_IOCTL_BASE + 1, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_QATI_CURSOR_MOVE \
    CTL_CODE(FILE_DEVICE_VIDEO, QATI_IOCTL_BASE + 2, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_QATI_QUERY_STATS \
    CTL_CODE(FILE_DEVICE_VIDEO, QATI_IOCTL_BASE + 3, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_QATI_DIAGNOSTIC_STAGE \
    CTL_CODE(FILE_DEVICE_VIDEO, QATI_IOCTL_BASE + 4, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_QATI_MAP_MMIO \
    CTL_CODE(FILE_DEVICE_VIDEO, QATI_IOCTL_BASE + 5, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define QATI_ACCEL_FILL                1
#define QATI_ACCEL_COPY                2

typedef struct _QATI_ACCEL_COMMAND {
    ULONG Operation;
    LONG DstX;
    LONG DstY;
    ULONG Width;
    ULONG Height;
    LONG SrcX;
    LONG SrcY;
    ULONG Color;
} QATI_ACCEL_COMMAND, *PQATI_ACCEL_COMMAND;

typedef struct _QATI_CURSOR_SHAPE {
    ULONG Width;
    ULONG Height;
    UCHAR Bits[QATI_CURSOR_BYTES];
} QATI_CURSOR_SHAPE, *PQATI_CURSOR_SHAPE;

#define QATI_CURSOR_SHOW               0x00000001

typedef struct _QATI_CURSOR_MOVE {
    LONG X;
    LONG Y;
    ULONG Flags;
} QATI_CURSOR_MOVE, *PQATI_CURSOR_MOVE;

typedef struct _QATI_STATS {
    ULONG Version;
    ULONG ModeSets;
    ULONG FillCommands;
    ULONG CopyCommands;
    ULONG CursorShapes;
    ULONG CursorMoves;
    ULONG SoftwareFallbacks;
    ULONG EdidValid;
    ULONG ModeCount;
    ULONG PreferredWidth;
    ULONG PreferredHeight;
    ULONG PreferredFrequency;
} QATI_STATS, *PQATI_STATS;

#define QATI_STATS_VERSION             2
#define QATI_ESCAPE_QUERY_STATS        0x51540001UL

/*
 * Rage128 register subset implemented by hw/display/ati.c and ati_2d.c.
 */
#define QATI_REG_CNFG_CNTL              0x00e0
#define QATI_REG_CNFG_MEMSIZE           0x00f8
#define QATI_REG_BIOS_0_SCRATCH         0x0010
#define QATI_REG_CRTC_GEN_CNTL          0x0050
#define QATI_REG_CRTC_EXT_CNTL          0x0054
#define QATI_REG_GPIO_MONID             0x0068
#define QATI_REG_CRTC_H_TOTAL_DISP      0x0200
#define QATI_REG_CRTC_V_TOTAL_DISP      0x0208
#define QATI_REG_CRTC_OFFSET            0x0224
#define QATI_REG_CRTC_OFFSET_CNTL       0x0228
#define QATI_REG_CRTC_PITCH             0x022c
#define QATI_REG_CUR_OFFSET             0x0260
#define QATI_REG_CUR_HORZ_VERT_POSN     0x0264
#define QATI_REG_CUR_HORZ_VERT_OFF      0x0268
#define QATI_REG_CUR_CLR0               0x026c
#define QATI_REG_CUR_CLR1               0x0270

#define QATI_REG_SRC_Y_X                0x1434
#define QATI_REG_DST_Y_X                0x1438
#define QATI_REG_DST_HEIGHT_WIDTH       0x143c
#define QATI_REG_DST_OFFSET             0x1404
#define QATI_REG_DST_PITCH              0x1408
#define QATI_REG_DP_GUI_MASTER_CNTL     0x146c
#define QATI_REG_DP_BRUSH_FRGD_CLR      0x147c
#define QATI_REG_SRC_OFFSET             0x15ac
#define QATI_REG_SRC_PITCH              0x15b0
#define QATI_REG_DP_CNTL                0x16c0
#define QATI_REG_DEFAULT_OFFSET         0x16e0
#define QATI_REG_DEFAULT_PITCH          0x16e4
#define QATI_REG_DEFAULT_SC_BOTTOM_RIGHT 0x16e8
#define QATI_REG_GUI_STAT               0x1740

#define QATI_CRTC_CUR_EN                0x00010000
#define QATI_CRTC_EXT_DISP_EN           0x01000000
#define QATI_CRTC_EN                    0x02000000
#define QATI_CRTC_PIX_WIDTH_32BPP       0x00000600
#define QATI_CRTC_DISPLAY_DISABLE       0x00000400

#define QATI_DP_X_LEFT_TO_RIGHT         0x00000001
#define QATI_DP_Y_TOP_TO_BOTTOM         0x00000002

#define QATI_GMC_SRC_PITCH_OFFSET_CNTL  0x00000001
#define QATI_GMC_DST_PITCH_OFFSET_CNTL  0x00000002
#define QATI_GMC_DST_32BPP              0x00000600
#define QATI_GMC_BRUSH_SOLIDCOLOR       0x000000d0
#define QATI_GMC_SRC_DSTCOLOR           0x00003000
#define QATI_GMC_ROP3_SRCCOPY           0x00cc0000
#define QATI_GMC_ROP3_PATCOPY           0x00f00000
#define QATI_GMC_DP_SRC_RECT            0x02000000

#endif
