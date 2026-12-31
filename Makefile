# Builds on 32-bit Renku (x86_gcc2h) with the default gcc 2.95.
# SPDX-License-Identifier: MIT
OUT = build
all: $(OUT)/libr5shim.so $(OUT)/r5host.accelerant $(OUT)/r5host

$(OUT)/libr5shim.so: shim/r5shim.c shim/vfs.c shim/kernel.c shim/notify.c shim/apps.c shim/r5shim.h shim/stubs.inc
	@mkdir -p $(OUT)
	gcc -O2 -Wall -shared -fPIC -o $@ shim/r5shim.c shim/vfs.c shim/kernel.c shim/notify.c shim/apps.c

$(OUT)/r5host.accelerant: accelerant/r5host.c accelerant/r5host_shared.h
	@mkdir -p $(OUT)
	gcc -O2 -Wall -shared -fPIC -I/boot/system/develop/headers/os/add-ons/graphics -o $@ accelerant/r5host.c

$(OUT)/r5host: host/r5host.cpp accelerant/r5host_shared.h
	@mkdir -p $(OUT)
	g++ -O2 -Wall -o $@ host/r5host.cpp -lbe

clean:
	rm -rf $(OUT)
