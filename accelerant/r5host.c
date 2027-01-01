/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5host.accelerant: a display for the BeOS R5 app_server running on Renku.
 * The frame buffer is a shared area that r5host, a native Renku app, creates
 * and shows in a window. No hardware, no acceleration: the app_server draws
 * everything itself, including the cursor.
 */

#include <Accelerant.h>
#include <OS.h>

#include <stdio.h>
#include <string.h>

#include "r5host_shared.h"

/* R5's libroot has no strlcpy: on 64-bit Renku this add-on runs with R5's
   own libraries only (r5run), so it uses nothing R5 lacks. */
static void
copy_name(char* to, const char* from, size_t size)
{
	strncpy(to, from, size - 1);
	to[size - 1] = '\0';
}


static area_id sArea = -1;
static r5host_shared* sShared;
static engine_token sEngine = { 1, B_2D_ACCELERATION, NULL };

/* The modes R5's Screen preferences can pick; r5host resizes its window.
   The frame buffer has room for the largest. */
static const uint32 kModes[][2] = {
	{ 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 1024 }
};
#define SIZE_COUNT	(sizeof(kModes) / sizeof(kModes[0]))
/* Each size in each of these spaces (games use 8 bits); r5host converts. */
static const uint32 kSpaces[] = { B_RGB32, B_RGB16, B_RGB15, B_CMAP8 };
#define SPACE_COUNT	(sizeof(kSpaces) / sizeof(kSpaces[0]))
#define MODE_COUNT	(SIZE_COUNT * SPACE_COUNT)


static void
make_virtual_mode(display_mode* mode, uint32 width, uint32 height,
	uint32 space, uint32 virtualWidth, uint32 virtualHeight);


static void
make_mode(display_mode* mode, uint32 width, uint32 height, uint32 space)
{
	make_virtual_mode(mode, width, height, space, width, height);
}


static void
make_virtual_mode(display_mode* mode, uint32 width, uint32 height,
	uint32 space, uint32 virtualWidth, uint32 virtualHeight)
{
	memset(mode, 0, sizeof(*mode));
	mode->timing.pixel_clock = width * height * 60 / 1000;
	mode->timing.h_display = width;
	mode->timing.h_sync_start = width + 8;
	mode->timing.h_sync_end = width + 16;
	mode->timing.h_total = width + 24;
	mode->timing.v_display = height;
	mode->timing.v_sync_start = height + 1;
	mode->timing.v_sync_end = height + 2;
	mode->timing.v_total = height + 3;
	mode->space = space;
	mode->virtual_width = virtualWidth;
	mode->virtual_height = virtualHeight;
	mode->flags = B_PARALLEL_ACCESS | B_HARDWARE_CURSOR;
}


static status_t
attach(void)
{
	area_id source = find_area(R5HOST_AREA_NAME);
	void* address;
	area_info info;
	if (source < 0) {
		fprintf(stderr, "r5host.accelerant: start r5host first\n");
		return source;
	}
	/* libr5shim maps the frame buffer at R5HOST_FB_BASE in every R5 team;
	   use that mapping, so frame buffer pointers are the same everywhere. */
	if (get_area_info(area_for(R5HOST_FB_BASE), &info) == B_OK
		&& info.address == R5HOST_FB_BASE
		&& strcmp(info.name, R5HOST_FB_CLONE) == 0) {
		sArea = -1;
		sShared = (r5host_shared*)info.address;
		return sShared->magic == R5HOST_MAGIC ? B_OK : B_BAD_DATA;
	}
	sArea = clone_area("r5host framebuffer clone", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (sArea < 0)
		return sArea;
	sShared = (r5host_shared*)address;
	if (sShared->magic != R5HOST_MAGIC)
		return B_BAD_DATA;
	return B_OK;
}


static status_t
r5h_init_accelerant(int fd)
{
	return attach();
}


static ssize_t
r5h_accelerant_clone_info_size(void)
{
	return B_OS_NAME_LENGTH;
}


static void
r5h_get_accelerant_clone_info(void* data)
{
	copy_name((char*)data, R5HOST_AREA_NAME, B_OS_NAME_LENGTH);
}


static status_t
r5h_clone_accelerant(void* data)
{
	return attach();
}


static void
r5h_uninit_accelerant(void)
{
	if (sArea >= 0)
		delete_area(sArea);
	sArea = -1;
	sShared = NULL;
}


static status_t
r5h_get_accelerant_device_info(accelerant_device_info* info)
{
	memset(info, 0, sizeof(*info));
	info->version = B_ACCELERANT_VERSION;
	copy_name(info->name, "Renku window", sizeof(info->name));
	copy_name(info->chipset, "r5host", sizeof(info->chipset));
	copy_name(info->serial_no, "0", sizeof(info->serial_no));
	info->memory = sShared != NULL ? sShared->size : 0;
	info->dac_speed = 0;
	return B_OK;
}


/*!	The seamless mode's size (r5host sets it to Renku's screen size), if
	there is one and it is not one of kModes; returns false otherwise. */
static bool
seamless_size(uint32* width, uint32* height)
{
	unsigned i;
	if (sShared == NULL || sShared->seamless_width == 0
		|| sShared->seamless_height == 0)
		return false;
	for (i = 0; i < SIZE_COUNT; i++) {
		if (kModes[i][0] == sShared->seamless_width
			&& kModes[i][1] == sShared->seamless_height)
			return false;
	}
	*width = sShared->seamless_width;
	*height = sShared->seamless_height;
	return true;
}


/*!	Whether this display size is offered. */
static bool
known_size(uint32 width, uint32 height)
{
	unsigned i;
	uint32 w, h;
	for (i = 0; i < SIZE_COUNT; i++) {
		if (kModes[i][0] == width && kModes[i][1] == height)
			return true;
	}
	return seamless_size(&w, &h) && w == width && h == height;
}


static bool
known_space(uint32 space)
{
	unsigned i;
	for (i = 0; i < SPACE_COUNT; i++) {
		if (kSpaces[i] == space)
			return true;
	}
	return false;
}


/*!	kModes in each space, then the seamless size in each space. The
	app_server asks for the count and then the list: r5host sets the
	seamless size before R5 starts. The list has the size the last count
	saw, so a change in between can't overrun the caller's buffer. */
static uint32 sListWidth, sListHeight;

static uint32
r5h_accelerant_mode_count(void)
{
	if (!seamless_size(&sListWidth, &sListHeight))
		sListWidth = sListHeight = 0;
	return MODE_COUNT + (sListWidth != 0 ? SPACE_COUNT : 0);
}


static status_t
r5h_get_mode_list(display_mode* modes)
{
	unsigned i;
	for (i = 0; i < MODE_COUNT; i++) {
		make_mode(&modes[i], kModes[i % SIZE_COUNT][0],
			kModes[i % SIZE_COUNT][1], kSpaces[i / SIZE_COUNT]);
	}
	for (i = 0; sListWidth != 0 && i < SPACE_COUNT; i++)
		make_mode(&modes[MODE_COUNT + i], sListWidth, sListHeight, kSpaces[i]);
	return B_OK;
}


static uint32
bytes_per_pixel(uint32 space)
{
	return space == B_CMAP8 ? 1 : space == B_RGB32 ? 4 : 2;
}


/*!	Checks mode and gives it our timing. The display size is one of
	kModes or the seamless size; the virtual size may be larger, up to what
	the frame buffer holds (BWindowScreen games page-flip with
	move_display_area). */
static status_t
check_mode(display_mode* mode)
{
	uint32 width = mode->timing.h_display, height = mode->timing.v_display;
	uint32 virtualWidth = mode->virtual_width;
	uint32 virtualHeight = mode->virtual_height;
	if (width == 0 || height == 0) {
		width = virtualWidth;
		height = virtualHeight;
	}
	if (sShared == NULL || !known_size(width, height)
		|| !known_space(mode->space) || virtualWidth < width
		|| virtualHeight < height
		|| virtualWidth * bytes_per_pixel(mode->space)
			> sShared->bytes_per_row
		|| virtualHeight > sShared->size / sShared->bytes_per_row)
		return B_BAD_VALUE;
	make_virtual_mode(mode, width, height, mode->space, virtualWidth,
		virtualHeight);
	return B_OK;
}


static status_t
r5h_propose_display_mode(display_mode* target, const display_mode* low,
	const display_mode* high)
{
	fprintf(stderr, "r5host.accelerant: propose %ux%u (%ux%u) space %#lx\n",
		target->timing.h_display, target->timing.v_display,
		target->virtual_width, target->virtual_height,
		(unsigned long)target->space);
	return check_mode(target);
}


/*!	Switches mode: r5host sees the new size and resizes its window. */
static status_t
r5h_set_display_mode(display_mode* mode)
{
	if (sShared == NULL)
		return B_NO_INIT;
	fprintf(stderr, "r5host.accelerant: set %ux%u space %#lx\n",
		mode->virtual_width, mode->virtual_height, (unsigned long)mode->space);
	if (check_mode(mode) != B_OK)
		return B_BAD_VALUE;
	memset((uint8*)sShared + sShared->offset, 0, sShared->size);
	sShared->space = mode->space;
	sShared->display_x = sShared->display_y = 0;
	sShared->virtual_width = mode->virtual_width;
	sShared->virtual_height = mode->virtual_height;
	sShared->width = mode->timing.h_display;
	sShared->height = mode->timing.v_display;
	return B_OK;
}


static status_t
r5h_get_display_mode(display_mode* mode)
{
	if (sShared == NULL)
		return B_NO_INIT;
	make_virtual_mode(mode, sShared->width, sShared->height,
		sShared->space != 0 ? sShared->space : B_RGB32,
		max_c(sShared->virtual_width, sShared->width),
		max_c(sShared->virtual_height, sShared->height));
	mode->h_display_start = sShared->display_x;
	mode->v_display_start = sShared->display_y;
	return B_OK;
}


static status_t
r5h_get_frame_buffer_config(frame_buffer_config* config)
{
	if (sShared == NULL)
		return B_NO_INIT;
	config->frame_buffer = (uint8*)sShared + sShared->offset;
	config->frame_buffer_dma = NULL;
	config->bytes_per_row = sShared->bytes_per_row;
	return B_OK;
}


static status_t
r5h_get_pixel_clock_limits(display_mode* mode, uint32* low, uint32* high)
{
	if (sShared == NULL)
		return B_NO_INIT;
	*low = *high = mode->timing.pixel_clock;
	return B_OK;
}


/*!	Shows another part of the virtual screen; r5host reads from there. */
static status_t
r5h_move_display(uint16 x, uint16 y)
{
	if (sShared == NULL)
		return B_NO_INIT;
	if (x + sShared->width > max_c(sShared->virtual_width, sShared->width)
		|| y + sShared->height
			> max_c(sShared->virtual_height, sShared->height))
		return B_BAD_VALUE;
	sShared->display_x = x;
	sShared->display_y = y;
	return B_OK;
}


static void
r5h_set_indexed_colors(uint count, uint8 first, uint8* colors, uint32 flags)
{
	if (sShared == NULL || first + count > 256)
		return;
	memcpy(sShared->palette + first * 3, colors, count * 3);
	atomic_add((int32*)&sShared->palette_serial, 1);
}


/*!	The hardware cursor: R5's app_server allows BDirectWindow only with one
	(so its own cursor drawing can't clash with direct writes). r5host shows
	the shape as the Renku pointer over its window; the position is the real
	pointer's, so move_cursor has nothing to do. */
static status_t
r5h_set_cursor_shape(uint16 width, uint16 height, uint16 hotX, uint16 hotY,
	uint8* andMask, uint8* xorMask)
{
	uint16 row, rowBytes = (width + 7) / 8;
	if (sShared == NULL)
		return B_NO_INIT;
	if (width > 16 || height > 16)
		return B_BAD_VALUE;
	memset(sShared->cursor_and, 0xff, sizeof(sShared->cursor_and));
	memset(sShared->cursor_xor, 0, sizeof(sShared->cursor_xor));
	for (row = 0; row < height; row++) {
		memcpy(sShared->cursor_and + row * 2, andMask + row * rowBytes,
			rowBytes);
		memcpy(sShared->cursor_xor + row * 2, xorMask + row * rowBytes,
			rowBytes);
	}
	sShared->cursor_hot_x = hotX;
	sShared->cursor_hot_y = hotY;
	atomic_add((int32*)&sShared->cursor_serial, 1);
	return B_OK;
}


static void
r5h_move_cursor(uint16 x, uint16 y)
{
}


static void
r5h_show_cursor(bool visible)
{
	if (sShared == NULL)
		return;
	sShared->cursor_visible = visible;
	atomic_add((int32*)&sShared->cursor_serial, 1);
}


static uint32
r5h_dpms_capabilities(void)
{
	return B_DPMS_ON;
}


static uint32
r5h_dpms_mode(void)
{
	return B_DPMS_ON;
}


static status_t
r5h_set_dpms_mode(uint32 mode)
{
	return B_OK;
}


static uint32
r5h_accelerant_engine_count(void)
{
	return 1;
}


static status_t
r5h_acquire_engine(uint32 capabilities, uint32 maxWait, sync_token* st,
	engine_token** et)
{
	*et = &sEngine;
	if (st != NULL) {
		st->counter = 0;
		st->engine_id = sEngine.engine_id;
	}
	return B_OK;
}


static status_t
r5h_release_engine(engine_token* et, sync_token* st)
{
	if (st != NULL) {
		st->counter = 0;
		st->engine_id = et->engine_id;
	}
	return B_OK;
}


static void
r5h_wait_engine_idle(void)
{
}


static status_t
r5h_get_sync_token(engine_token* et, sync_token* st)
{
	st->counter = 0;
	st->engine_id = et->engine_id;
	return B_OK;
}


static status_t
r5h_sync_to_token(sync_token* st)
{
	return B_OK;
}


void*
get_accelerant_hook(uint32 feature, void* data)
{
	switch (feature) {
		case B_INIT_ACCELERANT:				return (void*)r5h_init_accelerant;
		case B_ACCELERANT_CLONE_INFO_SIZE:	return (void*)r5h_accelerant_clone_info_size;
		case B_GET_ACCELERANT_CLONE_INFO:	return (void*)r5h_get_accelerant_clone_info;
		case B_CLONE_ACCELERANT:			return (void*)r5h_clone_accelerant;
		case B_UNINIT_ACCELERANT:			return (void*)r5h_uninit_accelerant;
		case B_GET_ACCELERANT_DEVICE_INFO:	return (void*)r5h_get_accelerant_device_info;
		case B_ACCELERANT_MODE_COUNT:		return (void*)r5h_accelerant_mode_count;
		case B_GET_MODE_LIST:				return (void*)r5h_get_mode_list;
		case B_PROPOSE_DISPLAY_MODE:		return (void*)r5h_propose_display_mode;
		case B_SET_DISPLAY_MODE:			return (void*)r5h_set_display_mode;
		case B_GET_DISPLAY_MODE:			return (void*)r5h_get_display_mode;
		case B_GET_FRAME_BUFFER_CONFIG:		return (void*)r5h_get_frame_buffer_config;
		case B_GET_PIXEL_CLOCK_LIMITS:		return (void*)r5h_get_pixel_clock_limits;
		case B_MOVE_DISPLAY:				return (void*)r5h_move_display;
		case B_SET_INDEXED_COLORS:			return (void*)r5h_set_indexed_colors;
		case B_SET_CURSOR_SHAPE:			return (void*)r5h_set_cursor_shape;
		case B_MOVE_CURSOR:					return (void*)r5h_move_cursor;
		case B_SHOW_CURSOR:					return (void*)r5h_show_cursor;
		case B_DPMS_CAPABILITIES:			return (void*)r5h_dpms_capabilities;
		case B_DPMS_MODE:					return (void*)r5h_dpms_mode;
		case B_SET_DPMS_MODE:				return (void*)r5h_set_dpms_mode;
		case B_ACCELERANT_ENGINE_COUNT:		return (void*)r5h_accelerant_engine_count;
		case B_ACQUIRE_ENGINE:				return (void*)r5h_acquire_engine;
		case B_RELEASE_ENGINE:				return (void*)r5h_release_engine;
		case B_WAIT_ENGINE_IDLE:			return (void*)r5h_wait_engine_idle;
		case B_GET_SYNC_TOKEN:				return (void*)r5h_get_sync_token;
		case B_SYNC_TO_TOKEN:				return (void*)r5h_sync_to_token;
	}
	fprintf(stderr, "r5host.accelerant: no hook %#lx\n", (unsigned long)feature);
	return NULL;
}
