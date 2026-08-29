#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

"""Test ATI DDC paths in an IA-64 QEMU build."""

import argparse
import os
import socket
import subprocess
import tempfile
import time


MODELS = {
    "rage128p": {
        "mmio": 0xC8000000,
        "gpio": 0x0068,
        "data_out": 0x00000002,
        "clock_out": 0x00000004,
        "data_in": 0x00000200,
        "enable": 0x02060000,
    },
    "rv100": {
        "mmio": 0xD0000000,
        "gpio": 0x0060,
        "data_out": 0x00000001,
        "clock_out": 0x00000002,
        "data_in": 0x00000100,
        "enable": 0x00030000,
    },
    "es1000": {
        "mmio": 0xD0000000,
        "gpio": 0x0060,
        "data_out": 0x00000001,
        "clock_out": 0x00000002,
        "data_in": 0x00000100,
        "enable": 0x00030000,
    },
}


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
    def __init__(self, qtest, model):
        self.qtest = qtest
        self.layout = MODELS[model]
        self.gpio = self.layout["mmio"] + self.layout["gpio"]

    def set_lines(self, clock_high, data_high):
        value = self.layout["enable"]
        if clock_high:
            value |= self.layout["clock_out"]
        if data_high:
            value |= self.layout["data_out"]
        self.qtest.writel(self.gpio, value)
        return self.qtest.readl(self.gpio)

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
        return bool(value & self.layout["data_in"])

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
                edid = Ddc(qtest, model).read_edid()
                video_memory_bytes = qtest.readl(
                    MODELS[model]["mmio"] + 0x00F8)
            finally:
                connection.close()
        finally:
            process.terminate()
            process.wait(timeout=10)

    if edid[:8] != b"\x00\xff\xff\xff\xff\xff\xff\x00":
        raise RuntimeError("%s: invalid EDID header: %s" %
                           (model, edid[:8].hex()))
    if sum(edid) & 0xFF:
        raise RuntimeError("%s: invalid EDID checksum" % model)
    width, height, frequency = preferred_timing(edid)
    expected_frequency = round(arguments.refresh_rate / 1000)
    if (width, height) != (arguments.xres, arguments.yres):
        raise RuntimeError(
            "%s: preferred mode is %dx%d, expected %dx%d" %
            (model, width, height, arguments.xres, arguments.yres))
    if abs(frequency - expected_frequency) > 1:
        raise RuntimeError(
            "%s: preferred refresh is %d Hz, expected %d Hz" %
            (model, frequency, expected_frequency))
    expected_video_memory_bytes = arguments.vgamem_mb * 1024 * 1024
    if video_memory_bytes != expected_video_memory_bytes:
        raise RuntimeError(
            "%s: video memory is %d bytes, expected %d bytes" %
            (model, video_memory_bytes, expected_video_memory_bytes))
    print("%s EDID: %dx%d@%d Hz, checksum valid, VRAM %d MiB" %
          (model, width, height, frequency, arguments.vgamem_mb))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--model", choices=MODELS,
                        help="test only the selected model")
    parser.add_argument("--xres", type=int, default=1920)
    parser.add_argument("--yres", type=int, default=1080)
    parser.add_argument("--refresh-rate", type=int, default=60000,
                        help="QEMU EDID refresh rate in millihertz")
    parser.add_argument("--vgamem-mb", type=int, default=64,
                        help="QEMU ATI video memory size in MiB")
    arguments = parser.parse_args()

    models = [arguments.model] if arguments.model else MODELS
    for model in models:
        run_model(arguments, model)


if __name__ == "__main__":
    main()
