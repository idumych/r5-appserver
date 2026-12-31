#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Retags BeOS R5 binaries ("GCC: (GNU) 2.9-beos-991026" -> "2.95-beos-99102",
same length) so that Renku's runtime loader resolves their symbols globally,
as for gcc 2.95 BeOS binaries, instead of only from their direct
dependencies. That lets libr5shim (LD_PRELOAD) supply the R5 private calls
Renku lacks. Only the .comment strings change.
usage: mark-gcc295.py FILE...   (in place; files without the tag are left alone)"""
import sys
OLD, NEW = b"GCC: (GNU) 2.9-beos-991026", b"GCC: (GNU) 2.95-beos-99102"
assert len(OLD) == len(NEW)
for path in sys.argv[1:]:
    with open(path, "rb") as f:
        data = f.read()
    if not data.startswith(b"\x7fELF") or OLD not in data:
        continue
    with open(path, "wb") as f:
        f.write(data.replace(OLD, NEW))
    print("retagged", path)
