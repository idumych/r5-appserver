/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5's areas, done with Renku's. R5 addresses are host addresses below
 * 4 GB, where Renku places nothing of a 64-bit team unless asked for an
 * exact address: so every R5 area is created or cloned with
 * B_EXACT_ADDRESS at an address r5_find_range() (core) picks for R5's
 * B_ANY_ADDRESS and B_BASE_ADDRESS. Being real areas at real addresses,
 * clone_area() between R5 teams works as on BeOS, and so does cloning
 * areas of 64-bit Renku programs (r5host's frame buffer).
 *
 * R5 had no B_CLONEABLE_AREA (every area could be cloned) and no
 * no-execute pages, so R5 areas get B_CLONEABLE_AREA, and B_EXECUTE_AREA
 * with B_READ_AREA.
 *
 * The app_server heap hints the 32-bit shim moved (0xd0000000, 0xde000000
 * and 0xdf000000, above that kernel's 0x80000000) are kept as R5 gave
 * them: the whole low 4 GB is R5's here.
 *
 * R5 libmedia's B_ANY_KERNEL_ADDRESS areas come from a pool every R5 team
 * maps at the same address (as shim/karea.c did): on BeOS they sat in
 * kernel space, which every team could reach, and audio_server hands
 * their pointers to client teams. The first R5 team creates the pool, the
 * others clone it. The ids handed out are not real areas.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#include "kobj.h"


/* R5's address specifications */
#define R5_ANY_ADDRESS			0
#define R5_EXACT_ADDRESS		1
#define R5_BASE_ADDRESS			2
#define R5_CLONE_ADDRESS		3
#define R5_ANY_KERNEL_ADDRESS	4

#define R5_LOW_TOP				0x100000000ULL


/*!	Renku protection for R5's: R5 had only read and write. */
static uint32
area_protection(uint32 r5)
{
	uint32 protection = (r5 & (B_READ_AREA | B_WRITE_AREA)) | B_CLONEABLE_AREA;
	if ((r5 & B_READ_AREA) != 0)
		protection |= B_EXECUTE_AREA;
	return protection;
}


static int
below_4g(const void* address, size_t size)
{
	return (uint64)(addr_t)address + size <= R5_LOW_TOP;
}


/*!	Picks the address for an area of size bytes by R5's spec; call with
	the memory lock held. */
static status_t
place(uint32 spec, uint32 hint, uint32 size, uint32* address)
{
	switch (spec) {
		case R5_EXACT_ADDRESS:
			if ((uint64)hint + size > R5_LOW_TOP || hint < 0x10000
				|| (hint & (B_PAGE_SIZE - 1)) != 0)
				return B_BAD_VALUE;
			*address = hint;
			return B_OK;
		case R5_BASE_ADDRESS:
			if (r5_find_range(hint, size, B_PAGE_SIZE, address) == 0)
				return B_OK;
			/* fall through: R5 took the base as a hint */
		case R5_ANY_ADDRESS:
		case R5_CLONE_ADDRESS:
			if (r5_find_range(0, size, B_PAGE_SIZE, address) == 0)
				return B_OK;
			return B_NO_MEMORY;
		default:
			return B_BAD_VALUE;
	}
}


/*	#pragma mark - the kernel area pool */


#define KAREA_NAME		"r5 kernel areas"
#define KAREA_BASE		0x60000000
#define KAREA_SIZE		(8 * 1024 * 1024)
#define KAREA_MAGIC		0x72356b61
#define KAREA_FIRST_ID	0x7e000000
#define KAREA_SLOTS		120

typedef struct karea_slot {
	uint32	offset;		/* from the pool's start; 0: never used */
	uint32	size;
	int32	team;		/* -1: free */
	char	name[20];
} karea_slot;

typedef struct karea_pool {
	uint32		magic;
	int32		lock;	/* 0, or the team that holds it */
	uint32		top;
	karea_slot	slots[KAREA_SLOTS];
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


void
kobj_karea_init(void)
{
	void* address = r5_ptr(KAREA_BASE);
	area_id area;
	if (sPool != NULL)
		return;
	area = find_area(KAREA_NAME);
	if (area >= 0) {
		area = clone_area(KAREA_NAME, &address, B_EXACT_ADDRESS,
			B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA, area);
	}
	if (area < 0) {
		address = r5_ptr(KAREA_BASE);
		area = create_area(KAREA_NAME, &address, B_EXACT_ADDRESS, KAREA_SIZE,
			B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
		if (area >= 0) {
			karea_pool* pool = (karea_pool*)address;
			pool->top = (sizeof(karea_pool) + B_PAGE_SIZE - 1)
				& ~(B_PAGE_SIZE - 1);
			pool->magic = KAREA_MAGIC;
		}
	}
	if (area < 0) {
		fprintf(stderr, "r5run: no kernel area pool at %#x: %s\n",
			KAREA_BASE, strerror(area));
		return;
	}
	sPool = (karea_pool*)address;
}


static int
is_karea(area_id area)
{
	return sPool != NULL && area >= KAREA_FIRST_ID
		&& area < KAREA_FIRST_ID + KAREA_SLOTS
		&& sPool->slots[area - KAREA_FIRST_ID].offset != 0;
}


static area_id
create_karea(const char* name, uint32* address, uint32 size)
{
	team_info info;
	int i, use = -1;
	if (sPool == NULL || sPool->magic != KAREA_MAGIC) {
		fprintf(stderr, "r5run: no pool for kernel area %s\n", name);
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
		fprintf(stderr, "r5run: kernel area pool full (%s, %lu bytes)\n",
			name, (unsigned long)size);
		return B_NO_MEMORY;
	}
	*address = KAREA_BASE + sPool->slots[use].offset;
	memset(r5_ptr(*address), 0, size);
	return KAREA_FIRST_ID + use;
}


static void
karea_info(area_id area, r5_area_info* info)
{
	karea_slot* slot = &sPool->slots[area - KAREA_FIRST_ID];
	memset(info, 0, sizeof(*info));
	info->area = area;
	strlcpy(info->name, slot->name, sizeof(info->name));
	info->size = slot->size;
	info->lock = B_FULL_LOCK;
	info->protection = B_READ_AREA | B_WRITE_AREA;
	info->team = slot->team;
	info->ram_size = slot->size;
	info->address = KAREA_BASE + slot->offset;
}


/*	#pragma mark - R5 calls */


KOBJ_CALL(create_area)
{
	char name[B_OS_NAME_LENGTH];
	uint32 spec = ARG(2), size = ARG(3), lock = ARG(4), address = 0;
	void* where;
	area_id area;
	status_t status;

	if (!r5_out(ARG(1), sizeof(uint32)) || size == 0) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	if (r5_string(ARG(0), name, sizeof(name)) == NULL)
		strcpy(name, "unnamed area");
	if (spec == R5_ANY_KERNEL_ADDRESS) {
		area = create_karea(name, &address, size);
		if (area >= 0)
			*(uint32*)PTR(1) = address;
		r5_return(call, area);
		return;
	}
	/* B_CONTIGUOUS and B_LOMEM only mattered to drivers */
	if (lock > B_FULL_LOCK)
		lock = B_FULL_LOCK;

	r5_mem_lock();
	status = place(spec, *(uint32*)PTR(1), size, &address);
	if (status == B_OK) {
		where = r5_ptr(address);
		area = create_area(name, &where, B_EXACT_ADDRESS, size, lock,
			area_protection(ARG(5)));
	} else
		area = status;
	r5_mem_unlock();
	if (area >= 0)
		*(uint32*)PTR(1) = address;
	r5_return(call, area);
}


KOBJ_CALL(clone_area)
{
	char name[B_OS_NAME_LENGTH];
	uint32 spec = ARG(2), hint, address = 0;
	area_id source = SARG(4), area;
	area_info info;
	void* where;
	status_t status;

	if (!r5_out(ARG(1), sizeof(uint32))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	if (r5_string(ARG(0), name, sizeof(name)) == NULL)
		strcpy(name, "unnamed area");
	if (is_karea(source)) {
		/* every R5 team has the pool at the same place */
		r5_area_info r5;
		karea_info(source, &r5);
		*(uint32*)PTR(1) = r5.address;
		r5_return(call, source);
		return;
	}
	status = get_area_info(source, &info);
	if (status != B_OK) {
		r5_return(call, status);
		return;
	}
	hint = *(uint32*)PTR(1);
	if (spec == R5_CLONE_ADDRESS) {
		if (below_4g(info.address, info.size)) {
			spec = R5_EXACT_ADDRESS;
			hint = r5_addr(info.address);
		} else
			spec = R5_ANY_ADDRESS;
	}

	r5_mem_lock();
	status = place(spec, hint, info.size, &address);
	if (status == B_OK) {
		where = r5_ptr(address);
		area = clone_area(name, &where, B_EXACT_ADDRESS,
			area_protection(ARG(3)), source);
	} else
		area = status;
	r5_mem_unlock();
	if (area >= 0)
		*(uint32*)PTR(1) = address;
	else {
		fprintf(stderr, "r5run: clone_area %s from %ld: %s\n", name,
			(long)source, strerror(area));
	}
	r5_return(call, area);
}


KOBJ_CALL(delete_area)
{
	area_id area = SARG(0);
	if (is_karea(area)) {
		lock_pool();
		sPool->slots[area - KAREA_FIRST_ID].team = -1;
		unlock_pool();
		r5_return(call, B_OK);
		return;
	}
	r5_return(call, delete_area(area));
}


KOBJ_CALL(resize_area)
{
	if (is_karea(SARG(0))) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, resize_area(SARG(0), ARG(1)));
}


KOBJ_CALL(set_area_protection)
{
	if (is_karea(SARG(0))) {
		r5_return(call, B_OK);
		return;
	}
	r5_return(call, set_area_protection(SARG(0), area_protection(ARG(1))));
}


KOBJ_CALL(find_area)
{
	char name[B_OS_NAME_LENGTH];
	const char* string = r5_string(ARG(0), name, sizeof(name));
	r5_return(call, string != NULL ? find_area(string) : B_BAD_VALUE);
}


KOBJ_CALL(area_for)
{
	r5_return(call, area_for(PTR(0)));
}


static void
to_r5_area_info(const area_info* info, r5_area_info* r5)
{
	memset(r5, 0, sizeof(*r5));
	r5->area = info->area;
	strlcpy(r5->name, info->name, sizeof(r5->name));
	r5->size = info->size;
	r5->lock = info->lock;
	r5->protection = info->protection & (B_READ_AREA | B_WRITE_AREA);
	r5->team = info->team;
	r5->ram_size = info->ram_size;
	r5->copy_count = info->copy_count;
	r5->in_count = info->in_count;
	r5->out_count = info->out_count;
	/* an area of a 64-bit program above 4 GB has no R5 address */
	if (below_4g(info->address, info->size))
		r5->address = r5_addr(info->address);
}


KOBJ_CALL(_get_area_info)
{
	area_info info;
	status_t status;
	if (ARG(2) < sizeof(r5_area_info)
		|| !r5_out(ARG(1), sizeof(r5_area_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	if (is_karea(SARG(0))) {
		karea_info(SARG(0), (r5_area_info*)PTR(1));
		r5_return(call, B_OK);
		return;
	}
	status = get_area_info(SARG(0), &info);
	if (status == B_OK)
		to_r5_area_info(&info, (r5_area_info*)PTR(1));
	r5_return(call, status);
}


/*!	Only areas below 4 GB: those above are r5run's own (or a 64-bit
	program's), nothing R5 code knows of. Renku's cookie is an ssize_t,
	R5's an int32: Renku's area cookie is the next area's base address, so
	once past 4 GB there is nothing more for R5 anyway. */
KOBJ_CALL(_get_next_area_info)
{
	area_info info;
	status_t status;
	ssize_t cookie;
	if (ARG(3) < sizeof(r5_area_info) || !r5_out(ARG(1), sizeof(int32))
		|| !r5_out(ARG(2), sizeof(r5_area_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	cookie = *(uint32*)PTR(1);
	if (cookie == -1) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_next_area_info(SARG(0), &cookie, &info);
	if (status == B_OK && !below_4g(info.address, info.size))
		status = B_BAD_VALUE;	/* the end of R5's areas */
	*(uint32*)PTR(1) = status == B_OK ? (uint32)cookie : 0xffffffff;
	if (status == B_OK)
		to_r5_area_info(&info, (r5_area_info*)PTR(2));
	r5_return(call, status);
}


/*!	Commits pages so a real-time thread's stack is in memory (app_server,
	libmedia). Renku faults pages in on demand; touching them does it now. */
KOBJ_CALL(_kmap_pages_)
{
	uint64 page = ARG(0) & ~(uint32)(B_PAGE_SIZE - 1);
	uint64 end = (uint64)ARG(0) + ARG(1);
	for (; page < end; page += B_PAGE_SIZE) {
		if (r5_check_range((uint32)page, 1, 0) != 0)
			break;
		(void)*(volatile uint8*)r5_ptr((uint32)page);
	}
	r5_return(call, B_OK);
}


/*!	Wires memory for libmedia's real-time threads: mlock() does it. */
KOBJ_CALL(_klock_memory_)
{
	r5_return(call, mlock(PTR(0), ARG(1)) == 0 ? B_OK : errno);
}


KOBJ_CALL(_kunlock_memory_)
{
	r5_return(call, munlock(PTR(0), ARG(1)) == 0 ? B_OK : errno);
}


/*!	Instruction cache flushes: x86 keeps its caches coherent. */
KOBJ_CALL(clear_caches)
{
	r5_return(call, B_OK);
}


KOBJ_CALL(_kmap_physical_memory_)
{
	r5_return(call, B_NOT_ALLOWED);
}


KOBJ_CALL(_kcopy_area_)
{
	r5_return(call, B_NOT_SUPPORTED);
}


KOBJ_CALL(_kfree_memory_)
{
	r5_return(call, B_NOT_SUPPORTED);
}
