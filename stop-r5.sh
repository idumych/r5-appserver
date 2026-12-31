#!/bin/sh
# SPDX-License-Identifier: MIT
# Stops the R5 world: everything started from R5_ROOT (directly on 32-bit
# Renku, as "r5run R5_ROOT/..." on 64-bit), r5host and r5audio.
# ps prints "name [args] team threads gid uid": the team is field NF-3.
R5_ROOT=${R5_ROOT:-/boot/r5}
for t in $(ps | awk -v r="$R5_ROOT/" 'index($0, r) || /build\/r5(host|audio|run)|\.\/(app_server|input_server|registrar)/ {print $(NF - 3)}'); do
	kill -9 "$t" 2>/dev/null
done
true
