/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Runs in the R5 world: an R5 BWindowScreen takes the screen, bands of
 * colour go straight into its frame buffer for 4 seconds, then it quits.
 * usage: r5screen [8|32] [flip]   (bits per pixel, default 32)
 * flip: a 640x960 virtual screen, bands in the top half and stripes in
 * the bottom one, shown in turn with MoveDisplayArea every second.
 * Build against R5 libbe and libgame:
 *   g++ -o r5screen tests/r5screen.cpp /boot/r5/lib/libbe.so \
 *       /boot/r5/lib/libgame.so
 *
 * Built with Renku's headers, whose BWindow has more virtual functions
 * than R5's, so this does not subclass: R5's own BWindowScreen is built in
 * a buffer larger than R5's object and only called non-virtually.
 */

#include <Application.h>
#include <WindowScreen.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static void
draw(BWindowScreen* screen, int depth)
{
	frame_buffer_info* info = screen->FrameBufferInfo();
	graphics_card_info* card = screen->CardInfo();
	printf("r5screen: frame buffer %p, %d x %d, %d bits, %d bytes a row\n",
		card->frame_buffer, info->display_width, info->display_height,
		info->bits_per_pixel, info->bytes_per_row);
	if (depth == 8) {
		rgb_color colors[256];
		for (int i = 0; i < 256; i++) {
			colors[i].red = i;
			colors[i].green = 255 - i;
			colors[i].blue = (i * 4) & 255;
			colors[i].alpha = 255;
		}
		screen->SetColorList(colors);
	}
	uint8* bits = (uint8*)card->frame_buffer;
	int width = info->display_width, height = info->display_height;
	for (int y = 0; y < height; y++) {
		uint8* row = bits + y * info->bytes_per_row;
		for (int x = 0; x < width; x++) {
			int band = x * 8 / width;
			if (depth == 8)
				row[x] = (uint8)(band * 32 + y * 31 / height);
			else {
				uint32 shade = 128 + y * 127 / height;
				((uint32*)row)[x] = ((band & 1) ? shade << 16 : 0)
					| ((band & 2) ? shade << 8 : 0) | ((band & 4) ? shade : 0);
			}
		}
	}
}


int
main(int argc, char** argv)
{
	int depth = argc > 1 && atoi(argv[1]) == 8 ? 8 : 32;
	BApplication app("application/x-vnd.idumych-r5screen");
	status_t error = B_ERROR;
	void* memory = calloc(1, 16384);
	BWindowScreen* screen = new(memory) BWindowScreen("r5screen",
		depth == 8 ? B_8_BIT_640x480 : B_32_BIT_640x480, &error, false);
	printf("r5screen: BWindowScreen: %s\n", strerror(error));
	if (error != B_OK)
		return 1;
	screen->BWindowScreen::Show();
	for (int i = 0; i < 50 && screen->CardInfo()->frame_buffer == NULL; i++)
		snooze(100000);
	snooze(500000);
	if (argc > 2 && strcmp(argv[2], "flip") == 0) {
		status_t status = screen->SetFrameBuffer(640, 960);
		printf("r5screen: SetFrameBuffer(640, 960): %s\n", strerror(status));
		draw(screen, depth);
		frame_buffer_info* info = screen->FrameBufferInfo();
		uint8* bits = (uint8*)screen->CardInfo()->frame_buffer;
		int bytes = depth / 8;
		for (int y = 480; y < 960 && status == B_OK; y++) {
			uint8* row = bits + y * info->bytes_per_row;
			for (int x = 0; x < 640 * bytes; x++)
				row[x] = (y / 40) & 1 ? 0xff : 0x40;
		}
		for (int i = 0; i < 4; i++) {
			status = screen->MoveDisplayArea(0, (i & 1) ? 0 : 480);
			printf("r5screen: MoveDisplayArea(0, %d): %s\n", (i & 1) ? 0 : 480,
				strerror(status));
			snooze(1000000);
		}
	} else {
		draw(screen, depth);
		snooze(4000000);
	}
	screen->Lock();
	screen->BWindowScreen::Quit();
	return 0;
}
