/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Seamless mode: each visible R5 window is a borderless Renku window at the
 * same place (R5's screen has the size of Renku's), showing that part of
 * R5's frame buffer, R5's own tab and border included. The window list and
 * the requests back to R5 go through the "r5host windows" area, which the
 * R5 program r5windows keeps (r5host_shared.h).
 *
 * Built by gcc 2.95 on 32-bit Renku too: no C++11.
 */

#include "r5host.h"

#include <Application.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <Cursor.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#ifndef B_TRANSPARENT_WINDOW
#	define B_TRANSPARENT_WINDOW	0x80000000	// RenkuOS
#endif

// RenkuOS: is the desktop built by a compositor? Weak, for Renku builds
// without it (then: no).
extern "C" bool is_composited_desktop() __attribute__((weak));


static bool sQuitting = false;
static BMessenger sHost;
	// the "BeOS R5" window, for Command+Shift+S

static const uint32 kMoveFlags = B_NOT_MOVABLE | B_NOT_CLOSABLE
	| B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE | B_NOT_RESIZABLE
	| B_NOT_H_RESIZABLE | B_NOT_V_RESIZABLE;


//!	Draws its window's part of R5's screen.
class SeamlessView : public BView {
public:
	SeamlessView(BRect frame, FrameMirror* mirror)
		: BView(frame, "r5 window", B_FOLLOW_ALL, B_WILL_DRAW),
		fMirror(mirror),
		fShaped(false)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	/*!	On a composited desktop with R5's frame: only the frame and the tab
		are drawn; the rest stays clear (see-through, clicks go behind). In
		window coordinates. */
	void SetShape(BRect body, BRect tab)
	{
		fShaped = true;
		fBody = body;
		fTab = tab;
	}

	virtual void Draw(BRect updateRect)
	{
		if (!fShaped) {
			DrawPart(updateRect);
			return;
		}
		DrawPart(updateRect & fBody);
		if (fTab.IsValid())
			DrawPart(updateRect & fTab);
	}

	void DrawPart(BRect rect)
	{
		BBitmap* bitmap = fMirror->Bitmap();
		if (bitmap == NULL || !rect.IsValid())
			return;
		BPoint origin = Window()->Frame().LeftTop();
		BRect source = rect.OffsetByCopy(origin);
		// Outside R5's screen (a smaller mode while switching): black.
		BRect inside = source & bitmap->Bounds();
		if (inside != source) {
			SetHighColor(0, 0, 0);
			FillRect(rect);
		}
		if (!inside.IsValid())
			return;
		DrawBitmap(bitmap, inside,
			inside.OffsetByCopy(-origin.x, -origin.y));
	}

private:
	FrameMirror*	fMirror;
	bool			fShaped;
	BRect			fBody, fTab;
};


/*!	A Renku window for an R5 window. With Renku's frame it covers R5's
	content area and Renku's decorator draws the tab and border (moving,
	resizing, zooming, closing and minimizing there go to R5); with R5's
	frame it is borderless and covers what R5 draws, tab included. */
class SeamlessWindow : public BWindow {
public:
	SeamlessWindow(Seamless* owner, const r5host_window& info, BRect frame,
		window_look look, bool listed, uint32 flags, bool renkuFrame)
		: BWindow(frame, info.title, look,
			listed ? B_NORMAL_WINDOW_FEEL : B_FLOATING_APP_WINDOW_FEEL,
			B_WILL_ACCEPT_FIRST_CLICK | (listed ? 0 : B_AVOID_FOCUS)
				| (renkuFrame ? (flags & kMoveFlags)
					: (flags & B_NOT_CLOSABLE) | B_NOT_RESIZABLE
						| B_NOT_ZOOMABLE),
			B_ALL_WORKSPACES),
		fOwner(owner),
		fToken(info.token),
		fListed(listed),
		fRenkuFrame(renkuFrame),
		fFootprint(frame),
		fFromR5(false),
		fMinimized(false),
		fR5Minimized(false),
		fPending(false),
		fClosing(false),
		fUserUntil(0),
		fCreated(system_time())
	{
		fR5Frame.Set(info.frame_left, info.frame_top, info.frame_right,
			info.frame_bottom);
		fView = new SeamlessView(Bounds(), owner->Mirror());
		AddChild(fView);
		strlcpy(fTitle, info.title, sizeof(fTitle));
	}

	int32 Token() const { return fToken; }
	bool Listed() const { return fListed; }
	bool RenkuFrame() const { return fRenkuFrame; }
	BRect Footprint() const { return fFootprint; }
	bool IsMinimizedHere() const { return fMinimized; }
	bool HasPending() const { return fPending; }
	//!	Quits without telling R5 (a minimized window is restored first).
	void Close()
	{
		fClosing = true;
		Quit();
	}
	SeamlessView* View() const { return fView; }

	//!	Follows R5: title, place, minimized. Call with the window locked.
	void Update(const r5host_window& info, BRect frame)
	{
		fR5Frame.Set(info.frame_left, info.frame_top, info.frame_right,
			info.frame_bottom);
		if (strcmp(fTitle, info.title) != 0) {
			strlcpy(fTitle, info.title, sizeof(fTitle));
			SetTitle(fTitle);
		}
		// While the user moves or resizes it here, R5 lags behind.
		if (frame != fFootprint && !fPending && system_time() > fUserUntil) {
			if (frame.LeftTop() != fFootprint.LeftTop())
				MoveTo(frame.LeftTop());
			if (frame.Width() != fFootprint.Width()
				|| frame.Height() != fFootprint.Height())
				ResizeTo(frame.Width(), frame.Height());
			fFootprint = frame;
			fView->Invalidate();
		}
		bool minimized = info.minimized != 0;
		if (minimized != fR5Minimized) {
			fR5Minimized = minimized;
			if (minimized != fMinimized) {
				fFromR5 = true;
				Minimize(minimized);
				fFromR5 = false;
			}
		}
	}

	//!	Sends a move or resize made here to R5. Call with the window locked.
	void FlushPending()
	{
		if (!fPending || fOwner->Outstanding() > R5HOST_REQUESTS_MAX / 2)
			return;
		BRect frame = Frame();
		BRect wanted = frame;
		if (!fRenkuFrame) {
			// R5's frame: the footprint moved, R5's frame by as much.
			wanted = fR5Frame.OffsetByCopy(frame.left - fFootprint.left,
				frame.top - fFootprint.top);
		}
		fPending = false;
		fUserUntil = system_time() + 500000;
		fFootprint = frame;
		fOwner->Request(R5HOST_REQUEST_MOVE_RESIZE, fToken,
			(int32)wanted.left, (int32)wanted.top, (int32)wanted.right,
			(int32)wanted.bottom);
	}

	virtual void DispatchMessage(BMessage* message, BHandler* handler)
	{
		switch (message->what) {
			case B_MOUSE_DOWN:
				// The click goes to R5 (which raises its window there) and
				// activates this one: Renku doesn't with first clicks.
				if (fListed && !IsActive())
					Activate();
				fView->SetMouseEventMask(B_POINTER_EVENTS,
					B_NO_POINTER_HISTORY);
				// fall through
			case B_MOUSE_MOVED:
			case B_MOUSE_UP:
			case B_MOUSE_WHEEL_CHANGED:
			case B_UNMAPPED_KEY_DOWN:
			case B_UNMAPPED_KEY_UP:
			case B_MODIFIERS_CHANGED:
				forward_event(message, fView, B_ORIGIN);
				return;
			case B_KEY_DOWN:
			case B_KEY_UP:
				if (is_toggle_key(message)) {
					if (message->what == B_KEY_DOWN)
						sHost.SendMessage(kToggleSeamless);
					return;
				}
				forward_event(message, fView, B_ORIGIN);
				return;
		}
		BWindow::DispatchMessage(message, handler);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->WasDropped() && message->HasRef("refs")) {
			const r5host_shared* shared = fOwner->Mirror()->Shared();
			BPoint where = message->DropPoint();
			drop_to_r5(message, where.x / shared->width,
				where.y / shared->height);
			return;
		}
		BWindow::MessageReceived(message);
	}

	//!	Clicked, or activated from Renku's Deskbar: R5 activates it too.
	virtual void WindowActivated(bool active)
	{
		if (!active || !fListed)
			return;
		fView->MakeFocus(true);
		if (system_time() - fCreated < 500000) {
			// Renku activates a window it shows: not the user's doing.
			return;
		}
		if (fMinimized) {
			// Deskbar brings back a minimized window by activating it.
			fMinimized = false;
			if (!fFromR5)
				fOwner->Request(R5HOST_REQUEST_RESTORE, fToken);
			return;
		}
		if (!fOwner->IsR5Active(fToken))
			fOwner->Request(R5HOST_REQUEST_ACTIVATE, fToken);
	}

	//!	Minimized or restored from Renku's Deskbar, or following R5.
	virtual void Minimize(bool minimize)
	{
		if (!fFromR5 && !fClosing && minimize != fMinimized) {
			fOwner->Request(minimize ? R5HOST_REQUEST_MINIMIZE
				: R5HOST_REQUEST_RESTORE, fToken);
		}
		fMinimized = minimize;
		BWindow::Minimize(minimize);
	}

	/*!	Moved or resized on the Renku side (Renku's tab and border, zoom,
		scripting; R5's own changes come from Update(), which sets
		fFootprint first): R5 follows, from FlushPending(). */
	virtual void FrameMoved(BPoint where)
	{
		if (where == Frame().LeftTop())
			UserChanged();
	}

	virtual void FrameResized(float width, float height)
	{
		if (width == Frame().Width() && height == Frame().Height())
			UserChanged();
	}

	void UserChanged()
	{
		if (Frame() == fFootprint)
			return;	// ours
		fPending = true;
		FlushPending();
	}

	//!	Closed from Renku: R5 closes it, as with its close box.
	virtual bool QuitRequested()
	{
		if (Seamless::Quitting() || fClosing)
			return true;
		fOwner->Request(R5HOST_REQUEST_CLOSE, fToken);
		return false;
	}

private:
	Seamless*		fOwner;
	int32			fToken;
	bool			fListed;
	bool			fRenkuFrame;
	BRect			fFootprint;		// this window's frame, as last set
	BRect			fR5Frame;		// R5's content frame
	bool			fFromR5;
	bool			fMinimized;		// here, as last asked
	bool			fR5Minimized;	// as R5 showed it last
	bool			fPending;		// a move/resize here R5 hasn't got
	bool			fClosing;
	bigtime_t		fUserUntil;
	bigtime_t		fCreated;
	char			fTitle[R5HOST_TITLE_MAX];
	SeamlessView*	fView;
};


bool
Seamless::Quitting()
{
	return sQuitting;
}


void
Seamless::SetQuitting()
{
	sQuitting = true;
}


Seamless::Seamless(FrameMirror* mirror)
	:
	fMirror(mirror),
	fClone(-1),
	fSource(-1),
	fShared(NULL),
	fArea(NULL),
	fLock("seamless requests"),
	fNextId(0),
	fFrameMode(kFrameAuto),
	fRenkuFrames(true),
	fTransparent(false),
	fSerial(0),
	fListValid(false),
	fListCount(0),
	fActive(-1),
	fWorkspace(0),
	fWindowCount(0),
	fOrderCount(0),
	fLastActive(-1),
	fCursorSerial(0),
	fModeWidth(0),
	fModeHeight(0),
	fModeAsked(0)
{
}


Seamless::~Seamless()
{
	if (fArea != NULL)
		Stop();
	Detach();
}


//!	Clones the helper's area; again if a new R5 world made a new one.
bool
Seamless::Attach()
{
	area_id source = find_area(R5HOST_WINDOWS_AREA);
	if (fShared != NULL) {
		area_info info;
		if (source >= 0 && get_area_info(fClone, &info) == B_OK
			&& fSource == source)
			return fShared->magic == R5HOST_WINDOWS_MAGIC;
		if (fArea != NULL)
			return false;	// don't pull it away while seamless runs
		Detach();
	}
	if (source < 0)
		return false;
	void* address;
	fClone = clone_area("r5host windows clone", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (fClone < 0)
		return false;
	fSource = source;
	fShared = (r5host_windows*)address;
	return fShared->magic == R5HOST_WINDOWS_MAGIC;
}


void
Seamless::Detach()
{
	if (fClone >= 0)
		delete_area(fClone);
	fClone = -1;
	fShared = NULL;
}


bool
Seamless::Available()
{
	return Attach() && fShared->version == R5HOST_WINDOWS_VERSION;
}


bool
Seamless::Start()
{
	if (!Attach())
		return false;
	fArea = fShared;
	rgb_color desktop = BScreen().DesktopColor();
	uint32 color = ((uint32)desktop.red << 16)
		| ((uint32)desktop.green << 8) | desktop.blue;
	fArea->desktop_color = color != 0 ? color : 0x010101;
		// 0 means "leave R5's alone"
	// r5windows shows R5's Deskbar again if this team dies in seamless
	// mode.
	thread_info thread;
	get_thread_info(find_thread(NULL), &thread);
	fArea->host_team = thread.team;
	fArea->enabled = 1;
	ChooseFrames();
	fListValid = false;
	fOrderCount = 0;
	fLastActive = -1;
	fCursorSerial = 0;
	r5host_shared* shared = fMirror->Shared();
	fModeWidth = shared->seamless_width;
	fModeHeight = shared->seamless_height;
	fModeAsked = 0;
	fprintf(stderr, "r5host: seamless mode on (%ux%u), %s frames%s\n",
		(unsigned)fModeWidth, (unsigned)fModeHeight,
		fRenkuFrames ? "Renku" : "R5",
		fTransparent ? " on a composited desktop" : "");
	return true;
}


void
Seamless::Stop()
{
	if (fArea == NULL)
		return;
	Request(R5HOST_REQUEST_RESTORE_MODE, -1);
	fArea->enabled = 0;
	QuitWindows();
	BAutolock lock(fLock);
	fArea = NULL;
	fprintf(stderr, "r5host: seamless mode off\n");
}


int32
Seamless::FrameModeFor(const char* name)
{
	if (strcmp(name, "renku") == 0)
		return kFrameRenku;
	if (strcmp(name, "r5") == 0)
		return kFrameR5;
	return kFrameAuto;
}


const char*
Seamless::FrameModeName(int32 mode)
{
	return mode == kFrameRenku ? "renku" : mode == kFrameR5 ? "r5" : "auto";
}


/*!	Auto: R5's own frames if Renku's desktop is composited (the window is
	see-through outside R5's tab and border), else Renku's frames. Asked on
	each switch into seamless mode. */
void
Seamless::ChooseFrames()
{
	bool composited = is_composited_desktop != NULL
		&& is_composited_desktop();
	fRenkuFrames = fFrameMode == kFrameRenku
		|| (fFrameMode == kFrameAuto && !composited);
	fTransparent = !fRenkuFrames && composited;
}


//!	The setting changed: the windows are made again, the other way.
void
Seamless::SetFrameMode(int32 mode)
{
	fFrameMode = mode;
	if (fArea == NULL)
		return;
	QuitWindows();
	ChooseFrames();
	fListValid = false;
	fOrderCount = 0;
	fLastActive = -1;
	fprintf(stderr, "r5host: %s frames%s\n", fRenkuFrames ? "Renku" : "R5",
		fTransparent ? " on a composited desktop" : "");
}


void
Seamless::QuitWindows()
{
	bool quitting = sQuitting;
	sQuitting = true;
	for (int32 i = 0; i < fWindowCount; i++) {
		if (fWindows[i]->Lock())
			fWindows[i]->Close();
	}
	sQuitting = quitting;
	fWindowCount = 0;
}


uint32
Seamless::Outstanding()
{
	BAutolock lock(fLock);
	if (fArea == NULL)
		return 0;
	return fArea->request_head - fArea->request_tail;
}


/*!	Renku's frame for this window? Not for R5's menus and the like (feels
	of R5's own, looks r5windows couldn't ask), which keep R5's look. */
bool
Seamless::UsesRenkuFrame(const r5host_window& window) const
{
	if (!fRenkuFrames || window.feel >= 1024)
		return false;
	switch (window.look) {
		case B_TITLED_WINDOW_LOOK:
		case B_DOCUMENT_WINDOW_LOOK:
		case B_MODAL_WINDOW_LOOK:
		case B_FLOATING_WINDOW_LOOK:
		case B_BORDERED_WINDOW_LOOK:
		case B_NO_BORDER_WINDOW_LOOK:
			return true;
	}
	return false;
}


//!	The Renku window's frame: R5's content area, or all R5 draws.
BRect
Seamless::WindowFrame(const r5host_window& window) const
{
	if (UsesRenkuFrame(window)) {
		return BRect(window.frame_left, window.frame_top, window.frame_right,
			window.frame_bottom);
	}
	return Footprint(window);
}


status_t
Seamless::Request(uint32 what, int32 token, int32 left, int32 top,
	int32 right, int32 bottom)
{
	BAutolock lock(fLock);
	if (fArea == NULL)
		return B_NO_INIT;
	uint32 head = fArea->request_head;
	if (head - fArea->request_tail >= R5HOST_REQUESTS_MAX) {
		fprintf(stderr, "r5host: request ring full, dropped %u\n",
			(unsigned)what);
		return B_BUSY;
	}
	r5host_window_request& request
		= fArea->requests[head % R5HOST_REQUESTS_MAX];
	if (++fNextId == 0)
		fNextId = 1;
	request.done = 0;
	request.result = 0;
	request.what = what;
	request.token = token;
	request.team = token;
	request.left = left;
	request.top = top;
	request.right = right;
	request.bottom = bottom;
	request.id = fNextId;
	// atomic_add is a full barrier: the slot is written before the head.
	atomic_add((int32*)&fArea->request_head, 1);
	if ((int32)fArea->event_sem > 0)
		release_sem((sem_id)fArea->event_sem);
		// wakes r5windows at once (64-bit: it waits on it)
	static bool debug = getenv("R5HOST_DEBUG") != NULL;
	if (debug) {
		fprintf(stderr, "r5host: request %u what %u token %d (%d %d)\n",
			(unsigned)fNextId, (unsigned)what, (int)token, (int)left,
			(int)top);
	}
	return B_OK;
}


bool
Seamless::IsR5Active(int32 token)
{
	BAutolock lock(fLock);
	return fActive == token;
}


//!	Copies the window list if it changed (a seqlock). True if it did.
bool
Seamless::ReadList()
{
	uint32 serial = (uint32)atomic_get((int32*)&fShared->serial);
	if ((serial & 1) != 0 || (fListValid && serial == fSerial))
		return false;
	int32 count = fShared->count;
	if (count < 0)
		count = 0;
	if (count > R5HOST_WINDOWS_MAX)
		count = R5HOST_WINDOWS_MAX;
	memcpy(fList, fShared->windows, count * sizeof(r5host_window));
	int32 active = fShared->active_token;
	int32 workspace = fShared->workspace;
	if ((uint32)atomic_get((int32*)&fShared->serial) != serial)
		return false;
	for (int32 i = 0; i < count; i++)
		fList[i].title[R5HOST_TITLE_MAX - 1] = '\0';
	fListCount = count;
	fWorkspace = workspace;
	fSerial = serial;
	fListValid = true;
	BAutolock lock(fLock);
	fActive = active;
	return true;
}


/*!	What R5 draws of the window: the frame grown by the borders, and the
	tab. Until r5windows gives them, the borders and tab of R5's titled
	look. */
BRect
Seamless::Footprint(const r5host_window& window) const
{
	BRect frame(window.frame_left, window.frame_top, window.frame_right,
		window.frame_bottom);
	bool given = window.border_left != 0 || window.border_top != 0
		|| window.border_right != 0 || window.border_bottom != 0
		|| window.tab_left != 0 || window.tab_right != 0
		|| window.tab_top != 0 || window.tab_bottom != 0;
	if (!given) {
		frame.InsetBy(-kGuessBorder, -kGuessBorder);
		frame.top -= kGuessTab;
		return frame;
	}
	frame.left -= window.border_left;
	frame.top -= window.border_top;
	frame.right += window.border_right;
	frame.bottom += window.border_bottom;
	if (window.tab_right >= window.tab_left) {
		frame = frame | BRect(window.tab_left, window.tab_top,
			window.tab_right, window.tab_bottom);
	}
	return frame;
}


bool
Seamless::Wanted(const r5host_window& window) const
{
	if (window.kind != R5HOST_WINDOW_NORMAL || window.hidden)
		return false;
	if (fWorkspace >= 0 && fWorkspace < 32
		&& (window.workspaces & (1UL << fWorkspace)) == 0)
		return false;
	BRect frame = WindowFrame(window);
	return frame.IsValid() && frame.Width() > 0 && frame.Height() > 0;
}


int32
Seamless::FindWindow(int32 token) const
{
	for (int32 i = 0; i < fWindowCount; i++) {
		if (fWindows[i]->Token() == token)
			return i;
	}
	return -1;
}


//!	Makes the Renku windows what R5's list says.
void
Seamless::Sync()
{
	bool seen[R5HOST_WINDOWS_MAX];
	memset(seen, 0, sizeof(seen));
	int32 created = -1;
	// Back to front: Renku activates a window it shows, so the frontmost
	// is shown last and R5's order stays as it is.
	for (int32 i = fListCount - 1; i >= 0; i--) {
		const r5host_window& info = fList[i];
		if (!Wanted(info))
			continue;
		BRect frame = WindowFrame(info);
		int32 index = FindWindow(info.token);
		if (index < 0) {
			if (fWindowCount == R5HOST_WINDOWS_MAX)
				continue;
			// Menus, alerts and floating windows have no Deskbar entry and
			// stay in front of the others.
			bool listed = info.feel == B_NORMAL_WINDOW_FEEL
				&& info.look != B_NO_BORDER_WINDOW_LOOK
				&& info.look != B_BORDERED_WINDOW_LOOK;
			bool renkuFrame = UsesRenkuFrame(info);
			SeamlessWindow* window = new SeamlessWindow(this, info, frame,
				renkuFrame ? (window_look)info.look : B_NO_BORDER_WINDOW_LOOK,
				listed, info.flags, renkuFrame);
			if (fTransparent && !renkuFrame) {
				// Only R5's frame and tab are drawn, the rest is clear.
				window->SetFlags(window->Flags() | B_TRANSPARENT_WINDOW);
				BRect body(info.frame_left - info.border_left,
					info.frame_top - info.border_top,
					info.frame_right + info.border_right,
					info.frame_bottom + info.border_bottom);
				BRect tab(info.tab_left, info.tab_top, info.tab_right,
					info.tab_bottom);
				body.OffsetBy(-frame.left, -frame.top);
				tab.OffsetBy(-frame.left, -frame.top);
				window->View()->SetShape(body, tab);
			}
			BCursor* cursor = make_r5_cursor(fMirror->Shared());
			window->View()->SetViewCursor(cursor);
			delete cursor;
			index = fWindowCount++;
			fWindows[index] = window;
			window->Show();
			if (info.minimized && window->Lock()) {
				window->Update(info, frame);
				window->Unlock();
			}
			if (info.token == fActive)
				created = info.token;
		} else if (fWindows[index]->Lock()) {
			fWindows[index]->Update(info, frame);
			fWindows[index]->Unlock();
		}
		seen[index] = true;
	}
	// R5 closed or hid these.
	bool quitting = sQuitting;
	sQuitting = true;
	for (int32 i = fWindowCount - 1; i >= 0; i--) {
		if (seen[i])
			continue;
		if (fWindows[i]->Lock())
			fWindows[i]->Close();
		fWindows[i] = fWindows[--fWindowCount];
		seen[i] = seen[fWindowCount];
	}
	sQuitting = quitting;

	Restack();

	// R5 activated another window: so does Renku, if the user is working
	// in R5 (one of ours is active) or the window is new.
	if (fActive != fLastActive) {
		fLastActive = fActive;
		int32 index = FindWindow(fActive);
		bool ours = false;
		for (int32 i = 0; i < fWindowCount; i++)
			ours = ours || fWindows[i]->IsActive();
		if (index >= 0 && fWindows[index]->Listed()
			&& !fWindows[index]->IsMinimizedHere()
			&& !fWindows[index]->IsActive()
			&& (ours || created == fActive) && fWindows[index]->Lock()) {
			fWindows[index]->Activate();
			fWindows[index]->Unlock();
		}
	}
}


//!	Renku's stacking of our windows follows R5's, front to back.
void
Seamless::Restack()
{
	int32 order[R5HOST_WINDOWS_MAX];
	int32 count = 0;
	for (int32 i = 0; i < fListCount; i++) {
		int32 index = FindWindow(fList[i].token);
		if (index >= 0 && !fWindows[index]->IsMinimizedHere())
			order[count++] = index;
	}
	bool same = count == fOrderCount;
	for (int32 i = 0; same && i < count; i++)
		same = fWindows[order[i]]->Token() == fOrder[i];
	if (same)
		return;
	for (int32 i = 1; i < count; i++) {
		SeamlessWindow* window = fWindows[order[i]];
		if (window->Lock()) {
			window->SendBehind(fWindows[order[i - 1]]);
			window->Unlock();
		}
	}
	for (int32 i = 0; i < count; i++)
		fOrder[i] = fWindows[order[i]]->Token();
	fOrderCount = count;
}


void
Seamless::UpdateCursor()
{
	const r5host_shared* shared = fMirror->Shared();
	uint32 serial = shared->cursor_serial;
	if (serial == fCursorSerial)
		return;
	fCursorSerial = serial;
	BCursor* cursor = make_r5_cursor(shared);
	for (int32 i = 0; i < fWindowCount; i++) {
		if (fWindows[i]->Lock()) {
			fWindows[i]->View()->SetViewCursor(cursor);
			fWindows[i]->Unlock();
		}
	}
	delete cursor;
}


bool
Seamless::Tick(bool refreshFrame)
{
	if (fArea == NULL)
		return false;
	r5host_shared* shared = fMirror->Shared();
	// R5's screen has Renku's size in seamless mode; ask again if R5 is
	// not there yet.
	if ((shared->width != fModeWidth || shared->height != fModeHeight)
		&& system_time() - fModeAsked > 5000000) {
		fModeAsked = system_time();
		Request(R5HOST_REQUEST_SET_MODE, -1, fModeWidth, fModeHeight);
	}

	bool changed = false;
	bool sameMode = true;
	if (refreshFrame) {
		sameMode = fMirror->Refresh();
		changed = fMirror->Changed();
	}
	if (ReadList()) {
		Sync();
		changed = true;
	}
	UpdateCursor();
	for (int32 i = 0; i < fWindowCount; i++) {
		if (fWindows[i]->HasPending() && fWindows[i]->Lock()) {
			fWindows[i]->FlushPending();
			fWindows[i]->Unlock();
		}
	}
	if (!changed)
		return false;

	for (int32 i = 0; i < fWindowCount; i++) {
		SeamlessWindow* window = fWindows[i];
		if (window->IsMinimizedHere())
			continue;
		BRect footprint = window->Footprint();
		bool locked = false;
		for (int32 band = 0; band < fMirror->CountBands(); band++) {
			BRect rect = sameMode ? fMirror->Band(band) & footprint
				: footprint;
			if (!rect.IsValid())
				continue;
			if (!locked && !(locked = window->Lock()))
				break;
			window->View()->Invalidate(
				rect.OffsetByCopy(-footprint.left, -footprint.top));
			if (!sameMode)
				break;
		}
		if (locked)
			window->Unlock();
	}
	return true;
}


void
Seamless::SetHost(BMessenger host)
{
	sHost = host;
}
