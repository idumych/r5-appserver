/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The R5 world's sound card: a multi_audio device that R5's own
 * multi_audio.media_addon finds at /dev/audio/multi/r5host/1 (a plain file
 * in R5_ROOT, made by r5setup; r5shim.c maps R5's /dev/audio there, so R5's
 * drivers never see Renku's devices). Its ioctls are answered here, in the
 * media_addon_server: 44.1 kHz 16-bit stereo playback and recording. Each
 * buffer exchange hands the buffer R5 just filled to r5audio through a
 * shared ring (media/r5audio_shared.h), fills the record buffer from
 * r5audio's input ring (what Renku's default input records), and waits one
 * buffer's time, so R5's node runs on real time. Without r5audio the sound
 * is dropped and the input is silent.
 *
 * Ioctl codes and structures follow the multi_audio driver API that Be
 * published for driver writers (version 0x4502); the codes R5 uses were
 * checked in multi_audio.media_addon (B_AUDIO_DRIVER_BASE 8000 + 20 + n).
 */

#include <OS.h>
#include <image.h>

#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "r5shim.h"
#include "../media/r5audio_shared.h"

enum {
	MULTI_GET_DESCRIPTION = 8020,
	MULTI_GET_EVENT_INFO,
	MULTI_SET_EVENT_INFO,
	MULTI_GET_EVENT,
	MULTI_GET_ENABLED_CHANNELS,
	MULTI_SET_ENABLED_CHANNELS,
	MULTI_GET_GLOBAL_FORMAT,
	MULTI_SET_GLOBAL_FORMAT,
	MULTI_GET_CHANNEL_FORMATS,
	MULTI_SET_CHANNEL_FORMATS,
	MULTI_GET_MIX,
	MULTI_SET_MIX,
	MULTI_LIST_MIX_CHANNELS,
	MULTI_LIST_MIX_CONTROLS,
	MULTI_LIST_MIX_CONNECTIONS,
	MULTI_GET_BUFFERS,
	MULTI_SET_BUFFERS,
	MULTI_SET_START_TIME,
	MULTI_BUFFER_EXCHANGE,
	MULTI_BUFFER_FORCE_STOP,
	MULTI_LAST = 8050
};

#define SR_44100				0x80
#define FMT_16BIT				0x10
#define LOCK_INTERNAL			0x1
#define INTERFACE_PLAYBACK		0x1
#define INTERFACE_RECORD		0x2
#define INPUT_CHANNEL			0x2
#define BUFFER_RECORD			0x2
#define CHANNEL_LEFT			0x1
#define CHANNEL_RIGHT			0x2
#define CHANNEL_STEREO_BUS		0x2000000
#define OUTPUT_CHANNEL			0x1
#define BUFFER_PLAYBACK			0x1

#define CHANNELS				2
#define MAX_BUFFERS				8
#define MAX_FRAMES				8192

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


/* The shim exports stat() with R5's structure, so ask the kernel. */
extern status_t _kern_read_stat(int fd, const char* path, bool traverseLink,
	struct stat* stat, size_t statSize);

static dev_t sDevice = -1;
static ino_t sNode = -1;

static int16* sBuffers[MAX_BUFFERS];
static int16* sRecord[MAX_BUFFERS];
static int16* sCopies[MAX_BUFFERS];
static int32 sBufferCount;
static int32 sFrames;
static int32 sNext;
static bigtime_t sNextTime;
static bigtime_t sFramesPlayed;

typedef struct shared_ring {
	const char*		name;
	r5audio_ring*	ring;
	area_id			area;
	bigtime_t		next_lookup;
} shared_ring;

static shared_ring sOutput = { R5AUDIO_AREA_NAME, NULL, -1, 0 };
static shared_ring sInput = { R5AUDIO_INPUT_AREA_NAME, NULL, -1, 0 };


static int
is_our_device(int fd)
{
	struct stat st;
	char path[B_PATH_NAME_LENGTH];
	if (sNode == (ino_t)-1) {
		const char* root = getenv("R5_ROOT");
		snprintf(path, sizeof(path), "%s/dev/audio/multi/r5host/1",
			root != NULL ? root : "/boot/r5");
		if (_kern_read_stat(-1, path, true, &st, sizeof(st)) != B_OK)
			return 0;
		sDevice = st.st_dev;
		sNode = st.st_ino;
	}
	return _kern_read_stat(fd, NULL, false, &st, sizeof(st)) == B_OK
		&& st.st_dev == sDevice && st.st_ino == sNode;
}


static void
drop(shared_ring* s)
{
	delete_area(s->area);
	s->ring = NULL;
	s->area = -1;
}


/*!	Finds one of r5audio's rings; drops it when r5audio stopped beating. */
static r5audio_ring*
ring(shared_ring* s)
{
	bigtime_t now = system_time();
	if (s->ring != NULL && now / 1000000 - s->ring->alive > 3)
		drop(s);
	if (s->ring == NULL && now >= s->next_lookup) {
		area_id source = find_area(s->name);
		void* address;
		s->next_lookup = now + 1000000;
		if (source >= 0) {
			s->area = clone_area("r5audio ring (R5)", &address,
				B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, source);
			if (s->area >= 0) {
				s->ring = (r5audio_ring*)address;
				if (s->ring->magic != R5AUDIO_MAGIC
					|| s->ring->frames != R5AUDIO_FRAMES
					|| now / 1000000 - s->ring->alive > 3)
					drop(s);
				else {
					fprintf(stderr, "r5shim: sound %s r5audio\n",
						s == &sOutput ? "goes to" : "comes from");
				}
			}
		}
	}
	return s->ring;
}


static void
push(const int16* samples, int32 frames)
{
	r5audio_ring* r = ring(&sOutput);
	int32 write, i;
	if (r == NULL)
		return;
	write = r->write_pos;
	if ((uint32)(write - r->read_pos) + frames > R5AUDIO_FRAMES)
		return;		/* r5audio is behind: drop this buffer */
	for (i = 0; i < frames; i++) {
		uint32 at = (uint32)(write + i) & (R5AUDIO_FRAMES - 1);
		r->data[at * 2] = samples[i * 2];
		r->data[at * 2 + 1] = samples[i * 2 + 1];
	}
	atomic_add((int32*)&r->write_pos, frames);
}


/*!	Fills one record buffer from r5audio's input ring, or with silence.
	r5audio writes in its recorder's chunks (several of R5's buffers), so a
	little is kept queued: after running dry, reading waits until
	kInputPrime frames are there, and a backlog beyond kInputMax is
	skipped, which keeps the delay short. */
static void
pull(int16* samples, int32 frames)
{
	static const int32 kInputPrime = 2048, kInputMax = 8192;
	static int sPrimed;
	r5audio_ring* r = ring(&sInput);
	int32 read, queued, i;
	if (r == NULL) {
		memset(samples, 0, frames * CHANNELS * sizeof(int16));
		return;
	}
	r->reader_alive = system_time() / 1000000;
	read = r->read_pos;
	queued = r->write_pos - read;
	if (queued > kInputMax) {
		read = r->write_pos - kInputPrime;
		queued = kInputPrime;
	}
	if (queued >= kInputPrime)
		sPrimed = 1;
	if (!sPrimed || queued < frames) {
		sPrimed = 0;
		memset(samples, 0, frames * CHANNELS * sizeof(int16));
		r->read_pos = read;
		return;
	}
	for (i = 0; i < frames; i++) {
		uint32 at = (uint32)(read + i) & (R5AUDIO_FRAMES - 1);
		samples[i * 2] = r->data[at * 2];
		samples[i * 2 + 1] = r->data[at * 2 + 1];
	}
	r->read_pos = read + frames;
}


static void
free_buffers(void)
{
	int32 i;
	for (i = 0; i < sBufferCount; i++) {
		free(sBuffers[i]);
		free(sCopies[i]);
		free(sRecord[i]);
		sBuffers[i] = sCopies[i] = sRecord[i] = NULL;
	}
	sBufferCount = 0;
}


static status_t
get_buffers(buffer_list* list)
{
	int32 b, c, count = list->request_playback_buffers;
	int32 frames = list->request_playback_buffer_size;

	if (count < 2)
		count = 2;
	if (count > MAX_BUFFERS)
		count = MAX_BUFFERS;
	if (frames < 64 || frames > MAX_FRAMES)
		frames = 512;

	free_buffers();
	for (b = 0; b < count; b++) {
		sBuffers[b] = (int16*)calloc(frames, CHANNELS * sizeof(int16));
		sCopies[b] = (int16*)calloc(frames, CHANNELS * sizeof(int16));
		sRecord[b] = (int16*)calloc(frames, CHANNELS * sizeof(int16));
		if (sBuffers[b] == NULL || sCopies[b] == NULL || sRecord[b] == NULL)
			return B_NO_MEMORY;
		sBufferCount = b + 1;
		for (c = 0; c < CHANNELS && list->playback_buffers != NULL
				&& b < list->request_playback_buffers
				&& list->playback_buffers[b] != NULL
				&& c < list->request_playback_channels; c++) {
			list->playback_buffers[b][c].base = (char*)(sBuffers[b] + c);
			list->playback_buffers[b][c].stride = CHANNELS * sizeof(int16);
		}
		for (c = 0; c < CHANNELS && list->record_buffers != NULL
				&& b < list->request_record_buffers
				&& list->record_buffers[b] != NULL
				&& c < list->request_record_channels; c++) {
			list->record_buffers[b][c].base = (char*)(sRecord[b] + c);
			list->record_buffers[b][c].stride = CHANNELS * sizeof(int16);
		}
	}
	sFrames = frames;
	sNext = 0;
	sNextTime = 0;
	sFramesPlayed = 0;

	fprintf(stderr, "r5shim: sound device: %ld buffers of %ld frames "
		"(asked %ld of %lu)\n", (long)count, (long)frames,
		(long)list->request_playback_buffers,
		(unsigned long)list->request_playback_buffer_size);
	list->flags = BUFFER_PLAYBACK | BUFFER_RECORD;
	list->return_playback_buffers = count;
	list->return_playback_channels = CHANNELS;
	list->return_playback_buffer_size = frames;
	list->return_record_buffers = count;
	list->return_record_channels = CHANNELS;
	list->return_record_buffer_size = frames;
	return B_OK;
}


/*!	Plays the buffer R5 filled since the last exchange: the one that changed
	(R5's node keeps its own buffer index), else the next in turn. Then
	waits until that buffer would have been played.
*/
static status_t
buffer_exchange(buffer_info* info)
{
	size_t size = sFrames * CHANNELS * sizeof(int16);
	int32 played = sNext, i;

	if (sBufferCount == 0)
		return B_ERROR;
	for (i = 0; i < sBufferCount; i++) {
		int32 b = (sNext + i) % sBufferCount;
		if (memcmp(sBuffers[b], sCopies[b], size) != 0) {
			played = b;
			break;
		}
	}
	memcpy(sCopies[played], sBuffers[played], size);
	push(sBuffers[played], sFrames);
	pull(sRecord[played], sFrames);
	sNext = (played + 1) % sBufferCount;

	if (sNextTime == 0 || sNextTime < system_time() - 100000)
		sNextTime = system_time();
	sNextTime += (bigtime_t)sFrames * 1000000 / R5AUDIO_RATE;
	snooze_until(sNextTime, B_SYSTEM_TIMEBASE);
	sFramesPlayed += sFrames;

	info->flags = BUFFER_PLAYBACK | BUFFER_RECORD;
	info->played_real_time = sNextTime;
	info->played_frames_count = sFramesPlayed;
	info->playback_buffer_cycle = played;
	info->recorded_real_time = sNextTime;
	info->recorded_frames_count = sFramesPlayed;
	info->record_buffer_cycle = played;
	return B_OK;
}


static status_t
describe(description* d)
{
	int32 i;
	d->interface_version = 0x4502;
	d->interface_minimum = 0x4502;
	strlcpy(d->friendly_name, "Renku sound", sizeof(d->friendly_name));
	strlcpy(d->vendor_info, "r5host", sizeof(d->vendor_info));
	d->output_channel_count = CHANNELS;
	d->input_channel_count = CHANNELS;
	d->output_bus_channel_count = 0;
	d->input_bus_channel_count = 0;
	d->aux_bus_channel_count = 0;
	for (i = 0; d->channels != NULL && i < 2 * CHANNELS
			&& i < d->request_channel_count; i++) {
		memset(&d->channels[i], 0, sizeof(channel_info));
		d->channels[i].channel_id = i;
		d->channels[i].kind = i < CHANNELS ? OUTPUT_CHANNEL : INPUT_CHANNEL;
		d->channels[i].designations = CHANNEL_STEREO_BUS
			| (i % 2 == 0 ? CHANNEL_LEFT : CHANNEL_RIGHT);
	}
	d->output_rates = SR_44100;
	d->input_rates = SR_44100;
	d->min_cvsr_rate = 0;
	d->max_cvsr_rate = 0;
	d->output_formats = FMT_16BIT;
	d->input_formats = FMT_16BIT;
	d->lock_sources = LOCK_INTERNAL;
	d->timecode_sources = 0;
	d->interface_flags = INTERFACE_PLAYBACK | INTERFACE_RECORD;
	d->start_latency = 3000;
	d->control_panel[0] = '\0';
	return B_OK;
}


/*!	Answers the ioctls of the R5 world's sound device: returns 1 with the
	result in *result, or 0 when fd is not that device. */
int
r5_media_ioctl(int fd, unsigned long op, void* buffer, int* result)
{
	if (op < MULTI_GET_DESCRIPTION || op > MULTI_LAST || !is_our_device(fd))
		return 0;
	*result = B_OK;
	if (buffer == NULL) {
		*result = B_BAD_VALUE;
		return 1;
	}
	switch (op) {
		case MULTI_GET_DESCRIPTION:
			*result = describe((description*)buffer);
			break;
		case MULTI_GET_ENABLED_CHANNELS:
		{
			channel_enable* e = (channel_enable*)buffer;
			if (e->enable_bits != NULL)
				e->enable_bits[0] = (1 << (2 * CHANNELS)) - 1;
			e->lock_source = LOCK_INTERNAL;
			e->lock_data = 0;
			e->timecode_source = 0;
			break;
		}
		case MULTI_SET_ENABLED_CHANNELS:
			break;
		case MULTI_GET_GLOBAL_FORMAT:
		{
			format_info* f = (format_info*)buffer;
			f->output_latency = 0;
			f->input_latency = 0;
			f->timecode_kind = 0;
			memset(&f->input, 0, sizeof(f->input));
			f->input.rate = SR_44100;
			f->input.format = FMT_16BIT;
			f->output = f->input;
			break;
		}
		case MULTI_SET_GLOBAL_FORMAT:
		{
			format_info* f = (format_info*)buffer;
			if (f->output.rate != SR_44100 || f->output.format != FMT_16BIT)
				*result = B_BAD_VALUE;
			break;
		}
		case MULTI_GET_BUFFERS:
			*result = get_buffers((buffer_list*)buffer);
			break;
		case MULTI_BUFFER_EXCHANGE:
			*result = buffer_exchange((buffer_info*)buffer);
			break;
		case MULTI_BUFFER_FORCE_STOP:
			sNextTime = 0;
			break;
		default:
			*result = B_BAD_VALUE;
			break;
	}
	return 1;
}


/*!	R5's media_server binds each decoder's formats to the path the decoder
	add-on reports for itself, and libmedia in an app looks decoders up by
	R5 paths (/boot/beos/system/add-ons/media/decoders/...). Images loaded
	from R5_ROOT would report R5_ROOT paths, so add-ons' names are given
	back as R5 paths.
*/
status_t
_get_image_info(image_id id, image_info* info, size_t size)
{
	static status_t (*real)(image_id, image_info*, size_t);
	static const char* kTops[] = { "/beos/", "/home/", "/apps/",
		"/preferences/", "/var/", "/demos/", "/optional/", NULL };
	const char* root = getenv("R5_ROOT");
	size_t length;
	status_t status;
	int i;

	if (real == NULL) {
		real = (status_t (*)(image_id, image_info*, size_t))
			dlsym(RTLD_NEXT, "_get_image_info");
	}
	status = real(id, info, size);
	if (status != B_OK || size < offsetof(image_info, name) + MAXPATHLEN
		|| info->type != B_ADD_ON_IMAGE)
		return status;
	if (root == NULL)
		root = "/boot/r5";
	length = strlen(root);
	if (strncmp(info->name, root, length) != 0)
		return status;
	for (i = 0; kTops[i] != NULL; i++) {
		if (strncmp(info->name + length, kTops[i], strlen(kTops[i])) == 0) {
			memmove(info->name + 5, info->name + length,
				strlen(info->name + length) + 1);
			memcpy(info->name, "/boot", 5);
			break;
		}
	}
	return status;
}
