/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5audio: plays the R5 world's sound through Renku's media kit. Creates the
 * ring that the R5 world's sound device (shim/media.c) writes to and feeds
 * it to a BSoundPlayer. Started by run-r5.sh; quits on SIGTERM/kill.
 */
#include <Application.h>
#include <MediaDefs.h>
#include <SoundPlayer.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "r5audio_shared.h"

static const char* kSignature = "application/x-vnd.idumych-r5audio";

// Start playing once this much is queued, and never let more queue up:
// the shim paces by the system clock, Renku's card by its own.
static const int32 kPrime = 2048;
static const int32 kMaxQueued = 8192;

static r5audio_ring* sRing;
static bool sPrimed;


static void
PlayBuffer(void*, void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	bool isFloat = format.format == media_raw_audio_format::B_AUDIO_FLOAT;
	int32 frames = size / (2 * (isFloat ? sizeof(float) : sizeof(int16)));
	int32 read = sRing->read_pos;
	int32 queued = sRing->write_pos - read;
	int32 i;

	sRing->alive = system_time() / 1000000;
	memset(buffer, 0, size);
	if (queued > kMaxQueued) {
		read += queued - kPrime;
		queued = kPrime;
	}
	if (!sPrimed && queued >= kPrime)
		sPrimed = true;
	if (!sPrimed)
		return;
	for (i = 0; i < frames && i < queued; i++) {
		uint32 at = (uint32)(read + i) & (R5AUDIO_FRAMES - 1);
		int16 left = sRing->data[at * 2], right = sRing->data[at * 2 + 1];
		if (isFloat) {
			((float*)buffer)[i * 2] = left / 32768.0f;
			((float*)buffer)[i * 2 + 1] = right / 32768.0f;
		} else {
			((int16*)buffer)[i * 2] = left;
			((int16*)buffer)[i * 2 + 1] = right;
		}
	}
	if (i < frames)
		sPrimed = false;
	sRing->read_pos = read + i;
}


int
main()
{
	BApplication app(kSignature);

	void* address;
	size_t size = (sizeof(r5audio_ring) + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	area_id area = create_area(R5AUDIO_AREA_NAME, &address, B_ANY_ADDRESS,
		size, B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < 0) {
		fprintf(stderr, "r5audio: no ring: %s\n", strerror(area));
		return 1;
	}
	sRing = (r5audio_ring*)address;
	memset(sRing, 0, sizeof(r5audio_ring));
	sRing->frames = R5AUDIO_FRAMES;
	sRing->rate = R5AUDIO_RATE;
	sRing->alive = system_time() / 1000000;
	sRing->magic = R5AUDIO_MAGIC;

	media_raw_audio_format format = media_raw_audio_format::wildcard;
	format.frame_rate = R5AUDIO_RATE;
	format.channel_count = 2;
	format.format = media_raw_audio_format::B_AUDIO_SHORT;
	format.byte_order = B_MEDIA_LITTLE_ENDIAN;
	format.buffer_size = 512 * 2 * sizeof(int16);

	BSoundPlayer player(&format, "R5 world", PlayBuffer);
	if (player.InitCheck() != B_OK) {
		fprintf(stderr, "r5audio: no sound output: %s\n",
			strerror(player.InitCheck()));
		return 1;
	}
	player.SetHasData(true);
	player.Start();
	// Keep beating while nothing plays, so the shim keeps the ring.
	for (int32 i = 0; ; i++) {
		sRing->alive = system_time() / 1000000;
		if (getenv("R5AUDIO_TRACE") != NULL && i % 10 == 0)
			fprintf(stderr, "r5audio: written %ld, played %ld\n",
				(long)sRing->write_pos, (long)sRing->read_pos);
		snooze(500000);
	}
	return 0;
}
