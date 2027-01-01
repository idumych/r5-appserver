/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * A Renku program that reads the "r5host windows" area the way r5host
 * does (seqlock copy) and prints it, or puts requests in its ring.
 *   r5windump                     print the list once
 *   r5windump watch [seconds]     print it on every change
 *   r5windump enable 0|1 [color [team]]  set enabled (desktop_color, hex;
 *                                 host_team)
 *   r5windump activate|minimize|restore|close TOKEN
 *   r5windump quit TEAM
 *   r5windump frame TOKEN LEFT TOP RIGHT BOTTOM
 *   r5windump workspace N
 *   r5windump mode WIDTH HEIGHT | restoremode
 * Build: gcc -o r5windump tests/r5windump.c
 */

#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../accelerant/r5host_shared.h"

#define barrier()	__asm__ __volatile__("" ::: "memory")

static r5host_windows* sArea;
static r5host_windows sCopy;


static int
copy_list(void)
{
	int tries;
	for (tries = 0; tries < 1000; tries++) {
		uint32 serial = sArea->serial;
		barrier();
		if ((serial & 1) == 0) {
			memcpy(&sCopy, sArea, sizeof(sCopy));
			barrier();
			if (sArea->serial == serial)
				return 0;
		}
		snooze(1000);
	}
	return -1;
}


static void
print_list(void)
{
	const char* kinds[] = { "", " DESKTOP", " DESKBAR" };
	int i;
	printf("serial %u heartbeat %u events %u enabled %u screen %dx%d"
		" workspace %d/%d active %d count %d\n", sCopy.serial, sCopy.heartbeat,
		sCopy.event_serial, sCopy.enabled,
		sCopy.screen_width, sCopy.screen_height, sCopy.workspace,
		sCopy.workspace_count, sCopy.active_token, sCopy.count);
	for (i = 0; i < sCopy.count && i < R5HOST_WINDOWS_MAX; i++) {
		r5host_window* w = &sCopy.windows[i];
		printf("%2d token %d team %d ws %#x layer %d feel %u look %u flags %#x"
			"%s%s%s\n   frame (%d,%d)-(%d,%d) border %d/%d/%d/%d"
			" tab (%d,%d)-(%d,%d) \"%s\" %s%s\n", i, w->token, w->team,
			w->workspaces, w->layer, w->feel, w->look, w->flags,
			w->minimized ? " MINI" : "", w->hidden ? " HIDDEN" : "",
			w->kind < 3 ? kinds[w->kind] : " ?", w->frame_left, w->frame_top,
			w->frame_right, w->frame_bottom, w->border_left, w->border_top,
			w->border_right, w->border_bottom, w->tab_left, w->tab_top,
			w->tab_right, w->tab_bottom, w->title, w->signature,
			w->has_icon ? " icon" : "");
	}
	fflush(stdout);
}


static int
request(uint32 what, int32 token, int32 team, int32 l, int32 t, int32 r,
	int32 b)
{
	static uint32 sId;
	uint32 head = sArea->request_head;
	r5host_window_request* slot = &sArea->requests[head % R5HOST_REQUESTS_MAX];
	uint32 id = (uint32)system_time() | 1;
	int i;
	id += sId++;
	slot->done = 0;
	slot->what = what;
	slot->token = token;
	slot->team = team;
	slot->left = l; slot->top = t; slot->right = r; slot->bottom = b;
	slot->result = 0;
	barrier();
	slot->id = id;
	barrier();
	sArea->request_head = head + 1;
	for (i = 0; i < 500; i++) {
		if (slot->done == id) {
			printf("request %u: %s\n", what, strerror(slot->result));
			return slot->result == B_OK ? 0 : 1;
		}
		snooze(10000);
	}
	printf("request %u: no answer\n", what);
	return 1;
}


int
main(int argc, char** argv)
{
	area_id source = find_area(R5HOST_WINDOWS_AREA);
	area_id area;
	const char* command = argc > 1 ? argv[1] : "print";
	int32 a = argc > 2 ? strtol(argv[2], NULL, 0) : 0;
	if (source < 0) {
		fprintf(stderr, "r5windump: no area \"%s\"\n", R5HOST_WINDOWS_AREA);
		return 1;
	}
	area = clone_area("r5windump", (void**)&sArea, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (area < 0) {
		fprintf(stderr, "r5windump: clone: %s\n", strerror(area));
		return 1;
	}
	if (sArea->magic != R5HOST_WINDOWS_MAGIC
		|| sArea->version != R5HOST_WINDOWS_VERSION) {
		fprintf(stderr, "r5windump: bad magic %#x / version %u\n",
			sArea->magic, sArea->version);
		return 1;
	}
#define ARG(n) (argc > (n) ? (int32)strtol(argv[n], NULL, 0) : 0)
	if (strcmp(command, "print") == 0) {
		if (copy_list() != 0)
			return 1;
		print_list();
	} else if (strcmp(command, "watch") == 0) {
		bigtime_t end = system_time() + (argc > 2 ? a : 30) * 1000000LL;
		uint32 last = 1;

		while (system_time() < end) {
			if (sArea->serial != last && copy_list() == 0) {
				last = sCopy.serial;
				printf("--- %.2f s\n", system_time() / 1e6);
				print_list();
			}
			snooze(20000);
		}
	} else if (strcmp(command, "enable") == 0) {
		if (argc > 3)
			sArea->desktop_color = strtoul(argv[3], NULL, 16);
		/* "enable 1 color team": host_team, to test r5host going away */
		if (argc > 4)
			sArea->host_team = strtoul(argv[4], NULL, 0);
		sArea->enabled = a;
	} else if (strcmp(command, "activate") == 0)
		return request(R5HOST_REQUEST_ACTIVATE, a, 0, 0, 0, 0, 0);
	else if (strcmp(command, "minimize") == 0)
		return request(R5HOST_REQUEST_MINIMIZE, a, 0, 0, 0, 0, 0);
	else if (strcmp(command, "restore") == 0)
		return request(R5HOST_REQUEST_RESTORE, a, 0, 0, 0, 0, 0);
	else if (strcmp(command, "close") == 0)
		return request(R5HOST_REQUEST_CLOSE, a, 0, 0, 0, 0, 0);
	else if (strcmp(command, "quit") == 0)
		return request(R5HOST_REQUEST_QUIT_APP, 0, a, 0, 0, 0, 0);
	else if (strcmp(command, "frame") == 0)
		return request(R5HOST_REQUEST_MOVE_RESIZE, a, 0, ARG(3), ARG(4),
			ARG(5), ARG(6));
	else if (strcmp(command, "workspace") == 0)
		return request(R5HOST_REQUEST_WORKSPACE, 0, 0, a, 0, 0, 0);
	else if (strcmp(command, "mode") == 0)
		return request(R5HOST_REQUEST_SET_MODE, 0, 0, a, ARG(3), 0, 0);
	else if (strcmp(command, "restoremode") == 0)
		return request(R5HOST_REQUEST_RESTORE_MODE, 0, 0, 0, 0, 0, 0);
	else {
		fprintf(stderr, "r5windump: unknown command %s\n", command);
		return 1;
	}
	return 0;
}
