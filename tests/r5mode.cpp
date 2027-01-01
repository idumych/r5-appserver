// SPDX-License-Identifier: MIT
// Shows or sets R5's screen mode through R5's own BScreen (an R5 program:
// build on 32-bit Renku with
//   g++ -I/boot/system/develop/headers/os/add-ons/graphics -o r5mode \
//       tests/r5mode.cpp /boot/r5/beos/system/lib/libbe.so
// and run it in the R5 world, under r5run on 64-bit Renku).
// usage: r5mode                 each workspace's mode
//        r5mode W H             the current workspace only
//        r5mode W H all         every workspace (SetMode by index)
#include <Accelerant.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// R5 libbe classes, declared by hand: only direct calls, sizes padded.
// screen_id comes from GraphicsDefs.h (via Accelerant.h).
class BApplication { public: BApplication(const char*); char pad[2048]; };
class BScreen { public: BScreen(screen_id); ~BScreen();
	long GetMode(unsigned long, display_mode*);
	long SetMode(unsigned long, display_mode*, bool); char pad[64]; };
long count_workspaces();
long current_workspace();

static void
show(BScreen& screen, unsigned long workspace)
{
	display_mode mode;
	long status = screen.GetMode(workspace, &mode);
	printf("workspace %ld: %s %ux%u virtual %ux%u space %#lx\n",
		(long)workspace, status == 0 ? "ok" : "error",
		mode.timing.h_display, mode.timing.v_display, mode.virtual_width,
		mode.virtual_height, (unsigned long)mode.space);
}

int
main(int argc, char** argv)
{
	new BApplication("application/x-vnd.idumych-r5mode");
	screen_id mainScreen;
	mainScreen.id = 0;
	BScreen screen(mainScreen);
	long count = count_workspaces();
	printf("%ld workspaces, current %ld\n", count, current_workspace());
	if (argc >= 3) {
		display_mode mode;
		screen.GetMode(0xffffffff, &mode);
		mode.timing.h_display = mode.virtual_width = atoi(argv[1]);
		mode.timing.v_display = mode.virtual_height = atoi(argv[2]);
		mode.h_display_start = mode.v_display_start = 0;
		bigtime_t start = system_time();
		long status = screen.SetMode(0xffffffff, &mode, false);
		printf("SetMode current: %#lx (%lld us)\n", status,
			system_time() - start);
		if (argc >= 4 && strcmp(argv[3], "all") == 0) {
			for (long i = 0; i < count; i++) {
				if (i == current_workspace())
					continue;
				display_mode other = mode;
				status = screen.SetMode(i, &other, false);
				printf("SetMode %ld: %#lx\n", i, status);
			}
		}
	}
	for (long i = 0; i < count; i++)
		show(screen, i);
	return 0;
}
