/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5windows: the R5 side of seamless mode. An R5 program (gcc 2.95, R5's
 * libbe) that keeps the area "r5host windows" (accelerant/r5host_shared.h)
 * filled with R5's window list, front to back, and carries out the
 * requests r5host puts in its ring. It always runs in the R5 world: while
 * r5host has not set enabled it only looks for requests twice a second.
 *
 * The window list comes from the app_server calls behind R5's Deskbar and
 * Workspaces (private in R5's libbe): get_token_list(), get_window_info(),
 * do_window_action(). Everything else is public BeOS API: BRoster,
 * BScreen, BNodeInfo, scripting (the "Look", "Frame" and "Hidden"
 * properties of a BWindow).
 *
 * Build on 32-bit Renku against R5's libbe (see tools/build-r5windows.sh):
 *   g++ -O2 -o r5windows tools/r5windows.cpp /boot/r5/lib/libbe.so
 * The R5 classes are declared here by hand, with only non-virtual calls
 * and room to spare: Renku's headers describe Renku's libbe, not R5's.
 * usage: r5windows [-v]   (-v: print the list whenever it changes)
 */

#include <OS.h>
#include <fs_attr.h>

#include <fcntl.h>
#include <new.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <unistd.h>

#include "../accelerant/r5host_shared.h"


/*	#pragma mark - R5 libbe, declared by hand */


class BRect {
public:
	float left, top, right, bottom;
	BRect() : left(0), top(0), right(-1), bottom(-1) {}
	BRect(float l, float t, float r, float b)
		: left(l), top(t), right(r), bottom(b) {}
	// R5's BRect has a copy constructor, so gcc 2.95 passes it by reference
	// and returns it through a hidden pointer; this one must too.
	BRect(const BRect& other) : left(other.left), top(other.top),
		right(other.right), bottom(other.bottom) {}
};

struct rgb_color { uint8 red, green, blue, alpha; };
struct screen_id { int32 id; };
enum color_space { B_CMAP8_SPACE = 0x0004 };
enum icon_size { B_LARGE_ICON_SIZE = 32, B_MINI_ICON_SIZE = 16 };
struct display_mode {
	struct {
		uint32 pixel_clock;
		uint16 h_display, h_sync_start, h_sync_end, h_total;
		uint16 v_display, v_sync_start, v_sync_end, v_total;
		uint32 flags;
	} timing;
	uint32 space;
	uint16 virtual_width, virtual_height;
	uint16 h_display_start, v_display_start;
	uint32 flags;
};
struct entry_ref { int32 device; int64 directory; char* name; };

class BApplication {
public:
	BApplication(const char* signature);
	char _pad[2048];
};

struct app_info {
	app_info();
	~app_info();
	int32 thread, team, port;
	uint32 flags;
	entry_ref ref;
	char signature[240];
	char _pad[64];
};

class BRoster {
public:
	status_t GetRunningAppInfo(team_id team, app_info* info) const;
	status_t GetActiveAppInfo(app_info* info) const;
};
extern const BRoster* be_roster;

class BMessage {
public:
	BMessage(uint32 what);
	~BMessage();
	status_t AddSpecifier(const char* property);
	status_t AddRect(const char* name, BRect rect);
	status_t AddBool(const char* name, bool value);
	status_t FindInt32(const char* name, int32* value) const;
	char _pad[512];
};

class BHandler;
class BMessenger {
public:
	// R5's private constructor: a messenger for a handler token
	// in a port of a team, as Deskbar makes them for windows.
	BMessenger(team_id team, port_id port, int32 token, bool preferred);
	BMessenger(const char* signature, team_id team, status_t* error);
	~BMessenger();
	status_t SendMessage(BMessage* message, BMessage* reply,
		bigtime_t deliveryTimeout, bigtime_t replyTimeout) const;
	status_t SendMessage(uint32 what, BHandler* replyTo) const;
	char _pad[64];
};

class BScreen {
public:
	BScreen(screen_id id);
	~BScreen();
	BRect Frame();
	status_t GetMode(uint32 workspace, display_mode* mode);
	status_t SetMode(uint32 workspace, display_mode* mode, bool makeDefault);
	rgb_color DesktopColor(uint32 workspace);
	void SetDesktopColor(rgb_color color, uint32 workspace, bool makeDefault);
	char _pad[64];
};

class BBitmap {
public:
	BBitmap(BRect bounds, color_space space, bool acceptsViews,
		bool needsContiguous);
	~BBitmap();
	void* Bits() const;
	char _pad[512];
};

class BNodeInfo {
public:
	static status_t GetTrackerIcon(const entry_ref* ref, BBitmap* icon,
		icon_size size);
};

class BFont {
public:
	float StringWidth(const char* string) const;
};
extern const BFont* be_bold_font;
extern const BFont* be_plain_font;

struct window_info {
	team_id	team;
	int32	server_token;
	int32	thread;
	int32	client_token;
	int32	client_port;
	uint32	workspaces;
	int32	layer;
	uint32	feel;
	uint32	flags;
	int32	window_left, window_top, window_right, window_bottom;
	int32	show_hide_level;
	bool	is_mini;
	char	name[1];
};

int32* get_token_list(team_id team, int32* count);
window_info* get_window_info(int32 token);
void do_window_action(int32 token, int32 action, BRect zoomRect, bool zoom);
int32 current_workspace();
int32 count_workspaces();
void activate_workspace(int32 workspace);

enum { kMinimizeWindow = 0, kBringToFront = 1 };	/* do_window_action */

#define B_QUIT_REQUESTED	'_QRQ'
#define B_GET_PROPERTY		'PGET'
#define B_SET_PROPERTY		'PSET'
#define B_REPLY				'_RPY'

#define B_BACKGROUND_APP	0x00000004
#define B_APP_FLAGS_TYPE	'APPF'


/*	#pragma mark - state */


/* What a window needs that the list doesn't carry, per token. */
struct window_extra {
	int32	token;
	int32	team;
	int32	port;			/* the window's looper port and handler token */
	int32	handler;
	uint32	look;			/* 0: not asked yet (or no answer) */
	int32	look_asked;		/* poll number of the last question */
	int32	seen;			/* poll number it was last seen in */
};

/* Per team: the app's signature and icons. */
struct team_extra {
	int32	team;
	int32	seen;
	char	signature[R5HOST_SIGNATURE_MAX];
	uint32	has_icon;
	uint8	icon_mini[16 * 16];
	uint8	icon_large[32 * 32];
};

#define EXTRA_MAX	256

static r5host_windows* sArea;
static r5host_window sList[R5HOST_WINDOWS_MAX];
static int32 sCount;
static window_extra sWindows[EXTRA_MAX];
static team_extra sTeams[EXTRA_MAX / 4];
static int32 sPoll;
static int32 sWorkspace;
static bool sVerbose;

/* Seamless on: the state to put back when it goes off. */
static bool sEnabled;
static bool sColorSaved;
static rgb_color sSavedColor[32];
static bool sModeSaved;
static display_mode sSavedMode[32];

#define barrier()	__asm__ __volatile__("" ::: "memory")


static void
copy_string(char* to, const char* from, size_t size)
{
	strncpy(to, from, size - 1);
	to[size - 1] = '\0';
}


/*	#pragma mark - scripting a window */


static window_extra*
find_extra(int32 token)
{
	for (int i = 0; i < EXTRA_MAX; i++) {
		if (sWindows[i].token == token && sWindows[i].seen != 0)
			return &sWindows[i];
	}
	return NULL;
}


/* A synchronous message to a window's BWindow, with short timeouts so that
   a busy window does not hold up the list. */
static status_t
send_to_window(const window_extra* window, BMessage* message, int32* result)
{
	BMessenger messenger(window->team, window->port, window->handler, false);
	BMessage reply(B_REPLY);
	status_t status = messenger.SendMessage(message, &reply, 100000, 250000);
	if (status != B_OK)
		return status;
	int32 error = B_OK;
	if (reply.FindInt32("error", &error) == B_OK && error != B_OK)
		return error;
	if (result != NULL)
		return reply.FindInt32("result", result);
	return B_OK;
}


static uint32
window_look(window_extra* window)
{
	/* A window that doesn't answer (busy, or no BWindow scripting) is
	   asked again only every 50 polls. */
	if (window->look != 0
		|| (window->look_asked != 0 && sPoll - window->look_asked < 50))
		return window->look;
	window->look_asked = sPoll;
	BMessage message(B_GET_PROPERTY);
	message.AddSpecifier("Look");
	int32 look;
	if (send_to_window(window, &message, &look) == B_OK)
		window->look = look;
	return window->look;
}


static status_t
set_hidden(int32 token, bool hidden)
{
	window_extra* window = find_extra(token);
	if (window == NULL)
		return B_BAD_VALUE;
	BMessage message(B_SET_PROPERTY);
	message.AddSpecifier("Hidden");
	message.AddBool("data", hidden);
	return send_to_window(window, &message, NULL);
}


/*	#pragma mark - the window list */


static team_extra*
team_for(int32 team)
{
	team_extra* slot = NULL;
	for (int i = 0; i < EXTRA_MAX / 4; i++) {
		if (sTeams[i].team == team && sTeams[i].seen != 0) {
			sTeams[i].seen = sPoll;
			return &sTeams[i];
		}
		if (slot == NULL && (sTeams[i].seen == 0 || sTeams[i].seen < sPoll - 100))
			slot = &sTeams[i];
	}
	if (slot == NULL)
		return NULL;
	memset(slot, 0, sizeof(*slot));
	slot->team = team;
	slot->seen = sPoll;
	app_info info;
	if (be_roster->GetRunningAppInfo(team, &info) != B_OK)
		return slot;
	copy_string(slot->signature, info.signature, sizeof(slot->signature));
	BBitmap mini(BRect(0, 0, 15, 15), B_CMAP8_SPACE, false, false);
	BBitmap large(BRect(0, 0, 31, 31), B_CMAP8_SPACE, false, false);
	if (BNodeInfo::GetTrackerIcon(&info.ref, &mini, B_MINI_ICON_SIZE) == B_OK
		&& BNodeInfo::GetTrackerIcon(&info.ref, &large, B_LARGE_ICON_SIZE)
			== B_OK) {
		memcpy(slot->icon_mini, mini.Bits(), sizeof(slot->icon_mini));
		memcpy(slot->icon_large, large.Bits(), sizeof(slot->icon_large));
		slot->has_icon = 1;
	}
	return slot;
}


static window_extra*
remember_window(const window_info* info)
{
	window_extra* free = NULL;
	for (int i = 0; i < EXTRA_MAX; i++) {
		window_extra* extra = &sWindows[i];
		if (extra->seen != 0 && extra->token == info->server_token
			&& extra->team == info->team) {
			extra->seen = sPoll;
			return extra;
		}
		if (free == NULL && (extra->seen == 0 || extra->seen < sPoll - 100))
			free = extra;
	}
	if (free == NULL)
		return NULL;
	memset(free, 0, sizeof(*free));
	free->token = info->server_token;
	free->team = info->team;
	free->port = info->client_port;
	free->handler = info->client_token;
	free->seen = sPoll;
	return free;
}


/* The border and tab R5 draws around a window's content, by look, as
   measured on screenshots of R5 windows of each look (tests/r5looks.cpp):
   titled and document windows have a 5 pixel border and a 19 pixel tab
   as wide as the title in be_bold_font + 36, + 18 for each of the close
   and zoom boxes; floating windows a 3 pixel border and a 15 pixel tab,
   be_plain_font + 23, + 14 a box; modal 5 and bordered 1 pixel borders.
   window_info's frame is the whole footprint, tab height included: the
   content frame is what is inside the border. */
static void
set_decoration(r5host_window* window)
{
	int32 border = 0, tabHeight = 0, base = 0, box = 0;
	const BFont* font = NULL;
	switch (window->look) {
		case 1:		/* B_TITLED_WINDOW_LOOK */
		case 11:	/* B_DOCUMENT_WINDOW_LOOK */
			border = 5; tabHeight = 19; font = be_bold_font; base = 36;
			box = 18;
			break;
		case 7:		/* B_FLOATING_WINDOW_LOOK */
			border = 3; tabHeight = 15; font = be_plain_font; base = 23;
			box = 14;
			break;
		case 3:		/* B_MODAL_WINDOW_LOOK */
			border = 5;
			break;
		case 20:	/* B_BORDERED_WINDOW_LOOK */
			border = 1;
			break;
		default:	/* B_NO_BORDER_WINDOW_LOOK, unknown */
			break;
	}
	int32 left = window->frame_left, top = window->frame_top;
	int32 right = window->frame_right;
	window->border_left = window->border_top = window->border_right
		= window->border_bottom = border;
	window->frame_left += border;
	window->frame_top += border + tabHeight;
	window->frame_right -= border;
	window->frame_bottom -= border;
	if (font == NULL) {
		window->tab_left = 0;
		window->tab_right = -1;
		window->tab_top = window->tab_bottom = 0;
		return;
	}
	int32 width = (int32)(font->StringWidth(window->title) + 0.999f) + base;
	if ((window->flags & 0x20) == 0)	/* B_NOT_CLOSABLE */
		width += box;
	if ((window->flags & 0x40) == 0)	/* B_NOT_ZOOMABLE */
		width += box;
	window->tab_left = left;
	window->tab_right = left + width - 1;
	if (window->tab_right > right)
		window->tab_right = right;
	window->tab_top = top;
	window->tab_bottom = top + tabHeight - 1;
}


static uint32
window_kind(const r5host_window* window)
{
	if (strcmp(window->signature, "application/x-vnd.Be-TRAK") == 0
		&& strcmp(window->title, "Desktop") == 0)
		return R5HOST_WINDOW_DESKTOP;
	if (strcmp(window->signature, "application/x-vnd.Be-TSKB") == 0
		&& strcmp(window->title, "Deskbar") == 0)
		return R5HOST_WINDOW_DESKBAR;
	return R5HOST_WINDOW_NORMAL;
}


/* What a quick look saw: the token order and the frontmost windows'
   window_info, so that a wake-up that changed nothing (mouse moves, most
   of them) costs three app_server calls instead of a full read. */
#define QUICK_WINDOWS	2
#define QUICK_INFO		(offsetof(window_info, name) + 128)
static int32 sQuickTokens[256];
static int32 sQuickCount = -1;
static char sQuickInfo[QUICK_WINDOWS][QUICK_INFO];


/* Records window_info for quick slot i; returns true if it differs. */
static bool
quick_info(int32 i, const window_info* info)
{
	char copy[QUICK_INFO];
	memset(copy, 0, sizeof(copy));
	if (info != NULL) {
		size_t length = strlen(info->name);
		size_t size = offsetof(window_info, name) + length + 1;
		memcpy(copy, info, size < QUICK_INFO ? size : QUICK_INFO);
	}
	bool changed = memcmp(copy, sQuickInfo[i], QUICK_INFO) != 0;
	memcpy(sQuickInfo[i], copy, QUICK_INFO);
	return changed;
}


static bool
quick_tokens(const int32* tokens, int32 count)
{
	if (count > 256)
		count = 256;
	bool changed = count != sQuickCount
		|| memcmp(tokens, sQuickTokens, count * sizeof(int32)) != 0;
	memcpy(sQuickTokens, tokens, count * sizeof(int32));
	sQuickCount = count;
	return changed;
}


/* True if the token order or one of the frontmost windows changed since
   the last look or full read. */
static bool
quick_changed()
{
	int32 count = 0;
	int32* tokens = get_token_list(-1, &count);
	if (tokens == NULL)
		return true;
	bool changed = quick_tokens(tokens, count);
	for (int32 i = 0; i < QUICK_WINDOWS; i++) {
		window_info* info = i < count ? get_window_info(tokens[i]) : NULL;
		if (quick_info(i, info))
			changed = true;
		free(info);
	}
	free(tokens);
	return changed;
}


/* Reads R5's window list into sList; returns the active token. */
static int32
read_list()
{
	sPoll++;
	sCount = 0;
	int32 count = 0;
	int32* tokens = get_token_list(-1, &count);
	if (tokens == NULL)
		return -1;
	quick_tokens(tokens, count);
	for (int32 i = count; i < QUICK_WINDOWS; i++)
		quick_info(i, NULL);
	int32 workspace = sWorkspace = current_workspace();
	int32 active = -1;
	team_id activeTeam = -1;
	{
		app_info info;
		if (be_roster->GetActiveAppInfo(&info) == B_OK)
			activeTeam = info.team;
	}
	for (int32 i = 0; i < count && sCount < R5HOST_WINDOWS_MAX; i++) {
		window_info* info = get_window_info(tokens[i]);
		if (i < QUICK_WINDOWS)
			quick_info(i, info);
		if (info == NULL)
			continue;
		if (info->team == (team_id)sArea->helper_team) {
			free(info);
			continue;
		}
		r5host_window* window = &sList[sCount++];
		memset(window, 0, sizeof(*window));
		window->token = info->server_token;
		window->team = info->team;
		window->workspaces = info->workspaces;
		window->layer = info->layer;
		window->feel = info->feel;
		window->flags = info->flags;
		window->minimized = info->is_mini ? 1 : 0;
		window->show_hide_level = info->show_hide_level;
		window->hidden = info->show_hide_level > 0 && !info->is_mini ? 1 : 0;
		window->frame_left = info->window_left;
		window->frame_top = info->window_top;
		window->frame_right = info->window_right;
		window->frame_bottom = info->window_bottom;
		copy_string(window->title, info->name, sizeof(window->title));
		window_extra* extra = remember_window(info);
		free(info);

		team_extra* team = team_for(window->team);
		if (team != NULL) {
			copy_string(window->signature, team->signature,
				sizeof(window->signature));
			window->has_icon = team->has_icon;
			memcpy(window->icon_mini, team->icon_mini, sizeof(team->icon_mini));
			memcpy(window->icon_large, team->icon_large,
				sizeof(team->icon_large));
		}
		window->kind = window_kind(window);
		if (extra != NULL && window->kind == R5HOST_WINDOW_NORMAL)
			window->look = window_look(extra);
		set_decoration(window);

		/* R5 keeps no "active" flag in window_info. The registrar knows
		   the active app: its frontmost window shown on this workspace
		   is the active window. */
		if (active < 0 && window->team == activeTeam
			&& window->kind == R5HOST_WINDOW_NORMAL
			&& !window->minimized && !window->hidden
			&& (window->workspaces & (1UL << workspace)) != 0)
			active = window->token;
	}
	free(tokens);
	return active;
}


static void
print_list(int32 active)
{
	printf("r5windows: serial %lu, workspace %ld, active %ld, %ld windows\n",
		(unsigned long)sArea->serial, (long)sArea->workspace, (long)active,
		(long)sCount);
	for (int32 i = 0; i < sCount; i++) {
		r5host_window* w = &sList[i];
		printf("  %ld team %ld ws %#lx layer %ld feel %lu look %lu flags %#lx"
			" %s%s kind %lu (%ld,%ld)-(%ld,%ld) tab (%ld,%ld)-(%ld,%ld)"
			" \"%s\" %s%s\n",
			(long)w->token, (long)w->team, (unsigned long)w->workspaces,
			(long)w->layer, (unsigned long)w->feel, (unsigned long)w->look,
			(unsigned long)w->flags, w->minimized ? "mini " : "",
			w->hidden ? "hidden " : "", (unsigned long)w->kind,
			(long)w->frame_left, (long)w->frame_top, (long)w->frame_right,
			(long)w->frame_bottom, (long)w->tab_left, (long)w->tab_top,
			(long)w->tab_right, (long)w->tab_bottom, w->title, w->signature,
			w->has_icon ? " icon" : "");
	}
	fflush(stdout);
}


/* The screen size and workspace count change rarely: read once a second
   and after requests, not on every poll (each is an app_server call). */
static int32 sScreenWidth, sScreenHeight, sWorkspaceCount;

static void
read_screen()
{
	screen_id mainScreen = { 0 };
	BScreen screen(mainScreen);
	BRect frame = screen.Frame();
	sScreenWidth = (int32)(frame.right - frame.left + 1);
	sScreenHeight = (int32)(frame.bottom - frame.top + 1);
	sWorkspaceCount = count_workspaces();
}


/* Publishes sList if it differs from what the area holds; returns true
   if it did. */
static bool
publish(int32 active)
{
	int32 width = sScreenWidth, height = sScreenHeight;
	int32 workspace = sWorkspace;
	int32 workspaces = sWorkspaceCount;

	if (sArea->count == sCount && sArea->active_token == active
		&& sArea->workspace == workspace && sArea->workspace_count == workspaces
		&& sArea->screen_width == width && sArea->screen_height == height
		&& memcmp(sArea->windows, sList, sCount * sizeof(r5host_window)) == 0)
		return false;

	sArea->serial++;
	barrier();
	sArea->screen_width = width;
	sArea->screen_height = height;
	sArea->workspace = workspace;
	sArea->workspace_count = workspaces;
	sArea->active_token = active;
	memcpy(sArea->windows, sList, sCount * sizeof(r5host_window));
	sArea->count = sCount;
	barrier();
	sArea->serial++;
	if (sVerbose)
		print_list(active);
	return true;
}


/*	#pragma mark - seamless on and off */


static int32
token_of_kind(uint32 kind)
{
	for (int32 i = 0; i < sCount; i++) {
		if (sList[i].kind == kind)
			return sList[i].token;
	}
	return -1;
}


static void
set_desktop_color(uint32 color)
{
	screen_id mainScreen = { 0 };
	BScreen screen(mainScreen);
	int32 count = count_workspaces();
	if (count > 32)
		count = 32;
	if (!sColorSaved) {
		for (int32 i = 0; i < count; i++)
			sSavedColor[i] = screen.DesktopColor(i);
		sColorSaved = true;
	}
	rgb_color rgb = { (uint8)(color >> 16), (uint8)(color >> 8), (uint8)color,
		255 };
	for (int32 i = 0; i < count; i++)
		screen.SetDesktopColor(rgb, i, false);
}


static void
restore_desktop_color()
{
	if (!sColorSaved)
		return;
	screen_id mainScreen = { 0 };
	BScreen screen(mainScreen);
	int32 count = count_workspaces();
	if (count > 32)
		count = 32;
	for (int32 i = 0; i < count; i++)
		screen.SetDesktopColor(sSavedColor[i], i, false);
	sColorSaved = false;
}


/* Called after each list read: hides R5's Deskbar and desktop window
   while seamless is on, and shows them again when it goes off. */
/* Seamless mode is on while r5host says so and its team is alive. */
static bool
seamless_on()
{
	if (sArea->enabled == 0)
		return false;
	team_info info;
	return sArea->host_team == 0
		|| get_team_info(sArea->host_team, &info) == B_OK;
}


static void
follow_enabled()
{
	bool enabled = seamless_on();
	static uint32 sColor;
	if (enabled) {
		int32 kinds[] = { R5HOST_WINDOW_DESKBAR, R5HOST_WINDOW_DESKTOP };
		for (int k = 0; k < 2; k++) {
			for (int32 i = 0; i < sCount; i++) {
				if (sList[i].kind == (uint32)kinds[k] && !sList[i].hidden)
					set_hidden(sList[i].token, true);
			}
		}
		uint32 color = sArea->desktop_color;
		if (color != 0 && (color != sColor || !sColorSaved)) {
			set_desktop_color(color);
			sColor = color;
		} else if (color == 0 && sColorSaved)
			restore_desktop_color();
	} else if (sEnabled) {
		int32 kinds[] = { R5HOST_WINDOW_DESKTOP, R5HOST_WINDOW_DESKBAR };
		for (int k = 0; k < 2; k++) {
			for (int32 i = 0; i < sCount; i++) {
				if (sList[i].kind == (uint32)kinds[k] && sList[i].hidden)
					set_hidden(sList[i].token, false);
			}
		}
		restore_desktop_color();
		sColor = 0;
	}
	sEnabled = enabled;
	(void)token_of_kind;
}


/*	#pragma mark - requests */


static status_t
set_mode(int32 width, int32 height)
{
	screen_id mainScreen = { 0 };
	BScreen screen(mainScreen);
	int32 count = count_workspaces();
	if (count > 32)
		count = 32;
	status_t status = B_OK;
	/* All modes first: setting one workspace's can change what R5 gives
	   for the others. */
	display_mode modes[32];
	for (int32 i = 0; i < count; i++) {
		status = screen.GetMode(i, &modes[i]);
		if (status != B_OK)
			return status;
	}
	if (!sModeSaved)
		memcpy(sSavedMode, modes, sizeof(modes));
	printf("r5windows: mode was %dx%d (space %#lx), asked %ldx%ld\n",
		modes[0].virtual_width, modes[0].virtual_height,
		(unsigned long)modes[0].space, (long)width, (long)height);
	/* The current workspace first (as BScreen::SetMode(mode) does), then
	   the others, so a workspace switch keeps the size. */
	int32 current = current_workspace();
	for (int32 n = -1; n < count; n++) {
		int32 i = n < 0 ? current : n;
		if (n == current)
			continue;
		display_mode mode = modes[i];
		mode.timing.h_display = width;
		mode.timing.v_display = height;
		mode.virtual_width = width;
		mode.virtual_height = height;
		mode.h_display_start = mode.v_display_start = 0;
		status_t result = screen.SetMode(n < 0 ? 0xffffffff : (uint32)i, &mode,
			false);
		if (n < 0 || result != B_OK)
			printf("r5windows: SetMode %ldx%ld workspace %ld: %s\n",
				(long)width, (long)height, (long)i, strerror(result));
		if (n < 0)
			status = result;
	}
	fflush(stdout);
	if (status == B_OK)
		sModeSaved = true;
	return status;
}

static status_t
restore_mode()
{
	if (!sModeSaved)
		return B_ERROR;
	screen_id mainScreen = { 0 };
	BScreen screen(mainScreen);
	int32 count = count_workspaces();
	if (count > 32)
		count = 32;
	/* The current workspace last: R5 may apply its mode to the others. */
	status_t status = B_OK;
	int32 current = current_workspace();
	for (int32 n = 0; n <= count; n++) {
		int32 i = n < count ? n : current;
		if (n < count && i == current)
			continue;
		status_t result = screen.SetMode(n < count ? (uint32)i : 0xffffffff,
			&sSavedMode[i], false);
		if (result != B_OK)
			status = result;
	}
	printf("r5windows: mode back to %dx%d: %s\n",
		sSavedMode[current].virtual_width, sSavedMode[current].virtual_height,
		strerror(status));
	fflush(stdout);
	sModeSaved = false;

	/* R5 leaves windows where they were when the screen shrinks: bring
	   back those now off screen, the whole window if it fits. */
	BRect frame = screen.Frame();
	int32 width = (int32)(frame.right + 1), height = (int32)(frame.bottom + 1);
	read_list();
	for (int32 i = 0; i < sCount; i++) {
		r5host_window* w = &sList[i];
		window_extra* extra = find_extra(w->token);
		if (w->kind != R5HOST_WINDOW_NORMAL || extra == NULL)
			continue;
		int32 left = w->frame_left - w->border_left;
		int32 top = w->frame_top - w->border_top
			- (w->tab_right >= w->tab_left ? w->tab_bottom - w->tab_top + 1 : 0);
		int32 right = w->frame_right + w->border_right;
		int32 bottom = w->frame_bottom + w->border_bottom;
		int32 dx = 0, dy = 0;
		if (right >= width)
			dx = width - 1 - right;
		if (bottom >= height)
			dy = height - 1 - bottom;
		if (left + dx < 0)
			dx = -left;
		if (top + dy < 0)
			dy = -top;
		if (dx == 0 && dy == 0)
			continue;
		BMessage message(B_SET_PROPERTY);
		message.AddSpecifier("Frame");
		message.AddRect("data", BRect(w->frame_left + dx, w->frame_top + dy,
			w->frame_right + dx, w->frame_bottom + dy));
		send_to_window(extra, &message, NULL);
	}
	return status;
}


static status_t
do_request(const r5host_window_request* request)
{
	window_extra* window = find_extra(request->token);
	BRect none;
	switch (request->what) {
		case R5HOST_REQUEST_ACTIVATE:
		case R5HOST_REQUEST_RESTORE:
			if (window == NULL)
				return B_BAD_VALUE;
			do_window_action(request->token, kBringToFront, none, false);
			return B_OK;
		case R5HOST_REQUEST_MINIMIZE:
			if (window == NULL)
				return B_BAD_VALUE;
			do_window_action(request->token, kMinimizeWindow, none, false);
			return B_OK;
		case R5HOST_REQUEST_CLOSE:
		{
			if (window == NULL)
				return B_BAD_VALUE;
			BMessenger messenger(window->team, window->port, window->handler,
				false);
			return messenger.SendMessage(B_QUIT_REQUESTED, NULL);
		}
		case R5HOST_REQUEST_QUIT_APP:
		{
			status_t error;
			BMessenger messenger(NULL, request->team, &error);
			if (error != B_OK)
				return error;
			return messenger.SendMessage(B_QUIT_REQUESTED, NULL);
		}
		case R5HOST_REQUEST_MOVE_RESIZE:
		{
			if (window == NULL)
				return B_BAD_VALUE;
			BMessage message(B_SET_PROPERTY);
			message.AddSpecifier("Frame");
			message.AddRect("data", BRect(request->left, request->top,
				request->right, request->bottom));
			return send_to_window(window, &message, NULL);
		}
		case R5HOST_REQUEST_WORKSPACE:
			if (request->left < 0 || request->left >= count_workspaces())
				return B_BAD_VALUE;
			activate_workspace(request->left);
			return B_OK;
		case R5HOST_REQUEST_SET_MODE:
			if (request->left < 64 || request->top < 64
				|| request->left > 8192 || request->top > 8192)
				return B_BAD_VALUE;
			return set_mode(request->left, request->top);
		case R5HOST_REQUEST_RESTORE_MODE:
			return restore_mode();
	}
	return B_BAD_VALUE;
}


/* Returns true if it did any. */
static bool
do_requests()
{
	bool any = false;
	while (sArea->request_tail != sArea->request_head) {
		barrier();
		r5host_window_request* request
			= &sArea->requests[sArea->request_tail % R5HOST_REQUESTS_MAX];
		status_t result = do_request(request);
		if (sVerbose || result != B_OK) {
			printf("r5windows: request %lu what %lu token %ld: %s\n",
				(unsigned long)request->id, (unsigned long)request->what,
				(long)request->token, strerror(result));
			fflush(stdout);
		}
		request->result = result;
		barrier();
		request->done = request->id;
		barrier();
		sArea->request_tail++;
		any = true;
	}
	return any;
}


/*	#pragma mark - */


/* Marks this program a background app, so R5's Deskbar does not list it:
   the flags are read from the executable when BApplication registers. */
static void
mark_background(const char* path)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return;
	uint32 flags = 0;
	if (fs_read_attr(fd, "BEOS:APP_FLAGS", B_APP_FLAGS_TYPE, 0, &flags,
			sizeof(flags)) != sizeof(flags) || (flags & B_BACKGROUND_APP) == 0) {
		flags |= B_BACKGROUND_APP;
		fs_write_attr(fd, "BEOS:APP_FLAGS", B_APP_FLAGS_TYPE, 0, &flags,
			sizeof(flags));
	}
	close(fd);
}


/* r5windows never runs its BApplication's looper, so nothing answers
   the B_QUIT_REQUESTED R5's registrar sends at Shut Down, which then
   waits on "Asking r5windows to quit" until the user kills it. Read the
   app port here instead, and leave when a quit request comes. */
static port_id sAppPort = -1;

static void
check_quit()
{
	if (sAppPort < 0 || port_count(sAppPort) <= 0)
		return;
	char buffer[256];
	int32 code;
	ssize_t size = read_port_etc(sAppPort, &code, buffer, sizeof(buffer),
		B_RELATIVE_TIMEOUT, 0);
	uint32 quit = B_QUIT_REQUESTED;
	for (ssize_t i = 0; i + 4 <= size && i < 64; i++) {
		if (memcmp(buffer + i, &quit, 4) == 0)
			exit(0);
	}
}


static r5host_windows*
open_area()
{
	r5host_windows* windows = NULL;
	size_t size = (sizeof(r5host_windows) + B_PAGE_SIZE - 1)
		& ~(B_PAGE_SIZE - 1);
	area_id area = create_area(R5HOST_WINDOWS_AREA, (void**)&windows,
		B_ANY_ADDRESS, size, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (area < 0) {
		fprintf(stderr, "r5windows: no area: %s\n", strerror(area));
		return NULL;
	}
	memset(windows, 0, sizeof(r5host_windows));
	windows->version = R5HOST_WINDOWS_VERSION;
	windows->active_token = -1;
	windows->event_sem = create_sem(0, "r5windows events");
	thread_info thread;
	get_thread_info(find_thread(NULL), &thread);
	windows->helper_team = thread.team;
	return windows;
}


int
main(int argc, char** argv)
{
	sVerbose = argc > 1 && strcmp(argv[1], "-v") == 0;
	mark_background(argv[0]);
	new(calloc(1, sizeof(BApplication))) BApplication(
		"application/x-vnd.idumych-r5windows");

	sArea = open_area();
	if (sArea == NULL)
		return 1;
	app_info info;
	thread_info self;
	get_thread_info(find_thread(NULL), &self);
	if (be_roster->GetRunningAppInfo(self.team, &info) == B_OK)
		sAppPort = info.port;
	read_screen();
	publish(read_list());
	barrier();
	sArea->magic = R5HOST_WINDOWS_MAGIC;

	/* With wake-ups from r5run (64-bit) and seamless on: when the
	   app_server has events for a window, a quick look (token order and
	   the two frontmost windows) every 30 ms while they come and for
	   150 ms after (menus and new windows show up a little after the
	   click), and a full read if it saw a change; otherwise a full read
	   every 500 ms as a safety net; off, once a second. Between reads it wakes every 50 ms for requests (at
	   once if r5host releases event_sem after queueing one).
	   Without events (32-bit): on, every 30 ms while things move, 100 ms
	   once they have been still for a second; off, the list once a second
	   and requests four times a second. */
	bigtime_t lastRead = 0, lastScreen = system_time(), lastChange = 0;
	bigtime_t fastUntil = 0, lastLook = 0;
	uint32 lastEvent = 0;
	bool wasEnabled = false;
	while (true) {
		bool enabled = sArea->enabled != 0;
		bool events = sArea->event_serial != 0;
		bigtime_t now = system_time();
		/* r5host gone with seamless on: follow_enabled() puts R5 back. */
		if (enabled && sEnabled && now - lastScreen >= 1000000
			&& !seamless_on())
			enabled = false;
		if (now - lastScreen >= 1000000) {
			read_screen();
			lastScreen = now;
		}
		bool read;
		if (events) {
			uint32 event = sArea->event_serial;
			if (event != lastEvent) {
				lastEvent = event;
				if (enabled)
					fastUntil = now + 150000;
			}
			read = enabled != wasEnabled
				|| now - lastRead >= (enabled ? 500000 : 1000000);
			if (!read && now < fastUntil && now - lastLook >= 30000) {
				lastLook = now;
				read = quick_changed();
			}
		} else
			read = enabled || sEnabled || now - lastRead >= 1000000;
		if (read) {
			if (publish(read_list()))
				lastChange = now;
			follow_enabled();
			lastRead = now;
		}
		wasEnabled = enabled;
		if (do_requests()) {
			read_screen();
			publish(read_list());
			lastRead = lastChange = lastScreen = system_time();
			fastUntil = lastRead + 150000;
		}
		check_quit();
		sArea->heartbeat++;
		if (events) {
			bigtime_t wait = system_time() < fastUntil ? 30000
				: enabled ? 50000 : 250000;
			acquire_sem_etc(sArea->event_sem, 1, B_RELATIVE_TIMEOUT, wait);
		} else {
			snooze(!enabled ? 250000
				: system_time() - lastChange < 1000000 ? 30000 : 100000);
		}
	}
	return 0;
}
