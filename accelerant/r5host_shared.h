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

#endif	/* R5HOST_SHARED_H */
