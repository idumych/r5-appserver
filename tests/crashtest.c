/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * crashtest: crashes (writes through a null pointer) after SECONDS, to test
 * how the shim handles a crashing R5 program.
 * usage: crashtest [SECONDS]
 * build: gcc -O2 -Wall -o build/crashtest tests/crashtest.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>


static void
crash(volatile int* pointer)
{
	*pointer = 42;
}


int
main(int argc, char** argv)
{
	sleep(argc > 1 ? atoi(argv[1]) : 0);
	fprintf(stderr, "crashtest: crashing now\n");
	crash(NULL);
	return 0;
}
