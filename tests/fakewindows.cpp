/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * A stand-in for r5windows, to test r5host's seamless mode without it:
 * creates the "r5host windows" area with the windows given as arguments
 * ("token:left,top,right,bottom:title", content frames in R5 screen
 * pixels, frontmost first) and carries out the requests on that list
 * (activate/restore move the window to the front, minimize and close
 * change it), logging each one.
 *   fakewindows 1:100,100,500,400:Terminal 2:300,250,700,600:StyledEdit
 */

#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../accelerant/r5host_shared.h"


static r5host_windows* sArea;


static int
find(int32 token)
{
	for (int i = 0; i < sArea->count; i++) {
		if (sArea->windows[i].token == token)
			return i;
	}
	return -1;
}


static void
to_front(int index)
{
	r5host_window window = sArea->windows[index];
	memmove(&sArea->windows[1], &sArea->windows[0],
		index * sizeof(r5host_window));
	sArea->windows[0] = window;
	sArea->active_token = window.token;
}


int
main(int argc, char** argv)
{
	void* address;
	size_t size = (sizeof(r5host_windows) + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	area_id area = create_area(R5HOST_WINDOWS_AREA, &address, B_ANY_ADDRESS,
		size, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < 0) {
		fprintf(stderr, "fakewindows: %s\n", strerror(area));
		return 1;
	}
	sArea = (r5host_windows*)address;
	memset(sArea, 0, sizeof(*sArea));
	sArea->version = R5HOST_WINDOWS_VERSION;
	sArea->helper_team = getpid();
	sArea->workspace_count = 1;
	sArea->active_token = -1;
	for (int i = 1; i < argc && sArea->count < R5HOST_WINDOWS_MAX; i++) {
		r5host_window& window = sArea->windows[sArea->count];
		int token, l, t, r, b, n = 0;
		if (sscanf(argv[i], "%d:%d,%d,%d,%d:%n", &token, &l, &t, &r, &b,
				&n) < 5 || n == 0)
			continue;
		window.token = token;
		window.team = 1000 + token;
		window.workspaces = 1;
		window.frame_left = l;
		window.frame_top = t;
		window.frame_right = r;
		window.frame_bottom = b;
		strncpy(window.title, argv[i] + n, R5HOST_TITLE_MAX - 1);
		if (sArea->count == 0)
			sArea->active_token = token;
		sArea->count++;
	}
	sArea->serial = 2;
	sArea->magic = R5HOST_WINDOWS_MAGIC;

	uint32 enabled = 0;
	while (true) {
		snooze(30000);
		sArea->heartbeat++;
		if (sArea->enabled != enabled) {
			enabled = sArea->enabled;
			printf("enabled %u, desktop colour %06x\n", (unsigned)enabled,
				(unsigned)sArea->desktop_color);
		}
		while (sArea->request_tail != sArea->request_head) {
			r5host_window_request& request
				= sArea->requests[sArea->request_tail % R5HOST_REQUESTS_MAX];
			int index = find(request.token);
			printf("request %u: what %u token %d (%d %d %d %d)\n",
				(unsigned)request.id, (unsigned)request.what,
				(int)request.token, (int)request.left, (int)request.top,
				(int)request.right, (int)request.bottom);
			atomic_add((int32*)&sArea->serial, 1);
			switch (request.what) {
				case R5HOST_REQUEST_ACTIVATE:
				case R5HOST_REQUEST_RESTORE:
					if (index >= 0) {
						sArea->windows[index].minimized = 0;
						to_front(index);
					}
					break;
				case R5HOST_REQUEST_MINIMIZE:
					if (index >= 0)
						sArea->windows[index].minimized = 1;
					break;
				case R5HOST_REQUEST_CLOSE:
					if (index >= 0) {
						memmove(&sArea->windows[index],
							&sArea->windows[index + 1],
							(sArea->count - index - 1)
								* sizeof(r5host_window));
						sArea->count--;
					}
					break;
			}
			atomic_add((int32*)&sArea->serial, 1);
			request.result = B_OK;
			request.done = request.id;
			sArea->request_tail++;
		}
		fflush(stdout);
	}
	return 0;
}
