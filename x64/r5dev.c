/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5-visible devices in r5run: ioctls (and one fcntl) that R5 code makes on
 * device files and that Renku can't answer as they are. The fs side asks
 * these hooks first (x64/r5dev.h).
 *
 * - The R5 world's sound card, /dev/audio/multi/r5host/1 (a plain file in
 *   R5_ROOT made by r5setup; R5 sees no other sound device): a multi_audio
 *   device for R5's own multi_audio.media_addon, 44.1 kHz 16-bit stereo,
 *   playback and recording. Each buffer exchange hands the buffer R5 just
 *   filled to r5audio (a 64-bit Renku program) through a shared ring
 *   (media/r5audio_shared.h), fills the record buffer from r5audio's input
 *   ring, and waits one buffer's time, so R5's node runs on real time.
 *   Without r5audio the sound is dropped and the input is silent. This is
 *   shim/media.c's device side for 32-bit R5 callers: the structures below
 *   are R5's (32-bit pointers and size_t, int64 aligned to 4), and the
 *   sample buffers R5 writes into are an area below 4 GB.
 * - The graphics device /dev/graphics/r5host (a plain file too): asked
 *   B_GET_ACCELERANT_SIGNATURE, it names r5host.accelerant.
 * - B_GET_GEOMETRY and B_GET_PARTITION_INFO: R5's structures are smaller
 *   than Renku's (shim/apps.c), so Renku's driver would write past R5's
 *   buffer (Tracker's automounter smashed its stack).
 * - R5's tty ioctls that Renku's tty doesn't know, and R5 Terminal's
 *   interrupt by O_NONBLOCK: see shim/tty.c for the whole story. R5's
 *   struct termios and winsize line up with Renku's on x86_64 too
 *   (16-bit flag words), so TCGETA and friends pass through.
 *
 * Ioctl codes and structures follow the multi_audio driver API that Be
 * published for driver writers (version 0x4502); the codes R5 uses were
 * checked in multi_audio.media_addon (B_AUDIO_DRIVER_BASE 8000 + 20 + n).
 */

#include <OS.h>
#include <Drivers.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "r5run.h"
#include "r5dev.h"
#include "../media/r5audio_shared.h"

#define R5DEV_CHECK(name, condition) \
	typedef char r5dev_check_##name[(condition) ? 1 : -1]

/* An int64 as i386 lays it out in a struct: aligned to 4. */
typedef int64_t r5_int64 __attribute__((aligned(4)));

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
#define OUTPUT_CHANNEL			0x1
#define INPUT_CHANNEL			0x2
#define BUFFER_PLAYBACK			0x1
#define BUFFER_RECORD			0x2
#define CHANNEL_LEFT			0x1
#define CHANNEL_RIGHT			0x2
#define CHANNEL_STEREO_BUS		0x2000000

#define CHANNELS				2
#define MAX_BUFFERS				8
#define MAX_FRAMES				8192

#define R5_GET_ACCELERANT_SIGNATURE	0x206c
#define R5_ACCELERANT				"r5host.accelerant"

#define R5_TTY_SET_PGID			0x70676964	/* 'pgid' */
#define R5_TTY_SET_WINSIZE		0x7773697a	/* 'wsiz' */
#define R5_TTY_INTERRUPT		0x800a		/* TCSETDTR on a pty master */
#define R5_TTY_INPUT_COUNT		0x69636872	/* 'ichr' */
#define R5_TTY_OUTPUT_COUNT		0x6f636872	/* 'ochr' */

/* R5's multi_audio structures, as 32-bit R5 code has them. Pointers and
   size_t are uint32 R5 addresses. The sizes and offsets are gcc 2.95's
   for shim/media.c's declarations (tests/r5devlayout.c on 32-bit Renku). */

typedef struct {
	int32_t		channel_id;
	uint32_t	kind;
	uint32_t	designations;
	uint32_t	connectors;
	uint32_t	_reserved[4];
} r5_channel_info;
R5DEV_CHECK(channel_info, sizeof(r5_channel_info) == 32);

typedef struct {
	uint32_t	info_size;
	uint32_t	interface_version;
	uint32_t	interface_minimum;
	char		friendly_name[32];
	char		vendor_info[32];
	int32_t		output_channel_count;
	int32_t		input_channel_count;
	int32_t		output_bus_channel_count;
	int32_t		input_bus_channel_count;
	int32_t		aux_bus_channel_count;
	int32_t		request_channel_count;
	uint32_t	channels;			/* r5_channel_info* */
	uint32_t	output_rates;
	uint32_t	input_rates;
	float		min_cvsr_rate;
	float		max_cvsr_rate;
	uint32_t	output_formats;
	uint32_t	input_formats;
	uint32_t	lock_sources;
	uint32_t	timecode_sources;
	uint32_t	interface_flags;
	r5_int64	start_latency;
	uint32_t	_reserved[11];
	char		control_panel[64];
} r5_description;
R5DEV_CHECK(description, sizeof(r5_description) == 256);
R5DEV_CHECK(description_channels, offsetof(r5_description, channels) == 100);
R5DEV_CHECK(description_latency, offsetof(r5_description, start_latency) == 140);

typedef struct {
	uint32_t	info_size;
	uint32_t	enable_bits;		/* uchar* */
	uint32_t	lock_source;
	int32_t		lock_data;
	uint32_t	timecode_source;
	uint32_t	connectors;			/* uint32* */
} r5_channel_enable;
R5DEV_CHECK(channel_enable, sizeof(r5_channel_enable) == 24);

typedef struct {
	uint32_t	rate;
	float		cvsr;
	uint32_t	format;
	uint32_t	_reserved[3];
} r5_one_format;

typedef struct {
	uint32_t	info_size;
	r5_int64	output_latency;
	r5_int64	input_latency;
	int32_t		timecode_kind;
	uint32_t	_reserved[7];
	r5_one_format input;
	r5_one_format output;
} r5_format_info;
R5DEV_CHECK(format_info, sizeof(r5_format_info) == 100);
R5DEV_CHECK(format_info_output, offsetof(r5_format_info, output) == 76);

typedef struct {
	uint32_t	base;				/* char* */
	uint32_t	stride;
	uint32_t	_reserved[2];
} r5_buffer_desc;
R5DEV_CHECK(buffer_desc, sizeof(r5_buffer_desc) == 16);

typedef struct {
	uint32_t	info_size;
	uint32_t	flags;
	int32_t		request_playback_buffers;
	int32_t		request_playback_channels;
	uint32_t	request_playback_buffer_size;
	int32_t		return_playback_buffers;
	int32_t		return_playback_channels;
	uint32_t	return_playback_buffer_size;
	uint32_t	playback_buffers;	/* r5_buffer_desc** */
	uint32_t	_reserved_1;
	int32_t		request_record_buffers;
	int32_t		request_record_channels;
	uint32_t	request_record_buffer_size;
	int32_t		return_record_buffers;
	int32_t		return_record_channels;
	uint32_t	return_record_buffer_size;
	uint32_t	record_buffers;		/* r5_buffer_desc** */
	uint32_t	_reserved_2;
} r5_buffer_list;
R5DEV_CHECK(buffer_list, sizeof(r5_buffer_list) == 72);
R5DEV_CHECK(buffer_list_record, offsetof(r5_buffer_list, record_buffers) == 64);

typedef struct {
	uint32_t	info_size;
	uint32_t	flags;
	r5_int64	played_real_time;
	r5_int64	played_frames_count;
	int32_t		_reserved_0;
	int32_t		playback_buffer_cycle;
	r5_int64	recorded_real_time;
	r5_int64	recorded_frames_count;
	int32_t		_reserved_1;
	int32_t		record_buffer_cycle;
} r5_buffer_info;
R5DEV_CHECK(buffer_info, sizeof(r5_buffer_info) == 56);
R5DEV_CHECK(buffer_info_recorded, offsetof(r5_buffer_info, recorded_real_time) == 32);

/* R5's partition_info: Renku inserts physical_block_size after
   logical_block_size. R5's device_geometry is Renku's first 20 bytes. */
typedef struct {
	r5_int64	offset;
	r5_int64	size;
	int32_t		logical_block_size;
	int32_t		session;
	int32_t		partition;
	char		device[256];
} r5_partition_info;
R5DEV_CHECK(partition_info, sizeof(r5_partition_info) == 284);
#define R5_DEVICE_GEOMETRY_SIZE	20


/* #pragma mark - the sound card */


typedef struct shared_ring {
	const char*		name;
	r5audio_ring*	ring;
	area_id			area;
	bigtime_t		next_lookup;
} shared_ring;

static shared_ring sOutput = { R5AUDIO_AREA_NAME, NULL, -1, 0 };
static shared_ring sInput = { R5AUDIO_INPUT_AREA_NAME, NULL, -1, 0 };

/* R5 writes into sBuffers and reads sRecord: one area below 4 GB, with
   the comparison copies. One media_addon_server drives the card, from one
   thread at a time, as with R5's own drivers' single opener. */
static area_id sBufferArea = -1;
static int16_t* sBuffers[MAX_BUFFERS];
static int16_t* sRecord[MAX_BUFFERS];
static int16_t* sCopies[MAX_BUFFERS];
static int32_t sBufferCount;
static int32_t sFrames;
static int32_t sNext;
static bigtime_t sNextTime;
static bigtime_t sFramesPlayed;


static int
is_sound_card(int fd)
{
	static dev_t sDevice = -1;
	static ino_t sNode = -1;
	struct stat st;
	if (sNode == (ino_t)-1) {
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/dev/audio/multi/r5host/1",
			r5run_root());
		if (stat(path, &st) != 0)
			return 0;
		sDevice = st.st_dev;
		sNode = st.st_ino;
	}
	return fstat(fd, &st) == 0 && st.st_dev == sDevice && st.st_ino == sNode;
}


static void
drop_ring(shared_ring* s)
{
	delete_area(s->area);
	s->ring = NULL;
	s->area = -1;
}


/*!	One of r5audio's rings, cloned anywhere (only this 64-bit code touches
	it); dropped when r5audio stopped beating. */
static r5audio_ring*
ring(shared_ring* s)
{
	bigtime_t now = system_time();
	if (s->ring != NULL && now / 1000000 - s->ring->alive > 3)
		drop_ring(s);
	if (s->ring == NULL && now >= s->next_lookup) {
		area_id source = find_area(s->name);
		void* address;
		s->next_lookup = now + 1000000;
		if (source >= 0) {
			s->area = clone_area("r5audio ring (r5run)", &address,
				B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, source);
			if (s->area >= 0) {
				s->ring = (r5audio_ring*)address;
				if (s->ring->magic != R5AUDIO_MAGIC
					|| s->ring->frames != R5AUDIO_FRAMES
					|| now / 1000000 - s->ring->alive > 3)
					drop_ring(s);
				else {
					fprintf(stderr, "r5run: sound %s r5audio\n",
						s == &sOutput ? "goes to" : "comes from");
				}
			}
		}
	}
	return s->ring;
}


static void
push(const int16_t* samples, int32_t frames)
{
	r5audio_ring* r = ring(&sOutput);
	int32_t write, i;
	if (r == NULL)
		return;
	write = r->write_pos;
	if ((uint32_t)(write - r->read_pos) + frames > R5AUDIO_FRAMES)
		return;		/* r5audio is behind: drop this buffer */
	for (i = 0; i < frames; i++) {
		uint32_t at = (uint32_t)(write + i) & (R5AUDIO_FRAMES - 1);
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
pull(int16_t* samples, int32_t frames)
{
	static const int32_t kInputPrime = 2048, kInputMax = 8192;
	static int sPrimed;
	r5audio_ring* r = ring(&sInput);
	int32_t read, queued, i;
	if (r == NULL) {
		memset(samples, 0, frames * CHANNELS * sizeof(int16_t));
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
		memset(samples, 0, frames * CHANNELS * sizeof(int16_t));
		r->read_pos = read;
		return;
	}
	for (i = 0; i < frames; i++) {
		uint32_t at = (uint32_t)(read + i) & (R5AUDIO_FRAMES - 1);
		samples[i * 2] = r->data[at * 2];
		samples[i * 2 + 1] = r->data[at * 2 + 1];
	}
	r->read_pos = read + frames;
}


static void
free_buffers(void)
{
	if (sBufferArea >= 0)
		delete_area(sBufferArea);
	sBufferArea = -1;
	memset(sBuffers, 0, sizeof(sBuffers));
	memset(sRecord, 0, sizeof(sRecord));
	memset(sCopies, 0, sizeof(sCopies));
	sBufferCount = 0;
}


/*!	The playback, record and comparison buffers, in one area below 4 GB. */
static status_t
allocate_buffers(int32_t count, int32_t frames)
{
	size_t one = (size_t)frames * CHANNELS * sizeof(int16_t);
	size_t size = (3 * count * one + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	uint32_t address;
	void* base;
	int32_t b;

	free_buffers();
	r5_mem_lock();
	if (r5_find_range(0, size, B_PAGE_SIZE, &address) != 0) {
		r5_mem_unlock();
		return B_NO_MEMORY;
	}
	base = r5_ptr(address);
	sBufferArea = create_area("r5host sound buffers", &base, B_EXACT_ADDRESS,
		size, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	r5_mem_unlock();
	if (sBufferArea < 0)
		return sBufferArea;
	for (b = 0; b < count; b++) {
		sBuffers[b] = (int16_t*)((uint8_t*)base + (3 * b) * one);
		sRecord[b] = (int16_t*)((uint8_t*)base + (3 * b + 1) * one);
		sCopies[b] = (int16_t*)((uint8_t*)base + (3 * b + 2) * one);
	}
	sBufferCount = count;
	return B_OK;
}


/*!	Points R5's buffer_desc arrays (descs: r5_buffer_desc**, an R5 address)
	at our buffers. */
static void
set_descs(uint32_t descs, int32_t requested, int32_t channels,
	int16_t** buffers, int32_t count)
{
	int32_t b, c;
	if (descs == 0 || channels <= 0)
		return;
	if (channels > CHANNELS)
		channels = CHANNELS;
	if (requested > count)
		requested = count;
	if (requested <= 0
		|| r5_check_range(descs, requested * sizeof(uint32_t), 0) != 0)
		return;
	for (b = 0; b < requested; b++) {
		uint32_t array = ((uint32_t*)r5_ptr(descs))[b];
		r5_buffer_desc* desc = (r5_buffer_desc*)r5_ptr(array);
		if (array == 0 || r5_check_range(array,
				channels * sizeof(r5_buffer_desc), 1) != 0)
			continue;
		for (c = 0; c < channels; c++) {
			desc[c].base = r5_addr(buffers[b] + c);
			desc[c].stride = CHANNELS * sizeof(int16_t);
		}
	}
}


static status_t
get_buffers(r5_buffer_list* list)
{
	int32_t count = list->request_playback_buffers;
	int32_t frames = list->request_playback_buffer_size;
	status_t status;

	if (count < 2)
		count = 2;
	if (count > MAX_BUFFERS)
		count = MAX_BUFFERS;
	if (frames < 64 || frames > MAX_FRAMES)
		frames = 512;
	status = allocate_buffers(count, frames);
	if (status != B_OK)
		return status;
	set_descs(list->playback_buffers, list->request_playback_buffers,
		list->request_playback_channels, sBuffers, count);
	set_descs(list->record_buffers, list->request_record_buffers,
		list->request_record_channels, sRecord, count);
	sFrames = frames;
	sNext = 0;
	sNextTime = 0;
	sFramesPlayed = 0;

	fprintf(stderr, "r5run: sound device: %d buffers of %d frames at %#x "
		"(asked %d of %u)\n", (int)count, (int)frames,
		(unsigned)r5_addr(sBuffers[0]), (int)list->request_playback_buffers,
		(unsigned)list->request_playback_buffer_size);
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
	waits until that buffer would have been played. */
static status_t
buffer_exchange(r5_buffer_info* info)
{
	size_t size = sFrames * CHANNELS * sizeof(int16_t);
	int32_t played = sNext, i;

	if (sBufferCount == 0)
		return B_ERROR;
	for (i = 0; i < sBufferCount; i++) {
		int32_t b = (sNext + i) % sBufferCount;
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
describe(r5_description* d)
{
	int32_t i, count = d->request_channel_count;
	r5_channel_info* channels = (r5_channel_info*)r5_ptr(d->channels);
	d->interface_version = 0x4502;
	d->interface_minimum = 0x4502;
	strncpy(d->friendly_name, "Renku sound", sizeof(d->friendly_name));
	strncpy(d->vendor_info, "r5host", sizeof(d->vendor_info));
	d->output_channel_count = CHANNELS;
	d->input_channel_count = CHANNELS;
	d->output_bus_channel_count = 0;
	d->input_bus_channel_count = 0;
	d->aux_bus_channel_count = 0;
	if (count > 2 * CHANNELS)
		count = 2 * CHANNELS;
	if (d->channels != 0 && count > 0 && r5_check_range(d->channels,
			count * sizeof(r5_channel_info), 1) == 0) {
		for (i = 0; i < count; i++) {
			memset(&channels[i], 0, sizeof(r5_channel_info));
			channels[i].channel_id = i;
			channels[i].kind = i < CHANNELS ? OUTPUT_CHANNEL : INPUT_CHANNEL;
			channels[i].designations = CHANNEL_STEREO_BUS
				| (i % 2 == 0 ? CHANNEL_LEFT : CHANNEL_RIGHT);
		}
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


static const struct { uint32_t op; uint32_t size; } kSoundSizes[] = {
	{ MULTI_GET_DESCRIPTION, sizeof(r5_description) },
	{ MULTI_GET_ENABLED_CHANNELS, sizeof(r5_channel_enable) },
	{ MULTI_SET_ENABLED_CHANNELS, sizeof(r5_channel_enable) },
	{ MULTI_GET_GLOBAL_FORMAT, sizeof(r5_format_info) },
	{ MULTI_SET_GLOBAL_FORMAT, sizeof(r5_format_info) },
	{ MULTI_GET_BUFFERS, sizeof(r5_buffer_list) },
	{ MULTI_BUFFER_EXCHANGE, sizeof(r5_buffer_info) },
};


static int32_t
sound_ioctl(uint32_t op, uint32_t address)
{
	void* buffer = r5_ptr(address);
	size_t i;

	if (address == 0)
		return B_BAD_VALUE;
	for (i = 0; i < sizeof(kSoundSizes) / sizeof(kSoundSizes[0]); i++) {
		if (kSoundSizes[i].op == op
			&& r5_check_range(address, kSoundSizes[i].size, 1) != 0)
			return B_BAD_ADDRESS;
	}
	switch (op) {
		case MULTI_GET_DESCRIPTION:
			return describe((r5_description*)buffer);
		case MULTI_GET_ENABLED_CHANNELS:
		{
			r5_channel_enable* e = (r5_channel_enable*)buffer;
			if (e->enable_bits != 0
				&& r5_check_range(e->enable_bits, 1, 1) == 0)
				*(uint8_t*)r5_ptr(e->enable_bits) = (1 << (2 * CHANNELS)) - 1;
			e->lock_source = LOCK_INTERNAL;
			e->lock_data = 0;
			e->timecode_source = 0;
			return B_OK;
		}
		case MULTI_SET_ENABLED_CHANNELS:
			return B_OK;
		case MULTI_GET_GLOBAL_FORMAT:
		{
			r5_format_info* f = (r5_format_info*)buffer;
			f->output_latency = 0;
			f->input_latency = 0;
			f->timecode_kind = 0;
			memset(&f->input, 0, sizeof(f->input));
			f->input.rate = SR_44100;
			f->input.format = FMT_16BIT;
			f->output = f->input;
			return B_OK;
		}
		case MULTI_SET_GLOBAL_FORMAT:
		{
			r5_format_info* f = (r5_format_info*)buffer;
			return f->output.rate == SR_44100 && f->output.format == FMT_16BIT
				? B_OK : B_BAD_VALUE;
		}
		case MULTI_GET_BUFFERS:
			return get_buffers((r5_buffer_list*)buffer);
		case MULTI_BUFFER_EXCHANGE:
			return buffer_exchange((r5_buffer_info*)buffer);
		case MULTI_BUFFER_FORCE_STOP:
			sNextTime = 0;
			return B_OK;
	}
	return B_BAD_VALUE;
}


/* #pragma mark - the graphics device */


/* fds opened by an R5 path under /dev/graphics/. A handful at most (one
   app_server); slot value fd + 1, 0 = free. */
#define MAX_GRAPHICS_FDS	8
static int32 sGraphicsFds[MAX_GRAPHICS_FDS];


static int
is_graphics(int fd)
{
	int i;
	for (i = 0; i < MAX_GRAPHICS_FDS; i++) {
		if (atomic_get(&sGraphicsFds[i]) == fd + 1)
			return 1;
	}
	return 0;
}


void
r5dev_opened(int fd, const char* r5path)
{
	int i;
	if (fd < 0)
		return;
	r5dev_closed(fd);	/* a reused number */
	if (r5path == NULL || strncmp(r5path, "/dev/graphics/", 14) != 0)
		return;
	for (i = 0; i < MAX_GRAPHICS_FDS; i++) {
		if (atomic_test_and_set(&sGraphicsFds[i], fd + 1, 0) == 0)
			return;
	}
}


void
r5dev_closed(int fd)
{
	int i;
	for (i = 0; i < MAX_GRAPHICS_FDS; i++)
		atomic_test_and_set(&sGraphicsFds[i], 0, fd + 1);
}


/* #pragma mark - disks */


static int32_t
disk_ioctl(int fd, uint32_t op, uint32_t address)
{
	if (op == B_GET_GEOMETRY) {
		device_geometry geometry;
		if (r5_check_range(address, R5_DEVICE_GEOMETRY_SIZE, 1) != 0)
			return B_BAD_ADDRESS;
		memset(&geometry, 0, sizeof(geometry));
		if (ioctl(fd, B_GET_GEOMETRY, &geometry, sizeof(geometry)) != 0)
			return errno;
		memcpy(r5_ptr(address), &geometry, R5_DEVICE_GEOMETRY_SIZE);
		return B_OK;
	} else {
		partition_info info;
		r5_partition_info* r5 = (r5_partition_info*)r5_ptr(address);
		if (r5_check_range(address, sizeof(r5_partition_info), 1) != 0)
			return B_BAD_ADDRESS;
		memset(&info, 0, sizeof(info));
		if (ioctl(fd, B_GET_PARTITION_INFO, &info, sizeof(info)) != 0)
			return errno;
		r5->offset = info.offset;
		r5->size = info.size;
		r5->logical_block_size = info.logical_block_size;
		r5->session = info.session;
		r5->partition = info.partition;
		memcpy(r5->device, info.device, sizeof(r5->device));
		return B_OK;
	}
}


/* #pragma mark - ttys */


/* The fd R5 last flushed (TCFLSH): the O_NONBLOCK that follows a flush is
   not an interrupt. Per team, like the shim's. */
static int sFlushedFd = -1;


static int
is_pty_master(int fd)
{
	char name[B_PATH_NAME_LENGTH];
	return ttyname_r(fd, name, sizeof(name)) == 0
		&& strncmp(name, "/dev/pt/", 8) == 0;
}


/*!	Returns 1 with *result for R5's own tty ioctls, else 0. */
static int
tty_ioctl(int fd, uint32_t op, uint32_t address, int32_t* result)
{
	switch (op) {
		case R5_TTY_SET_PGID:
			/* the child sets its own (see shim/tty.c) */
			*result = B_OK;
			return 1;
		case R5_TTY_SET_WINSIZE:
			if (r5_check_range(address, sizeof(struct winsize), 0) != 0) {
				*result = B_BAD_ADDRESS;
				return 1;
			}
			*result = ioctl(fd, TIOCSWINSZ, r5_ptr(address),
				sizeof(struct winsize)) == 0 ? B_OK : errno;
			return 1;
		case R5_TTY_INPUT_COUNT:
		case R5_TTY_OUTPUT_COUNT:
		{
			int input = op == R5_TTY_INPUT_COUNT;
			struct pollfd pfd;
			int count = 0;

			if (address == 0)
				return 0;
			if (r5_check_range(address, sizeof(int32_t), 1) != 0) {
				*result = B_BAD_ADDRESS;
				return 1;
			}
			if (input && ioctl(fd, FIONREAD, &count, sizeof(count)) == 0
				&& count > 0) {
				*(int32_t*)r5_ptr(address) = count;
				*result = B_OK;
				return 1;
			}
			pfd.fd = fd;
			pfd.events = input ? POLLIN : POLLOUT;
			pfd.revents = 0;
			if (poll(&pfd, 1, 0) < 0) {
				*result = errno;
				return 1;
			}
			*(int32_t*)r5_ptr(address)
				= (pfd.revents & (pfd.events | POLLHUP | POLLERR)) != 0;
			*result = B_OK;
			return 1;
		}
		case R5_TTY_INTERRUPT:
			if (!is_pty_master(fd))
				return 0;	/* a real TCSETDTR */
			*result = B_OK;	/* done when O_NONBLOCK was set */
			return 1;
		case TCFLSH:
			sFlushedFd = fd;
			return 0;
	}
	return 0;
}


/*!	R5's Terminal interrupts by making its pty master non-blocking without
	a TCFLSH just before: then fd's VINTR is written to it, which signals
	the foreground group (ISIG) and wakes the blocked reader. */
int
r5dev_fcntl(int fd, uint32_t op, uint32_t arg, int32_t* result)
{
	int flushed = sFlushedFd == fd;
	int flags;
	struct termios settings;

	sFlushedFd = -1;
	if (op != F_SETFL || (arg & O_NONBLOCK) == 0 || flushed)
		return 0;
	flags = fcntl(fd, F_GETFL);
	if (flags < 0 || (flags & O_NONBLOCK) != 0 || !is_pty_master(fd))
		return 0;
	if (fcntl(fd, F_SETFL, (int)arg) != 0) {
		*result = errno;
		return 1;
	}
	if (tcgetattr(fd, &settings) == 0 && (settings.c_lflag & ISIG) != 0)
		write(fd, &settings.c_cc[VINTR], 1);
	*result = B_OK;
	return 1;
}


/* #pragma mark - the ioctl hook */


int
r5dev_ioctl(int fd, uint32_t op, uint32_t buffer, uint32_t length,
	int32_t* result)
{
	if (op >= MULTI_GET_DESCRIPTION && op <= MULTI_LAST && is_sound_card(fd)) {
		*result = sound_ioctl(op, buffer);
		return 1;
	}
	if (op == R5_GET_ACCELERANT_SIGNATURE && is_graphics(fd)) {
		if (buffer == 0 || r5_check_range(buffer, sizeof(R5_ACCELERANT), 1)) {
			*result = B_BAD_ADDRESS;
			return 1;
		}
		strcpy((char*)r5_ptr(buffer), R5_ACCELERANT);
		*result = B_OK;
		return 1;
	}
	if ((op == B_GET_GEOMETRY || op == B_GET_PARTITION_INFO) && buffer != 0) {
		*result = disk_ioctl(fd, op, buffer);
		return 1;
	}
	return tty_ioctl(fd, op, buffer, result);
}
