#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds r5run on 64-bit Renku: sh x64/build.sh [out-dir] (default build/).
# HEADERS: Renku's develop/headers, if haiku_devel isn't active (a VM copy
# may have it only extracted, e.g. HEADERS=~/hdev/develop/headers).
set -e
cd "$(dirname "$0")"
OUT=${1:-../build}
mkdir -p "$OUT"
FLAGS="-O2 -g -Wall -Wno-unused-parameter"
if [ -n "$HEADERS" ]; then
	for d in posix config os os/kernel os/support os/app os/storage \
			os/drivers private/system; do
		FLAGS="$FLAGS -isystem $HEADERS/$d"
	done
fi
SOURCES="r5run.c r5cpu.c r5enter.S r5load.c r5mem.c r5stubs.c"
# the R5 kernel calls of the fs and kobj sides, when they are there
for f in r5sys_table.c r5fs*.c r5kobj*.c kobj_*.c fs_*.c r5net.c r5dev.c r5fb.c; do
	[ -f "$f" ] && SOURCES="$SOURCES $f"
done
gcc $FLAGS -o "$OUT/r5run" $SOURCES -lnetwork
echo "built $OUT/r5run"
