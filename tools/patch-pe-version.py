#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

"""Lower an IA-64 PE image's minimum version to Windows NT 5.1."""

import argparse
import pathlib
import struct


IMAGE_FILE_MACHINE_IA64 = 0x0200
PE32_PLUS_MAGIC = 0x020B


def read_u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def read_u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def patch_image(path, major, minor):
    data = bytearray(path.read_bytes())
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("%s is not an MZ image" % path)

    pe_offset = read_u32(data, 0x3C)
    if pe_offset + 24 + 72 > len(data) or \
            data[pe_offset:pe_offset + 4] != b"PE\0\0":
        raise ValueError("%s has an invalid PE header" % path)
    if read_u16(data, pe_offset + 4) != IMAGE_FILE_MACHINE_IA64:
        raise ValueError("%s is not an IA-64 image" % path)

    optional = pe_offset + 24
    if read_u16(data, optional) != PE32_PLUS_MAGIC:
        raise ValueError("%s is not a PE32+ image" % path)

    old_os = (read_u16(data, optional + 40),
              read_u16(data, optional + 42))
    old_subsystem = (read_u16(data, optional + 48),
                     read_u16(data, optional + 50))
    struct.pack_into("<HH", data, optional + 40, major, minor)
    struct.pack_into("<HH", data, optional + 48, major, minor)
    struct.pack_into("<I", data, optional + 64, 0)
    path.write_bytes(data)
    print("%s: os %d.%02d -> %d.%02d, subsystem %d.%02d -> %d.%02d" %
          (path, old_os[0], old_os[1], major, minor,
           old_subsystem[0], old_subsystem[1], major, minor))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("images", nargs="+")
    parser.add_argument("--major", type=int, default=5)
    parser.add_argument("--minor", type=int, default=1)
    arguments = parser.parse_args()
    if not 0 <= arguments.major <= 0xFFFF or \
            not 0 <= arguments.minor <= 0xFFFF:
        parser.error("version components must fit in 16 bits")

    for image in arguments.images:
        patch_image(pathlib.Path(image), arguments.major, arguments.minor)


if __name__ == "__main__":
    main()
