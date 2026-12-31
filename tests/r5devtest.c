/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * 64-bit test of x64/r5dev.c without R5 code: R5-layout structures in
 * memory below 4 GB, passed to r5dev_ioctl() by R5 address, as r5run's
 * _kioctl_ does. Plays two seconds of a 440 Hz tone through the R5 sound
 * card to r5audio (start r5audio first to hear it), checks the graphics
 * device's accelerant name and the R5-sized B_GET_GEOMETRY.
 *   gcc -o r5devtest tests/r5devtest.c x64/r5mem.c && ./r5devtest [disk]
 */
#include "../x64/r5dev.c"

#include <math.h>

static uint8_t* sLow;
static uint32_t sLowUsed;

/* R5 memory: a bump allocator in one area below 4 GB. */
static void*
low(size_t size)
{
	void* p = sLow + sLowUsed;
	sLowUsed += (size + 15) & ~15u;
	memset(p, 0, size);
	return p;
}


static int sFailed;

static void
check(const char* what, int ok)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		sFailed = 1;
}


int
main(int argc, char** argv)
{
	uint32_t address;
	void* base;
	char path[B_PATH_NAME_LENGTH];
	int32_t result;
	int fd;

	if (r5_find_range(0, 1024 * 1024, B_PAGE_SIZE, &address) != 0)
		return 1;
	base = r5_ptr(address);
	if (create_area("r5devtest", &base, B_EXACT_ADDRESS, 1024 * 1024,
			B_NO_LOCK, B_READ_AREA | B_WRITE_AREA) < 0)
		return 1;
	sLow = (uint8_t*)base;
	printf("R5 memory at %#x\n", (unsigned)address);

	/* the graphics device */
	{
		char* name = (char*)low(64);
		int g;
		snprintf(path, sizeof(path), "%s/dev/graphics/r5host", r5run_root());
		g = open(path, O_RDONLY);
		check("open dev/graphics/r5host", g >= 0);
		check("0x206c on an fd not opened as /dev/graphics: not claimed",
			!r5dev_ioctl(g, R5_GET_ACCELERANT_SIGNATURE, r5_addr(name), 0,
				&result));
		r5dev_opened(g, "/dev/graphics/r5host");
		check("0x206c names r5host.accelerant",
			r5dev_ioctl(g, R5_GET_ACCELERANT_SIGNATURE, r5_addr(name), 0,
				&result) && result == B_OK
			&& strcmp(name, "r5host.accelerant") == 0);
		r5dev_closed(g);
		check("closed: not claimed", !r5dev_ioctl(g,
			R5_GET_ACCELERANT_SIGNATURE, r5_addr(name), 0, &result));
		close(g);
	}

	/* a disk: R5's 20-byte device_geometry, nothing written past it */
	{
		const char* disk = argc > 1 ? argv[1] : "/dev/disk/scsi/2/0/0/raw";
		uint8_t* geometry = (uint8_t*)low(32);
		int d = open(disk, O_RDONLY);
		memset(geometry, 0xee, 32);
		if (d >= 0) {
			int handled = r5dev_ioctl(d, B_GET_GEOMETRY, r5_addr(geometry),
				0, &result);
			check("B_GET_GEOMETRY answered with R5's size", handled
				&& result == B_OK && geometry[20] == 0xee
				&& geometry[23] == 0xee
				&& ((uint32_t*)geometry)[0] != 0xeeeeeeee);
			printf("  bytes_per_sector %u, sectors_per_track %u\n",
				((uint32_t*)geometry)[0], ((uint32_t*)geometry)[1]);
			close(d);
		} else
			printf("skip B_GET_GEOMETRY: cannot open %s\n", disk);
	}

	/* the sound card */
	snprintf(path, sizeof(path), "%s/dev/audio/multi/r5host/1",
		r5run_root());
	fd = open(path, O_RDWR);
	check("open dev/audio/multi/r5host/1", fd >= 0);
	if (fd < 0)
		return 1;
	{
		r5_description* d = (r5_description*)low(sizeof(*d));
		r5_channel_info* channels = (r5_channel_info*)low(4 * sizeof(*channels));
		d->info_size = sizeof(*d);
		d->request_channel_count = 4;
		d->channels = r5_addr(channels);
		check("MULTI_GET_DESCRIPTION", r5dev_ioctl(fd, MULTI_GET_DESCRIPTION,
			r5_addr(d), 0, &result) && result == B_OK
			&& strcmp(d->friendly_name, "Renku sound") == 0
			&& d->start_latency == 3000 && channels[3].channel_id == 3
			&& channels[2].kind == INPUT_CHANNEL);
	}
	{
		enum { COUNT = 2, FRAMES = 1024 };
		r5_buffer_list* list = (r5_buffer_list*)low(sizeof(*list));
		uint32_t* playback = (uint32_t*)low(COUNT * sizeof(uint32_t));
		uint32_t* record = (uint32_t*)low(COUNT * sizeof(uint32_t));
		r5_buffer_info* info = (r5_buffer_info*)low(sizeof(*info));
		r5audio_ring* out;
		int32_t before = 0, b, i, n;
		double phase = 0;

		for (b = 0; b < COUNT; b++) {
			playback[b] = r5_addr(low(CHANNELS * sizeof(r5_buffer_desc)));
			record[b] = r5_addr(low(CHANNELS * sizeof(r5_buffer_desc)));
		}
		list->info_size = sizeof(*list);
		list->request_playback_buffers = COUNT;
		list->request_playback_channels = CHANNELS;
		list->request_playback_buffer_size = FRAMES;
		list->playback_buffers = r5_addr(playback);
		list->request_record_buffers = COUNT;
		list->request_record_channels = CHANNELS;
		list->request_record_buffer_size = FRAMES;
		list->record_buffers = r5_addr(record);
		check("MULTI_GET_BUFFERS", r5dev_ioctl(fd, MULTI_GET_BUFFERS,
			r5_addr(list), 0, &result) && result == B_OK
			&& list->return_playback_buffer_size == FRAMES);
		{
			r5_buffer_desc* desc = (r5_buffer_desc*)r5_ptr(playback[1]);
			check("buffers below 4 GB, interleaved", desc[0].base != 0
				&& desc[1].base == desc[0].base + 2
				&& desc[0].stride == 4
				&& r5_check_range(desc[0].base, FRAMES * 4, 1) == 0);
		}

		out = ring(&sOutput);
		if (out != NULL)
			before = out->write_pos;
		else
			printf("note: r5audio not running, the tone is dropped\n");
		n = 2 * R5AUDIO_RATE / FRAMES;
		for (i = 0; i < n; i++) {
			/* fill the buffer after the one last played, as R5's node does */
			b = i % COUNT;
			r5_buffer_desc* desc
				= (r5_buffer_desc*)r5_ptr(playback[b]);
			int16_t* left = (int16_t*)r5_ptr(desc[0].base);
			int f;
			for (f = 0; f < FRAMES; f++) {
				int16_t v = (int16_t)(8000 * sin(phase));
				phase += 2 * M_PI * 440 / R5AUDIO_RATE;
				left[f * 2] = v;
				left[f * 2 + 1] = v;
			}
			info->info_size = sizeof(*info);
			if (!r5dev_ioctl(fd, MULTI_BUFFER_EXCHANGE, r5_addr(info), 0,
					&result) || result != B_OK)
				break;
		}
		check("MULTI_BUFFER_EXCHANGE x n", i == n
			&& info->played_frames_count == (int64_t)n * FRAMES);
		printf("  %d exchanges, %lld frames played\n", (int)i,
			(long long)info->played_frames_count);
		if (out != NULL) {
			printf("  r5audio ring: %d frames written\n",
				(int)(out->write_pos - before));
			check("the tone went to r5audio's ring",
				out->write_pos - before >= (n - 2) * FRAMES);
		}
	}
	check("non-multi_audio ioctl on the card: not claimed",
		!r5dev_ioctl(fd, 0x12345, 0, 0, &result));
	close(fd);
	printf(sFailed ? "r5devtest: FAILED\n" : "r5devtest: all passed\n");
	return sFailed;
}
