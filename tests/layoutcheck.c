/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Prints the layout of every struct shared between 64-bit Renku programs
 * and 32-bit R5 code. Build it on both sides (gcc 2.95 on 32-bit Renku,
 * gcc 13 on x86_64) and compare: the output must be identical. The headers'
 * own checks already stop a build whose layout differs from the expected.
 *   gcc -o layoutcheck tests/layoutcheck.c && ./layoutcheck
 */
#include <stdio.h>

#include "../accelerant/r5host_shared.h"
#include "../media/r5audio_shared.h"

#define F(type, field) \
	printf("%s.%s %u %u\n", #type, #field, (unsigned)offsetof(type, field), \
		(unsigned)sizeof(((type*)0)->field))
#define S(type) printf("%s %u\n", #type, (unsigned)sizeof(type))

int
main(void)
{
	S(r5host_shared);
	F(r5host_shared, magic); F(r5host_shared, width); F(r5host_shared, height);
	F(r5host_shared, bytes_per_row); F(r5host_shared, offset);
	F(r5host_shared, size); F(r5host_shared, cursor_serial);
	F(r5host_shared, cursor_visible); F(r5host_shared, cursor_hot_x);
	F(r5host_shared, cursor_hot_y); F(r5host_shared, cursor_and);
	F(r5host_shared, cursor_xor); F(r5host_shared, space);
	F(r5host_shared, palette_serial); F(r5host_shared, palette);
	F(r5host_shared, virtual_width); F(r5host_shared, virtual_height);
	F(r5host_shared, display_x); F(r5host_shared, display_y);
	F(r5host_shared, seamless_width); F(r5host_shared, seamless_height);
	S(r5host_event);
	F(r5host_event, what); F(r5host_event, when); F(r5host_event, x);
	F(r5host_event, y); F(r5host_event, buttons); F(r5host_event, clicks);
	F(r5host_event, modifiers); F(r5host_event, key);
	F(r5host_event, raw_char); F(r5host_event, wheel_x);
	F(r5host_event, wheel_y); F(r5host_event, bytes);
	F(r5host_event, states); F(r5host_event, repeat);
	F(r5host_event, old_modifiers);
	S(r5host_drop);
	F(r5host_drop, x); F(r5host_drop, y); F(r5host_drop, count);
	F(r5host_drop, modifiers);
	S(r5host_drop_entry);
	F(r5host_drop_entry, device); F(r5host_drop_entry, directory);
	F(r5host_drop_entry, name);
	S(r5host_window);
	F(r5host_window, token); F(r5host_window, workspaces);
	F(r5host_window, look); F(r5host_window, frame_left);
	F(r5host_window, border_left); F(r5host_window, tab_left);
	F(r5host_window, kind); F(r5host_window, has_icon);
	F(r5host_window, title); F(r5host_window, signature);
	F(r5host_window, icon_mini); F(r5host_window, icon_large);
	S(r5host_window_request);
	F(r5host_window_request, id); F(r5host_window_request, left);
	F(r5host_window_request, result); F(r5host_window_request, done);
	S(r5host_windows);
	F(r5host_windows, magic); F(r5host_windows, serial);
	F(r5host_windows, active_token); F(r5host_windows, count);
	F(r5host_windows, windows); F(r5host_windows, request_head);
	F(r5host_windows, request_tail); F(r5host_windows, requests);
	F(r5host_windows, desktop_color); F(r5host_windows, host_team);
	F(r5host_windows, event_serial); F(r5host_windows, event_sem);
	S(r5audio_ring);
	F(r5audio_ring, magic); F(r5audio_ring, frames); F(r5audio_ring, rate);
	F(r5audio_ring, write_pos); F(r5audio_ring, read_pos);
	F(r5audio_ring, alive); F(r5audio_ring, reader_alive);
	F(r5audio_ring, data);
	return 0;
}
