#!/bin/sh
# SPDX-License-Identifier: MIT
# Checks that the R5-side add-ons (built on 32-bit Renku with
# "build.sh addons") need only R5's own libraries: on 64-bit Renku they run
# under r5run with R5's libroot, libbe and libstdc++, nothing of Renku's.
# usage: sh tests/addon-deps.sh   (on 32-bit Renku, R5_ROOT installed)
cd "$(dirname "$0")/.."
R5_ROOT=${R5_ROOT:-/boot/r5}
L=$R5_ROOT/beos/system/lib
T=${TMPDIR:-/tmp}/addon-deps.$$
failed=0
for l in $L/libroot.so $L/libbe.so $L/libstdc++.r4.so \
		$R5_ROOT/beos/system/servers/input_server \
		$R5_ROOT/beos/system/servers/app_server; do
	nm -D --defined-only "$l" 2>/dev/null
done | awk '{ print $3 }' | sort -u > "$T.defined"
for f in build/r5host.accelerant build/r5host_input; do
	for n in $(readelf -d "$f" | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p'); do
		[ -f "$L/$n" ] || { echo "FAIL $f needs $n, which R5 lacks"; failed=1; }
	done
	nm -D --undefined-only "$f" | awk '{ print $2 }' | sort -u > "$T.undefined"
	missing=$(comm -23 "$T.undefined" "$T.defined")
	if [ -n "$missing" ]; then
		echo "FAIL $f uses symbols R5 lacks:" $missing
		failed=1
	else
		echo "PASS $f links only to R5's libraries"
	fi
done
rm -f "$T.defined" "$T.undefined"
exit $failed
