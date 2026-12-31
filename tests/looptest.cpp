// SPDX-License-Identifier: MIT
// End-to-end: a real R5 BLooper receives node monitor and live query
// messages through R5's own watch_node() and BQuery.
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
class BMessage { public: void PrintToStream() const; };
enum filter_result { B_SKIP_MESSAGE, B_DISPATCH_MESSAGE };
enum message_delivery { B_ANY_DELIVERY };
enum message_source { B_ANY_SOURCE };
typedef filter_result (*filter_hook)(BMessage*, BHandler**, BMessageFilter*);
class BMessageFilter { public: BMessageFilter(message_delivery, message_source, filter_hook); char pad[256]; };
class BLooper { public: BLooper(const char*, long, long); long Run(); bool Lock(); void Unlock();
	void AddCommonFilter(BMessageFilter*); };
class BMessenger { public: BMessenger(const BHandler*, const BLooper*, long*);
	BMessenger(const BMessenger&); ~BMessenger(); char pad[24]; };
class BVolume { public: BVolume(long); };
class BQuery { public: BQuery(); long SetVolume(const BVolume*); long SetPredicate(const char*);
	long SetTarget(BMessenger); long Fetch(); };
struct node_ref { long device; long long node; };
long watch_node(const node_ref*, unsigned long, const BHandler*, const BLooper*);

static int sCount;

static filter_result
hook(BMessage* message, BHandler**, BMessageFilter*)
{
	sCount++;
	message->PrintToStream();
	fflush(stdout);
	return B_SKIP_MESSAGE;
}

int
main()
{
	const char* dir = "/boot/home/looptest.dir";
	char path[256], path2[256];
	struct stat st;
	mkdir(dir, 0755);
	stat(dir, &st);

	BLooper* looper = new(malloc(4096)) BLooper("looptest", 10, 100);
	looper->AddCommonFilter(new(malloc(512)) BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, hook));
	looper->Run();

	node_ref ref = { st.st_dev, st.st_ino };
	printf("watch_node: %lx\n", watch_node(&ref, 0x0f, NULL, looper));
	BVolume* volume = new(malloc(256)) BVolume(st.st_dev);
	BQuery* query = new(malloc(4096)) BQuery();
	query->SetVolume(volume);
	query->SetPredicate("name==looptest_q*");
	long err = 0;
	BMessenger messenger(NULL, looper, &err);
	printf("messenger: %lx SetTarget: %lx\n", err, query->SetTarget(messenger));
	printf("Fetch: %lx\n", query->Fetch());
	fflush(stdout);

	snprintf(path, sizeof(path), "%s/looptest_q1", dir);
	snprintf(path2, sizeof(path2), "%s/looptest_q2", dir);
	close(open(path, O_CREAT | O_WRONLY, 0644));
	snooze(300000);
	rename(path, path2);
	snooze(300000);
	unlink(path2);
	snooze(500000);
	printf("received %d messages (want 2 + 3 + 2 = 7)\n", sCount);
	printf("stop: %lx\n", watch_node(&ref, 0, NULL, looper));
	return 0;
}
