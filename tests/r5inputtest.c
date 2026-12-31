/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Reads r5host's input events from its port and prints them, as the
 * r5host_input add-on would read them in R5's input_server.
 *   gcc -o r5inputtest tests/r5inputtest.c && ./r5inputtest [COUNT]
 * Move the mouse over r5host's window first: r5host creates the port then.
 */
#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../accelerant/r5host_shared.h"

int
main(int argc, char** argv)
{
	int count = argc > 1 ? atoi(argv[1]) : 5;
	port_id port = find_port(R5HOST_INPUT_PORT);
	if (port < 0) {
		printf("no port \"%s\"\n", R5HOST_INPUT_PORT);
		return 1;
	}
	while (count-- > 0) {
		r5host_event event;
		int32 code;
		ssize_t size = read_port_etc(port, &code, &event, sizeof(event),
			B_RELATIVE_TIMEOUT, 10000000);
		if (size < 0) {
			printf("read_port: %s\n", strerror(size));
			return 1;
		}
		printf("%zd bytes, code %.4s: %.4s when %lld at %.3f,%.3f buttons %d "
			"clicks %d key %d bytes '%s'\n", size, (char*)&code,
			(char*)&event.what, (long long)event.when, event.x, event.y,
			(int)event.buttons, (int)event.clicks, (int)event.key,
			event.bytes);
	}
	return 0;
}
