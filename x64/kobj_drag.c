/*
 * SPDX-License-Identifier: MIT
 *
 * Drags out of the R5 world. When an R5 program starts a drag, its BView
 * sends the drag message (a flattened BMessage) to the app_server over its
 * link port. If that message has "refs", their Renku paths go into
 * r5host's "r5host drag refs" area, and r5host turns a drag that leaves
 * its window into a Renku drag of those files.
 */
#include "kobj.h"
#include "../accelerant/r5host_shared.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef R5HOST_DRAG_AREA
/* until accelerant/r5host_shared.h has them (host's layout) */
#define R5HOST_DRAG_AREA	"r5host drag refs"
#define R5HOST_DRAG_MAGIC	0x52354447
#define R5HOST_DRAG_MAX		16
#define R5HOST_DRAG_PATH	1024
typedef struct r5host_drag {
	uint32	magic;
	uint32	serial;
	int64	when;
	int32	count;
	uint32	_pad0;
	char	paths[R5HOST_DRAG_MAX][R5HOST_DRAG_PATH];
} r5host_drag;
#endif

extern status_t _kern_entry_ref_to_path(dev_t device, ino_t inode,
	const char* leaf, char* userPath, size_t pathLength);

#define R5_MESSAGE_PORT_CODE	0x706a7070	/* 'pjpp': a BMessage to a looper */
#define R5_REF_TYPE				0x52524546	/* 'RREF' */

static r5host_drag* sDrag;


/*	The shared area, cloned once; NULL while r5host has none. */
static r5host_drag*
drag_area(void)
{
	static bigtime_t sLastTry;
	void* address;
	area_id source, area;
	if (sDrag != NULL)
		return sDrag;
	if (system_time() - sLastTry < 1000000)
		return NULL;
	sLastTry = system_time();
	source = find_area(R5HOST_DRAG_AREA);
	if (source < 0)
		return NULL;
	area = clone_area("r5 drag refs", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (area < 0)
		return NULL;
	if (((r5host_drag*)address)->magic != R5HOST_DRAG_MAGIC) {
		delete_area(area);
		return NULL;
	}
	sDrag = (r5host_drag*)address;
	return sDrag;
}


/*!	The Renku path of an R5 entry_ref. Refs into R5's /boot name the
	top directory of Renku's /boot, which R5 sees as its own root. */
static int
ref_path(dev_t device, ino_t dir, const char* name, char* path, size_t size)
{
	char dirPath[B_PATH_NAME_LENGTH], r5[B_PATH_NAME_LENGTH];
	if (_kern_entry_ref_to_path(device, dir, NULL, dirPath,
			sizeof(dirPath)) != B_OK)
		return 0;
	if (strcmp(dirPath, "/boot") == 0) {
		const char* mapped;
		snprintf(r5, sizeof(r5), "/boot/%s", name);
		mapped = r5_path != NULL ? r5_path(r5, path, size) : r5;
		if (mapped == NULL)
			return 0;
		if (mapped != path)
			strlcpy(path, mapped, size);
		return 1;
	}
	return snprintf(path, size, "%s/%s", dirPath, name) < (int)size;
}


/*!	Reads the refs of R5's flattened message at data (size bytes) into the
	drag area. Returns how many it found. */
static int
take_refs(const uint8* data, size_t size)
{
	r5host_drag* drag;
	const uint8* end = data + size;
	const uint8* p;
	uint32 flattened;
	int count = 0;

	if (size < 17)
		return 0;
	memcpy(&flattened, data + 8, 4);
	if (flattened < 17 || flattened > size)
		return 0;
	end = data + flattened;
	p = data + 16;
	{
		uint8 flags = *p++;
		if (flags & 4)		/* a reply's message: not a drag */
			return 0;
		if (flags & 2)
			p += 4;			/* the target */
	}
	drag = NULL;
	while (p < end && (*p & 1) != 0) {
		uint8 flags = *p++;
		int mini = (flags & 2) != 0, fixed = (flags & 4) != 0;
		uint32 type, items = 1, dataSize, i;
		uint8 nameLength;
		const uint8* name;
		const uint8* item;
		if (p + 4 > end)
			return 0;
		memcpy(&type, p, 4);
		p += 4;
		if (!(flags & 8)) {
			if (mini)
				items = *p++;
			else {
				memcpy(&items, p, 4);
				p += 4;
			}
		}
		if (mini)
			dataSize = *p++;
		else {
			memcpy(&dataSize, p, 4);
			p += 4;
		}
		nameLength = *p++;
		name = p;
		p += nameLength;
		item = p;
		p += dataSize;
		if (p > end)
			return 0;
		if (type != R5_REF_TYPE || fixed || nameLength != 4
			|| memcmp(name, "refs", 4) != 0)
			continue;
		/* variable items: int32 size, data, padded to 8 with the size */
		for (i = 0; i < items && count < R5HOST_DRAG_MAX; i++) {
			int32 itemSize, device;
			int64 dir;
			char leaf[B_FILE_NAME_LENGTH];
			if (item + 4 > p)
				break;
			memcpy(&itemSize, item, 4);
			if (itemSize < 13 || item + 4 + itemSize > p)
				break;
			memcpy(&device, item + 4, 4);
			memcpy(&dir, item + 8, 8);
			strlcpy(leaf, (const char*)item + 16,
				MIN((size_t)itemSize - 12 + 1, sizeof(leaf)));
			if (drag == NULL && (drag = drag_area()) == NULL)
				return 0;
			if (ref_path(device, dir, leaf, drag->paths[count],
					R5HOST_DRAG_PATH))
				count++;
			item += (itemSize + 4 + 7) & ~7;
		}
	}
	if (drag != NULL && count > 0) {
		drag->count = count;
		drag->when = system_time();
		atomic_add((int32*)&drag->serial, 1);
	}
	return count;
}


/*!	write_port()'s look at what R5 sends: a flattened message with "refs"
	that does not go to a looper (BMessage ports get code 'pjpp') is a
	drag on its way to the app_server. */
void
kobj_drag_check(port_id port, int32 code, const void* buffer, size_t size)
{
	const uint8* data = (const uint8*)buffer;
	const uint8* at;
	if (code == R5_MESSAGE_PORT_CODE || buffer == NULL || size < 40)
		return;
	at = memmem(data, size, "1BOF", 4);
	if (at == NULL || memmem(at, data + size - at, "refs", 4) == NULL)
		return;
	if (getenv("R5RUN_DRAGDEBUG") != NULL)
		fprintf(stderr, "r5run: drag from port %d: %d refs\n", (int)port,
			take_refs(at, data + size - at));
	else
		take_refs(at, data + size - at);
}
