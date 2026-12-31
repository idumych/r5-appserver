/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The low 4 GB of an r5run team. Renku keeps everything of a 64-bit team
 * above 4 GB unless it asks for an exact address below (RenkuOS PR #2266),
 * so the R5 range needs no reservation: R5 areas are created with
 * B_EXACT_ADDRESS at a hole found here.
 */
#include "r5run.h"

#include <OS.h>

#include <stdlib.h>
#include <string.h>

#define LOW_START	0x10000ull
#define LOW_END		0x100000000ull

static int32 sMemLock;


void
r5_mem_lock(void)
{
	while (atomic_test_and_set(&sMemLock, 1, 0) != 0)
		snooze(10);
}


void
r5_mem_unlock(void)
{
	atomic_set(&sMemLock, 0);
}


typedef struct range {
	uint64_t start, end;
} range;


static int
compare_ranges(const void* a, const void* b)
{
	const range* x = a;
	const range* y = b;
	return x->start < y->start ? -1 : x->start > y->start;
}


int
r5_find_range(uint32_t base, uint32_t size, uint32_t align, uint32_t* address)
{
	if (size == 0)
		return -1;
	if (align < B_PAGE_SIZE)
		align = B_PAGE_SIZE;
	range used[1024];
	int count = 0;
	area_info info;
	ssize_t cookie = 0;
	while (get_next_area_info(0, &cookie, &info) == B_OK && count < 1024) {
		uint64_t start = (uintptr_t)info.address;
		if (start >= LOW_END)
			continue;
		used[count].start = start;
		used[count].end = start + info.size;
		count++;
	}
	qsort(used, count, sizeof(range), compare_ranges);

	/* from base up, then (if base was given) from the bottom */
	for (int pass = 0; pass < 2; pass++) {
		uint64_t candidate = pass == 0 ? base : LOW_START;
		if (candidate < LOW_START)
			candidate = LOW_START;
		candidate = (candidate + align - 1) & ~(uint64_t)(align - 1);
		for (int i = 0; i <= count; i++) {
			uint64_t holeEnd = i < count ? used[i].start : LOW_END;
			if (i < count && used[i].end <= candidate)
				continue;
			if (candidate + size <= holeEnd) {
				*address = (uint32_t)candidate;
				return 0;
			}
			if (i < count) {
				candidate = (used[i].end + align - 1) & ~(uint64_t)(align - 1);
			}
		}
		if (base == 0)
			break;
	}
	return -1;
}


int
r5_check_range(uint32_t addr, size_t len, int write)
{
	if (len == 0)
		return 0;
	uint64_t end = (uint64_t)addr + len;
	if (end > LOW_END || addr < LOW_START)
		return -1;
	uint64_t at = addr;
	while (at < end) {
		area_id area = area_for(r5_ptr((uint32_t)at));
		area_info info;
		if (area < 0 || get_area_info(area, &info) != B_OK)
			return -1;
		if (!(info.protection & B_READ_AREA)
			|| (write && !(info.protection & B_WRITE_AREA)))
			return -1;
		at = (uintptr_t)info.address + info.size;
	}
	return 0;
}


const char*
r5run_root(void)
{
	const char* root = getenv("R5_ROOT");
	return root != NULL && root[0] != '\0' ? root : "/boot/r5";
}
