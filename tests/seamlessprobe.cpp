/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * seamlessprobe: checks seamless mode from the Renku side (tests/seamless64.sh).
 * It reads r5host's frame buffer area, r5windows' window list ("r5host
 * windows"), r5host's own windows (by scripting) and the real screen.
 *
 * usage: seamlessprobe list              print everything
 *        seamlessprobe size              R5's screen == Renku's screen
 *        seamlessprobe windows [FRAME]   one r5host window per visible R5
 *                                        window, at its footprint
 *        seamlessprobe pixels [PERCENT [FRAME]]  each such window on screen
 *                                        shows the frame buffer (default 97%)
 *          FRAME: r5 (default; R5 draws tab and border, the r5host window
 *          covers the footprint) or renku (a Renku window with R5's look
 *          around R5's content frame, for titled, document, modal,
 *          floating, bordered and borderless R5 windows of feel < 1024;
 *          others as r5)
 *        seamlessprobe drag X1 Y1 X2 Y2  drags with the left button in R5
 *                                        (R5 screen pixels), through
 *                                        r5host's input port, as a user
 *        seamlessprobe single W H        windowed: R5 is W x H, only the
 *                                        "BeOS R5" window is shown, every R5
 *                                        window is at least partly on R5's
 *                                        screen
 * Exit status 0 when the check passes.
 */

#include <Application.h>
#include <Bitmap.h>
#include <InterfaceDefs.h>
#include <Messenger.h>
#include <Screen.h>
#include <String.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../accelerant/r5host_shared.h"

static const char* kHostSignature = "application/x-vnd.idumych-r5host";
static const char* kHostTitle = "BeOS R5";	// r5host's own window

static r5host_shared* sShared;
static r5host_windows sList;	// a consistent copy


struct HostWindow {
	BRect	frame;
	bool	hidden;
	BString	title;
};


static void*
clone(const char* name)
{
	area_id source = find_area(name);
	void* address;
	if (source < 0 || clone_area("seamlessprobe", &address, B_ANY_ADDRESS,
			B_READ_AREA, source) < 0)
		return NULL;
	return address;
}


static bool
attach()
{
	sShared = (r5host_shared*)clone(R5HOST_AREA_NAME);
	if (sShared == NULL || sShared->magic != R5HOST_MAGIC) {
		printf("  no r5host frame buffer\n");
		return false;
	}
	const r5host_windows* list = (const r5host_windows*)clone(
		R5HOST_WINDOWS_AREA);
	if (list == NULL || list->magic != R5HOST_WINDOWS_MAGIC) {
		printf("  no \"%s\" area\n", R5HOST_WINDOWS_AREA);
		return false;
	}
	// The seqlock (r5host_shared.h): retry while odd or changed.
	for (int i = 0; i < 1000; i++) {
		uint32 serial = list->serial;
		if ((serial & 1) == 0) {
			__sync_synchronize();
			memcpy(&sList, list, sizeof(sList));
			__sync_synchronize();
			if (list->serial == serial)
				return true;
		}
		snooze(1000);
	}
	printf("  window list never settled\n");
	return false;
}


//!	R5 windows that seamless mode shows: normal, visible, on this workspace.
static bool
shown(const r5host_window& w)
{
	return w.kind == R5HOST_WINDOW_NORMAL && !w.minimized && !w.hidden
		&& (w.workspaces & (1u << sList.workspace)) != 0;
}


//!	The window's footprint: the frame grown by the borders, and the tab.
static BRect
footprint(const r5host_window& w)
{
	BRect r(w.frame_left - w.border_left, w.frame_top - w.border_top,
		w.frame_right + w.border_right, w.frame_bottom + w.border_bottom);
	if (w.tab_right >= w.tab_left)
		r = r | BRect(w.tab_left, w.tab_top, w.tab_right, w.tab_bottom);
	return r;
}


static status_t
get_property(BMessenger& target, const char* property, int32 index,
	BMessage* reply)
{
	BMessage message(B_GET_PROPERTY);
	message.AddSpecifier(property);
	message.AddSpecifier("Window", index);
	return target.SendMessage(&message, reply, 1000000, 1000000);
}


//!	r5host's windows, by scripting. Returns how many, or -1.
static int32
host_windows(HostWindow* windows, int32 max)
{
	BMessenger host(kHostSignature);
	if (!host.IsValid()) {
		printf("  r5host not running\n");
		return -1;
	}
	BMessage count(B_COUNT_PROPERTIES), reply;
	count.AddSpecifier("Window");
	int32 n = 0;
	if (host.SendMessage(&count, &reply, 1000000, 1000000) != B_OK
		|| reply.FindInt32("result", &n) != B_OK)
		return -1;
	int32 found = 0;
	for (int32 i = 0; i < n && found < max; i++) {
		BMessage frame, hidden, title;
		HostWindow& w = windows[found];
		if (get_property(host, "Frame", i, &frame) != B_OK
			|| frame.FindRect("result", &w.frame) != B_OK)
			continue;
		bool isHidden = true;
		if (get_property(host, "Hidden", i, &hidden) == B_OK)
			hidden.FindBool("result", &isHidden);
		w.hidden = isHidden;
		const char* t = "";
		if (get_property(host, "Title", i, &title) == B_OK)
			title.FindString("result", &t);
		w.title = t;
		found++;
	}
	return found;
}


static void
print_rect(const char* what, BRect r)
{
	printf("%s %d,%d-%d,%d", what, (int)r.left, (int)r.top, (int)r.right,
		(int)r.bottom);
}


static bool sRenkuFrames;

/*!	Where r5host's window for w is: R5's content frame when a Renku frame
	goes around it, the footprint otherwise (host/seamless.cpp). */
static BRect
expected(const r5host_window& w)
{
	// R5's looks: titled 1, modal 3, floating 7, document 11,
	// no border 19, bordered 20
	bool renkuLook = w.look == 1 || w.look == 3 || w.look == 7
		|| w.look == 11 || w.look == 19 || w.look == 20;
	if (sRenkuFrames && renkuLook && w.feel < 1024)
		return BRect(w.frame_left, w.frame_top, w.frame_right, w.frame_bottom);
	return footprint(w);
}


static int
list()
{
	BRect screen = BScreen().Frame();
	printf("R5 screen %ux%u space %#x, Renku screen %dx%d\n", sShared->width,
		sShared->height, (unsigned)sShared->space,
		screen.IntegerWidth() + 1, screen.IntegerHeight() + 1);
	printf("r5windows: enabled %u, workspace %d, active %d, %d windows\n",
		sList.enabled, sList.workspace, sList.active_token, sList.count);
	for (int32 i = 0; i < sList.count && i < R5HOST_WINDOWS_MAX; i++) {
		const r5host_window& w = sList.windows[i];
		printf("  R5 %d kind %u%s%s ", w.token, w.kind,
			w.minimized ? " minimized" : "", w.hidden ? " hidden" : "");
		print_rect("footprint", footprint(w));
		printf(" look %u feel %u \"%s\"\n", w.look, w.feel, w.title);
	}
	HostWindow windows[128];
	int32 count = host_windows(windows, 128);
	printf("r5host: %d windows\n", count);
	for (int32 i = 0; i < count; i++) {
		printf("  %s ", windows[i].hidden ? "hidden" : "shown ");
		print_rect("frame", windows[i].frame);
		printf(" \"%s\"\n", windows[i].title.String());
	}
	return 0;
}


static int
check_size()
{
	BRect screen = BScreen().Frame();
	printf("  R5 %ux%u, Renku %dx%d\n", sShared->width, sShared->height,
		screen.IntegerWidth() + 1, screen.IntegerHeight() + 1);
	return sShared->width == (uint32)screen.IntegerWidth() + 1
		&& sShared->height == (uint32)screen.IntegerHeight() + 1 ? 0 : 1;
}


static int
check_windows()
{
	HostWindow windows[128];
	int32 count = host_windows(windows, 128);
	if (count < 0)
		return 1;
	int bad = 0, r5shown = 0, hostShown = 0;
	for (int32 i = 0; i < count; i++) {
		if (windows[i].hidden)
			continue;
		if (windows[i].title == kHostTitle) {
			printf("  r5host's \"%s\" window is shown\n", kHostTitle);
			bad++;
			continue;
		}
		hostShown++;
	}
	for (int32 i = 0; i < sList.count && i < R5HOST_WINDOWS_MAX; i++) {
		const r5host_window& w = sList.windows[i];
		if (!shown(w))
			continue;
		r5shown++;
		BRect want = expected(w);
		bool found = false;
		for (int32 j = 0; j < count && !found; j++)
			found = !windows[j].hidden && windows[j].frame == want;
		if (!found) {
			printf("  no r5host window for \"%s\" ", w.title);
			print_rect("at", want);
			printf("\n");
			bad++;
		}
	}
	printf("  %d R5 windows shown, %d r5host windows shown\n", r5shown,
		hostShown);
	return bad == 0 && r5shown == hostShown && r5shown > 0 ? 0 : 1;
}


/*!	The share of rect's pixels where the screen shows what the frame buffer
	has (RGB32 only). Pixels in any of the count rects in above (the R5
	windows in front, with Renku's frame around them) are left out.
	Returns 100 if nothing is left. */
static float
match(BBitmap* screen, BRect rect, const BRect* above, int32 count)
{
	rect = rect & screen->Bounds()
		& BRect(0, 0, sShared->width - 1, sShared->height - 1);
	if (!rect.IsValid())
		return 0;
	const uint8* fb = (const uint8*)sShared + sShared->offset;
	int32 same = 0, total = 0;
	for (int32 y = (int32)rect.top; y <= (int32)rect.bottom; y++) {
		const uint32* a = (const uint32*)(fb + y * sShared->bytes_per_row);
		const uint32* b = (const uint32*)((const uint8*)screen->Bits()
			+ y * screen->BytesPerRow());
		for (int32 x = (int32)rect.left; x <= (int32)rect.right; x++) {
			bool covered = false;
			for (int32 i = 0; i < count && !covered; i++)
				covered = above[i].Contains(BPoint(x, y));
			if (covered)
				continue;
			same += ((a[x] ^ b[x]) & 0xffffff) == 0;
			total++;
		}
	}
	return total > 0 ? 100.0f * same / total : 100;
}


//!	For a failed check: what the screen showed.
static void
save_ppm(BBitmap* bitmap, const char* path)
{
	FILE* file = fopen(path, "wb");
	if (file == NULL)
		return;
	int32 width = bitmap->Bounds().IntegerWidth() + 1;
	int32 height = bitmap->Bounds().IntegerHeight() + 1;
	fprintf(file, "P6\n%d %d\n255\n", (int)width, (int)height);
	for (int32 y = 0; y < height; y++) {
		const uint8* row = (const uint8*)bitmap->Bits()
			+ y * bitmap->BytesPerRow();
		for (int32 x = 0; x < width; x++) {
			uint8 rgb[3] = { row[x * 4 + 2], row[x * 4 + 1], row[x * 4] };
			fwrite(rgb, 1, 3, file);
		}
	}
	fclose(file);
	printf("  screen saved to %s\n", path);
}


static int
check_pixels(float minimum)
{
	if (sShared->space != B_RGB32) {
		printf("  R5 is not in B_RGB32\n");
		return 1;
	}
	BBitmap* screen = NULL;
	if (BScreen().GetBitmap(&screen, false) != B_OK || screen == NULL
		|| screen->ColorSpace() != B_RGB32) {
		printf("  can't read the screen\n");
		return 1;
	}
	int bad = 0, n = 0;
	BRect above[R5HOST_WINDOWS_MAX];
	for (int32 i = 0; i < sList.count && i < R5HOST_WINDOWS_MAX; i++) {
		const r5host_window& w = sList.windows[i];
		if (!shown(w))
			continue;
		float percent = match(screen, expected(w), above, n);
		printf("  \"%s\": %.1f%% of the pixels match\n", w.title, percent);
		bad += percent < minimum;
		// Windows behind this one are compared only where it isn't; with
		// Renku frames, Renku's tab and border go around it (generously).
		BRect r = expected(w);
		if (sRenkuFrames)
			r.Set(r.left - 10, r.top - 40, r.right + 10, r.bottom + 10);
		above[n++] = r;
	}
	if (bad > 0) {
		char path[64];
		snprintf(path, sizeof(path), "/tmp/r5/seamless-screen-%lld.ppm",
			(long long)(system_time() / 1000));
		save_ppm(screen, path);
	}
	delete screen;
	return bad == 0 && n > 0 ? 0 : 1;
}


static int
check_single(uint32 width, uint32 height)
{
	int bad = 0;
	if (sShared->width != width || sShared->height != height) {
		printf("  R5 is %ux%u, not %ux%u\n", sShared->width, sShared->height,
			width, height);
		bad++;
	}
	HostWindow windows[128];
	int32 count = host_windows(windows, 128), shownCount = 0;
	for (int32 i = 0; i < count; i++) {
		if (windows[i].hidden)
			continue;
		shownCount++;
		// R5's screen, under r5host's menu bar.
		if (windows[i].title != kHostTitle
			|| windows[i].frame.IntegerWidth() + 1 != (int32)width
			|| windows[i].frame.IntegerHeight() + 1 < (int32)height) {
			print_rect("  r5host window", windows[i].frame);
			printf(" \"%s\" shown\n", windows[i].title.String());
			bad++;
		}
	}
	if (shownCount != 1) {
		printf("  %d r5host windows shown, not 1\n", shownCount);
		bad++;
	}
	BRect r5screen(0, 0, width - 1, height - 1);
	for (int32 i = 0; i < sList.count && i < R5HOST_WINDOWS_MAX; i++) {
		const r5host_window& w = sList.windows[i];
		if (!shown(w))
			continue;
		// Its top left 20x10 pixels (the tab's start) are on R5's screen.
		BRect r = footprint(w);
		BRect grip(r.left, r.top, r.left + 19, r.top + 9);
		if ((grip & r5screen) != grip) {
			print_rect("  off R5's screen:", r);
			printf(" \"%s\"\n", w.title);
			bad++;
		}
	}
	return bad == 0 ? 0 : 1;
}


static void
send_mouse(port_id port, uint32 what, float x, float y, int32 buttons)
{
	r5host_event event;
	memset(&event, 0, sizeof(event));
	event.what = what;
	event.when = system_time();
	event.x = x / sShared->width;
	event.y = y / sShared->height;
	event.buttons = buttons;
	event.clicks = 1;
	write_port(port, R5HOST_EVENT_CODE, &event, sizeof(event));
	snooze(20000);
}


static int
drag(float x1, float y1, float x2, float y2)
{
	port_id port = find_port(R5HOST_INPUT_PORT);
	if (port < 0) {
		printf("  no \"%s\" port\n", R5HOST_INPUT_PORT);
		return 1;
	}
	send_mouse(port, B_MOUSE_MOVED, x1, y1, 0);
	send_mouse(port, B_MOUSE_DOWN, x1, y1, 1 /* B_PRIMARY_MOUSE_BUTTON */);
	for (int i = 1; i <= 20; i++) {
		send_mouse(port, B_MOUSE_MOVED, x1 + (x2 - x1) * i / 20,
			y1 + (y2 - y1) * i / 20, 1 /* B_PRIMARY_MOUSE_BUTTON */);
	}
	send_mouse(port, B_MOUSE_UP, x2, y2, 0);
	return 0;
}


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.idumych-seamlessprobe");
	if (argc < 2 || !attach())
		return 2;
	if (strcmp(argv[1], "list") == 0)
		return list();
	if (strcmp(argv[1], "size") == 0)
		return check_size();
	if (strcmp(argv[1], "windows") == 0) {
		sRenkuFrames = argc > 2 && strcmp(argv[2], "renku") == 0;
		return check_windows();
	}
	if (strcmp(argv[1], "pixels") == 0) {
		sRenkuFrames = argc > 3 && strcmp(argv[3], "renku") == 0;
		return check_pixels(argc > 2 ? atof(argv[2]) : 97);
	}
	if (strcmp(argv[1], "drag") == 0 && argc > 5)
		return drag(atof(argv[2]), atof(argv[3]), atof(argv[4]), atof(argv[5]));
	if (strcmp(argv[1], "single") == 0 && argc > 3)
		return check_single(atoi(argv[2]), atoi(argv[3]));
	fprintf(stderr, "seamlessprobe: unknown check %s\n", argv[1]);
	return 2;
}
