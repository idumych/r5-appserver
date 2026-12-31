// SPDX-License-Identifier: MIT
// R5's node monitor and live queries under r5run: an R5 BLooper watches a
// directory (watch_node) and another is the target of a live BQuery. The
// program creates, renames and removes files itself, then waits while
// Renku does the same (tests/x64-fswatch.sh), and prints every message:
//   <looper> <what> opcode=<n> name=<name>
// Build on the 32-bit VM with gcc 2.95 (R5's ABI):
//   g++ -O -o fswatch tests/fswatch.cpp -lbe
#include <OS.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <new.h>

// R5 libbe classes, declared by hand: only direct calls, sizes padded.
class BHandler;
class BMessageFilter;
class BMessage {
public:
	long FindInt32(const char*, long*) const;
	long FindString(const char*, const char**) const;
};
enum filter_result { B_SKIP_MESSAGE, B_DISPATCH_MESSAGE };
enum message_delivery { B_ANY_DELIVERY };
enum message_source { B_ANY_SOURCE };
typedef filter_result (*filter_hook)(BMessage*, BHandler**, BMessageFilter*);
class BMessageFilter {
public:
	BMessageFilter(message_delivery, message_source, filter_hook);
	char pad[256];
};
class BLooper {
public:
	BLooper(const char*, long, long);
	long Run();
	void AddCommonFilter(BMessageFilter*);
};
class BMessenger {
public:
	BMessenger(const BHandler*, const BLooper*, long*);
	BMessenger(const BMessenger&);
	~BMessenger();
	char pad[24];
};
class BVolume { public: BVolume(long); char pad[64]; };
class BQuery {
public:
	BQuery();
	long SetVolume(const BVolume*);
	long SetPredicate(const char*);
	long SetTarget(BMessenger);
	long Fetch();
};
struct node_ref { long device; long long node; };
long watch_node(const node_ref*, unsigned long, const BHandler*,
	const BLooper*);

#define B_WATCH_DIRECTORY	0x08

static int sMessages;


static void
print(const char* looper, BMessage* message)
{
	long opcode = -1;
	const char* name = "-";
	message->FindInt32("opcode", &opcode);
	message->FindString("name", &name);
	printf("%s opcode=%ld name=%s\n", looper, opcode, name);
	fflush(stdout);
	atomic_add((long*)&sMessages, 1);
}


static filter_result
monitor_hook(BMessage* message, BHandler**, BMessageFilter*)
{
	print("monitor", message);
	return B_SKIP_MESSAGE;
}


static filter_result
query_hook(BMessage* message, BHandler**, BMessageFilter*)
{
	print("query", message);
	return B_SKIP_MESSAGE;
}


static BLooper*
start_looper(const char* name, filter_hook hook)
{
	BLooper* looper = new(malloc(4096)) BLooper(name, 10, 100);
	looper->AddCommonFilter(new(malloc(512)) BMessageFilter(B_ANY_DELIVERY,
		B_ANY_SOURCE, hook));
	looper->Run();
	return looper;
}


int
main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/boot/home/fswatch.dir";
	int wait = argc > 2 ? atoi(argv[2]) : 0;
	char path[256], path2[256];
	struct stat st;
	long error = 0;

	mkdir(dir, 0755);
	if (stat(dir, &st) != 0) {
		printf("no %s\n", dir);
		return 1;
	}

	BLooper* monitor = start_looper("monitor", monitor_hook);
	BLooper* target = start_looper("query", query_hook);

	node_ref ref = { st.st_dev, st.st_ino };
	printf("watch_node %lx\n", watch_node(&ref, B_WATCH_DIRECTORY, NULL,
		monitor));
	BVolume* volume = new(malloc(256)) BVolume(st.st_dev);
	BQuery* query = new(malloc(4096)) BQuery();
	query->SetVolume(volume);
	query->SetPredicate("name==fswatch_*");
	BMessenger messenger(NULL, target, &error);
	printf("SetTarget %lx\n", query->SetTarget(messenger));
	printf("Fetch %lx\n", query->Fetch());
	fflush(stdout);

	// R5's own changes
	snprintf(path, sizeof(path), "%s/fswatch_r5", dir);
	snprintf(path2, sizeof(path2), "%s/fswatch_r5_moved", dir);
	close(open(path, O_CREAT | O_WRONLY, 0644));
	snooze(200000);
	rename(path, path2);
	snooze(200000);
	unlink(path2);
	snooze(300000);
	printf("r5 done\n");
	fflush(stdout);

	// Renku's, while we wait
	snooze(wait * 1000000LL);
	printf("received %d messages\n", sMessages);
	printf("stop %lx\n", watch_node(&ref, 0, NULL, monitor));
	return 0;
}
