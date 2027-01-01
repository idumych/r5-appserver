/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5host: shows the BeOS R5 app_server's screen in a Renku window. It owns
 * the frame buffer area that r5host.accelerant draws into.
 */

#include <Application.h>
#include <Bitmap.h>
#include <ByteOrder.h>
#include <Clipboard.h>
#include <Cursor.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Path.h>
#include <String.h>
#include <MessageRunner.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <InterfaceDefs.h>

#include "r5host.h"


// The frame buffer has room for the largest mode r5host.accelerant offers.
static const uint32 kMaxWidth = 1280, kMaxHeight = 1024;
static const uint32 kRefresh = 'rfsh';
static const uint32 kFromR5 = 'r5cl';

static port_id sClipToR5 = -1, sClipToRenku = -1;
static r5host_shared* sShared = NULL;
static r5host_drag* sDrag = NULL;


//!	Faster than Renku's memcmp, which goes byte by byte.
static bool
SameRow(const uint32* a, const uint32* b, uint32 count)
{
	uint32 i = 0;
	for (; i + 4 <= count; i += 4) {
		if (((a[i] ^ b[i]) | (a[i + 1] ^ b[i + 1]) | (a[i + 2] ^ b[i + 2])
				| (a[i + 3] ^ b[i + 3])) != 0)
			return false;
	}
	for (; i < count; i++) {
		if (a[i] != b[i])
			return false;
	}
	return true;
}


FrameMirror::FrameMirror(r5host_shared* shared)
	:
	fShared(shared),
	fBitmap(NULL),
	fShadow(NULL),
	fSpace(B_RGB32),
	fPaletteSerial(0),
	fBandCount(0)
{
}


FrameMirror::~FrameMirror()
{
	delete fBitmap;
	free(fShadow);
}


BRect
FrameMirror::Band(int32 index) const
{
	return BRect(0, fFirst[index], fBitmap->Bounds().right, fLast[index]);
}


//!	Row y changed: joins the last band if it is close, else starts one.
void
FrameMirror::AddRow(uint32 y)
{
	int32 row = (int32)y;
	if (fBandCount > 0 && (row - fLast[fBandCount - 1] <= 8
			|| fBandCount == kMaxBands)) {
		fLast[fBandCount - 1] = row;
		return;
	}
	fFirst[fBandCount] = fLast[fBandCount] = row;
	fBandCount++;
}


/*!	Copies R5's frame buffer. Returns false when R5 switched to another
	mode, after resizing the bitmap.
*/
bool
FrameMirror::Refresh(bool redrawAll)
{
	fBandCount = 0;
	uint32 width = fShared->width, height = fShared->height;
	bool same = fBitmap != NULL
		&& fBitmap->Bounds().IntegerWidth() + 1 == (int32)width
		&& fBitmap->Bounds().IntegerHeight() + 1 == (int32)height;
	if (!same) {
		delete fBitmap;
		fBitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32);
	}
	uint32 space = fShared->space != 0 ? fShared->space : B_RGB32;
	uint32 paletteSerial = fShared->palette_serial;
	bool redraw = !same || redrawAll || space != fSpace
		|| (space == B_CMAP8 && paletteSerial != fPaletteSerial);
	fSpace = space;
	fPaletteSerial = paletteSerial;
	if (space != B_RGB32)
		return RefreshConverted(width, height, redraw) && same;
	// Copy only the rows that changed: when R5 is idle, neither r5host
	// nor Renku's app_server does any work.
	const uint8* source = DisplayStart();
	uint8* target = (uint8*)fBitmap->Bits();
	for (uint32 y = 0; y < height; y++) {
		const uint8* from = source + y * fShared->bytes_per_row;
		uint8* to = target + y * fBitmap->BytesPerRow();
		if (!redraw && SameRow((const uint32*)from, (const uint32*)to, width))
			continue;
		memcpy(to, from, width * 4);
		AddRow(y);
	}
	return same;
}


/*!	15, 16 and 8 bit modes (BWindowScreen games): rows are compared
	with a copy of R5's last frame, and the changed ones converted. */
bool
FrameMirror::RefreshConverted(uint32 width, uint32 height, bool redraw)
{
	uint32 rowBytes = fShared->bytes_per_row;
	if (fShadow == NULL)
		fShadow = (uint8*)malloc(fShared->size);
	if (fShadow == NULL)
		return false;
	uint32 used = fSpace == B_CMAP8 ? width : width * 2;
	used = (used + 15) & ~15;
	const uint8* source = DisplayStart();
	for (uint32 y = 0; y < height; y++) {
		const uint8* from = source + y * rowBytes;
		uint8* shadow = fShadow + y * rowBytes;
		if (!redraw && SameRow((const uint32*)from,
				(const uint32*)shadow, used / 4))
			continue;
		memcpy(shadow, from, used);
		ConvertRow(shadow, (uint32*)((uint8*)fBitmap->Bits()
			+ y * fBitmap->BytesPerRow()), width);
		AddRow(y);
	}
	return true;
}


void
FrameMirror::ConvertRow(const uint8* from, uint32* to, uint32 width)
{
	if (fSpace == B_CMAP8) {
		const uint8* palette = fShared->palette;
		for (uint32 x = 0; x < width; x++) {
			const uint8* c = palette + from[x] * 3;
			to[x] = 0xff000000 | (c[0] << 16) | (c[1] << 8) | c[2];
		}
		return;
	}
	const uint16* pixels = (const uint16*)from;
	for (uint32 x = 0; x < width; x++) {
		uint32 p = pixels[x], r, g, b;
		if (fSpace == B_RGB16) {
			r = (p >> 11) & 31;
			g = (p >> 5) & 63;
			b = p & 31;
			g = (g << 2) | (g >> 4);
		} else {
			r = (p >> 10) & 31;
			g = (p >> 5) & 31;
			b = p & 31;
			g = (g << 3) | (g >> 2);
		}
		r = (r << 3) | (r >> 2);
		b = (b << 3) | (b >> 2);
		to[x] = 0xff000000 | (r << 16) | (g << 8) | b;
	}
}


//!	The shown part of R5's virtual screen (move_display_area).
const uint8*
FrameMirror::DisplayStart() const
{
	uint32 space = fShared->space != 0 ? fShared->space : B_RGB32;
	uint32 bytes = space == B_CMAP8 ? 1 : space == B_RGB32 ? 4 : 2;
	return (const uint8*)fShared + fShared->offset
		+ fShared->display_y * fShared->bytes_per_row
		+ fShared->display_x * bytes;
}


//!	R5's screen in the "BeOS R5" window.
class ScreenView : public BView {
public:
	ScreenView(BRect frame, FrameMirror* mirror)
		: BView(frame, "screen", B_FOLLOW_ALL, B_WILL_DRAW),
		fMirror(mirror)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	//!	Returns false when R5 switched to another mode.
	bool Refresh()
	{
		bool same = fMirror->Refresh();
		for (int32 i = 0; i < fMirror->CountBands(); i++)
			Invalidate(fMirror->Band(i));
		return same;
	}

	virtual void Draw(BRect updateRect)
	{
		DrawBitmap(fMirror->Bitmap(), updateRect, updateRect);
	}

	const r5host_shared* Shared() const { return fMirror->Shared(); }
	bool Changed() const { return fMirror->Changed(); }

private:
	FrameMirror*	fMirror;
};


/*!	Sends mouse and keyboard messages for the screen view to the R5
	input_server's r5host_input add-on, through a port.
*/
static port_id
input_port()
{
	static port_id port = -1;
	if (port < 0)
		port = create_port(64, R5HOST_INPUT_PORT);
	return port;
}


/*!	A pointer event of r5host's own for R5: x, y 0..1 across the screen. */
void
send_pointer(uint32 what, float x, float y, int32 buttons)
{
	r5host_event event;
	memset(&event, 0, sizeof(event));
	event.what = what;
	event.when = system_time();
	event.x = x;
	event.y = y;
	event.buttons = buttons;
	event.modifiers = modifiers();
	write_port_etc(input_port(), R5HOST_EVENT_CODE, &event, sizeof(event),
		B_RELATIVE_TIMEOUT, 0);
}


r5host_event
forward_event(BMessage* message, BView* view, BPoint origin)
{
	port_id port = input_port();
	r5host_event event;
	memset(&event, 0, sizeof(event));
	event.what = message->what;
	event.when = system_time();
	message->FindInt64("when", &event.when);

	BPoint where;
	if (message->FindPoint("be:view_where", &where) == B_OK
		|| message->FindPoint("where", &where) == B_OK) {
		if (message->HasPoint("be:view_where"))
			where = view->ConvertToScreen(where);
		where -= origin;
		event.x = where.x / sShared->width;
		event.y = where.y / sShared->height;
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
	if (port >= 0) {
		write_port_etc(port, R5HOST_EVENT_CODE, &event, sizeof(event),
			B_RELATIVE_TIMEOUT, 0);
	}
	return event;
}


/*!	Files dropped at x, y (0..1 across R5's screen): to the r5host_input
	add-on, which drops them in R5 there. */
void
drop_to_r5(BMessage* message, float x, float y)
{
	port_id port = find_port(R5HOST_DROP_PORT);
	if (port < 0)
		return;
	size_t size = sizeof(r5host_drop)
		+ R5HOST_DROP_MAX * sizeof(r5host_drop_entry);
	uint8* buffer = (uint8*)calloc(1, size);
	if (buffer == NULL)
		return;
	r5host_drop* drop = (r5host_drop*)buffer;
	r5host_drop_entry* entries = (r5host_drop_entry*)(drop + 1);
	drop->x = x;
	drop->y = y;
	drop->modifiers = modifiers();
	entry_ref ref;
	for (int32 i = 0; drop->count < R5HOST_DROP_MAX
			&& message->FindRef("refs", i, &ref) == B_OK; i++) {
		if (ref.name == NULL)
			continue;
		r5host_drop_entry& entry = entries[drop->count++];
		entry.device = ref.device;
		entry.directory = ref.directory;
		strlcpy(entry.name, ref.name, sizeof(entry.name));
	}
	if (drop->count > 0) {
		write_port_etc(port, R5HOST_DROP_CODE, buffer, sizeof(r5host_drop)
			+ drop->count * sizeof(r5host_drop_entry), B_RELATIVE_TIMEOUT,
			1000000);
	}
	free(buffer);
}


/*!	R5's hardware cursor (r5host.accelerant) as a Renku cursor. AND/XOR
	masks as R5's app_server sends them: 0/0 white, 0/1 black, 1/0
	transparent, 1/1 inverted (shown black). */
BCursor*
make_r5_cursor(const r5host_shared* shared)
{
	uint8 data[68];
	memset(data, 0, sizeof(data));
	data[0] = 16;
	data[1] = 1;
	if (shared->cursor_visible) {
		data[2] = shared->cursor_hot_y;
		data[3] = shared->cursor_hot_x;
		for (int i = 0; i < 32; i++) {
			uint8 andBits = shared->cursor_and[i];
			uint8 xorBits = shared->cursor_xor[i];
			data[4 + i] = xorBits;
			data[36 + i] = ~andBits | xorBits;
		}
	}
	return new BCursor(data);
}


//!	Command+Shift+S switches between the window and seamless mode.
bool
is_toggle_key(BMessage* message)
{
	if (message->what != B_KEY_DOWN && message->what != B_KEY_UP)
		return false;
	int32 mods = 0, raw = 0;
	message->FindInt32("modifiers", &mods);
	message->FindInt32("raw_char", &raw);
	return (mods & (B_COMMAND_KEY | B_SHIFT_KEY | B_CONTROL_KEY
			| B_OPTION_KEY)) == (B_COMMAND_KEY | B_SHIFT_KEY)
		&& (raw == 's' || raw == 'S');
}


//!	r5host's settings: "seamless 0|1" in ~/config/settings/r5host_settings.
static void
settings_path(char* path, size_t size)
{
	BPath settings;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settings) == B_OK)
		snprintf(path, size, "%s/r5host_settings", settings.Path());
	else
		strlcpy(path, "/boot/home/config/settings/r5host_settings", size);
}


/*!	Reads "seamless 0|1" and "seamless_frame auto|renku|r5";
	R5HOST_SEAMLESS and R5HOST_SEAMLESS_FRAME override them. */
static void
load_seamless_settings(bool* seamless, int32* frame)
{
	*seamless = false;
	*frame = Seamless::kFrameAuto;
	char path[B_PATH_NAME_LENGTH];
	settings_path(path, sizeof(path));
	FILE* file = fopen(path, "r");
	if (file != NULL) {
		char line[128], name[32];
		int value;
		while (fgets(line, sizeof(line), file) != NULL) {
			if (sscanf(line, "seamless_frame %31s", name) == 1)
				*frame = Seamless::FrameModeFor(name);
			else if (sscanf(line, "seamless %d", &value) == 1)
				*seamless = value != 0;
		}
		fclose(file);
	}
	const char* env = getenv("R5HOST_SEAMLESS");
	if (env != NULL)
		*seamless = atoi(env) != 0;
	env = getenv("R5HOST_SEAMLESS_FRAME");
	if (env != NULL)
		*frame = Seamless::FrameModeFor(env);
}


static void
save_seamless_settings(bool seamless, int32 frame)
{
	char path[B_PATH_NAME_LENGTH];
	settings_path(path, sizeof(path));
	FILE* file = fopen(path, "w");
	if (file == NULL)
		return;
	fprintf(file, "seamless %d\nseamless_frame %s\n", seamless ? 1 : 0,
		Seamless::FrameModeName(frame));
	fclose(file);
}


class HostWindow : public BWindow {
public:
	HostWindow(r5host_shared* shared, bool seamless, int32 frame)
		: BWindow(BRect(0, 0, shared->width - 1, shared->height - 1), "BeOS R5",
			B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| B_QUIT_ON_WINDOW_CLOSE),
		fMirror(shared),
		fSeamless(&fMirror),
		fWantSeamless(seamless),
		fFrameMode(frame),
		fWaited(0),
		fIdle(0),
		fTick(0),
		fCursorSerial(0),
		fDragSerial(0),
		fDragging(false),
		fOutsideLogged(false),
		fDownX(0),
		fDownY(0)
	{
		fSeamless.SetFrameMode(frame);
		// Exactly R5's screen: no menu bar (Command+Shift+S switches modes).
		fView = new ScreenView(Bounds(), &fMirror);
		AddChild(fView);

		// R5's app_server draws its own cursor: hide Renku's over the view.
		static const uint8 kBlank[68] = { 16, 1, 0, 0 };
		BCursor blank(kBlank);
		fView->SetViewCursor(&blank);
		Place();
	}

	//!	Centres the window, keeping its tab and left border on screen.
	void Place()
	{
		CenterOnScreen();
		BRect frame = Frame();
		MoveTo(frame.left < 5 ? 5 : frame.left,
			frame.top < 28 ? 28 : frame.top);
	}

	//!	Where R5's screen starts on Renku's.
	BPoint Origin() const
	{
		return fView->ConvertToScreen(B_ORIGIN);
	}

	virtual void DispatchMessage(BMessage* message, BHandler* handler)
	{
		if (is_toggle_key(message)) {
			if (message->what == B_KEY_DOWN)
				PostMessage(kToggleSeamless);
			return;
		}
		switch (message->what) {
			case B_MOUSE_DOWN:
			{
				fView->SetMouseEventMask(B_POINTER_EVENTS,
					B_NO_POINTER_HISTORY);
				fIdle = 0;
				fDragging = false;
				r5host_event event = forward_event(message, fView, Origin());
				fDownX = event.x;
				fDownY = event.y;
				return;
			}
			case B_MOUSE_MOVED:
				fIdle = 0;
				if (!DragOut(message))
					forward_event(message, fView, Origin());
				return;
			case B_MOUSE_UP:
				fIdle = 0;
				if (fDragging) {
					fDragging = false;
					return;
				}
				forward_event(message, fView, Origin());
				return;
			case B_MOUSE_WHEEL_CHANGED:
				fIdle = 0;
				forward_event(message, fView, Origin());
				return;
			case B_KEY_DOWN:
			case B_KEY_UP:
			case B_UNMAPPED_KEY_DOWN:
			case B_UNMAPPED_KEY_UP:
			case B_MODIFIERS_CHANGED:
				fIdle = 0;
				forward_event(message, fView, Origin());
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
		if (message->what == B_CLIPBOARD_CHANGED) {
			ClipboardToR5();
			return;
		}
		if (message->what == kFromR5) {
			ClipboardFromR5(message);
			return;
		}
		if (message->WasDropped() && message->HasRef("refs")) {
			DropToR5(message);
			return;
		}
		if (message->what == kToggleSeamless) {
			// "on" (bool) sets the mode, without it the mode switches;
			// "frame" (auto, renku, r5) sets who draws the frames.
			const char* frame = NULL;
			if (message->FindString("frame", &frame) == B_OK) {
				fFrameMode = Seamless::FrameModeFor(frame);
				fSeamless.SetFrameMode(fFrameMode);
				save_seamless_settings(fWantSeamless, fFrameMode);
			}
			bool on;
			if (message->FindBool("on", &on) != B_OK)
				on = frame != NULL ? fWantSeamless : !fWantSeamless;
			if (on == fWantSeamless)
				return;
			fWantSeamless = on;
			save_seamless_settings(fWantSeamless, fFrameMode);
			if (fWantSeamless)
				StartSeamless();
			else
				StopSeamless();
			return;
		}
		if (message->what == kRefresh) {
			if (fSeamless.IsRunning()) {
				// After a second without changes, look at the frame 8
				// times a second instead of 30; the window list always.
				bool look = fIdle <= 30 || (++fTick & 3) == 0;
				fIdle = fSeamless.Tick(look) ? 0 : fIdle + 1;
				return;
			}
			if (fWantSeamless && (++fWaited % 10) == 0)
				StartSeamless();
			if (IsHidden() && !fSeamless.IsRunning() && fWaited > 600) {
				// r5windows never came: show R5 in the window.
				fprintf(stderr, "r5host: no R5 window list, no seamless "
					"mode\n");
				Show();
			}
			UpdateCursor();
			// After a second without changes or input, look 8 times a
			// second instead of 30.
			if (fIdle > 30 && (++fTick & 3) != 0)
				return;
			bool sameMode = fView->Refresh();
			fIdle = fView->Changed() ? 0 : fIdle + 1;
			if (!sameMode)
				FitMode();
		} else
			BWindow::MessageReceived(message);
	}

	void FitMode()
	{
		const r5host_shared* shared = fView->Shared();
		if (Bounds().Width() + 1 == shared->width
			&& Bounds().Height() + 1 == shared->height)
			return;
		ResizeTo(shared->width - 1, shared->height - 1);
		Place();
	}

	void StartSeamless()
	{
		if (fSeamless.IsRunning() || !fSeamless.Available()
			|| !fSeamless.Start())
			return;
		fWaited = 0;
		if (!IsHidden())
			Hide();
	}

	void StopSeamless()
	{
		if (fSeamless.IsRunning())
			fSeamless.Stop();
		fMirror.Refresh(true);
		FitMode();
		fView->Invalidate();
		fCursorSerial = 0;
		if (IsHidden())
			Show();
		Activate();
	}

	virtual bool QuitRequested()
	{
		fSeamless.SetQuitting();
		if (fSeamless.IsRunning())
			fSeamless.Stop();
		return BWindow::QuitRequested();
	}

	/*!	R5's hardware cursor (r5host.accelerant) as the Renku pointer over the
		view. AND/XOR masks as R5's app_server sends them: 0/0 white, 0/1
		black, 1/0 transparent, 1/1 inverted (shown black). */
	void UpdateCursor()
	{
		const r5host_shared* shared = fView->Shared();
		uint32 serial = shared->cursor_serial;
		if (serial == fCursorSerial)
			return;
		fCursorSerial = serial;
		BCursor* cursor = make_r5_cursor(shared);
		fView->SetViewCursor(cursor);
		delete cursor;
	}

	/*!	The pointer left the window with a button held while an R5 program
		drags files (r5run records them in sDrag): starts a Renku drag of
		them, so Renku's Tracker copies or moves them on a drop. R5's own
		drag then ends where it started: r5host sends R5 the button-up at
		the mouse-down point (a drop on the source does nothing) and keeps
		the pointer from R5 until the Renku drag's button goes up.
		Returns true when the event is not for R5. */
	bool DragOut(BMessage* message)
	{
		int32 buttons = 0;
		BPoint where;
		message->FindInt32("buttons", &buttons);
		if (fDragging) {
			if (buttons == 0)
				fDragging = false;
			return true;
		}
		if (buttons == 0 || sDrag == NULL
			|| message->FindPoint("be:view_where", &where) != B_OK
			|| fView->Bounds().Contains(where)) {
			fOutsideLogged = false;
			return false;
		}
		uint32 serial = atomic_get((int32*)&sDrag->serial);
		int32 count = sDrag->count;
		bigtime_t age = system_time() - sDrag->when;
		if (serial == fDragSerial || count <= 0 || count > R5HOST_DRAG_MAX
			|| age > 30000000) {
			if (!fOutsideLogged) {
				fprintf(stderr, "r5host: out of the window with buttons %#x: "
					"no new R5 drag (serial %u, last %u, count %d, age %lld "
					"ms)\n", (unsigned)buttons, (unsigned)serial,
					(unsigned)fDragSerial, (int)count,
					(long long)(age / 1000));
				fOutsideLogged = true;
			}
			return false;
		}
		fDragSerial = serial;
		BMessage drag(B_SIMPLE_DATA);
		for (int32 i = 0; i < count; i++) {
			char path[R5HOST_DRAG_PATH];
			strlcpy(path, sDrag->paths[i], sizeof(path));
			entry_ref ref;
			if (get_ref_for_path(path, &ref) == B_OK)
				drag.AddRef("refs", &ref);
			else
				fprintf(stderr, "r5host: drag: no entry for %s\n", path);
		}
		if (!drag.HasRef("refs"))
			return false;
		drag.AddInt32("be:actions", B_COPY_TARGET);
		drag.AddInt32("be:actions", B_MOVE_TARGET);
		BPoint offset(8, 8);
		fView->DragMessage(&drag, BRect(where - offset, where + offset));
		fprintf(stderr, "r5host: drag of %d file(s) out of R5 to Renku "
			"(serial %u)\n", (int)count, (unsigned)serial);
		// End R5's drag on its source.
		send_pointer(B_MOUSE_MOVED, fDownX, fDownY, buttons);
		send_pointer(B_MOUSE_UP, fDownX, fDownY, 0);
		fDragging = true;
		return true;
	}

	//!	Files dropped on the window: to the r5host_input add-on, which drops
	//	them in R5 at the same point.
	void DropToR5(BMessage* message)
	{
		BPoint where = message->DropPoint() - Origin();
		drop_to_r5(message, where.x / fView->Shared()->width,
			where.y / fView->Shared()->height);
		Activate();
	}

	//!	Renku's clipboard changed: send its text to R5, unless it came from R5.
	void ClipboardToR5()
	{
		const void* data;
		ssize_t length;
		BString text;
		if (!be_clipboard->Lock())
			return;
		BMessage* clip = be_clipboard->Data();
		bool found = clip != NULL && clip->FindData("text/plain", B_MIME_TYPE,
			&data, &length) == B_OK && length <= R5HOST_CLIP_MAX;
		if (found)
			text.SetTo((const char*)data, length);
		be_clipboard->Unlock();
		if (!found || text == fLastFromR5)
			return;
		write_port_etc(sClipToR5, R5HOST_CLIP_CODE, text.String(),
			text.Length(), B_RELATIVE_TIMEOUT, 100000);
	}

	//!	Text copied in R5: put it into Renku's clipboard.
	void ClipboardFromR5(BMessage* message)
	{
		const void* data;
		ssize_t length;
		if (message->FindData("text", B_RAW_TYPE, &data, &length) != B_OK)
			return;
		fLastFromR5.SetTo((const char*)data, length);
		if (!be_clipboard->Lock())
			return;
		be_clipboard->Clear();
		be_clipboard->Data()->AddData("text/plain", B_MIME_TYPE, data, length);
		be_clipboard->Commit();
		be_clipboard->Unlock();
	}

private:
	FrameMirror	fMirror;
	Seamless	fSeamless;
	bool		fWantSeamless;
	int32		fFrameMode;
	int32		fWaited;
	BString		fLastFromR5;
	ScreenView*	fView;
	int32		fIdle;
	uint32		fTick;
	uint32		fCursorSerial;
	uint32		fDragSerial;
	bool		fDragging;
	bool		fOutsideLogged;
	float		fDownX, fDownY;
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


/*!	Reads text the r5host_input add-on sends from R5's clipboard. */
static int32
clipboard_reader(void* data)
{
	BMessenger target(*(BMessenger*)data);
	char* buffer = (char*)malloc(R5HOST_CLIP_MAX);
	if (buffer == NULL)
		return B_NO_MEMORY;
	while (true) {
		int32 code;
		ssize_t length = read_port(sClipToRenku, &code, buffer,
			R5HOST_CLIP_MAX);
		if (length == B_INTERRUPTED)
			continue;
		if (length < 0)
			break;
		if (code != R5HOST_CLIP_CODE)
			continue;
		BMessage message(kFromR5);
		message.AddData("text", B_RAW_TYPE, buffer, length);
		target.SendMessage(&message);
	}
	free(buffer);
	return B_OK;
}


/*!	Seeds R5's app_server settings with this mode if there are none, so
	that the first boot doesn't come up at R5's default 640x480. The format
	is the one R5's app_server writes (ReadSettings/WriteSettings); the
	timing matches r5host.accelerant's make_mode().
*/
static void
seed_app_server_settings(uint32 width, uint32 height)
{
	const char* root = getenv("R5_ROOT");
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/home/config/settings/app_server_settings",
		root != NULL ? root : "/boot/r5");
	if (access(path, F_OK) == 0)
		return;
	FILE* file = fopen(path, "w");
	if (file == NULL)
		return;
	fprintf(file, "Device /dev/graphics/r5host\nWorkspaces 9 {\n");
	for (int i = 0; i < 32; i++) {
		fprintf(file, "\tWorkspace %d {\n"
			"\t\ttiming %lu  %lu %lu %lu %lu  %lu %lu %lu %lu  0x00000000\n"
			"\t\tcolorspace 0x00000008\n"
			"\t\tvirtual %lu %lu\n"
			"\t\tflags 0x00000008\n"
			"\t\tcolor 336698\n"
			"\t}\n", i,
			(unsigned long)(width * height * 60 / 1000),
			(unsigned long)width, (unsigned long)width + 8,
			(unsigned long)width + 16, (unsigned long)width + 24,
			(unsigned long)height, (unsigned long)height + 1,
			(unsigned long)height + 2, (unsigned long)height + 3,
			(unsigned long)width, (unsigned long)height);
	}
	fprintf(file, "}\nInterface {\n\tScrollbars {\n\t\tproportional 1\n"
		"\t\tarrows 2\n\t\tknobtype 1\n\t\tknobsize 15\n\t}\n"
		"\tOptions {\n\t\tffm 0\n\t\tdecor 0\n\t}\n}\n");
	fclose(file);
}


/*!	Writes Renku's current key map as R5's (R5_ROOT/.../Key_map), which R5's
	input_server reads at start: the file format is the same (key_map in
	32-bit big-endian words, then the size of the characters and the
	characters). Typed text doesn't depend on it, r5host forwards Renku's
	bytes, but R5 programs that read the key map (Keymap, get_key_map())
	then see Renku's layout.
*/
static void
seed_key_map()
{
	key_map* keys;
	char* chars;
	get_key_map(&keys, &chars);
	if (keys == NULL || chars == NULL) {
		free(keys);
		free(chars);
		return;
	}
	// get_key_map() doesn't give the size of chars: the end of the last
	// string any map or dead key table points to.
	ssize_t charsSize = 0;
	const int32* maps[] = { keys->control_map, keys->option_caps_shift_map,
		keys->option_caps_map, keys->option_shift_map, keys->option_map,
		keys->caps_shift_map, keys->caps_map, keys->shift_map,
		keys->normal_map };
	for (uint32 m = 0; m < sizeof(maps) / sizeof(maps[0]); m++) {
		for (int k = 0; k < 128; k++) {
			int32 offset = maps[m][k];
			if (offset >= 0 && offset + 1 + (uint8)chars[offset] > charsSize)
				charsSize = offset + 1 + (uint8)chars[offset];
		}
	}
	const int32* deadKeys[] = { keys->acute_dead_key, keys->grave_dead_key,
		keys->circumflex_dead_key, keys->dieresis_dead_key,
		keys->tilde_dead_key };
	for (uint32 d = 0; d < sizeof(deadKeys) / sizeof(deadKeys[0]); d++) {
		for (int k = 0; k < 32; k++) {
			int32 offset = deadKeys[d][k];
			if (offset >= 0 && offset + 1 + (uint8)chars[offset] > charsSize)
				charsSize = offset + 1 + (uint8)chars[offset];
		}
	}

	const char* root = getenv("R5_ROOT");
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/home/config/settings/Key_map",
		root != NULL ? root : "/boot/r5");
	FILE* file = fopen(path, "w");
	if (file != NULL) {
		uint32* words = (uint32*)keys;
		for (uint32 i = 0; i < sizeof(key_map) / sizeof(uint32); i++) {
			uint32 word = B_HOST_TO_BENDIAN_INT32(words[i]);
			fwrite(&word, sizeof(word), 1, file);
		}
		uint32 size = B_HOST_TO_BENDIAN_INT32((uint32)charsSize);
		fwrite(&size, sizeof(size), 1, file);
		fwrite(chars, charsSize, 1, file);
		fclose(file);
	}
	free(keys);
	free(chars);
}


/*!	Is this team an R5 program? On 32-bit Renku R5 programs run directly
	("R5_ROOT/beos/..."), on 64-bit Renku under r5run ("…/r5run R5_ROOT/…").
*/
static bool
is_r5_team(const char* args, const char* prefix)
{
	size_t length = strlen(prefix);
	if (strncmp(args, prefix, length) == 0)
		return true;
	const char* space = strchr(args, ' ');
	if (space == NULL || space - args < 5
		|| strncmp(space - 5, "r5run", 5) != 0)
		return false;
	return strncmp(space + 1, prefix, length) == 0;
}


/*!	Closing the window ends the R5 world: every team started from R5_ROOT. */
static void
stop_r5_world()
{
	const char* root = getenv("R5_ROOT");
	char prefix[B_PATH_NAME_LENGTH];
	snprintf(prefix, sizeof(prefix), "%s/", root != NULL ? root : "/boot/r5");

	int32 cookie = 0;
	team_info info;
	while (get_next_team_info(&cookie, &info) == B_OK) {
		if (is_r5_team(info.args, prefix))
			kill_team(info.team);
	}
}


//!	Quitting r5host (Deskbar's Quit) closes the seamless windows too.
class R5HostApp : public BApplication {
public:
	R5HostApp() : BApplication("application/x-vnd.idumych-r5host") {}

	virtual bool QuitRequested()
	{
		Seamless::SetQuitting();
		return BApplication::QuitRequested();
	}

	//!	'r5sl' (optional bool "on") from scripts: to the "BeOS R5" window.
	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == kToggleSeamless && fHost.IsValid()) {
			fHost.SendMessage(message);
			return;
		}
		BApplication::MessageReceived(message);
	}

	BMessenger	fHost;
};


int
main()
{
	uint32 width, height;
	R5HostApp app;
	default_mode(&width, &height);
	seed_app_server_settings(width, height);
	seed_key_map();

	// Room for the largest window mode and for seamless mode, where R5's
	// screen has the size of Renku's.
	BRect screen = BScreen().Frame();
	uint32 screenWidth = screen.IntegerWidth() + 1;
	uint32 screenHeight = screen.IntegerHeight() + 1;
	uint32 maxWidth = max_c(kMaxWidth, screenWidth);
	uint32 maxHeight = max_c(kMaxHeight, screenHeight);
	uint32 bytesPerRow = maxWidth * 4;
	uint32 offset = B_PAGE_SIZE;
	size_t size = (offset + bytesPerRow * maxHeight + B_PAGE_SIZE - 1)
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
	sShared = shared;
	shared->width = width;
	shared->height = height;
	shared->bytes_per_row = bytesPerRow;
	shared->offset = offset;
	shared->size = bytesPerRow * maxHeight;
	shared->seamless_width = screenWidth;
	shared->seamless_height = screenHeight;
	shared->space = B_RGB32;
	shared->magic = R5HOST_MAGIC;

	// Drags out of R5 (r5host_shared.h): written by r5run, read here.
	void* dragAddress;
	area_id dragArea = create_area(R5HOST_DRAG_AREA, &dragAddress,
		B_ANY_ADDRESS, (sizeof(r5host_drag) + B_PAGE_SIZE - 1)
			& ~(size_t)(B_PAGE_SIZE - 1),
		B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (dragArea >= 0) {
		sDrag = (r5host_drag*)dragAddress;
		sDrag->magic = R5HOST_DRAG_MAGIC;
	}

	// In seamless mode the window stays hidden (its thread runs) until the
	// R5 window list is there.
	bool seamless;
	int32 frame;
	load_seamless_settings(&seamless, &frame);
	HostWindow* window = new HostWindow(shared, seamless, frame);
	if (seamless)
		window->Hide();
	window->Show();

	input_port();
		// now, so that R5's input add-on finds it at once
	sClipToR5 = create_port(8, R5HOST_CLIP_TO_R5_PORT);
	sClipToRenku = create_port(8, R5HOST_CLIP_TO_RENKU_PORT);
	static BMessenger windowMessenger(window);
	Seamless::SetHost(windowMessenger);
	app.fHost = windowMessenger;
	be_clipboard->StartWatching(windowMessenger);
	resume_thread(spawn_thread(clipboard_reader, "clipboard from R5",
		B_NORMAL_PRIORITY, &windowMessenger));
	window->PostMessage(B_CLIPBOARD_CHANGED);
		// R5 starts with what Renku's clipboard holds
	BMessage refresh(kRefresh);
	BMessenger target(window);
	BMessageRunner runner(target, &refresh, 33333);
	app.Run();
	delete_port(sClipToRenku);
	delete_port(sClipToR5);
	stop_r5_world();
	if (dragArea >= 0)
		delete_area(dragArea);
	delete_area(area);
	return 0;
}
