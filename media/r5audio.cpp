/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5audio: plays and records the R5 world's sound through Renku's media kit.
 * Creates the ring that the R5 world's sound device (shim/media.c) writes to
 * and feeds it to a BSoundPlayer. Creates a second ring for the device's
 * input and, while the shim reads it, fills it from Renku's default audio
 * input with a BMediaRecorder (converted to 44.1 kHz 16-bit stereo).
 * Started by run-r5.sh; quits on SIGTERM/kill.
 */
#include <Application.h>
#include <MediaDefs.h>
#include <MediaRecorder.h>
#include <MediaRoster.h>
#include <SoundPlayer.h>

#include <math.h>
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
static r5audio_ring* sInput;
static bool sPrimed;

// Input conversion state: where the next 44.1 kHz frame falls, in frames of
// the current input buffer (-1..0: between the last buffer's end and this
// buffer's start), and the last buffer's last frame.
static double sInputPhase;
static float sLast[2];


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


static float
InputSample(const void* data, uint32 kind, int32 channels, int32 frame,
	int32 channel)
{
	int32 at = frame * channels + (channel < channels ? channel : 0);
	switch (kind) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
			return ((const float*)data)[at];
		case media_raw_audio_format::B_AUDIO_INT:
			return ((const int32*)data)[at] / 2147483648.0f;
		case media_raw_audio_format::B_AUDIO_SHORT:
			return ((const int16*)data)[at] / 32768.0f;
		case media_raw_audio_format::B_AUDIO_CHAR:
			return ((const int8*)data)[at] / 128.0f;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			return (((const uint8*)data)[at] - 128) / 128.0f;
	}
	return 0;
}


static int16
ToShort(float value)
{
	if (value >= 1.0f)
		return 32767;
	if (value <= -1.0f)
		return -32768;
	return (int16)lrintf(value * 32767.0f);
}


// BMediaRecorder hook: converts what Renku's input recorded and appends it
// to the input ring; drops it when the shim is behind.
static void
RecordBuffer(void*, bigtime_t, void* data, size_t size,
	const media_format& format)
{
	const media_raw_audio_format& raw = format.u.raw_audio;
	int32 channels = raw.channel_count > 0 ? raw.channel_count : 1;
	int32 bytes = raw.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
	if (bytes == 0 || raw.frame_rate <= 0)
		return;
	int32 frames = size / (bytes * channels);
	double step = raw.frame_rate / R5AUDIO_RATE;
	int32 write = sInput->write_pos;
	int32 written = 0;

	while (sInputPhase < frames - 1) {
		int32 i = (int32)floor(sInputPhase);
		float f = sInputPhase - i;
		int16 out[2];
		for (int32 c = 0; c < 2; c++) {
			float a = i < 0 ? sLast[c]
				: InputSample(data, raw.format, channels, i, c);
			float b = InputSample(data, raw.format, channels, i + 1, c);
			out[c] = ToShort(a + (b - a) * f);
		}
		if ((uint32)(write + written - sInput->read_pos) < R5AUDIO_FRAMES) {
			uint32 at = (uint32)(write + written) & (R5AUDIO_FRAMES - 1);
			sInput->data[at * 2] = out[0];
			sInput->data[at * 2 + 1] = out[1];
			written++;
		}
		sInputPhase += step;
	}
	if (frames > 0) {
		sInputPhase -= frames;
		for (int32 c = 0; c < 2; c++)
			sLast[c] = InputSample(data, raw.format, channels, frames - 1, c);
	}
	atomic_add((int32*)&sInput->write_pos, written);
}


static r5audio_ring*
CreateRing(const char* name)
{
	void* address;
	size_t size = (sizeof(r5audio_ring) + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	area_id area = create_area(name, &address, B_ANY_ADDRESS, size,
		B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < 0) {
		fprintf(stderr, "r5audio: no %s: %s\n", name, strerror(area));
		return NULL;
	}
	r5audio_ring* ring = (r5audio_ring*)address;
	memset(ring, 0, sizeof(r5audio_ring));
	ring->frames = R5AUDIO_FRAMES;
	ring->rate = R5AUDIO_RATE;
	ring->alive = system_time() / 1000000;
	ring->magic = R5AUDIO_MAGIC;
	return ring;
}


// Records from Renku's default audio input while the shim reads the input
// ring (it beats reader_alive), and stops a few seconds after it stopped.
static void
UpdateRecorder(BMediaRecorder*& recorder)
{
	int32 now = system_time() / 1000000;
	bool wanted = sInput->reader_alive != 0 && now - sInput->reader_alive <= 3;
	if (wanted && recorder == NULL) {
		static bool sReported;
		recorder = new BMediaRecorder("R5 world input", B_MEDIA_RAW_AUDIO);
		// As Renku's SoundRecorder does it: the default input's free output,
		// in the format it offers.
		media_node input;
		media_output output;
		int32 count = 0;
		status_t status = recorder->InitCheck();
		if (status == B_OK)
			status = BMediaRoster::Roster()->GetAudioInput(&input);
		if (status == B_OK) {
			status = BMediaRoster::Roster()->GetFreeOutputsFor(input, &output,
				1, &count, B_MEDIA_RAW_AUDIO);
			if (status == B_OK && count < 1)
				status = B_MEDIA_NOT_CONNECTED;
		}
		if (status == B_OK)
			status = recorder->SetHooks(RecordBuffer);
		if (status == B_OK) {
			recorder->SetAcceptedFormat(output.format);
			status = recorder->Connect(input, &output, &output.format);
		}
		if (status == B_OK)
			status = recorder->Start();
		if (status != B_OK) {
			if (!sReported)
				fprintf(stderr, "r5audio: no sound input: %s\n",
					strerror(status));
			sReported = true;
			delete recorder;
			recorder = NULL;
			return;
		}
		sReported = false;
		sInputPhase = 0;
		sLast[0] = sLast[1] = 0;
		const media_raw_audio_format& raw = recorder->Format().u.raw_audio;
		fprintf(stderr, "r5audio: recording %g Hz, %ld channels, "
			"format 0x%lx\n", raw.frame_rate, (long)raw.channel_count,
			(long)raw.format);
	} else if (!wanted && recorder != NULL) {
		recorder->Stop();
		recorder->Disconnect();
		delete recorder;
		recorder = NULL;
		fprintf(stderr, "r5audio: recording stopped\n");
	}
}


int
main()
{
	BApplication app(kSignature);

	sRing = CreateRing(R5AUDIO_AREA_NAME);
	sInput = CreateRing(R5AUDIO_INPUT_AREA_NAME);
	if (sRing == NULL || sInput == NULL)
		return 1;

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
	// Keep beating while nothing plays, so the shim keeps the rings.
	BMediaRecorder* recorder = NULL;
	for (int32 i = 0; ; i++) {
		sRing->alive = system_time() / 1000000;
		sInput->alive = sRing->alive;
		UpdateRecorder(recorder);
		if (getenv("R5AUDIO_TRACE") != NULL && i % 10 == 0)
			fprintf(stderr, "r5audio: written %ld, played %ld; recorded %ld, "
				"taken %ld\n", (long)sRing->write_pos, (long)sRing->read_pos,
				(long)sInput->write_pos, (long)sInput->read_pos);
		snooze(500000);
	}
	return 0;
}
