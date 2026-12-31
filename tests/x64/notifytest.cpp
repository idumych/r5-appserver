/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * 64-bit test of x64/kobj_notify.c: a node monitor on a directory, through
 * r5_notify_target(), must arrive on the "app" port as an R5 flattened
 * message ('FOB1', code 'pjpp') to the app's token. Renku's BMessage
 * reads R5's format, so it checks the fields.
 * Build on 64-bit Renku:
 *   gcc -c -Ix64 -o kobj_notify.o x64/kobj_notify.c
 *   g++ -o notifytest tests/x64/notifytest.cpp kobj_notify.o -lbe
 */

#include <Message.h>
#include <NodeMonitor.h>
#include <OS.h>

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
void r5_notify_target(port_id port, int32 token, int create,
	port_id* kernelPort, int32* kernelToken);
status_t _kern_start_watching(dev_t device, ino_t node, uint32 flags,
	port_id port, uint32 token);
}

static int sFailures;

#define CHECK(what, condition) do { \
	bool _ok = (condition); \
	printf("%s %s\n", _ok ? "ok  " : "FAIL", what); \
	if (!_ok) sFailures++; \
} while (0)


int
main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/tmp/notifytest";
	char path[256];
	struct stat st;
	port_id app = create_port(10, "app looper");
	port_id kernelPort;
	int32 kernelToken, code;
	char buffer[4096];

	mkdir(dir, 0755);
	stat(dir, &st);
	r5_notify_target(app, 1234, 1, &kernelPort, &kernelToken);
	CHECK("the kernel gets r5run's port", kernelPort != app && kernelPort >= 0);
	CHECK("watch the directory", _kern_start_watching(st.st_dev, st.st_ino,
		B_WATCH_DIRECTORY, kernelPort, kernelToken) == B_OK);

	snprintf(path, sizeof(path), "%s/file-%d", dir, (int)getpid());
	close(open(path, O_CREAT | O_WRONLY, 0644));

	ssize_t size = read_port_etc(app, &code, buffer, sizeof(buffer),
		B_RELATIVE_TIMEOUT, 2000000);
	CHECK("a message arrives on the app's port", size > 0);
	CHECK("with R5's code 'pjpp'", code == 'pjpp');
	CHECK("in R5's format 'FOB1'", size > 4
		&& *(uint32*)buffer == 'FOB1');
	CHECK("its size field is right", *(int32*)(buffer + 8) == size);
	CHECK("its target is the app's token", *(int32*)(buffer + 17) == 1234);

	BMessage message;
	CHECK("Renku's BMessage reads it", message.Unflatten(buffer) == B_OK);
	message.PrintToStream();
	CHECK("what is B_NODE_MONITOR", message.what == B_NODE_MONITOR);
	CHECK("opcode B_ENTRY_CREATED",
		message.GetInt32("opcode", -1) == B_ENTRY_CREATED);
	CHECK("name is the file's", message.GetString("name", NULL) != NULL
		&& strcmp(message.GetString("name", ""), strrchr(path, '/') + 1) == 0);
	CHECK("directory is the watched one",
		message.GetInt64("directory", -1) == st.st_ino);
	CHECK("device", message.GetInt32("device", -1) == st.st_dev);

	unlink(path);
	size = read_port_etc(app, &code, buffer, sizeof(buffer),
		B_RELATIVE_TIMEOUT, 2000000);
	CHECK("B_ENTRY_REMOVED arrives too", size > 0
		&& message.Unflatten(buffer) == B_OK
		&& message.GetInt32("opcode", -1) == B_ENTRY_REMOVED);

	port_id again;
	int32 againToken;
	r5_notify_target(app, 1234, 0, &again, &againToken);
	CHECK("the same target maps to the same token",
		again == kernelPort && againToken == kernelToken);

	printf("%d failure(s)\n", sFailures);
	return sFailures;
}
