#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds on 32-bit Renku (x86_gcc2h) with the default gcc 2.95. Same as the Makefile.
set -e
cd "$(dirname "$0")"
mkdir -p build
gcc -O2 -Wall -shared -fPIC -o build/libr5shim.so shim/r5shim.c shim/vfs.c shim/kernel.c shim/notify.c shim/apps.c
gcc -O2 -Wall -shared -fPIC -I/boot/system/develop/headers/os/add-ons/graphics -o build/r5host.accelerant accelerant/r5host.c
g++ -O2 -Wall -Wno-multichar -o build/r5host host/r5host.cpp -lbe
gcc -O2 -Wall -o build/r5shot host/r5shot.c
gcc -O2 -Wall -o build/r5retag tools/r5retag.c
gcc -O2 -Wall -o build/r5setup tools/r5setup.c
# The input add-on imports BInputServerDevice from R5's input_server: link it as _APP_.
ln -sf "${R5_ROOT:-/boot/r5}/beos/system/servers/input_server" build/_APP_
(cd build && g++ -O2 -Wall -Wno-multichar -shared -fPIC -I/boot/system/develop/headers/os/add-ons/input_server -o r5host_input ../input/r5host_input.cpp -lbe _APP_)
