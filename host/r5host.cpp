/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5host: shows the BeOS R5 app_server's screen in a Renku window. It owns
 * the frame buffer area that r5host.accelerant draws into.
 */

#include <Application.h>
#include <Bitmap.h>
#include <Cursor.h>
#include <MessageRunner.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <InterfaceDefs.h>

#include "../accelerant/r5host_shared.h"


// The frame buffer has room for the largest mode r5host.accelerant offers.
static const uint32 kMaxWidth = 1280, kMaxHeight = 1024;
static const uint32 kRefresh = 'rfsh';


class ScreenView : public BView {
public:
	ScreenView(BRect frame, r5host_shared* shared)
		: BView(frame, "screen", B_FOLLOW_ALL, B_WILL_DRAW),
		fShared(shared),
		fBitmap(NULL)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	/*!	Copies R5's frame buffer. Returns false when R5 switched to another
		mode, after resizing the bitmap: the caller resizes the window.
	*/
	bool Refresh()
	{
		uint32 width = fShared->width, height = fShared->height;
		bool same = fBitmap != NULL
			&& fBitmap->Bounds().IntegerWidth() + 1 == (int32)width
			&& fBitmap->Bounds().IntegerHeight() + 1 == (int32)height;
		if (!same) {
			delete fBitmap;
			fBitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32);
		}
		const uint8* source = (const uint8*)fShared + fShared->offset;
		uint8* target = (uint8*)fBitmap->Bits();
		for (uint32 y = 0; y < height; y++) {
			memcpy(target + y * fBitmap->BytesPerRow(),
				source + y * fShared->bytes_per_row, width * 4);
		}
		Invalidate();
		return same;
	}

	virtual void Draw(BRect updateRect)
	{
		DrawBitmap(fBitmap, updateRect, updateRect);
	}

	const r5host_shared* Shared() const { return fShared; }

private:
	r5host_shared*	fShared;
	BBitmap*		fBitmap;
};


/*!	Sends mouse and keyboard messages for the screen view to the R5
	input_server's r5host_input add-on, through a port.
*/
static void
forward_event(BMessage* message, BView* view)
{
	static port_id port = -1;
	if (port < 0) {
		port = create_port(64, R5HOST_INPUT_PORT);
		if (port < 0)
			return;
	}

	r5host_event event;
	memset(&event, 0, sizeof(event));
	event.what = message->what;
	event.when = system_time();
	message->FindInt64("when", &event.when);

	BPoint where;
	if (message->FindPoint("be:view_where", &where) == B_OK
		|| message->FindPoint("where", &where) == B_OK) {
		if (message->HasPoint("be:view_where") == false)
			view->ConvertFromScreen(&where);
		BRect bounds = view->Bounds();
		event.x = where.x / (bounds.Width() + 1);
		event.y = where.y / (bounds.Height() + 1);
		if (event.x < 0) event.x = 0;
		if (event.y < 0) event.y = 0;
		if (event.x > 1) event.x = 1;
		if (event.y > 1) event.y = 1;
	}
	message->FindInt32("buttons", &event.buttons);
	message->FindInt32("clicks", &event.clicks);
	message->FindInt32("modifiers", &event.modifiers);
	message->FindInt32("key", &event.key);
	message->FindInt32("raw_char", &event.raw_char);
	message->FindInt32("be:key_repeat", &event.repeat);
	message->FindInt32("be:old_modifiers", &event.old_modifiers);
	float delta;
	if (message->FindFloat("be:wheel_delta_x", &delta) == B_OK)
		event.wheel_x = (int32)delta;
	if (message->FindFloat("be:wheel_delta_y", &delta) == B_OK)
		event.wheel_y = (int32)delta;
	const char* bytes;
	if (message->FindString("bytes", &bytes) == B_OK)
		strlcpy(event.bytes, bytes, sizeof(event.bytes));
	const void* states;
	ssize_t size;
	if (message->FindData("states", B_UINT8_TYPE, &states, &size) == B_OK)
		memcpy(event.states, states, min_c(size, (ssize_t)sizeof(event.states)));

	static int debug = getenv("R5HOST_DEBUG") != NULL;
	if (debug && event.what != B_MOUSE_MOVED) {
		fprintf(stderr, "r5host: %.4s key %#lx mods %#lx bytes '%s' buttons %ld\n",
			(char*)&event.what, (long)event.key, (long)event.modifiers,
			event.bytes, (long)event.buttons);
	}
	write_port_etc(port, R5HOST_EVENT_CODE, &event, sizeof(event),
		B_RELATIVE_TIMEOUT, 0);
}


class HostWindow : public BWindow {
public:
	HostWindow(r5host_shared* shared)
		: BWindow(BRect(0, 0, shared->width - 1, shared->height - 1), "BeOS R5",
			B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| B_QUIT_ON_WINDOW_CLOSE)
	{
		fView = new ScreenView(Bounds(), shared);
		AddChild(fView);

		// R5's app_server draws its own cursor: hide Renku's over the view.
		static const uint8 kBlank[68] = { 16, 1, 0, 0 };
		BCursor blank(kBlank);
		fView->SetViewCursor(&blank);
		CenterOnScreen();
	}

	virtual void DispatchMessage(BMessage* message, BHandler* handler)
	{
		switch (message->what) {
			case B_MOUSE_DOWN:
				fView->SetMouseEventMask(B_POINTER_EVENTS,
					B_NO_POINTER_HISTORY);
				forward_event(message, fView);
				return;
			case B_MOUSE_MOVED:
			case B_MOUSE_UP:
			case B_MOUSE_WHEEL_CHANGED:
				forward_event(message, fView);
				return;
			case B_KEY_DOWN:
			case B_KEY_UP:
			case B_UNMAPPED_KEY_DOWN:
			case B_UNMAPPED_KEY_UP:
			case B_MODIFIERS_CHANGED:
				forward_event(message, fView);
				return;
		}
		BWindow::DispatchMessage(message, handler);
	}

	virtual void WindowActivated(bool active)
	{
		if (active)
			fView->MakeFocus(true);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == kRefresh) {
			if (!fView->Refresh()) {
				const r5host_shared* shared = fView->Shared();
				ResizeTo(shared->width - 1, shared->height - 1);
			}
		} else
			BWindow::MessageReceived(message);
	}

private:
	ScreenView*	fView;
};


/*!	The largest of R5's modes whose window fits on the Renku screen, or
	R5HOST_MODE=WIDTHxHEIGHT.
*/
static void
default_mode(uint32* width, uint32* height)
{
	static const uint32 kModes[][2] = {
		{ 1280, 1024 }, { 1024, 768 }, { 800, 600 }, { 640, 480 }
	};
	const char* mode = getenv("R5HOST_MODE");
	unsigned w, h;
	if (mode != NULL && sscanf(mode, "%ux%u", &w, &h) == 2
		&& w >= 640 && w <= kMaxWidth && h >= 480 && h <= kMaxHeight) {
		*width = w;
		*height = h;
		return;
	}
	// Room for the window's tab and borders.
	BRect screen = BScreen().Frame();
	for (size_t i = 0; i < sizeof(kModes) / sizeof(kModes[0]); i++) {
		*width = kModes[i][0];
		*height = kModes[i][1];
		if (*width + 10 <= screen.Width() + 1
			&& *height + 32 <= screen.Height() + 1)
			return;
	}
}


/*!	Closing the window ends the R5 world: every team started from R5_ROOT. */
static void
stop_r5_world()
{
	const char* root = getenv("R5_ROOT");
	char prefix[B_PATH_NAME_LENGTH];
	snprintf(prefix, sizeof(prefix), "%s/", root != NULL ? root : "/boot/r5");
	size_t length = strlen(prefix);

	int32 cookie = 0;
	team_info info;
	while (get_next_team_info(&cookie, &info) == B_OK) {
		if (strncmp(info.args, prefix, length) == 0)
			kill_team(info.team);
	}
}


int
main()
{
	uint32 width, height;
	BApplication app("application/x-vnd.idumych-r5host");
	default_mode(&width, &height);

	uint32 bytesPerRow = kMaxWidth * 4;
	uint32 offset = B_PAGE_SIZE;
	size_t size = (offset + bytesPerRow * kMaxHeight + B_PAGE_SIZE - 1)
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
	shared->width = width;
	shared->height = height;
	shared->bytes_per_row = bytesPerRow;
	shared->offset = offset;
	shared->size = bytesPerRow * kMaxHeight;
	shared->magic = R5HOST_MAGIC;

	HostWindow* window = new HostWindow(shared);
	window->Show();
	BMessage refresh(kRefresh);
	BMessenger target(window);
	BMessageRunner runner(target, &refresh, 33333);
	app.Run();
	stop_r5_world();
	delete_area(area);
	return 0;
}
