/*
 * SPDX-License-Identifier: MIT
 *
 * Window events for seamless mode. R5's app_server doesn't send window
 * events (activated, moved, mouse, keys...) as BMessages over the
 * window's port: it puts them in a queue the window shares with it and
 * only writes a small "_EVP" message (events pending, port code 1) to the
 * window's port to wake it. In the app_server's r5run, write_port() counts
 * those: each one bumps event_serial in the "r5host windows" area and
 * releases its event_sem, so r5windows reads the window list when
 * something happens instead of polling (accelerant/r5host_shared.h).
 */
#include "kobj.h"
#include "../accelerant/r5host_shared.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define R5_EVENTS_PENDING_CODE	1
#define R5_EVENTS_PENDING		0x5f455650	/* '_EVP' */

static r5host_windows* sWindows;
static int sIsAppServer = -1;


static int
is_app_server(void)
{
	if (sIsAppServer < 0) {
		team_info info;
		sIsAppServer = get_team_info(B_CURRENT_TEAM, &info) == B_OK
			&& strstr(info.args, "servers/app_server") != NULL;
	}
	return sIsAppServer;
}


/*	The area r5windows creates, cloned once it is there. Checked again at
	most once a second: a restarted r5windows makes a new one. */
static r5host_windows*
windows_area(void)
{
	static bigtime_t sLastTry;
	static area_id sSource = -1, sClone = -1;
	void* address;
	area_id source, area;
	if (sWindows != NULL && system_time() - sLastTry < 1000000)
		return sWindows;
	if (sWindows == NULL && system_time() - sLastTry < 1000000)
		return NULL;
	sLastTry = system_time();
	source = find_area(R5HOST_WINDOWS_AREA);
	if (source == sSource && sWindows != NULL)
		return sWindows;
	if (sClone >= 0)
		delete_area(sClone);
	sWindows = NULL;
	sClone = sSource = -1;
	if (source < 0)
		return NULL;
	area = clone_area("r5 windows events", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (area < 0)
		return NULL;
	if (((r5host_windows*)address)->magic != R5HOST_WINDOWS_MAGIC
		|| ((r5host_windows*)address)->version != R5HOST_WINDOWS_VERSION) {
		delete_area(area);
		return NULL;
	}
	sSource = source;
	sClone = area;
	sWindows = (r5host_windows*)address;
	return sWindows;
}


void
kobj_windows_check(port_id port, int32 code, const void* buffer, size_t size)
{
	const uint8* data = (const uint8*)buffer;
	r5host_windows* windows;
	uint32 what;
	/* a flattened R5 message: "1BOF", checksum, size, what, ... */
	if (code != R5_EVENTS_PENDING_CODE || buffer == NULL || size < 16
		|| memcmp(data, "1BOF", 4) != 0)
		return;
	memcpy(&what, data + 12, 4);
	if (what != R5_EVENTS_PENDING || !is_app_server()
		|| (windows = windows_area()) == NULL)
		return;
	atomic_add((int32*)&windows->event_serial, 1);
	if (windows->event_sem > 0) {
		int32 count;
		if (get_sem_count(windows->event_sem, &count) == B_OK && count <= 0)
			release_sem_etc(windows->event_sem, 1, B_DO_NOT_RESCHEDULE);
	}
	(void)port;
}
