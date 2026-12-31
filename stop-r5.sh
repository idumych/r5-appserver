#!/bin/sh
# SPDX-License-Identifier: MIT
# Stops the R5 world: everything started from R5_ROOT, and r5host.
R5_ROOT=${R5_ROOT:-/boot/r5}
for t in $(ps | awk -v r="$R5_ROOT/" 'index($0, r) || /build\/r5host|\.\/(app_server|input_server|registrar)/ {print $2}'); do
	kill -9 "$t" 2>/dev/null
done
true
