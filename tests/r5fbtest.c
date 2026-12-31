/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * 64-bit test of the frame buffer path without R5: reserves the low 4 GB
 * like r5run, maps r5host's frame buffer at 0x6c000000 with
 * r5_map_frame_buffer() (x64/r5fb.c) and draws a test pattern through that
 * mapping, as R5's app_server would through r5host.accelerant.
 *   gcc -o r5fbtest tests/r5fbtest.c x64/r5fb.c && ./r5fbtest [--no-reserve]
 */
#include <OS.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../accelerant/r5host_shared.h"

extern area_id r5_map_frame_buffer(void);
extern status_t _kern_reserve_address_range(addr_t* address, uint32 spec,
	addr_t size);

int
main(int argc, char** argv)
{
	if (argc < 2 || strcmp(argv[1], "--no-reserve") != 0) {
		addr_t base = 0x10000;
		status_t status = _kern_reserve_address_range(&base, B_EXACT_ADDRESS,
			0x100000000ull - base);
		printf("reserve %#lx..4G: %s\n", (unsigned long)base, strerror(status));
	}
	area_id area = r5_map_frame_buffer();
	if (area < 0) {
		printf("r5_map_frame_buffer: %s\n", strerror(area));
		return 1;
	}
	area_info info;
	get_area_info(area_for((void*)(uintptr_t)0x6c000000), &info);
	printf("area %d '%s' at %p, %lu bytes\n", (int)info.area, info.name,
		info.address, (unsigned long)info.size);

	r5host_shared* shared = (r5host_shared*)(uintptr_t)0x6c000000;
	if (shared->magic != R5HOST_MAGIC) {
		printf("bad magic %#x\n", shared->magic);
		return 1;
	}
	uint32 w = shared->width, h = shared->height;
	printf("frame buffer %ux%u, %u bytes a row\n", w, h, shared->bytes_per_row);
	/* Eight colour bars over a grey ramp, a white frame and a diagonal. */
	static const uint32 kBars[8] = { 0xffffff, 0xffff00, 0x00ffff, 0x00ff00,
		0xff00ff, 0xff0000, 0x0000ff, 0x000000 };
	for (uint32 y = 0; y < h; y++) {
		uint32* row = (uint32*)((uint8*)shared + shared->offset
			+ y * shared->bytes_per_row);
		for (uint32 x = 0; x < w; x++) {
			uint32 c = y < h * 2 / 3 ? kBars[x * 8 / w]
				: (x * 255 / w) * 0x010101;
			if (x < 4 || y < 4 || x >= w - 4 || y >= h - 4
				|| (x * h / w == y))
				c = 0xffffff;
			row[x] = 0xff000000 | c;
		}
	}
	printf("test pattern written through 0x6c000000\n");
	return 0;
}
