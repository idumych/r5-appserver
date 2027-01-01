/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The shared area between r5host (the Renku window) and r5host.accelerant.
 */
#ifndef R5HOST_SHARED_H
#define R5HOST_SHARED_H

#include <SupportDefs.h>
#include <stddef.h>

/* These structs are shared between 64-bit Renku programs (r5host, gcc 13
   x86_64) and 32-bit R5 code (the accelerant and input add-on, gcc 2.95
   -m32): fixed-size types only, no pointers or longs, and explicit padding
   so that every 64-bit field sits at a multiple of 8 on both sides (i386
   aligns int64 to 4, x86_64 to 8). R5HOST_CHECK fails the build of either
   side if a layout changes; tests/layoutcheck.c prints them all. */
#define R5HOST_CHECK(name, condition) \
	typedef char r5host_check_##name[(condition) ? 1 : -1]

#define R5HOST_AREA_NAME	"r5host framebuffer"
#define R5HOST_MAGIC		0x52354853	/* 'R5HS' */

typedef struct r5host_shared {
	uint32	magic;
	uint32	width;
	uint32	height;
	uint32	bytes_per_row;
	uint32	offset;			/* of the frame buffer, from the area start */
	uint32	size;			/* of the frame buffer */
	/* The hardware cursor, set by the accelerant, shown by r5host as the
	   Renku pointer over its window. A 16x16 cursor, 2 bytes a row. */
	uint32	cursor_serial;	/* incremented on each change */
	uint32	cursor_visible;
	uint16	cursor_hot_x, cursor_hot_y;
	uint8	cursor_and[32];
	uint8	cursor_xor[32];
	/* The mode's colour space (B_RGB32, B_RGB16, B_RGB15, B_CMAP8); r5host
	   converts to RGB32. The palette is for B_CMAP8: r, g, b per index. */
	uint32	space;
	uint32	palette_serial;	/* incremented on each change */
	uint8	palette[256 * 3];
	/* The virtual screen (0: same as width/height) and the part shown,
	   set by move_display_area. */
	uint32	virtual_width, virtual_height;
	uint32	display_x, display_y;
	/* Seamless mode. r5host sets seamless_width/height to Renku's screen
	   size before R5 starts (0: none; the frame buffer must hold it); the
	   accelerant then offers that size too, in every colour space. The
	   switch to it is r5side's helper (BScreen::SetMode). */
	uint32	seamless_width, seamless_height;
	uint32	_reserved[6];	/* for accel (dirty tracking), zero */
} r5host_shared;

R5HOST_CHECK(shared_size, sizeof(r5host_shared) == 924);
R5HOST_CHECK(shared_seamless, offsetof(r5host_shared, seamless_width) == 892);
R5HOST_CHECK(shared_cursor, offsetof(r5host_shared, cursor_hot_x) == 32);
R5HOST_CHECK(shared_palette, offsetof(r5host_shared, palette) == 108);
R5HOST_CHECK(shared_display, offsetof(r5host_shared, display_y) == 888);

/* Every R5 team maps the frame buffer area here (libr5shim), as R5 had it
   in kernel space at one address for all teams: BDirectWindow clients get
   the app_server's frame buffer pointer and write through it. */
#define R5HOST_FB_BASE		((void*)0x6c000000)
#define R5HOST_FB_CLONE		"r5host framebuffer (r5)"

/* Input: r5host writes these to the port R5HOST_INPUT_PORT; the
   r5host_input add-on in R5's input_server turns them into BMessages. */
#define R5HOST_INPUT_PORT	"r5host input"
#define R5HOST_EVENT_CODE	'r5ev'

typedef struct r5host_event {
	uint32	what;			/* B_MOUSE_MOVED, B_KEY_DOWN, ... */
	uint32	_pad0;
	int64	when;
	float	x, y;			/* 0..1 across the R5 screen */
	int32	buttons;
	int32	clicks;
	int32	modifiers;
	int32	key;
	int32	raw_char;
	int32	wheel_x, wheel_y;
	char	bytes[8];
	uint8	states[16];
	int32	repeat;			/* be:key_repeat */
	int32	old_modifiers;	/* be:old_modifiers */
	uint32	_pad1;
} r5host_event;

R5HOST_CHECK(event_size, sizeof(r5host_event) == 88);
R5HOST_CHECK(event_when, offsetof(r5host_event, when) == 8);
R5HOST_CHECK(event_x, offsetof(r5host_event, x) == 16);
R5HOST_CHECK(event_bytes, offsetof(r5host_event, bytes) == 52);
R5HOST_CHECK(event_old, offsetof(r5host_event, old_modifiers) == 80);

/* Clipboard text (text/plain), both ways: r5host bridges Renku's clipboard,
   the r5host_input add-on R5's. Ports are created by r5host. */
#define R5HOST_CLIP_TO_R5_PORT		"r5host clipboard to r5"
#define R5HOST_CLIP_TO_RENKU_PORT	"r5host clipboard to renku"
#define R5HOST_CLIP_CODE			'r5cb'
#define R5HOST_CLIP_MAX				65536

/* Files dropped on r5host's window: one message on R5HOST_DROP_PORT, an
   r5host_drop and then count r5host_drop_entry records. The entries are
   Renku entry_refs; R5 programs open them through the shim. */
#define R5HOST_DROP_PORT		"r5host drop"
#define R5HOST_DROP_CODE		'r5dr'
#define R5HOST_DROP_MAX			32

typedef struct r5host_drop {
	float	x, y;			/* 0..1 across the R5 screen */
	int32	count;
	int32	modifiers;
} r5host_drop;

R5HOST_CHECK(drop_size, sizeof(r5host_drop) == 16);

typedef struct r5host_drop_entry {
	int32	device;
	uint32	_pad0;
	int64	directory;
	char	name[256];
} r5host_drop_entry;

R5HOST_CHECK(drop_entry_size, sizeof(r5host_drop_entry) == 272);
R5HOST_CHECK(drop_entry_directory, offsetof(r5host_drop_entry, directory) == 8);

/* Drag out of R5: r5run (kobj) records the refs of the drag an R5 program
   starts (BView::DragMessage to the app_server) as Renku paths in this
   area, which r5host creates; when the Renku pointer leaves r5host's window
   with a button held, r5host starts a Renku drag of those files. serial is
   bumped after the rest is written; count 0 means no drag. */
#define R5HOST_DRAG_AREA		"r5host drag refs"
#define R5HOST_DRAG_MAGIC		0x52354447	/* 'R5DG' */
#define R5HOST_DRAG_MAX			16
#define R5HOST_DRAG_PATH		1024

typedef struct r5host_drag {
	uint32	magic;
	uint32	serial;
	int64	when;			/* system_time() of the write */
	int32	count;
	uint32	_pad0;
	char	paths[R5HOST_DRAG_MAX][R5HOST_DRAG_PATH];	/* Renku paths */
} r5host_drag;

R5HOST_CHECK(drag_when, offsetof(r5host_drag, when) == 8);
R5HOST_CHECK(drag_size, sizeof(r5host_drag) == 24 + R5HOST_DRAG_MAX * R5HOST_DRAG_PATH);

/* Seamless mode: the R5 window list and requests on it. The R5 helper
   r5windows (tools/r5windows.cpp, an R5 program started by run-r5.sh)
   creates this area, fills the list from R5's app_server and carries out
   the requests; r5host finds and clones it by name. r5windows always runs:
   it polls slowly until r5host sets enabled, then every ~30 ms.

   The list is a seqlock: r5windows makes serial odd, writes, then makes it
   even again. A reader copies what it needs and retries if serial was odd
   or changed meanwhile. serial changes only when something in the list
   does; heartbeat is bumped on every poll, so r5host can tell the helper
   is alive.

   Requests: r5host fills requests[request_head % R5HOST_REQUESTS_MAX]
   (id nonzero and unique, what, token, ...), then increments request_head.
   r5windows takes them in order, writes result, then done = id, then
   increments request_tail. A slot is reused after R5HOST_REQUESTS_MAX more
   requests; r5host must not have more than that outstanding.

   Coordinates are R5 screen pixels, rectangles inclusive (as BRect).
   All fields are 4 bytes or arrays of bytes: the layout is the same under
   gcc 2.95 -m32 and gcc 13 x86_64. */
#define R5HOST_WINDOWS_AREA		"r5host windows"
#define R5HOST_WINDOWS_MAGIC	0x5235574c	/* 'R5WL' */
#define R5HOST_WINDOWS_VERSION	1
#define R5HOST_WINDOWS_MAX		64
#define R5HOST_REQUESTS_MAX		16
#define R5HOST_TITLE_MAX		128
#define R5HOST_SIGNATURE_MAX	256

/* r5host_window.kind */
enum {
	R5HOST_WINDOW_NORMAL = 0,
	R5HOST_WINDOW_DESKTOP,			/* Tracker's desktop window */
	R5HOST_WINDOW_DESKBAR			/* Deskbar's window (hidden in R5 while enabled) */
};

typedef struct r5host_window {
	int32	token;			/* the app_server's token (window_info server_token) */
	int32	team;
	uint32	workspaces;		/* bit n: on workspace n (0xffffffff: all) */
	int32	layer;			/* window_info layer, as R5 gives it */
	uint32	feel;			/* window_feel */
	uint32	flags;			/* window flags (B_NOT_MOVABLE, ...) */
	uint32	look;			/* window_look (B_TITLED_WINDOW_LOOK ...), 0 if unknown */
	uint32	minimized;		/* 1: minimized (window_info is_mini) */
	uint32	hidden;			/* 1: Hide()n (show_hide_level > 0, not minimized) */
	int32	show_hide_level;
	/* The content area (BWindow::Frame()). R5's window_info frame is the
	   whole footprint, tab height included; r5windows takes the border and
	   tab off. */
	int32	frame_left, frame_top, frame_right, frame_bottom;
	/* What R5 draws outside it: the border widths on each side (top is the
	   border under the tab) and the tab, in screen coordinates (inclusive;
	   tab_right < tab_left if the look has no tab). The window's whole
	   footprint is the union of the grown frame and the tab. */
	int32	border_left, border_top, border_right, border_bottom;
	int32	tab_left, tab_top, tab_right, tab_bottom;
	uint32	kind;			/* R5HOST_WINDOW_NORMAL, _DESKTOP, _DESKBAR */
	uint32	has_icon;		/* 1: the icons below are set */
	char	title[R5HOST_TITLE_MAX];			/* UTF-8, NUL-terminated */
	char	signature[R5HOST_SIGNATURE_MAX];	/* the app's MIME signature */
	/* The app's Tracker icons, B_CMAP8 in R5's system palette
	   (B_TRANSPARENT_8_BIT = 0xff). */
	uint8	icon_mini[16 * 16];
	uint8	icon_large[32 * 32];
} r5host_window;

R5HOST_CHECK(window_frame, offsetof(r5host_window, frame_left) == 40);
R5HOST_CHECK(window_tab, offsetof(r5host_window, tab_left) == 72);
R5HOST_CHECK(window_title, offsetof(r5host_window, title) == 96);
R5HOST_CHECK(window_size, sizeof(r5host_window) == 96 + 128 + 256 + 256 + 1024);

/* r5host_window_request.what */
enum {
	R5HOST_REQUEST_ACTIVATE = 1,	/* bring token to front, restore if minimized */
	R5HOST_REQUEST_MINIMIZE,		/* minimize token */
	R5HOST_REQUEST_RESTORE,			/* unminimize token (and activate it) */
	R5HOST_REQUEST_CLOSE,			/* B_QUIT_REQUESTED to the window, as its close box */
	R5HOST_REQUEST_QUIT_APP,		/* B_QUIT_REQUESTED to team's application */
	R5HOST_REQUEST_MOVE_RESIZE,		/* set token's content frame to left..bottom */
	R5HOST_REQUEST_WORKSPACE,		/* switch R5 to workspace left */
	R5HOST_REQUEST_SET_MODE,		/* BScreen::SetMode to left x top (width x height,
									   32 bits); the mode before is remembered */
	R5HOST_REQUEST_RESTORE_MODE		/* back to the mode remembered by SET_MODE */
};

typedef struct r5host_window_request {
	uint32	id;				/* set by r5host, nonzero */
	uint32	what;
	int32	token;
	int32	team;			/* R5HOST_REQUEST_QUIT_APP */
	int32	left, top, right, bottom;
	int32	result;			/* status_t, set by r5windows */
	uint32	done;			/* = id once result is set */
} r5host_window_request;

R5HOST_CHECK(request_size, sizeof(r5host_window_request) == 40);

typedef struct r5host_windows {
	uint32	magic;			/* set by r5windows once the rest is valid */
	uint32	version;		/* R5HOST_WINDOWS_VERSION */
	uint32	enabled;		/* set by r5host: 1 in seamless mode (poll fast,
							   hide R5's Deskbar; 0 shows it again) */
	uint32	helper_team;	/* set by r5windows */
	uint32	heartbeat;		/* bumped by r5windows on every poll */
	uint32	serial;			/* seqlock, see above */
	int32	screen_width, screen_height;
	int32	workspace;		/* R5's current workspace */
	int32	workspace_count;
	int32	active_token;	/* the active R5 window, -1 if none */
	int32	count;			/* windows[0] is frontmost */
	r5host_window windows[R5HOST_WINDOWS_MAX];
	uint32	request_head;	/* written by r5host */
	uint32	request_tail;	/* written by r5windows */
	r5host_window_request requests[R5HOST_REQUESTS_MAX];
	/* Set by r5host, used while enabled: R5's desktop colour (0x00RRGGBB;
	   0 leaves it alone). r5windows sets it in R5 and hides Tracker's
	   desktop icons, and puts both back when enabled goes to 0. */
	uint32	desktop_color;
	/* Set by r5host along with enabled: its team. If that team is gone,
	   r5windows acts as if enabled were 0 (shows Deskbar again). */
	uint32	host_team;
	/* Wake-ups for r5windows. On 64-bit the app_server's r5run
	   (x64/kobj_windows.c) bumps event_serial and releases event_sem
	   (created by r5windows; 0 or less: none) whenever the app_server tells an
	   R5 window it has events (activation, moves, mouse, keys...), so
	   r5windows reads the list when something happens instead of
	   polling. r5host should release event_sem too after queueing a
	   request, so it is carried out at once. */
	uint32	event_serial;
	int32	event_sem;
	uint32	_reserved[4];
} r5host_windows;

R5HOST_CHECK(windows_list, offsetof(r5host_windows, windows) == 48);
R5HOST_CHECK(windows_head, offsetof(r5host_windows, request_head)
	== 48 + R5HOST_WINDOWS_MAX * sizeof(r5host_window));
R5HOST_CHECK(windows_desktop_color, offsetof(r5host_windows, desktop_color)
	== 56 + R5HOST_WINDOWS_MAX * sizeof(r5host_window)
		+ R5HOST_REQUESTS_MAX * sizeof(r5host_window_request));
R5HOST_CHECK(windows_host_team, offsetof(r5host_windows, host_team)
	== offsetof(r5host_windows, desktop_color) + 4);
R5HOST_CHECK(windows_events, offsetof(r5host_windows, event_serial)
	== offsetof(r5host_windows, desktop_color) + 8);
R5HOST_CHECK(windows_size, sizeof(r5host_windows)
	== offsetof(r5host_windows, desktop_color) + 32);

#endif	/* R5HOST_SHARED_H */
