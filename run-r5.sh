#!/bin/sh
# SPDX-License-Identifier: MIT
# Starts the R5 world: r5host (the window), then R5's app_server.
# usage: run-r5.sh [server...]   (default: app_server)
R5_ROOT=${R5_ROOT:-/boot/r5}
export R5_ROOT
HERE=$(cd "$(dirname "$0")" && pwd)
LOG=${LOG:-/tmp/r5}
mkdir -p "$LOG"
pgrep() { ps | grep -v grep | grep -q "$1"; }
pgrep "build/r5host" || { nohup "$HERE/build/r5host" < /dev/null > "$LOG/r5host.log" 2>&1 & sleep 2; }
r5env() {
	LD_PRELOAD=$R5_ROOT/lib/libr5shim.so \
	LIBRARY_PATH=$R5_ROOT/lib:/boot/system/lib \
	"$@"
}
for s in ${@:-app_server}; do
	(cd "$R5_ROOT/beos/system/servers" && r5env nohup ./$s < /dev/null > "$LOG/$s.log" 2>&1 &)
	sleep 2
done
