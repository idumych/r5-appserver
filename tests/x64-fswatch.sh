#!/bin/sh
# SPDX-License-Identifier: MIT
# R5's node monitor and live queries under r5run (tests/fswatch.cpp, built
# with gcc 2.95 on the 32-bit VM): R5 and then Renku create, rename and
# remove a file in a watched directory; both loopers must see all of it.
#   sh tests/x64-fswatch.sh path/to/r5run path/to/fswatch
R=${1:-build/r5run}
PROGRAM=${2:-fswatch}
ROOT=${R5_ROOT:-/boot/r5}
DIR=$ROOT/home/fswatch.dir
OUT=/tmp/x64-fswatch.out
export R5RUN_QUIET=1

rm -rf "$DIR"
"$R" "$PROGRAM" /boot/home/fswatch.dir 4 > $OUT 2>&1 &
PID=$!
i=0
while ! grep -q "r5 done" $OUT 2>/dev/null && [ $i -lt 100 ]; do
	sleep 0.1; i=$((i + 1))
done
touch "$DIR/fswatch_renku"; sleep 0.3
mv "$DIR/fswatch_renku" "$DIR/fswatch_renku_moved"; sleep 0.3
rm "$DIR/fswatch_renku_moved"
wait $PID
cat $OUT

# B_ENTRY_CREATED 1, B_ENTRY_REMOVED 2, B_ENTRY_MOVED 3
want() {	# looper opcode name
	if grep -qx "$1 opcode=$2 name=$3" $OUT; then
		echo "ok   $1 $2 $3"
	else
		echo "FAIL $1 $2 $3"
		FAILED=$((FAILED + 1))
	fi
}
FAILED=0
for who in r5 renku; do
	want monitor 1 fswatch_$who
	want monitor 3 fswatch_${who}_moved
	want monitor 2 fswatch_${who}_moved
	want query 1 fswatch_$who
	want query 2 fswatch_$who
	want query 1 fswatch_${who}_moved
	want query 2 fswatch_${who}_moved
done
rm -rf "$DIR"
echo "$FAILED failed"
[ $FAILED = 0 ]
