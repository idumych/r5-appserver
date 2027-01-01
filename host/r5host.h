/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * What r5host.cpp (the "BeOS R5" window) and seamless.cpp (one Renku
 * window per R5 window) share. Built by gcc 2.95 on 32-bit Renku too: no
 * C++11.
 */
#ifndef R5HOST_H
#define R5HOST_H

#include <Locker.h>
#include <Messenger.h>
#include <Rect.h>

#include "../accelerant/r5host_shared.h"

class BBitmap;
class BCursor;
class BMessage;
class BView;
class SeamlessWindow;

static const uint32 kToggleSeamless = 'r5sl';


/*!	An RGB32 copy of R5's frame buffer. Refresh() copies the rows that
	changed and returns them as bands of rows. */
class FrameMirror {
public:
	enum { kMaxBands = 32 };

						FrameMirror(r5host_shared* shared);
						~FrameMirror();

	// Returns false when R5 switched to another size (everything is then
	// one band).
	bool				Refresh(bool redrawAll = false);
	int32				CountBands() const { return fBandCount; }
	BRect				Band(int32 index) const;
	BBitmap*			Bitmap() const { return fBitmap; }
	r5host_shared*		Shared() const { return fShared; }
	bool				Changed() const { return fBandCount > 0; }

private:
	void				AddRow(uint32 y);
	bool				RefreshConverted(uint32 width, uint32 height,
							bool redraw);
	void				ConvertRow(const uint8* from, uint32* to,
							uint32 width);
	const uint8*		DisplayStart() const;

	r5host_shared*		fShared;
	BBitmap*			fBitmap;
	uint8*				fShadow;
	uint32				fSpace;
	uint32				fPaletteSerial;
	int32				fBandCount;
	int32				fFirst[kMaxBands], fLast[kMaxBands];
};


/*!	Sends a Renku mouse or key message to R5's input add-on. where is taken
	from the message (view coordinates), turned into screen coordinates,
	then into R5 screen coordinates by subtracting origin (where R5's
	screen's top left is on Renku's screen). */
r5host_event forward_event(BMessage* message, BView* view, BPoint origin);
void send_pointer(uint32 what, float x, float y, int32 buttons);
//!	Files dropped at x, y (0..1 across R5's screen).
void drop_to_r5(BMessage* message, float x, float y);
//!	R5's hardware cursor as a Renku cursor (NULL: hidden).
BCursor* make_r5_cursor(const r5host_shared* shared);
bool is_toggle_key(BMessage* message);


/*!	Seamless mode: keeps one Renku window per visible R5 window, from the
	list r5windows (an R5 program) writes into the "r5host windows" area.
	Tick() runs in the "BeOS R5" window's thread; SeamlessWindows call
	Request() and IsR5Active() from theirs. */
class Seamless {
public:
	// Who draws the frames (tab and border) of R5's windows.
	enum {
		kFrameAuto = 0,		// R5 with a compositor, else Renku
		kFrameRenku,		// Renku's decorator, around R5's content
		kFrameR5			// R5's own (a strip beside the tab without a
							// compositor)
	};
	static int32		FrameModeFor(const char* name);
	static const char*	FrameModeName(int32 mode);

						Seamless(FrameMirror* mirror);
						~Seamless();

	// The helper's area is there and alive: Start() can work.
	bool				Available();
	bool				Start();
	void				Stop();
	bool				IsRunning() const { return fArea != NULL; }
	// Returns true when something changed (for the idle throttle).
	bool				Tick(bool refreshFrame);

	void				SetFrameMode(int32 mode);
	int32				FrameMode() const { return fFrameMode; }
	uint32				Outstanding();

	status_t			Request(uint32 what, int32 token, int32 left = 0,
							int32 top = 0, int32 right = 0, int32 bottom = 0);
	bool				IsR5Active(int32 token);
	// r5host is quitting: Renku windows may close without asking R5.
	static bool			Quitting();
	static void			SetQuitting();
	FrameMirror*		Mirror() const { return fMirror; }
	// Where Command+Shift+S in an R5 window goes.
	static void			SetHost(BMessenger host);

	// R5's titled look when r5windows gives no borders and tab.
	enum { kGuessBorder = 5, kGuessTab = 19 };

private:
	bool				Attach();
	void				Detach();
	bool				ReadList();
	void				Sync();
	void				Restack();
	void				UpdateCursor();
	int32				FindWindow(int32 token) const;
	BRect				Footprint(const r5host_window& window) const;
	bool				UsesRenkuFrame(const r5host_window& window) const;
	BRect				WindowFrame(const r5host_window& window) const;
	void				QuitWindows();
	void				ChooseFrames();
	bool				Wanted(const r5host_window& window) const;

	FrameMirror*		fMirror;
	area_id				fClone;
	area_id				fSource;
	r5host_windows*		fShared;		// the clone, while attached
	r5host_windows*		fArea;			// set while seamless runs
	BLocker				fLock;			// requests, fActive
	uint32				fNextId;
	int32				fFrameMode;		// the setting
	bool				fRenkuFrames;	// chosen at Start()
	bool				fTransparent;	// R5 frames on a composited desktop

	uint32				fSerial;
	bool				fListValid;
	int32				fListCount;
	int32				fActive;
	int32				fWorkspace;
	r5host_window		fList[R5HOST_WINDOWS_MAX];

	int32				fWindowCount;
	SeamlessWindow*		fWindows[R5HOST_WINDOWS_MAX];
	int32				fOrder[R5HOST_WINDOWS_MAX];	// tokens, last restack
	int32				fOrderCount;
	int32				fLastActive;
	uint32				fCursorSerial;
	uint32				fModeWidth, fModeHeight;
	bigtime_t			fModeAsked;
};

#endif	/* R5HOST_H */
