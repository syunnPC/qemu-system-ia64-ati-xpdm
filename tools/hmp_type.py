#!/usr/bin/env python3
# Copyright (C) 2026 syunnPC
# SPDX-License-Identifier: GPL-2.0-only

import argparse
import socket
import time


JP_KEYS = {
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


US_KEYS = {
    " ": "spc",
    "\t": "tab",
    "\n": "ret",
    ".": "dot",
    ",": "comma",
    "-": "minus",
    "_": "shift-minus",
    "/": "slash",
    "\\": "backslash",
    ":": "shift-semicolon",
    ";": "semicolon",
    "=": "equal",
    "+": "shift-equal",
    "%": "shift-5",
    "^": "shift-6",
    "(": "shift-9",
    ")": "shift-0",
    "\"": "shift-apostrophe",
    "'": "apostrophe",
    "@": "shift-2",
    "&": "shift-7",
    "|": "shift-backslash",
    ">": "shift-dot",
    "<": "shift-comma",
    "*": "shift-8",
    "?": "shift-slash",
}


def key_name(character, keys):
    if "a" <= character <= "z" or "0" <= character <= "9":
        return character
    if "A" <= character <= "Z":
        return "shift-" + character.lower()
    if character in keys:
        return keys[character]
    raise ValueError("unsupported character: {!r}".format(character))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("socket_path")
    parser.add_argument("text")
    parser.add_argument("--enter", action="store_true")
    parser.add_argument("--delay", type=float, default=0.025)
    parser.add_argument("--layout", choices=("jp", "us"), default="jp")
    args = parser.parse_args()

    keys = US_KEYS if args.layout == "us" else JP_KEYS

    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as monitor:
        monitor.connect(args.socket_path)
        monitor.settimeout(0.1)
        try:
            monitor.recv(4096)
        except socket.timeout:
            pass

        text = args.text + ("\n" if args.enter else "")
        for character in text:
            command = "sendkey {}\n".format(key_name(character, keys))
            monitor.sendall(command.encode("ascii"))
            time.sleep(args.delay)


if __name__ == "__main__":
    main()
