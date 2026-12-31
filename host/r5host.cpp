/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5host: shows the BeOS R5 app_server's screen in a Renku window. It owns
 * the frame buffer area that r5host.accelerant draws into.
 */

#include <Application.h>
#include <Bitmap.h>
#include <MessageRunner.h>
#include <View.h>
#include <Window.h>

#include <stdio.h>
#include <string.h>

#include "../accelerant/r5host_shared.h"


static const uint32 kWidth = 1024, kHeight = 768;
static const uint32 kRefresh = 'rfsh';


class ScreenView : public BView {
public:
	ScreenView(BRect frame, r5host_shared* shared)
		: BView(frame, "screen", B_FOLLOW_ALL, B_WILL_DRAW),
		fShared(shared),
		fBitmap(new BBitmap(BRect(0, 0, kWidth - 1, kHeight - 1), B_RGB32))
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void Refresh()
	{
		const uint8* source = (const uint8*)fShared + fShared->offset;
		uint8* target = (uint8*)fBitmap->Bits();
		for (uint32 y = 0; y < kHeight; y++) {
			memcpy(target + y * fBitmap->BytesPerRow(),
				source + y * fShared->bytes_per_row, kWidth * 4);
		}
		Invalidate();
	}

	virtual void Draw(BRect updateRect)
	{
		DrawBitmap(fBitmap, updateRect, updateRect);
	}

private:
	r5host_shared*	fShared;
	BBitmap*		fBitmap;
};


class HostWindow : public BWindow {
public:
	HostWindow(r5host_shared* shared)
		: BWindow(BRect(50, 50, 50 + kWidth - 1, 50 + kHeight - 1), "BeOS R5",
			B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| B_QUIT_ON_WINDOW_CLOSE)
	{
		fView = new ScreenView(Bounds(), shared);
		AddChild(fView);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == kRefresh)
			fView->Refresh();
		else
			BWindow::MessageReceived(message);
	}

private:
	ScreenView*	fView;
};


int
main()
{
	uint32 bytesPerRow = kWidth * 4;
	uint32 offset = B_PAGE_SIZE;
	size_t size = (offset + bytesPerRow * kHeight + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	void* address;
	area_id area = create_area(R5HOST_AREA_NAME, &address, B_ANY_ADDRESS,
		size, B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < 0) {
		fprintf(stderr, "r5host: can't create the frame buffer: %s\n",
			strerror(area));
		return 1;
	}
	r5host_shared* shared = (r5host_shared*)address;
	shared->width = kWidth;
	shared->height = kHeight;
	shared->bytes_per_row = bytesPerRow;
	shared->offset = offset;
	shared->size = bytesPerRow * kHeight;
	shared->magic = R5HOST_MAGIC;

	BApplication app("application/x-vnd.idumych-r5host");
	HostWindow* window = new HostWindow(shared);
	window->Show();
	BMessage refresh(kRefresh);
	BMessenger target(window);
	BMessageRunner runner(target, &refresh, 33333);
	app.Run();
	delete_area(area);
	return 0;
}
