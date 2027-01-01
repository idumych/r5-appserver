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


static bool sQuitting = false;
static BMessenger sHost;
	// the "BeOS R5" window, for Command+Shift+S


//!	Draws its window's part of R5's screen.
class SeamlessView : public BView {
public:
	SeamlessView(BRect frame, FrameMirror* mirror)
		: BView(frame, "r5 window", B_FOLLOW_ALL, B_WILL_DRAW),
		fMirror(mirror)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	virtual void Draw(BRect updateRect)
	{
		BBitmap* bitmap = fMirror->Bitmap();
		if (bitmap == NULL)
			return;
		BPoint origin = Window()->Frame().LeftTop();
		BRect source = updateRect.OffsetByCopy(origin);
		// Outside R5's screen (a smaller mode while switching): black.
		BRect inside = source & bitmap->Bounds();
		if (inside != source) {
			SetHighColor(0, 0, 0);
			FillRect(updateRect);
		}
		if (!inside.IsValid())
			return;
		DrawBitmap(bitmap, inside,
			inside.OffsetByCopy(-origin.x, -origin.y));
	}

private:
	FrameMirror*	fMirror;
};


class SeamlessWindow : public BWindow {
public:
	SeamlessWindow(Seamless* owner, const r5host_window& info, BRect frame,
		bool listed)
		: BWindow(frame, info.title, B_NO_BORDER_WINDOW_LOOK,
			listed ? B_NORMAL_WINDOW_FEEL : B_FLOATING_APP_WINDOW_FEEL,
			B_WILL_ACCEPT_FIRST_CLICK | B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| (listed ? 0 : B_AVOID_FOCUS),
			B_ALL_WORKSPACES),
		fOwner(owner),
		fToken(info.token),
		fListed(listed),
		fFootprint(frame),
		fFromR5(false),
		fMinimized(false),
		fR5Minimized(false),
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
	BRect Footprint() const { return fFootprint; }
	bool IsMinimizedHere() const { return fMinimized; }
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
		if (frame != fFootprint) {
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
		if (!fFromR5 && minimize != fMinimized) {
			fOwner->Request(minimize ? R5HOST_REQUEST_MINIMIZE
				: R5HOST_REQUEST_RESTORE, fToken);
		}
		fMinimized = minimize;
		BWindow::Minimize(minimize);
	}

	/*!	Moved on the Renku side (scripting, a window manager; R5's own moves
		come from Update(), which sets fFootprint first): R5 moves it too. */
	virtual void FrameMoved(BPoint where)
	{
		BPoint now = Frame().LeftTop();
		if (where != now || now == fFootprint.LeftTop())
			return;	// an older move, or ours
		BPoint delta = now - fFootprint.LeftTop();
		fOwner->Request(R5HOST_REQUEST_MOVE_RESIZE, fToken,
			(int32)(fR5Frame.left + delta.x), (int32)(fR5Frame.top + delta.y),
			(int32)(fR5Frame.right + delta.x),
			(int32)(fR5Frame.bottom + delta.y));
	}

	//!	Closed from Renku: R5 closes it, as with its close box.
	virtual bool QuitRequested()
	{
		if (Seamless::Quitting())
			return true;
		fOwner->Request(R5HOST_REQUEST_CLOSE, fToken);
		return false;
	}

private:
	Seamless*		fOwner;
	int32			fToken;
	bool			fListed;
	BRect			fFootprint;
	BRect			fR5Frame;		// R5's content frame
	bool			fFromR5;
	bool			fMinimized;		// here, as last asked
	bool			fR5Minimized;	// as R5 showed it last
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
	fListValid = false;
	fOrderCount = 0;
	fLastActive = -1;
	fCursorSerial = 0;
	r5host_shared* shared = fMirror->Shared();
	fModeWidth = shared->seamless_width;
	fModeHeight = shared->seamless_height;
	fModeAsked = 0;
	fprintf(stderr, "r5host: seamless mode on (%ux%u)\n",
		(unsigned)fModeWidth, (unsigned)fModeHeight);
	return true;
}


void
Seamless::Stop()
{
	if (fArea == NULL)
		return;
	Request(R5HOST_REQUEST_RESTORE_MODE, -1);
	fArea->enabled = 0;
	bool quitting = sQuitting;
	sQuitting = true;
	for (int32 i = 0; i < fWindowCount; i++) {
		if (fWindows[i]->Lock())
			fWindows[i]->Quit();
	}
	sQuitting = quitting;
	fWindowCount = 0;
	BAutolock lock(fLock);
	fArea = NULL;
	fprintf(stderr, "r5host: seamless mode off\n");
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
	BRect frame = Footprint(window);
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
		BRect frame = Footprint(info);
		int32 index = FindWindow(info.token);
		if (index < 0) {
			if (fWindowCount == R5HOST_WINDOWS_MAX)
				continue;
			// Menus, alerts and floating windows have no Deskbar entry and
			// stay in front of the others.
			bool listed = info.feel == B_NORMAL_WINDOW_FEEL
				&& info.look != B_NO_BORDER_WINDOW_LOOK
				&& info.look != B_BORDERED_WINDOW_LOOK;
			SeamlessWindow* window = new SeamlessWindow(this, info, frame,
				listed);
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
			fWindows[i]->Quit();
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
