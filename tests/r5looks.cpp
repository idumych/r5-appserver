/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Runs in the R5 world: opens one R5 window of each look at a known
 * content frame, for measuring the border and tab R5 draws around it
 * (r5windows' decoration table). Stays up for the given seconds.
 * usage: r5looks [seconds]
 * Build against R5's libbe (32-bit Renku, gcc 2.95):
 *   g++ -o r5looks tests/r5looks.cpp /boot/r5/lib/libbe.so
 * The R5 classes are declared by hand; only non-virtual calls.
 */

#include <OS.h>

#include <new.h>
#include <stdio.h>
#include <stdlib.h>

class BRect {
public:
	float left, top, right, bottom;
	BRect(float l, float t, float r, float b)
		: left(l), top(t), right(r), bottom(b) {}
	BRect(const BRect& o) : left(o.left), top(o.top), right(o.right),
		bottom(o.bottom) {}
};

enum window_look { LOOK_DUMMY = 0x7fffffff };
enum window_feel { FEEL_DUMMY = 0x7fffffff };

class BApplication {
public:
	BApplication(const char* signature);
	char _pad[2048];
};

class BFont {
public:
	BFont(const BFont* font);
	void SetSize(float size);
	float StringWidth(const char* string) const;
	char _pad[256];
};
extern const BFont* be_bold_font;
extern const BFont* be_plain_font;

class BWindow {
public:
	BWindow(BRect frame, const char* title, window_look look,
		window_feel feel, uint32 flags, uint32 workspaces);
	void Show();
	char _pad[4096];
};


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 60;
	new(calloc(1, sizeof(BApplication))) BApplication(
		"application/x-vnd.idumych-r5looks");
	static const struct { int look; const char* title; uint32 flags; } kLooks[] = {
		{ 1, "Titled", 0 },
		{ 11, "Document", 0 },
		{ 3, "Modal", 0 },
		{ 7, "Floating", 0 },
		{ 20, "Bordered", 0 },
		{ 19, "No border", 0 },
		{ 1, "Titled, not zoomable", 0x40 },
		{ 1, "Titled, not closable", 0x20 },
		{ 1, "Titled, neither", 0x60 },
		{ 7, "Floating, neither", 0x60 },
		{ 7, "Floating, not zoomable", 0x40 },
		{ 7, "Floating, with a much longer title", 0x60 },
	};
	for (int i = 0; i < (int)(sizeof(kLooks) / sizeof(kLooks[0])); i++) {
		float x = 60 + (i % 3) * 320, y = 80 + (i / 3) * 170;
		BWindow* window = new(calloc(1, sizeof(BWindow))) BWindow(
			BRect(x, y, x + 249, y + 99), kLooks[i].title,
			(window_look)kLooks[i].look, (window_feel)0, kLooks[i].flags,
			0xffffffff);
		window->BWindow::Show();
		printf("r5looks: look %d \"%s\" content (%g,%g)-(%g,%g)\n",
			kLooks[i].look, kLooks[i].title, x, y, x + 249, y + 99);
	}
	/* The title widths in the fonts a tab might use. */
	for (int i = 0; i < (int)(sizeof(kLooks) / sizeof(kLooks[0])); i++) {
		printf("r5looks: \"%s\"", kLooks[i].title);
		for (int bold = 1; bold >= 0; bold--) {
			for (int size = 9; size <= 12; size++) {
				BFont font(bold ? be_bold_font : be_plain_font);
				font.SetSize(size);
				printf(" %s%d=%.2f", bold ? "b" : "p", size,
					font.StringWidth(kLooks[i].title));
			}
		}
		printf("\n");
	}
	fflush(stdout);
	snooze(seconds * 1000000LL);
	return 0;
}
