/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5stack: prints the stack (frame pointer chain) of every thread of a
 * running team, or of one thread, without stopping it for good: for hangs
 * in the R5 world, where Debugger's save-report has no stacks for threads
 * that aren't stopped. Each address is shown as image + offset; feed the
 * offsets to objdump for names (R5 binaries keep their symbols).
 *
 * usage: r5stack TEAM | -t THREAD
 *        r5stack -x TEAM OFFSET [WORDS]: dumps 32-bit words at OFFSET from
 *        the team's app image base (an address as objdump shows it)
 * build: gcc -O2 -Wall -o build/r5stack tools/r5stack.c
 */

#include <OS.h>
#include <image.h>
#include <debugger.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static team_id sTeam;
static port_id sNubPort;
static port_id sReplyPort;


static void
print_address(uint32 address)
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(sTeam, &cookie, &info) == B_OK) {
		uint32 text = (uint32)info.text;
		if (address >= text && address < text + info.text_size) {
			const char* name = strrchr(info.name, '/');
			printf("  %#010lx  %s + %#lx\n", (unsigned long)address,
				name != NULL ? name + 1 : info.name,
				(unsigned long)(address - text));
			return;
		}
	}
	printf("  %#010lx  ?\n", (unsigned long)address);
}


static int
read_memory(uint32 address, void* buffer, int32 size)
{
	debug_nub_read_memory message;
	debug_nub_read_memory_reply reply;
	int32 code;
	message.reply_port = sReplyPort;
	message.address = (void*)address;
	message.size = size;
	if (write_port(sNubPort, B_DEBUG_MESSAGE_READ_MEMORY, &message,
			sizeof(message)) != B_OK
		|| read_port(sReplyPort, &code, &reply, sizeof(reply)) < 0
		|| reply.error != B_OK || reply.size != size)
		return -1;
	memcpy(buffer, reply.data, size);
	return 0;
}


static void
print_stack(thread_id thread)
{
	debug_nub_get_cpu_state message;
	debug_nub_get_cpu_state_reply reply;
	thread_info info;
	uint32 frame, depth;
	int32 code;

	get_thread_info(thread, &info);
	printf("thread %ld %s (state %d)\n", (long)thread, info.name,
		(int)info.state);
	message.reply_port = sReplyPort;
	message.thread = thread;
	if (write_port(sNubPort, B_DEBUG_MESSAGE_GET_CPU_STATE, &message,
			sizeof(message)) != B_OK
		|| read_port(sReplyPort, &code, &reply, sizeof(reply)) < 0
		|| reply.error != B_OK) {
		printf("  no CPU state\n");
		return;
	}
	print_address(reply.cpu_state.eip);
	frame = reply.cpu_state.ebp;
	for (depth = 0; frame != 0 && depth < 64; depth++) {
		uint32 pair[2];
		if (read_memory(frame, pair, sizeof(pair)) != 0)
			break;
		if (pair[1] == 0)
			break;
		print_address(pair[1]);
		if (pair[0] <= frame)
			break;
		frame = pair[0];
	}
}


int
main(int argc, char** argv)
{
	thread_id only = -1, threads[256];
	int32 count = 0, debugged = 0, cookie = 0, i;
	thread_info info;
	port_id port;

	if (argc >= 4 && strcmp(argv[1], "-x") == 0) {
		image_info image;
		int32 imageCookie = 0, words = argc > 4 ? atol(argv[4]) : 8, w;
		uint32 address;
		sTeam = atol(argv[2]);
		while (get_next_image_info(sTeam, &imageCookie, &image) == B_OK
			&& image.type != B_APP_IMAGE)
			;
		address = (uint32)image.text + strtoul(argv[3], NULL, 16);
		port = create_port(64, "r5stack");
		sReplyPort = create_port(4, "r5stack reply");
		sNubPort = install_team_debugger(sTeam, port);
		if (sNubPort < 0)
			return 1;
		for (w = 0; w < words; w++) {
			uint32 value;
			if (read_memory(address + w * 4, &value, 4) != 0)
				break;
			printf("%#lx: %#010lx %ld\n", strtoul(argv[3], NULL, 16) + w * 4,
				(unsigned long)value, (long)value);
		}
		remove_team_debugger(sTeam);
		return 0;
	}
	if (argc == 3 && strcmp(argv[1], "-t") == 0) {
		only = atol(argv[2]);
		if (get_thread_info(only, &info) != B_OK) {
			fprintf(stderr, "r5stack: no thread %s\n", argv[2]);
			return 1;
		}
		sTeam = info.team;
	} else if (argc == 2)
		sTeam = atol(argv[1]);
	else {
		fprintf(stderr, "usage: r5stack TEAM | -t THREAD\n");
		return 1;
	}

	port = create_port(64, "r5stack");
	sReplyPort = create_port(4, "r5stack reply");
	sNubPort = install_team_debugger(sTeam, port);
	if (sNubPort < 0) {
		fprintf(stderr, "r5stack: can't debug team %ld: %s\n", (long)sTeam,
			strerror(sNubPort));
		return 1;
	}

	if (only >= 0)
		threads[count++] = only;
	else {
		while (count < 256 && get_next_thread_info(sTeam, &cookie, &info)
				== B_OK)
			threads[count++] = info.thread;
	}
	// A thread in receive_data() doesn't stop until data arrives; once the
	// debugger is gone it would then stop for the debug_server and stay
	// stopped (R5's picasso thread did). Such threads are left alone.
	for (i = 0; i < count; i++) {
		if (get_thread_info(threads[i], &info) == B_OK
			&& info.state == B_THREAD_RECEIVING) {
			printf("thread %ld %s: in receive_data, not stopped\n",
				(long)threads[i], info.name);
			threads[i--] = threads[--count];
			continue;
		}
		debug_thread(threads[i]);
	}

	// Wait until the threads have stopped (or 2 s pass).
	while (debugged < count) {
		union {
			debug_debugger_message_data data;
			char buffer[2048];
		} message;
		int32 code;
		if (read_port_etc(port, &code, &message, sizeof(message),
				B_RELATIVE_TIMEOUT, 2000000) < 0)
			break;
		if (code == B_DEBUGGER_MESSAGE_THREAD_DEBUGGED)
			debugged++;
	}

	for (i = 0; i < count; i++)
		print_stack(threads[i]);

	remove_team_debugger(sTeam);
	return 0;
}
