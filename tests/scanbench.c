/*
 * SPDX-License-Identifier: MIT
 *
 * scanbench: what a full frame buffer scan costs r5host (dirty tracking by
 * row comparison), at the sizes seamless mode uses.
 * Build: gcc -O2 -o scanbench tests/scanbench.c
 * usage: scanbench [ROUNDS]
 */
#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* r5host's loop (host/r5host.cpp SameRow): 4 words at a time. */
static int
same_row32(const uint32* a, const uint32* b, uint32 count)
{
	uint32 i;
	for (i = 0; i < count; i += 4) {
		if (((a[i] ^ b[i]) | (a[i + 1] ^ b[i + 1]) | (a[i + 2] ^ b[i + 2])
				| (a[i + 3] ^ b[i + 3])) != 0)
			return 0;
	}
	return 1;
}

/* The same with 64-bit words, 8 pixels an iteration. */
static int
same_row64(const uint64* a, const uint64* b, uint32 count)
{
	uint32 i;
	for (i = 0; i < count; i += 4) {
		if (((a[i] ^ b[i]) | (a[i + 1] ^ b[i + 1]) | (a[i + 2] ^ b[i + 2])
				| (a[i + 3] ^ b[i + 3])) != 0)
			return 0;
	}
	return 1;
}

/* A 64-bit hash of a row: one read stream instead of two. */
static uint64
hash_row(const uint64* a, uint32 count)
{
	uint64 h0 = 0, h1 = 0, h2 = 0, h3 = 0;
	uint32 i;
	for (i = 0; i < count; i += 4) {
		h0 = (h0 ^ a[i]) * 0x9e3779b97f4a7c15ULL;
		h1 = (h1 ^ a[i + 1]) * 0x9e3779b97f4a7c15ULL;
		h2 = (h2 ^ a[i + 2]) * 0x9e3779b97f4a7c15ULL;
		h3 = (h3 ^ a[i + 3]) * 0x9e3779b97f4a7c15ULL;
	}
	return h0 ^ (h1 << 1) ^ (h2 << 2) ^ (h3 << 3);
}


static void
bench(uint32 width, uint32 height, int rounds)
{
	uint32 rowBytes = 2560 * 4 > width * 4 ? 2560 * 4 : width * 4;
	uint8* fb;
	uint8* copy = malloc(rowBytes * height);
	area_id area = create_area("scanbench fb", (void**)&fb, B_ANY_ADDRESS,
		(rowBytes * height + B_PAGE_SIZE - 1) & ~(B_PAGE_SIZE - 1),
		B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA);
	uint64* hashes = malloc(height * sizeof(uint64));
	bigtime_t t;
	uint32 y, same = 0;
	int r;
	if (area < 0 || copy == NULL)
		return;
	for (y = 0; y < rowBytes * height; y++)
		fb[y] = copy[y] = (uint8)(y * 7);

	t = system_time();
	for (r = 0; r < rounds; r++)
		for (y = 0; y < height; y++)
			same += same_row32((uint32*)(fb + y * rowBytes),
				(uint32*)(copy + y * rowBytes), width);
	t = system_time() - t;
	printf("%ux%u compare32: %.2f ms/frame\n", width, height,
		t / 1000.0 / rounds);

	t = system_time();
	for (r = 0; r < rounds; r++)
		for (y = 0; y < height; y++)
			same += same_row64((uint64*)(fb + y * rowBytes),
				(uint64*)(copy + y * rowBytes), width / 2);
	t = system_time() - t;
	printf("%ux%u compare64: %.2f ms/frame\n", width, height,
		t / 1000.0 / rounds);

	t = system_time();
	for (r = 0; r < rounds; r++)
		for (y = 0; y < height; y++)
			hashes[y] = hash_row((uint64*)(fb + y * rowBytes), width / 2);
	t = system_time() - t;
	printf("%ux%u hash64:    %.2f ms/frame\n", width, height,
		t / 1000.0 / rounds);

	t = system_time();
	for (r = 0; r < rounds; r++)
		for (y = 0; y < height; y++)
			memcpy(copy + y * rowBytes, fb + y * rowBytes, width * 4);
	t = system_time() - t;
	printf("%ux%u memcpy:    %.2f ms/frame (full copy)\n", width, height,
		t / 1000.0 / rounds);

	if (same == 12345)
		printf("%llu\n", (unsigned long long)hashes[0]);
	delete_area(area);
	free(copy);
	free(hashes);
}


int
main(int argc, char** argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 100;
	bench(1024, 768, rounds);
	bench(1280, 800, rounds);
	bench(1920, 1080, rounds);
	bench(2560, 1440, rounds);
	return 0;
}
