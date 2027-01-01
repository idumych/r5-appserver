#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds on 32-bit Renku (x86_gcc2h) with the default gcc 2.95, or the
# host side on 64-bit Renku (x86_64, gcc 13): see below.
set -e
cd "$(dirname "$0")"
mkdir -p build

if [ "$(getarch)" = x86_64 ]; then
	# 64-bit Renku: the R5 world runs under r5run (x64/, built by
	# x64/build.sh), so there is no shim. These are the Renku-side programs.
	# The R5-side add-ons (r5host.accelerant, r5host_input) stay 32-bit
	# gcc 2.95 binaries: build them on 32-bit Renku with
	# "build.sh addons" and copy them into build/.
	W="-O2 -Wall -Wno-multichar -Wno-format-truncation"
	g++ $W -o build/r5host host/r5host.cpp host/seamless.cpp -lbe
	gcc $W -o build/r5shot host/r5shot.c
	g++ $W -o build/r5audio media/r5audio.cpp -lbe -lmedia
	gcc $W -o build/r5retag tools/r5retag.c
	gcc $W -o build/r5setup tools/r5setup.c
	gcc $W -o build/r5fbtest tests/r5fbtest.c x64/r5fb.c
	gcc $W -o build/layoutcheck tests/layoutcheck.c
	g++ $W -o build/seamlessprobe tests/seamlessprobe.cpp -lbe
	gcc $W -o build/r5windump tests/r5windump.c
	exit 0
fi

# The R5-side add-ons. They run inside R5's app_server and input_server.
gcc -O2 -Wall -shared -fPIC -I/boot/system/develop/headers/os/add-ons/graphics -o build/r5host.accelerant accelerant/r5host.c
# The input add-on runs in R5's input_server. It links against no libbe
# (Renku's has versioned symbols R5's lacks): BMessage and
# BInputServerDevice resolve from R5's libbe and input_server at load time.
g++ -O2 -Wall -Wno-multichar -shared -fPIC -I/boot/system/develop/headers/os/add-ons/input_server -o build/r5host_input input/r5host_input.cpp
gcc -O2 -Wall -o build/layoutcheck tests/layoutcheck.c
# r5windows (seamless mode's window list) is an R5 program: it links
# against R5's own libbe, from an R5 world made by r5setup.
R5_LIBBE=${R5_ROOT:-/boot/r5}/lib/libbe.so
if [ -f "$R5_LIBBE" ]; then
	g++ -O2 -Wall -Wno-multichar -o build/r5windows tools/r5windows.cpp "$R5_LIBBE"
else
	echo "build.sh: no $R5_LIBBE, r5windows not built" >&2
fi
[ "$1" = addons ] && exit 0

gcc -O2 -Wall -shared -fPIC -o build/libr5shim.so shim/r5shim.c shim/r5paths.c shim/vfs.c shim/kernel.c shim/notify.c shim/apps.c shim/media.c shim/tty.c shim/karea.c
g++ -O2 -Wall -Wno-multichar -o build/r5host host/r5host.cpp host/seamless.cpp -lbe
gcc -O2 -Wall -o build/r5shot host/r5shot.c
g++ -O2 -Wall -Wno-multichar -o build/r5audio media/r5audio.cpp -lbe -lmedia
gcc -O2 -Wall -o build/r5retag tools/r5retag.c
gcc -O2 -Wall -o build/r5setup tools/r5setup.c
gcc -O2 -Wall -o build/r5windump tests/r5windump.c
