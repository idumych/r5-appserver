/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5shot: writes the R5 screen (r5host's frame buffer) to a PPM file.
 */
#include <OS.h>
#include <stdio.h>

#include "../accelerant/r5host_shared.h"

int
main(int argc, char** argv)
{
	area_id source = find_area(R5HOST_AREA_NAME), area;
	r5host_shared* shared;
	FILE* file;
	uint32 x, y;
	if (argc != 2 || source < 0) {
		fprintf(stderr, "usage: r5shot FILE.ppm (with r5host running)\n");
		return 1;
	}
	area = clone_area("r5shot", (void**)&shared, B_ANY_ADDRESS, B_READ_AREA,
		source);
	if (area < 0 || (file = fopen(argv[1], "wb")) == NULL)
		return 1;
	fprintf(file, "P6\n%lu %lu\n255\n", (unsigned long)shared->width,
		(unsigned long)shared->height);
	for (y = 0; y < shared->height; y++) {
		const uint8* row = (const uint8*)shared + shared->offset
			+ y * shared->bytes_per_row;
		for (x = 0; x < shared->width; x++) {
			fputc(row[x * 4 + 2], file);
			fputc(row[x * 4 + 1], file);
			fputc(row[x * 4], file);
		}
	}
	fclose(file);
	delete_area(area);
	return 0;
}
