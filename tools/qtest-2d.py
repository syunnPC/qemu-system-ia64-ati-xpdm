#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

"""Test ATI 2D register paths used by the XPDM driver."""

import argparse
import os
import socket
import subprocess
import tempfile
import time


MODELS = {
    "rage128p": {
        "vram": 0xC4000000,
        "mmio": 0xC8000000,
        "radeon": False,
    },
    "rv100": {
        "vram": 0xC8000000,
        "mmio": 0xD0000000,
        "radeon": True,
    },
    "es1000": {
        "vram": 0xC8000000,
        "mmio": 0xD0000000,
        "radeon": True,
    },
}

PCI_CONFIG = 0x7FF0000000 + ((5 << 3) << 12)

DST_OFFSET = 0x1404
DST_PITCH = 0x1408
SRC_Y_X = 0x1434
DST_Y_X = 0x1438
DST_HEIGHT_WIDTH = 0x143C
DP_GUI_MASTER_CNTL = 0x146C
DP_BRUSH_FRGD_CLR = 0x147C
SRC_OFFSET = 0x15AC
SRC_PITCH = 0x15B0
DP_CNTL = 0x16C0
DEFAULT_OFFSET = 0x16E0
DEFAULT_PITCH = 0x16E4
DEFAULT_SC_BOTTOM_RIGHT = 0x16E8
SC_TOP_LEFT = 0x16EC
SC_BOTTOM_RIGHT = 0x16F0
SRC_SC_BOTTOM_RIGHT = 0x16F4
CNFG_MEMSIZE = 0x00F8
CRTC_GEN_CNTL = 0x0050
CUR_OFFSET = 0x0260
CUR_HORZ_VERT_POSN = 0x0264
CUR_HORZ_VERT_OFF = 0x0268

GMC_SRC_PITCH_OFFSET_CNTL = 0x00000001
GMC_DST_PITCH_OFFSET_CNTL = 0x00000002
GMC_DST_32BPP = 0x00000600
GMC_BRUSH_SOLIDCOLOR = 0x000000D0
GMC_SRC_DSTCOLOR = 0x00003000
GMC_ROP3_SRCCOPY = 0x00CC0000
GMC_ROP3_PATCOPY = 0x00F00000
GMC_DP_SRC_RECT = 0x02000000
GMC_CLR_CMP_DISABLE = 0x10000000
GMC_WRITE_MASK_SET = 0x40000000
DP_LEFT_TO_RIGHT = 0x00000001
DP_TOP_TO_BOTTOM = 0x00000002
CRTC_CUR_ENABLE = 0x00010000
R100_CURSOR_MODE_MASK = 0x00700000
R100_CURSOR_MODE_ARGB = 0x00200000
CURSOR_RESERVE_BYTES = 64 * 64 * 4
MAX_COMMAND_PIXELS = 16 * 1024 * 1024


class QTest:
    def __init__(self, connection, model):
        self.connection = connection
        self.input = connection.makefile("rb", buffering=0)
        self.model = model
        self.layout = MODELS[model]

    def command(self, command):
        self.connection.sendall(command.encode("ascii") + b"\n")
        while True:
            response = self.input.readline()
            if not response:
                raise RuntimeError("QEMU closed the qtest connection")
            fields = response.decode("ascii").strip().split()
            if fields and fields[0] == "OK":
                return fields[1:]
            if fields and fields[0] == "FAIL":
                raise RuntimeError("qtest command failed: " + " ".join(fields))

    def readl(self, address):
        return int(self.command("readl 0x%x" % address)[0], 0)

    def writel(self, address, value):
        self.command("writel 0x%x 0x%x" % (address, value & 0xFFFFFFFF))

    def mmio(self, register, value):
        self.writel(self.layout["mmio"] + register, value)

    def mmio_read(self, register):
        return self.readl(self.layout["mmio"] + register)

    def pitch(self, pitch):
        return pitch if self.layout["radeon"] else pitch // 32


def connect_qtest(path):
    deadline = time.monotonic() + 10
    while True:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            connection.connect(path)
            return connection
        except (FileNotFoundError, ConnectionRefusedError):
            connection.close()
            if time.monotonic() >= deadline:
                raise RuntimeError("timed out waiting for qtest socket")
            time.sleep(0.02)


def pixel_address(qtest, offset, pitch, x, y):
    return qtest.layout["vram"] + offset + y * pitch + x * 4


def screen_fill_test(qtest):
    width = 64
    height = 16
    pitch = width * 4
    color = 0x0055AA33
    for y in range(height):
        for x in range(width):
            qtest.writel(pixel_address(qtest, 0, pitch, x, y), 0)

    if qtest.layout["radeon"]:
        qtest.mmio(DEFAULT_OFFSET, pitch << 16)
        qtest.mmio(DEFAULT_SC_BOTTOM_RIGHT, (height << 16) | width)
    else:
        qtest.mmio(DEFAULT_OFFSET, 0)
        qtest.mmio(DEFAULT_PITCH, pitch // 32)
        qtest.mmio(
            DEFAULT_SC_BOTTOM_RIGHT,
            ((height - 1) << 16) | (width - 1))

    master = (GMC_DST_32BPP | GMC_BRUSH_SOLIDCOLOR |
              GMC_SRC_DSTCOLOR | GMC_ROP3_PATCOPY | GMC_DP_SRC_RECT |
              GMC_CLR_CMP_DISABLE | GMC_WRITE_MASK_SET)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(DP_BRUSH_FRGD_CLR, color)
    qtest.mmio(DP_CNTL, DP_LEFT_TO_RIGHT | DP_TOP_TO_BOTTOM)
    qtest.mmio(DST_Y_X, (2 << 16) | 3)
    qtest.mmio(DST_HEIGHT_WIDTH, (4 << 16) | 5)

    for y in range(height):
        for x in range(width):
            expected = color if 3 <= x < 8 and 2 <= y < 6 else 0
            actual = qtest.readl(pixel_address(qtest, 0, pitch, x, y))
            if actual != expected:
                raise RuntimeError(
                    "%s screen fill mismatch at (%d,%d): %08x != %08x" %
                    (qtest.model, x, y, actual, expected))


def fill_test(qtest):
    offset = 0x00100000
    pitch = 256
    color = 0x002468AC
    for y in range(8):
        for x in range(16):
            qtest.writel(pixel_address(qtest, offset, pitch, x, y), 0)

    master = (GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_BRUSH_SOLIDCOLOR | GMC_SRC_DSTCOLOR |
              GMC_ROP3_PATCOPY | GMC_DP_SRC_RECT |
              GMC_CLR_CMP_DISABLE | GMC_WRITE_MASK_SET)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(DST_OFFSET, offset)
    qtest.mmio(DST_PITCH, qtest.pitch(pitch))
    qtest.mmio(DP_BRUSH_FRGD_CLR, color)
    qtest.mmio(DP_CNTL, DP_LEFT_TO_RIGHT | DP_TOP_TO_BOTTOM)
    qtest.mmio(DST_Y_X, (2 << 16) | 3)
    qtest.mmio(DST_HEIGHT_WIDTH, (4 << 16) | 5)

    for y in range(8):
        for x in range(16):
            expected = color if 3 <= x < 8 and 2 <= y < 6 else 0
            actual = qtest.readl(
                pixel_address(qtest, offset, pitch, x, y))
            if actual != expected:
                raise RuntimeError(
                    "fill mismatch at (%d,%d): %08x != %08x" %
                    (x, y, actual, expected))


def copy_test(qtest):
    source_offset = 0x00110000
    destination_offset = 0x00120000
    pitch = 256
    for y in range(8):
        for x in range(16):
            qtest.writel(
                pixel_address(qtest, source_offset, pitch, x, y),
                0x01000000 | (y << 8) | x)
            qtest.writel(
                pixel_address(qtest, destination_offset, pitch, x, y), 0)

    master = (GMC_SRC_PITCH_OFFSET_CNTL |
              GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_SRC_DSTCOLOR | GMC_ROP3_SRCCOPY | GMC_DP_SRC_RECT |
              GMC_CLR_CMP_DISABLE | GMC_WRITE_MASK_SET)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(SRC_OFFSET, source_offset)
    qtest.mmio(SRC_PITCH, qtest.pitch(pitch))
    qtest.mmio(DST_OFFSET, destination_offset)
    qtest.mmio(DST_PITCH, qtest.pitch(pitch))
    qtest.mmio(DP_CNTL, DP_LEFT_TO_RIGHT | DP_TOP_TO_BOTTOM)
    qtest.mmio(SRC_Y_X, (1 << 16) | 2)
    qtest.mmio(DST_Y_X, (3 << 16) | 4)
    qtest.mmio(DST_HEIGHT_WIDTH, (3 << 16) | 6)

    for y in range(8):
        for x in range(16):
            expected = 0
            if 4 <= x < 10 and 3 <= y < 6:
                expected = 0x01000000 | ((y - 2) << 8) | (x - 2)
            actual = qtest.readl(
                pixel_address(qtest, destination_offset, pitch, x, y))
            if actual != expected:
                raise RuntimeError(
                    "copy mismatch at (%d,%d): %08x != %08x" %
                    (x, y, actual, expected))


def overlap_test(qtest):
    offset = 0x00130000
    pitch = 256
    original = [0x02000000 | x for x in range(16)]
    for x, value in enumerate(original):
        qtest.writel(pixel_address(qtest, offset, pitch, x, 0), value)

    master = (GMC_SRC_PITCH_OFFSET_CNTL |
              GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_SRC_DSTCOLOR | GMC_ROP3_SRCCOPY | GMC_DP_SRC_RECT |
              GMC_CLR_CMP_DISABLE | GMC_WRITE_MASK_SET)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(SRC_OFFSET, offset)
    qtest.mmio(SRC_PITCH, qtest.pitch(pitch))
    qtest.mmio(DST_OFFSET, offset)
    qtest.mmio(DST_PITCH, qtest.pitch(pitch))
    qtest.mmio(DP_CNTL, DP_TOP_TO_BOTTOM)
    qtest.mmio(SRC_Y_X, 7)
    qtest.mmio(DST_Y_X, 11)
    qtest.mmio(DST_HEIGHT_WIDTH, (1 << 16) | 8)

    expected = original[:]
    expected[4:12] = original[0:8]
    actual = [
        qtest.readl(pixel_address(qtest, offset, pitch, x, 0))
        for x in range(16)
    ]
    if actual != expected:
        raise RuntimeError(
            "overlap mismatch: %s != %s" %
            (["%08x" % value for value in actual],
             ["%08x" % value for value in expected]))


def set_direct_draw_surface(qtest, source_offset, source_pitch,
                            destination_offset, destination_pitch):
    scissor = 0x20002000 if qtest.layout["radeon"] else 0x1FFF1FFF
    qtest.mmio(
        DEFAULT_SC_BOTTOM_RIGHT,
        scissor)
    qtest.mmio(SC_TOP_LEFT, 0)
    qtest.mmio(SC_BOTTOM_RIGHT, scissor)
    qtest.mmio(SRC_SC_BOTTOM_RIGHT, scissor)
    qtest.mmio(SRC_OFFSET, source_offset)
    qtest.mmio(SRC_PITCH, qtest.pitch(source_pitch))
    qtest.mmio(DST_OFFSET, destination_offset)
    qtest.mmio(DST_PITCH, qtest.pitch(destination_pitch))


def submit_ati_fill(qtest, x, y, width, height, color):
    master = (GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_BRUSH_SOLIDCOLOR | GMC_SRC_DSTCOLOR |
              GMC_ROP3_PATCOPY | GMC_DP_SRC_RECT |
              GMC_CLR_CMP_DISABLE | GMC_WRITE_MASK_SET)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(DP_BRUSH_FRGD_CLR, color)
    qtest.mmio(DP_CNTL, DP_LEFT_TO_RIGHT | DP_TOP_TO_BOTTOM)
    qtest.mmio(DST_Y_X, (y << 16) | x)
    qtest.mmio(DST_HEIGHT_WIDTH, (height << 16) | width)


def submit_tiled_ati_fill(qtest, x, y, width, height, color):
    max_rows = MAX_COMMAND_PIXELS // width
    if not max_rows:
        raise RuntimeError("ATI fill width exceeds the command limit")
    offset = 0
    while offset < height:
        tile_height = min(max_rows, height - offset)
        submit_ati_fill(qtest, x, y + offset, width, tile_height, color)
        offset += tile_height


def submit_tiled_ati_copy(qtest, source_x, source_y,
                          destination_x, destination_y, width, height):
    master = (GMC_SRC_PITCH_OFFSET_CNTL |
              GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_SRC_DSTCOLOR | GMC_ROP3_SRCCOPY | GMC_DP_SRC_RECT |
              GMC_CLR_CMP_DISABLE | GMC_WRITE_MASK_SET)
    max_rows = MAX_COMMAND_PIXELS // width
    bottom_up = destination_y > source_y
    remaining = height
    offset = 0

    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(
        DP_CNTL,
        DP_LEFT_TO_RIGHT | (0 if bottom_up else DP_TOP_TO_BOTTOM))
    while remaining:
        tile_height = min(max_rows, remaining)
        if bottom_up:
            offset = remaining - tile_height
        source_tile_y = source_y + offset
        destination_tile_y = destination_y + offset
        if bottom_up:
            source_tile_y += tile_height - 1
            destination_tile_y += tile_height - 1
        qtest.mmio(SRC_Y_X, (source_tile_y << 16) | source_x)
        qtest.mmio(
            DST_Y_X, (destination_tile_y << 16) | destination_x)
        qtest.mmio(DST_HEIGHT_WIDTH, (tile_height << 16) | width)
        remaining -= tile_height
        if not bottom_up:
            offset += tile_height


def large_rectangle_test(qtest):
    # 4080 pixels is the largest 64-byte-aligned 32-bpp pitch below 0x4000.
    width = 4080
    pitch = width * 4
    boundary_height = MAX_COMMAND_PIXELS // width
    color = 0x003579BD
    boundary_points = [(0, 0), (width - 1, boundary_height - 1)]

    set_direct_draw_surface(qtest, 0, pitch, 0, pitch)
    for index, (x, y) in enumerate(boundary_points):
        qtest.writel(
            pixel_address(qtest, 0, pitch, x, y), 0x11000000 + index)
    submit_ati_fill(qtest, 0, 0, width, boundary_height, color)
    for x, y in boundary_points:
        actual = qtest.readl(pixel_address(qtest, 0, pitch, x, y))
        if actual != color:
            raise RuntimeError(
                "%s command-limit fill failed at (%d,%d): %08x" %
                (qtest.model, x, y, actual))

    if not qtest.layout["radeon"]:
        return

    tiled_height = boundary_height + 1
    tiled_points = [
        (0, 0),
        (width - 1, boundary_height - 1),
        (0, boundary_height),
        (width - 1, tiled_height - 1),
    ]
    for index, (x, y) in enumerate(tiled_points):
        qtest.writel(
            pixel_address(qtest, 0, pitch, x, y), 0x22000000 + index)
    submit_tiled_ati_fill(qtest, 0, 0, width, tiled_height, color)
    for x, y in tiled_points:
        actual = qtest.readl(pixel_address(qtest, 0, pitch, x, y))
        if actual != color:
            raise RuntimeError(
                "%s tiled fill failed at (%d,%d): %08x" %
                (qtest.model, x, y, actual))

    markers = {
        (0, 0): 0x00404040,
        (width - 1, 0): 0x00505050,
        (0, boundary_height): 0x00606060,
        (width - 1, boundary_height): 0x00707070,
    }
    for (x, y), value in markers.items():
        qtest.writel(pixel_address(qtest, 0, pitch, x, y), value)
    set_direct_draw_surface(qtest, 0, pitch, 0, pitch)
    submit_tiled_ati_copy(qtest, 0, 0, 0, 1, width, tiled_height)
    for (x, y), expected in markers.items():
        actual = qtest.readl(pixel_address(qtest, 0, pitch, x, y + 1))
        if actual != expected:
            raise RuntimeError(
                "%s tiled overlap failed at (%d,%d): %08x != %08x" %
                (qtest.model, x, y + 1, actual, expected))


def over_budget_rejection_test(qtest):
    if not qtest.layout["radeon"]:
        return
    width = 4080
    height = MAX_COMMAND_PIXELS // width + 1
    pitch = width * 4
    sentinels = {
        (0, 0): 0x11111111,
        (width - 1, height - 1): 0x22222222,
    }

    set_direct_draw_surface(qtest, 0, pitch, 0, pitch)
    for (x, y), value in sentinels.items():
        qtest.writel(pixel_address(qtest, 0, pitch, x, y), value)
    submit_ati_fill(qtest, 0, 0, width, height, 0x00ABCDEF)
    for (x, y), expected in sentinels.items():
        actual = qtest.readl(pixel_address(qtest, 0, pitch, x, y))
        if actual != expected:
            raise RuntimeError(
                "%s oversized fill changed (%d,%d)" %
                (qtest.model, x, y))


def cursor_test(qtest):
    vram_bytes = qtest.mmio_read(CNFG_MEMSIZE)
    cursor_offset = (vram_bytes - CURSOR_RESERVE_BYTES) & ~15
    crtc = qtest.mmio_read(CRTC_GEN_CNTL)
    crtc &= ~(CRTC_CUR_ENABLE | R100_CURSOR_MODE_MASK)

    if qtest.layout["radeon"]:
        words = [0xFFFF0000, 0x80800000, 0xFF00FF00, 0x40000040]
        crtc |= R100_CURSOR_MODE_ARGB
    else:
        words = [0xFFFFFFFF, 0x7FFFFFFF, 0, 0x80000000]
    for index, value in enumerate(words):
        qtest.writel(
            qtest.layout["vram"] + cursor_offset + index * 4,
            value)

    qtest.mmio(CRTC_GEN_CNTL, crtc)
    qtest.mmio(CUR_OFFSET, cursor_offset | 0x80000000)
    qtest.mmio(CUR_HORZ_VERT_OFF, 0x80000000)
    qtest.mmio(CUR_HORZ_VERT_POSN, 0x80000000 | (17 << 16) | 23)
    qtest.mmio(CUR_OFFSET, cursor_offset)
    qtest.mmio(CRTC_GEN_CNTL, crtc | CRTC_CUR_ENABLE)

    if qtest.mmio_read(CUR_OFFSET) != cursor_offset:
        raise RuntimeError("%s cursor offset mismatch" % qtest.model)
    if qtest.mmio_read(CUR_HORZ_VERT_POSN) != ((17 << 16) | 23):
        raise RuntimeError("%s cursor position mismatch" % qtest.model)
    actual_mode = qtest.mmio_read(CRTC_GEN_CNTL) & R100_CURSOR_MODE_MASK
    expected_mode = R100_CURSOR_MODE_ARGB if qtest.layout["radeon"] else 0
    if actual_mode != expected_mode:
        raise RuntimeError(
            "%s cursor mode is %08x, expected %08x" %
            (qtest.model, actual_mode, expected_mode))
    for index, expected in enumerate(words):
        actual = qtest.readl(
            qtest.layout["vram"] + cursor_offset + index * 4)
        if actual != expected:
            raise RuntimeError(
                "%s cursor word %d is %08x, expected %08x" %
                (qtest.model, index, actual, expected))


def run_model(arguments, model):
    with tempfile.TemporaryDirectory(prefix="qati-qtest-") as temp_dir:
        socket_path = os.path.join(temp_dir, "qtest.sock")
        command = [
            arguments.qemu,
            "-machine", "itanium2-vpc,nvram=none",
            "-m", "256M",
            "-accel", "qtest",
            "-vga", "ati",
            "-S",
            "-display", "none",
            "-monitor", "none",
            "-serial", "none",
            "-qtest", "unix:%s,server=on,wait=off" % socket_path,
            "-global", "ati-vga.model=%s" % model,
            "-global", "ati-vga.vgamem_mb=%d" %
                       (128 if MODELS[model]["radeon"] else 64),
            "-global", "ati-vga.guest_hwcursor=on",
        ]
        process = subprocess.Popen(
            command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            connection = connect_qtest(socket_path)
            try:
                qtest = QTest(connection, model)
                bar0 = qtest.readl(PCI_CONFIG + 0x10) & 0xFFFFFFF0
                bar2 = qtest.readl(PCI_CONFIG + 0x18) & 0xFFFFFFF0
                if (bar0, bar2) != (qtest.layout["vram"],
                                    qtest.layout["mmio"]):
                    raise RuntimeError(
                        "%s PCI BARs are %08x/%08x, expected %08x/%08x" %
                        (model, bar0, bar2, qtest.layout["vram"],
                         qtest.layout["mmio"]))
                screen_fill_test(qtest)
                fill_test(qtest)
                copy_test(qtest)
                overlap_test(qtest)
                large_rectangle_test(qtest)
                cursor_test(qtest)
                over_budget_rejection_test(qtest)
            finally:
                connection.close()
        finally:
            process.terminate()
            process.wait(timeout=10)

    print("%s 2D screen fill: valid" % model)
    print("%s 2D offscreen fill/copy/overlap: valid" % model)
    print("%s 2D command-limit fill: valid" % model)
    if MODELS[model]["radeon"]:
        print("%s 2D tiled fill/copy: valid" % model)
        print("%s 2D oversized fill: no sentinel changes" % model)
    print("%s %s cursor: valid" %
          (model, "ARGB" if MODELS[model]["radeon"] else "mono"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--model", choices=MODELS,
                        help="test only the selected model")
    arguments = parser.parse_args()

    models = [arguments.model] if arguments.model else MODELS
    for model in models:
        run_model(arguments, model)


if __name__ == "__main__":
    main()
