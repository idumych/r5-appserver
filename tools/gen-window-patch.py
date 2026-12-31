#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds the patch table that moves R5 app_server's area window
(0x90000000-0xE0000000, 0x50000 pages) to NEW_BASE..NEW_END.
usage: objdump -d app_server | gen-window-patch.py app_server > table (offset old new)"""
import re, sys
NEW_BASE, NEW_END = 0x40000000, 0x60000000
MAP = {0x90000000: NEW_BASE, 0x8fffffff: NEW_BASE - 1, 0xe0000000: NEW_END,
       0xdfffffff: NEW_END - 1, 0x70000000: (-NEW_BASE) & 0xffffffff,
       0x50000: (NEW_END - NEW_BASE) >> 12}
# Area and Chunker code, and the input_server shared area in launch_input_server.
data = open(sys.argv[1], 'rb').read()	# text: file offset == address
RANGES = [(0x4e274, 0x4f700), (0x4fb75, 0x4fb7f)]
for line in sys.stdin:
    m = re.match(r"\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(.*)", line)
    if not m:
        continue
    addr = int(m.group(1), 16)
    if not any(a <= addr < b for a, b in RANGES):
        continue
    raw = data[addr:addr + 15]
    for old, new in MAP.items():
        if not re.search(r"0x%x\b" % old, m.group(3)):
            continue
        pos = raw.find(old.to_bytes(4, "little"))
        if pos < 0:
            sys.exit("constant not found at %#x" % addr)
        print("%#x %#010x %#010x" % (addr + pos, old, new))
