#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

import argparse
import socket
import time


KEYS = {
    " ": "spc",
    "\t": "tab",
    "\n": "ret",
    ".": "dot",
    ",": "comma",
    "-": "minus",
    "_": "shift-ro",
    "/": "slash",
    "\\": "yen",
    ":": "apostrophe",
    ";": "semicolon",
    "=": "shift-minus",
    "+": "shift-equal",
    "%": "shift-5",
    "(": "shift-9",
    ")": "shift-0",
    "\"": "shift-2",
    "'": "apostrophe",
    "@": "shift-2",
    "&": "shift-6",
    "|": "shift-backslash",
    ">": "shift-dot",
    "<": "shift-comma",
    "*": "shift-apostrophe",
    "?": "shift-slash",
}


def key_name(character):
    if "a" <= character <= "z" or "0" <= character <= "9":
        return character
    if "A" <= character <= "Z":
        return "shift-" + character.lower()
    if character in KEYS:
        return KEYS[character]
    raise ValueError("unsupported character: {!r}".format(character))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("socket_path")
    parser.add_argument("text")
    parser.add_argument("--enter", action="store_true")
    parser.add_argument("--delay", type=float, default=0.025)
    args = parser.parse_args()

    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as monitor:
        monitor.connect(args.socket_path)
        monitor.settimeout(0.1)
        try:
            monitor.recv(4096)
        except socket.timeout:
            pass

        text = args.text + ("\n" if args.enter else "")
        for character in text:
            command = "sendkey {}\n".format(key_name(character))
            monitor.sendall(command.encode("ascii"))
            time.sleep(args.delay)


if __name__ == "__main__":
    main()
