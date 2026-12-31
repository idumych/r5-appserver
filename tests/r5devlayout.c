/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Prints the layout of R5's multi_audio and partition_info structures as
 * 32-bit R5 code has them (build with gcc 2.95 on 32-bit Renku), to check
 * the R5DEV_CHECK values in x64/r5dev.c. The declarations are
 * shim/media.c's.
 *   gcc -o r5devlayout tests/r5devlayout.c && ./r5devlayout
 */
#include <OS.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
	int32		channel_id;
	uint32		kind;
	uint32		designations;
	uint32		connectors;
	uint32		_reserved[4];
} channel_info;

typedef struct {
	size_t		info_size;
	uint32		interface_version;
	uint32		interface_minimum;
	char		friendly_name[32];
	char		vendor_info[32];
	int32		output_channel_count;
	int32		input_channel_count;
	int32		output_bus_channel_count;
	int32		input_bus_channel_count;
	int32		aux_bus_channel_count;
	int32		request_channel_count;
	channel_info* channels;
	uint32		output_rates;
	uint32		input_rates;
	float		min_cvsr_rate;
	float		max_cvsr_rate;
	uint32		output_formats;
	uint32		input_formats;
	uint32		lock_sources;
	uint32		timecode_sources;
	uint32		interface_flags;
	bigtime_t	start_latency;
	uint32		_reserved[11];
	char		control_panel[64];
} description;

typedef struct {
	size_t		info_size;
	uchar*		enable_bits;
	uint32		lock_source;
	int32		lock_data;
	uint32		timecode_source;
	uint32*		connectors;
} channel_enable;

typedef struct {
	uint32		rate;
	float		cvsr;
	uint32		format;
	uint32		_reserved[3];
} one_format;

typedef struct {
	size_t		info_size;
	bigtime_t	output_latency;
	bigtime_t	input_latency;
	int32		timecode_kind;
	uint32		_reserved[7];
	one_format	input;
	one_format	output;
} format_info;

typedef struct {
	char*		base;
	size_t		stride;
	uint32		_reserved[2];
} buffer_desc;

typedef struct {
	size_t		info_size;
	uint32		flags;
	int32		request_playback_buffers;
	int32		request_playback_channels;
	uint32		request_playback_buffer_size;
	int32		return_playback_buffers;
	int32		return_playback_channels;
	uint32		return_playback_buffer_size;
	buffer_desc** playback_buffers;
	void*		_reserved_1;
	int32		request_record_buffers;
	int32		request_record_channels;
	uint32		request_record_buffer_size;
	int32		return_record_buffers;
	int32		return_record_channels;
	uint32		return_record_buffer_size;
	buffer_desc** record_buffers;
	void*		_reserved_2;
} buffer_list;

typedef struct {
	size_t		info_size;
	uint32		flags;
	bigtime_t	played_real_time;
	bigtime_t	played_frames_count;
	int32		_reserved_0;
	int32		playback_buffer_cycle;
	bigtime_t	recorded_real_time;
	bigtime_t	recorded_frames_count;
	int32		_reserved_1;
	int32		record_buffer_cycle;
} buffer_info;

typedef struct {
	off_t	offset;
	off_t	size;
	int32	logical_block_size;
	int32	session;
	int32	partition;
	char	device[256];
} r5_partition_info;

#define S(t) printf("%s %u\n", #t, (unsigned)sizeof(t))
#define O(t, f) printf("%s.%s %u\n", #t, #f, (unsigned)offsetof(t, f))

int
main(void)
{
	S(channel_info); S(description); O(description, channels);
	O(description, start_latency); S(channel_enable); S(format_info);
	O(format_info, output); S(buffer_desc); S(buffer_list);
	O(buffer_list, record_buffers); S(buffer_info);
	O(buffer_info, recorded_real_time); S(r5_partition_info);
	return 0;
}
