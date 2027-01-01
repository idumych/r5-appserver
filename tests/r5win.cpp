// SPDX-License-Identifier: MIT
// Opens an R5 window at a given frame and keeps it for a while, to see what
// R5 does with windows when the screen mode changes. An R5 program: build on
// 32-bit Renku with
//   g++ -o r5win tests/r5win.cpp /boot/r5/beos/system/lib/libbe.so
// usage: r5win LEFT TOP RIGHT BOTTOM [SECONDS]
#include <OS.h>
#include <stdio.h>
#include <stdlib.h>
#include <new.h>

// R5 libbe classes, declared by hand: only direct calls, sizes padded.
// R5's BRect has a copy constructor, so gcc 2.95 passes it by reference.
struct BRect { float left, top, right, bottom;
	BRect(float l, float t, float r, float b)
		: left(l), top(t), right(r), bottom(b) {}
	BRect(const BRect& o)
		: left(o.left), top(o.top), right(o.right), bottom(o.bottom) {} };
class BApplication { public: BApplication(const char*); char pad[2048]; };
enum window_type { B_TITLED_WINDOW = 1 };
class BLooper { public: bool Lock(); void Unlock(); };
class BWindow { public: BWindow(BRect, const char*, window_type,
	unsigned long, unsigned long); void Show(); BRect Frame() const;
	char pad[4096]; };

int
main(int argc, char** argv)
{
	if (argc < 5)
		return 1;
	new BApplication("application/x-vnd.idumych-r5win");
	BRect frame(atof(argv[1]), atof(argv[2]), atof(argv[3]), atof(argv[4]));
	// no flags, B_CURRENT_WORKSPACE = 0
	BWindow* window = new(new char[sizeof(BWindow)]) BWindow(frame,
		"r5win", B_TITLED_WINDOW, 0, 0);
	BLooper* looper = (BLooper*)window;	// its first base class
	window->Show();
	int seconds = argc > 5 ? atoi(argv[5]) : 30;
	for (int i = 0; i < seconds; i++) {
		if (looper->Lock()) {
			BRect f = window->Frame();
			looper->Unlock();
			printf("frame %g %g %g %g\n", f.left, f.top, f.right, f.bottom);
			fflush(stdout);
		}
		snooze(1000000);
	}
	return 0;
}
