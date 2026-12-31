#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Applies a patch table ("offset old new" per line, 32-bit little-endian values)
to the user's own copy of a BeOS file. Checks every old value first.
usage: apply-patch.py TABLE IN OUT"""
import sys
table, src, dst = sys.argv[1:4]
data = bytearray(open(src, "rb").read())
for line in open(table):
    off, old, new = (int(x, 16) for x in line.split())
    if data[off:off + 4] != old.to_bytes(4, "little"):
        sys.exit("%s: unexpected bytes at %#x; not the BeOS 5.0.3 file?" % (src, off))
    data[off:off + 4] = new.to_bytes(4, "little")
open(dst, "wb").write(data)
