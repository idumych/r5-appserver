/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The frame buffer in every R5 team (r5run). R5's frame buffer was in kernel
 * space, at one address in every team, and R5's app_server hands that
 * address to BDirectWindow clients. r5host (64-bit) creates the area; each
 * r5run maps it at R5HOST_FB_BASE before any R5 code runs, inside its
 * low-4GB reservation, so the address is free and the same everywhere.
 * r5host.accelerant uses this mapping when it finds it (area_for +
 * get_area_info: the name and address below). The 32-bit shim did the same
 * in a constructor (shim/kernel.c).
 */
#include <OS.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define R5HOST_AREA_NAME	"r5host framebuffer"
#define R5HOST_FB_CLONE		"r5host framebuffer (r5)"
#define R5HOST_FB_ADDRESS	0x6c000000u

/* Maps r5host's frame buffer at 0x6c000000; returns the clone's id, or an
   error (no r5host running is not an error worth reporting). */
area_id
r5_map_frame_buffer(void)
{
	void* address = (void*)(uintptr_t)R5HOST_FB_ADDRESS;
	area_id source = find_area(R5HOST_AREA_NAME);
	area_id area;
	if (source < 0)
		return source;
	area = clone_area(R5HOST_FB_CLONE, &address, B_EXACT_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (area < 0 && getenv("R5RUN_TRACE") != NULL)
		fprintf(stderr, "r5run: frame buffer not mapped at %#x: %s\n",
			R5HOST_FB_ADDRESS, strerror(area));
	return area;
}
