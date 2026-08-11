#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

"""Verify the Rage128 DDC path against an IA-64 QEMU build."""

import argparse
import os
import socket
import subprocess
import tempfile
import time


MMIO_BASE = 0xC8000000
GPIO_MONID = MMIO_BASE + 0x0068
CNFG_MEMSIZE = MMIO_BASE + 0x00F8
DDC_DATA_OUT = 0x00000002
DDC_CLOCK_OUT = 0x00000004
DDC_DATA_IN = 0x00000200
DDC_DATA_ENABLE = 0x00020000
DDC_CLOCK_ENABLE = 0x00040000
DDC_MONID_ENABLE = 0x02000000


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
        self.command("writel 0x%x 0x%x" % (address, value))


class Ddc:
    def __init__(self, qtest):
        self.qtest = qtest

    def set_lines(self, clock_high, data_high):
        value = DDC_MONID_ENABLE | DDC_DATA_ENABLE | DDC_CLOCK_ENABLE
        if clock_high:
            value |= DDC_CLOCK_OUT
        if data_high:
            value |= DDC_DATA_OUT
        self.qtest.writel(GPIO_MONID, value)
        return self.qtest.readl(GPIO_MONID)

    def start(self):
        self.set_lines(True, True)
        self.set_lines(True, False)
        self.set_lines(False, False)

    def stop(self):
        self.set_lines(False, False)
        self.set_lines(True, False)
        self.set_lines(True, True)

    def write_bit(self, bit):
        self.set_lines(False, bit)
        self.set_lines(True, bit)
        self.set_lines(False, bit)

    def read_bit(self):
        self.set_lines(False, True)
        value = self.set_lines(True, True)
        self.set_lines(False, True)
        return bool(value & DDC_DATA_IN)

    def write_byte(self, value):
        for shift in range(7, -1, -1):
            self.write_bit(bool(value & (1 << shift)))
        return not self.read_bit()

    def read_byte(self, acknowledge):
        value = 0
        for _ in range(8):
            value = (value << 1) | self.read_bit()
        self.write_bit(not acknowledge)
        return value

    def read_edid(self):
        self.set_lines(True, True)
        for _ in range(9):
            self.set_lines(False, True)
            self.set_lines(True, True)
        self.stop()

        self.start()
        if not self.write_byte(0xA0) or not self.write_byte(0):
            self.stop()
            raise RuntimeError("EDID write address was not acknowledged")
        self.start()
        if not self.write_byte(0xA1):
            self.stop()
            raise RuntimeError("EDID read address was not acknowledged")
        data = bytes(self.read_byte(index != 127) for index in range(128))
        self.stop()
        return data


def preferred_timing(edid):
    descriptor = edid[54:72]
    pixel_clock = int.from_bytes(descriptor[0:2], "little")
    width = descriptor[2] | ((descriptor[4] & 0xF0) << 4)
    horizontal_blank = descriptor[3] | ((descriptor[4] & 0x0F) << 8)
    height = descriptor[5] | ((descriptor[7] & 0xF0) << 4)
    vertical_blank = descriptor[6] | ((descriptor[7] & 0x0F) << 8)
    total = (width + horizontal_blank) * (height + vertical_blank)
    frequency = round(pixel_clock * 10000 / total) if total else 0
    return width, height, frequency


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--xres", type=int, default=1920)
    parser.add_argument("--yres", type=int, default=1080)
    parser.add_argument("--refresh-rate", type=int, default=60000,
                        help="QEMU EDID refresh rate in millihertz")
    parser.add_argument("--vgamem-mb", type=int, default=64,
                        help="QEMU ATI video memory size in MiB")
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
            "-global", "ati-vga.xres=%d" % arguments.xres,
            "-global", "ati-vga.yres=%d" % arguments.yres,
            "-global", "ati-vga.refresh_rate=%d" % arguments.refresh_rate,
            "-global", "ati-vga.vgamem_mb=%d" % arguments.vgamem_mb,
        ]
        process = subprocess.Popen(
            command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            connection = connect_qtest(socket_path)
            try:
                qtest = QTest(connection)
                edid = Ddc(qtest).read_edid()
                video_memory_bytes = qtest.readl(CNFG_MEMSIZE)
            finally:
                connection.close()
        finally:
            process.terminate()
            process.wait(timeout=10)

    if edid[:8] != b"\x00\xff\xff\xff\xff\xff\xff\x00":
        raise RuntimeError("invalid EDID header: " + edid[:8].hex())
    if sum(edid) & 0xFF:
        raise RuntimeError("invalid EDID checksum")
    width, height, frequency = preferred_timing(edid)
    expected_frequency = round(arguments.refresh_rate / 1000)
    if (width, height) != (arguments.xres, arguments.yres):
        raise RuntimeError(
            "preferred mode is %dx%d, expected %dx%d" %
            (width, height, arguments.xres, arguments.yres))
    if abs(frequency - expected_frequency) > 1:
        raise RuntimeError(
            "preferred refresh is %d Hz, expected %d Hz" %
            (frequency, expected_frequency))
    expected_video_memory_bytes = arguments.vgamem_mb * 1024 * 1024
    if video_memory_bytes != expected_video_memory_bytes:
        raise RuntimeError(
            "video memory is %d bytes, expected %d bytes" %
            (video_memory_bytes, expected_video_memory_bytes))
    print("EDID preferred mode: %dx%d@%d Hz" %
          (width, height, frequency))
    print("EDID checksum: valid")
    print("ATI video memory: %d MiB" % arguments.vgamem_mb)


if __name__ == "__main__":
    main()
