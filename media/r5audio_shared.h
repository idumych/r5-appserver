/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The rings between the R5 world's sound device (shim/media.c, in R5's
 * media_addon_server) and r5audio, which plays and records through Renku's
 * media kit. Output ring: the shim writes, r5audio reads. Input ring: r5audio
 * writes what Renku's default input records, the shim reads. Positions count
 * frames and wrap at 2^32.
 */
#ifndef R5AUDIO_SHARED_H
#define R5AUDIO_SHARED_H

#include <OS.h>
#include <stddef.h>

#define R5AUDIO_AREA_NAME	"r5audio ring"
#define R5AUDIO_INPUT_AREA_NAME	"r5audio input ring"
#define R5AUDIO_MAGIC		0x72356175	/* 'r5au' */
#define R5AUDIO_RATE		44100
#define R5AUDIO_FRAMES		32768		/* power of two, about 0.74 s */

typedef struct r5audio_ring {
	uint32			magic;
	uint32			frames;			/* R5AUDIO_FRAMES */
	uint32			rate;			/* R5AUDIO_RATE */
	volatile int32	write_pos;		/* frames written */
	volatile int32	read_pos;		/* frames taken */
	volatile int32	alive;			/* r5audio's heartbeat, in seconds */
	volatile int32	reader_alive;	/* input ring: the shim's, in seconds */
	uint32			_reserved[9];
	int16			data[R5AUDIO_FRAMES * 2];	/* stereo, interleaved */
} r5audio_ring;

/* Shared between 64-bit programs and 32-bit R5 code: fixed-size fields only
   (see accelerant/r5host_shared.h). */
typedef char r5audio_check_size[sizeof(r5audio_ring)
	== 64 + R5AUDIO_FRAMES * 4 ? 1 : -1];
typedef char r5audio_check_data[offsetof(r5audio_ring, data) == 64 ? 1 : -1];

#endif	/* R5AUDIO_SHARED_H */
