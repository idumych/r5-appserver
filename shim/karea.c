/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5's "kernel" areas. R5 libmedia creates the old sound API's buffer
 * streams and their buffers with create_area(B_ANY_KERNEL_ADDRESS): on
 * BeOS such an area sat in kernel space, which every team could reach, so
 * audio_server hands its pointers to client teams (MidiPlayer, 3dmiX, ...)
 * and they use them as they are. Renku refuses that address spec, and its
 * user areas are per team. So these areas come from one shared pool that
 * every R5 team maps at the same address when the shim loads: the first R5
 * team creates it, the others clone it. The ids handed out are not real
 * areas; delete_area() frees them. A block whose team died is reused.
 */

#include <OS.h>

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define KAREA_NAME "r5 kernel areas"
#define KAREA_BASE ((void*)0x60000000)
#define KAREA_SIZE (8 * 1024 * 1024)
#define KAREA_MAGIC 0x72356b61
#define KAREA_FIRST_ID 0x7e000000
#define KAREA_SLOTS 120

typedef struct karea_slot {
	uint32 offset;		/* from the pool's start; 0: never used */
	uint32 size;
	team_id team;		/* -1: free */
	char name[20];
} karea_slot;

typedef struct karea_pool {
	uint32 magic;
	int32 lock;			/* 0, or the team that holds it */
	uint32 top;
	karea_slot slots[KAREA_SLOTS];
} karea_pool;

static karea_pool* sPool;


/*!	A team killed while holding the lock would block every R5 team's
	kernel areas for good, so a waiter takes over a dead team's lock. */
static void
lock_pool(void)
{
	team_id self = getpid();
	int32 owner;
	while ((owner = atomic_test_and_set(&sPool->lock, self, 0)) != 0) {
		team_info info;
		if (get_team_info(owner, &info) != B_OK
			&& atomic_test_and_set(&sPool->lock, self, owner) == owner)
			return;
		snooze(100);
	}
}


static void
unlock_pool(void)
{
	atomic_set(&sPool->lock, 0);
}


static void __attribute__((constructor))
init_pool(void)
{
	void* address = KAREA_BASE;
	area_id area = find_area(KAREA_NAME);
	if (area >= 0) {
		area = clone_area(KAREA_NAME, &address, B_EXACT_ADDRESS,
			B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA, area);
	} else {
		area = create_area(KAREA_NAME, &address, B_EXACT_ADDRESS, KAREA_SIZE,
			B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
		if (area >= 0) {
			karea_pool* pool = (karea_pool*)address;
			pool->top = (sizeof(karea_pool) + B_PAGE_SIZE - 1)
				& ~(B_PAGE_SIZE - 1);
			pool->magic = KAREA_MAGIC;
		}
	}
	if (area < 0)
		return;
	sPool = (karea_pool*)address;
}


/*!	create_area(B_ANY_KERNEL_ADDRESS) for R5 (kernel.c). */
area_id
r5_kernel_area(const char* name, void** address, size_t size)
{
	team_info info;
	int i, use = -1;
	if (sPool == NULL || sPool->magic != KAREA_MAGIC) {
		fprintf(stderr, "r5shim: no pool for kernel area %s\n", name);
		return B_NO_MEMORY;
	}
	size = (size + B_PAGE_SIZE - 1) & ~(B_PAGE_SIZE - 1);
	lock_pool();
	for (i = 0; i < KAREA_SLOTS; i++) {
		karea_slot* slot = &sPool->slots[i];
		if (slot->offset != 0 && slot->team >= 0
			&& get_team_info(slot->team, &info) != B_OK)
			slot->team = -1;
		if (slot->offset != 0 && slot->team < 0 && slot->size == size
			&& use < 0)
			use = i;
	}
	if (use < 0 && sPool->top + size <= KAREA_SIZE) {
		for (i = 0; i < KAREA_SLOTS; i++) {
			if (sPool->slots[i].offset == 0) {
				sPool->slots[i].offset = sPool->top;
				sPool->slots[i].size = size;
				sPool->top += size;
				use = i;
				break;
			}
		}
	}
	if (use >= 0) {
		sPool->slots[use].team = getpid();
		strlcpy(sPool->slots[use].name, name, sizeof(sPool->slots[use].name));
	}
	unlock_pool();
	if (use < 0) {
		fprintf(stderr, "r5shim: kernel area pool full (%s, %lu bytes)\n",
			name, (unsigned long)size);
		return B_NO_MEMORY;
	}
	*address = (char*)sPool + sPool->slots[use].offset;
	memset(*address, 0, size);
	return KAREA_FIRST_ID + use;
}


status_t
delete_area(area_id area)
{
	static status_t (*real)(area_id);
	if (sPool != NULL && area >= KAREA_FIRST_ID
		&& area < KAREA_FIRST_ID + KAREA_SLOTS) {
		lock_pool();
		sPool->slots[area - KAREA_FIRST_ID].team = -1;
		unlock_pool();
		return B_OK;
	}
	if (real == NULL)
		real = (status_t (*)(area_id))dlsym(RTLD_NEXT, "delete_area");
	return real(area);
}
