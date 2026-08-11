#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

"""Exercise the Rage128 2D register path used by the XPDM driver."""

import argparse
import os
import socket
import subprocess
import tempfile
import time


VRAM_BASE = 0xC4000000
MMIO_BASE = 0xC8000000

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
DEFAULT_SC_BOTTOM_RIGHT = 0x16E8

GMC_SRC_PITCH_OFFSET_CNTL = 0x00000001
GMC_DST_PITCH_OFFSET_CNTL = 0x00000002
GMC_DST_32BPP = 0x00000600
GMC_BRUSH_SOLIDCOLOR = 0x000000D0
GMC_SRC_DSTCOLOR = 0x00003000
GMC_ROP3_SRCCOPY = 0x00CC0000
GMC_ROP3_PATCOPY = 0x00F00000
GMC_DP_SRC_RECT = 0x02000000
DP_LEFT_TO_RIGHT = 0x00000001
DP_TOP_TO_BOTTOM = 0x00000002


class QTest:
    def __init__(self, connection):
        self.connection = connection
        self.input = connection.makefile("rb", buffering=0)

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
        self.writel(MMIO_BASE + register, value)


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


def pixel_address(offset, pitch, x, y):
    return VRAM_BASE + offset + y * pitch + x * 4


def fill_test(qtest):
    offset = 0x00100000
    pitch = 256
    color = 0x002468AC
    for y in range(8):
        for x in range(16):
            qtest.writel(pixel_address(offset, pitch, x, y), 0)

    master = (GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_BRUSH_SOLIDCOLOR | GMC_SRC_DSTCOLOR |
              GMC_ROP3_PATCOPY | GMC_DP_SRC_RECT)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(DST_OFFSET, offset)
    qtest.mmio(DST_PITCH, pitch // 32)
    qtest.mmio(DP_BRUSH_FRGD_CLR, color)
    qtest.mmio(DP_CNTL, DP_LEFT_TO_RIGHT | DP_TOP_TO_BOTTOM)
    qtest.mmio(DST_Y_X, (2 << 16) | 3)
    qtest.mmio(DST_HEIGHT_WIDTH, (4 << 16) | 5)

    for y in range(8):
        for x in range(16):
            expected = color if 3 <= x < 8 and 2 <= y < 6 else 0
            actual = qtest.readl(pixel_address(offset, pitch, x, y))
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
                pixel_address(source_offset, pitch, x, y),
                0x01000000 | (y << 8) | x)
            qtest.writel(pixel_address(destination_offset, pitch, x, y), 0)

    master = (GMC_SRC_PITCH_OFFSET_CNTL |
              GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_SRC_DSTCOLOR | GMC_ROP3_SRCCOPY | GMC_DP_SRC_RECT)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(SRC_OFFSET, source_offset)
    qtest.mmio(SRC_PITCH, pitch // 32)
    qtest.mmio(DST_OFFSET, destination_offset)
    qtest.mmio(DST_PITCH, pitch // 32)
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
                pixel_address(destination_offset, pitch, x, y))
            if actual != expected:
                raise RuntimeError(
                    "copy mismatch at (%d,%d): %08x != %08x" %
                    (x, y, actual, expected))


def overlap_test(qtest):
    offset = 0x00130000
    pitch = 256
    original = [0x02000000 | x for x in range(16)]
    for x, value in enumerate(original):
        qtest.writel(pixel_address(offset, pitch, x, 0), value)

    master = (GMC_SRC_PITCH_OFFSET_CNTL |
              GMC_DST_PITCH_OFFSET_CNTL | GMC_DST_32BPP |
              GMC_SRC_DSTCOLOR | GMC_ROP3_SRCCOPY | GMC_DP_SRC_RECT)
    qtest.mmio(DP_GUI_MASTER_CNTL, master)
    qtest.mmio(SRC_OFFSET, offset)
    qtest.mmio(SRC_PITCH, pitch // 32)
    qtest.mmio(DST_OFFSET, offset)
    qtest.mmio(DST_PITCH, pitch // 32)
    qtest.mmio(DP_CNTL, DP_TOP_TO_BOTTOM)
    qtest.mmio(SRC_Y_X, 7)
    qtest.mmio(DST_Y_X, 11)
    qtest.mmio(DST_HEIGHT_WIDTH, (1 << 16) | 8)

    expected = original[:]
    expected[4:12] = original[0:8]
    actual = [
        qtest.readl(pixel_address(offset, pitch, x, 0))
        for x in range(16)
    ]
    if actual != expected:
        raise RuntimeError(
            "overlap mismatch: %s != %s" %
            (["%08x" % value for value in actual],
             ["%08x" % value for value in expected]))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qemu", required=True)
    arguments = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="qati-qtest-") as temp_dir:
        socket_path = os.path.join(temp_dir, "qtest.sock")
        command = [
            arguments.qemu,
            "-machine", "itanium2-vpc",
            "-vga", "ati",
            "-S",
            "-display", "none",
            "-monitor", "none",
            "-serial", "none",
            "-qtest", "unix:%s,server=on,wait=off" % socket_path,
        ]
        process = subprocess.Popen(
            command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            connection = connect_qtest(socket_path)
            try:
                qtest = QTest(connection)
                qtest.mmio(
                    DEFAULT_SC_BOTTOM_RIGHT,
                    (0x3FFF << 16) | 0x3FFF)
                fill_test(qtest)
                copy_test(qtest)
                overlap_test(qtest)
            finally:
                connection.close()
        finally:
            process.terminate()
            process.wait(timeout=10)

    print("Rage128 2D fill: valid")
    print("Rage128 2D surface copy: valid")
    print("Rage128 2D overlapping copy: valid")


if __name__ == "__main__":
    main()
