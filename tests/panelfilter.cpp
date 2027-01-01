// SPDX-License-Identifier: MIT
// R5 test program: opens a file panel on a directory with a BRefFilter
// that prints every entry Tracker asks about, with its node, stat mode and
// MIME type, and what the translation kit identifies it as (in Tracker's
// thread, as Backgrounds' image filter does), then accepts it. Quits after a few seconds. stat_beos is
// R5's struct stat in the headers of 32-bit Renku, where this is built.
//   panelfilter [directory]	(build with gcc2 on R5:
//   g++ -o panelfilter panelfilter.cpp -lbe -ltracker -ltranslation)
#include <Application.h>
#include <Entry.h>
#include <File.h>
#include <FilePanel.h>
#include <TranslatorRoster.h>
#include <string.h>
#include <Node.h>
#include <stdio.h>
#include <sys/stat.h>

class PrintFilter : public BRefFilter {
public:
	bool Filter(const entry_ref* ref, BNode* node, struct stat_beos* st,
		const char* mimetype)
	{
		printf("filter: %s node %p mode %o type %s\n", ref->name, node,
			st != NULL ? ((unsigned*)st)[3] : 0,	/* R5 st_mode: offset 12 */
			mimetype != NULL ? mimetype : "(null)");
		/* as Backgrounds' ImageFilter, in Tracker's thread */
		BFile file(ref, B_READ_ONLY);
		translator_info info;
		status_t status = BTranslatorRoster::Default()->Identify(&file, NULL,
			&info, 0, mimetype, 0);
		printf("  identify: %s\n", status == B_OK ? info.name
			: strerror(status));
		fflush(stdout);
		return true;
	}
};

class App : public BApplication {
public:
	App(const char* dir) : BApplication("application/x-vnd.r5x64-panelfilter")
	{
		entry_ref ref;
		get_ref_for_path(dir, &ref);
		fPanel = new BFilePanel(B_OPEN_PANEL, NULL, &ref, 0, false, NULL,
			&fFilter);
	}
	void ReadyToRun()
	{
		fPanel->Show();
		SetPulseRate(5000000);
	}
	void Pulse() { PostMessage(B_QUIT_REQUESTED); }
private:
	PrintFilter	fFilter;
	BFilePanel*	fPanel;
};

int
main(int argc, char** argv)
{
	App app(argc > 1 ? argv[1] : "/boot/home");
	app.Run();
	return 0;
}
