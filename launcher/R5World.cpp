/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5World: the "BeOS R5" launcher in Renku's Deskbar menu. Starts the R5
 * world with run-r5.sh, or, when R5_ROOT is not set up yet, says how to
 * run r5setup with the user's own BeOS 5 CD.
 */
#include <Alert.h>
#include <Application.h>
#include <Entry.h>
#include <Path.h>
#include <Roster.h>
#include <String.h>

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char* kSignature = "application/x-vnd.idumych-R5World";
static const char* kHostSignature = "application/x-vnd.idumych-r5host";
static const char* kTerminalSignature = "application/x-vnd.Haiku-Terminal";

// The file r5setup installs that tells an up-to-date R5_ROOT: the shim on
// 32-bit Renku; on 64-bit Renku (r5run, no shim) the accelerant.
#ifdef __x86_64__
static const char* kMarkBuild = "/build/r5host.accelerant";
static const char* kMarkRoot = "/beos/system/add-ons/accelerants/r5host.accelerant";
#else
static const char* kMarkBuild = "/build/libr5shim.so";
static const char* kMarkRoot = "/lib/libr5shim.so";
#endif


static bool
Exists(const BString& dir, const char* sub)
{
	BString path(dir);
	path << sub;
	struct stat st;
	return stat(path.String(), &st) == 0;
}


class R5World : public BApplication {
public:
	R5World() : BApplication(kSignature) {}

	virtual void ReadyToRun()
	{
		Start();
		Quit();
	}

private:
	BString AppDirectory()
	{
		app_info info;
		BPath path;
		if (GetAppInfo(&info) != B_OK || path.SetTo(&info.ref) != B_OK
			|| path.GetParent(&path) != B_OK)
			return "/boot/system/apps/R5World";
		return path.Path();
	}

	void Start()
	{
		BString dir = AppDirectory();
		BString root("/boot/r5");
		if (getenv("R5_ROOT") != NULL && getenv("R5_ROOT")[0] != '\0')
			root = getenv("R5_ROOT");

		if (be_roster->IsRunning(kHostSignature)) {
			be_roster->ActivateApp(be_roster->TeamFor(kHostSignature));
			return;
		}
		if (!Exists(root, "/beos/system/servers/app_server.orig")
			|| !Exists(root, kMarkRoot)) {
			NotSetUp(root);
			return;
		}

		mkdir("/tmp/r5", 0755);
		// After an update of this package, bring R5_ROOT's copies of the
		// shim and add-ons up to date first.
		BString command;
		command << "cmp -s '" << dir << kMarkBuild << "' '" << root
			<< kMarkRoot << "' || R5_ROOT='" << root << "' '" << dir
			<< "/build/r5setup' > /tmp/r5/r5setup.log 2>&1";
		system(command.String());

		if (fork() == 0) {
			BString script(dir);
			script << "/run-r5.sh";
			int log = open("/tmp/r5/run-r5.log", O_WRONLY | O_CREAT | O_TRUNC,
				0644);
			int null = open("/dev/null", O_RDONLY);
			setsid();
			dup2(null, 0);
			dup2(log, 1);
			dup2(log, 2);
			setenv("R5_ROOT", root.String(), 1);
			execl("/bin/sh", "sh", script.String(), (char*)NULL);
			_exit(1);
		}
	}

	void NotSetUp(const BString& root)
	{
		BString text;
		text << "BeOS R5 is not set up yet.\n\n"
			"R5 World runs your own copy of BeOS 5. Copy it in once, in a "
			"Terminal:\n\n"
			"    r5setup /path/to/BeOS5.cue\n\n"
			"Give it your BeOS 5 CD image (.cue, .bin or .iso) or a mounted "
			"BeOS 5 volume. It sets up " << root << ".";
		BAlert* alert = new BAlert("BeOS R5", text.String(), "Cancel",
			"Open Terminal", NULL, B_WIDTH_AS_USUAL, B_INFO_ALERT);
		if (alert->Go() != 1)
			return;

		BString script;
		script << "echo 'BeOS R5 is not set up yet. Run:'; echo; "
			"echo '    r5setup /path/to/BeOS5.cue'; echo; "
			"echo 'with your BeOS 5 CD image (.cue, .bin or .iso) or a mounted "
			"BeOS 5 volume. It sets up " << root << ".'; "
			"echo 'Then start BeOS R5 from the Deskbar again.'; echo; "
			"exec /bin/bash -l";
		const char* args[] = { "-t", "BeOS R5 setup", "/bin/sh", "-c",
			script.String() };
		be_roster->Launch(kTerminalSignature, 5, (char**)args);
	}
};


int
main()
{
	R5World app;
	app.Run();
	return 0;
}
