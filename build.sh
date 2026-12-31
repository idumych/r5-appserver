#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds on 32-bit Renku (x86_gcc2h) with the default gcc 2.95. Same as the Makefile.
set -e
cd "$(dirname "$0")"
mkdir -p build
gcc -O2 -Wall -shared -fPIC -o build/libr5shim.so shim/r5shim.c shim/r5paths.c shim/vfs.c shim/kernel.c shim/notify.c shim/apps.c shim/media.c shim/tty.c shim/karea.c
gcc -O2 -Wall -shared -fPIC -I/boot/system/develop/headers/os/add-ons/graphics -o build/r5host.accelerant accelerant/r5host.c
g++ -O2 -Wall -Wno-multichar -o build/r5host host/r5host.cpp -lbe
gcc -O2 -Wall -o build/r5shot host/r5shot.c
g++ -O2 -Wall -Wno-multichar -o build/r5audio media/r5audio.cpp -lbe -lmedia
gcc -O2 -Wall -o build/r5retag tools/r5retag.c
gcc -O2 -Wall -o build/r5setup tools/r5setup.c
# The input add-on runs in R5's input_server. It links against no libbe
# (Renku's has versioned symbols R5's lacks): BMessage and
# BInputServerDevice resolve from R5's libbe and input_server at load time.
g++ -O2 -Wall -Wno-multichar -shared -fPIC -I/boot/system/develop/headers/os/add-ons/input_server -o build/r5host_input input/r5host_input.cpp
