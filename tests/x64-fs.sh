#!/bin/sh
# SPDX-License-Identifier: MIT
# The R5 file system calls of r5run, with R5's own tools, on 64-bit Renku:
#   sh tests/x64-fs.sh [path/to/r5run]
# Needs the R5 tree at $R5_ROOT (default /boot/r5), with its attributes
# (Tracker needs the MIME types and icons): tar drops them, Renku's zip
# keeps them: `cd /boot && zip -qry r5.zip r5` on a VM that has the tree,
# `cd /boot && unzip -qo r5.zip` on this one. Works in
# $R5_ROOT/home/x64-fs-test and removes it at the end.

R=$(cd "$(dirname "${1:-build/r5run}")" && pwd)/$(basename "${1:-build/r5run}")
ROOT=${R5_ROOT:-/boot/r5}
B=$ROOT/beos/bin
T=$ROOT/home/x64-fs-test
export R5RUN_QUIET=1
FAILED=0

r5() { "$R" "$B/$@" 2>/dev/null; }

check() {	# name expected actual
	if [ "$2" = "$3" ]; then
		echo "ok   $1"
	else
		echo "FAIL $1: expected [$2], got [$3]"
		FAILED=$((FAILED + 1))
	fi
}

rm -rf "$T"
mkdir -p "$T/sub"
echo hello > "$T/file"

# Paths R5 gets back
check "pwd in R5's home" /boot/home/x64-fs-test/sub \
	"$(cd "$T/sub" && r5 pwd)"
check "pwd in Renku's home" /boot/renku-home \
	"$(cd /boot/home && r5 pwd)"
check "/boot lists R5's home and Renku's" "home renku-home" \
	"$(r5 ls /boot | grep -x 'home\|renku-home' | tr '\n' ' ' | sed 's/ $//')"
check "relative .. out of R5's home" hello \
	"$(cd "$T" && r5 cat ../../home/x64-fs-test/file)"
check "absolute .. out of R5's home" hello \
	"$(r5 cat /boot/home/../home/x64-fs-test/file)"
check "absolute .. to Renku's home" "$(ls -d /boot/home/config)" \
	"$(r5 ls -d /boot/home/../renku-home/config | sed 's|/boot/home/../renku-home|/boot/home|')"
check "symlink contents stay R5's" /boot/home/x64-fs-test/file \
	"$(r5 ln -s /boot/home/x64-fs-test/file /boot/home/x64-fs-test/link
	r5 ls -l /boot/home/x64-fs-test/link | sed 's/.* -> //')"
check "the link leads to R5's file" hello "$(r5 cat /boot/home/x64-fs-test/link)"

# Data
dd if=/dev/urandom of="$T/big" bs=64k count=64 2>/dev/null
r5 cp /boot/home/x64-fs-test/big /boot/home/x64-fs-test/big2
check "cp of 4 MB" "$(md5sum < "$T/big")" "$(md5sum < "$T/big2")"

# Entries
r5 mkdir /boot/home/x64-fs-test/d
r5 mv /boot/home/x64-fs-test/d /boot/home/x64-fs-test/d2
check "mkdir and mv" yes "$([ -d "$T/d2" ] && echo yes)"
r5 rmdir /boot/home/x64-fs-test/d2
check "rmdir" no "$([ -d "$T/d2" ] && echo yes || echo no)"
r5 touch -t 200001020304 /boot/home/x64-fs-test/file
check "touch -t (wstat)" 200001020304 "$(date -r "$T/file" +%Y%m%d%H%M)"

# Attributes, indexes, queries
r5 addattr -t string X64FS:test "fs value" /boot/home/x64-fs-test/file
check "addattr, catattr" "/boot/home/x64-fs-test/file : string : fs value" \
	"$(r5 catattr X64FS:test /boot/home/x64-fs-test/file)"
check "Renku sees the attribute" "fs value" \
	"$(catattr X64FS:test "$T/file" | sed 's/.*: //')"
r5 rmattr X64FS:test /boot/home/x64-fs-test/file
check "rmattr" 0 "$(listattr "$T/file" | grep -c X64FS)"
r5 mkindex -t string X64FS:indexed
check "mkindex, lsindex" X64FS:indexed "$(r5 lsindex | grep -x X64FS:indexed)"
r5 addattr -t string X64FS:indexed "q-value" /boot/home/x64-fs-test/file
check "query" /boot/home/x64-fs-test/file \
	"$(cd "$T" && r5 query 'X64FS:indexed==q-*')"
r5 rmindex X64FS:indexed
check "rmindex" "" "$(r5 lsindex | grep -x X64FS:indexed)"
check "df lists /boot" bfs "$(r5 df | awk '$1 == "/boot" { print $2 }')"
check "finddir" /boot/home/Desktop "$(r5 finddir B_DESKTOP_DIRECTORY)"

# The write guard
r5 mkdir /boot/system/x64-fs-test
check "no mkdir in /boot/system" no \
	"$([ -d /boot/system/x64-fs-test ] && echo yes || echo no)"
r5 touch /boot/x64-fs-test
check "no new file in /boot" no "$([ -e /boot/x64-fs-test ] && echo yes || echo no)"
check "no rm in /boot/system through .." yes \
	"$(cd "$T" && r5 rm ../../system/settings/network/hosts; [ -e /boot/system/settings/network/hosts ] && echo yes)"

rm -rf "$T"
echo "$FAILED failed"
[ $FAILED = 0 ]
