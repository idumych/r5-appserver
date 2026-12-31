#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Split a MODE1/2352 .bin into 2048-byte-sector track images.
usage: bin2iso.py IMAGE.bin OUTDIR START_SECTOR [START_SECTOR...]
(track start sectors from the .cue: (mm*60+ss)*75+ff)"""
import os, sys
src, out, starts = sys.argv[1], sys.argv[2], [int(s) for s in sys.argv[3:]]
total = os.path.getsize(src) // 2352
bounds = starts + [total]
os.makedirs(out, exist_ok=True)
with open(src, "rb") as f:
    for t in range(len(starts)):
        f.seek(bounds[t] * 2352)
        with open(os.path.join(out, f"track{t+1:02}.img"), "wb") as o:
            for _ in range(bounds[t + 1] - bounds[t]):
                o.write(f.read(2352)[16:16 + 2048])
