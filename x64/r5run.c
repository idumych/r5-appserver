/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5run: runs one BeOS R5 team on 64-bit Renku.
 *
 *     r5run <Renku path of an R5 executable> [arguments...]
 *     r5run --selftest [calls]     32-bit entry and trap test, trap cost
 *
 * $R5_ROOT (default /boot/r5) is R5's /boot. If R5ENV_* variables are set,
 * the R5 team's environment is those, without the prefix; else r5run's own,
 * with R5's PATH and without Renku's PWD.
 * R5RUN_TRACE=1 logs every R5 kernel call.
 */
#include "r5run.h"
#include "r5run_private.h"

#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char** environ;


__attribute__((weak)) void
r5_register_table(void)
{
}


__attribute__((weak)) void
r5_register_net(void)
{
}


/*!	Copies strings into low memory as an R5 char* array. */
static uint32_t
copy_vector(char** strings, int count, uint32_t* cursor)
{
	uint32_t vector = *cursor;
	uint32_t* slots = (uint32_t*)r5_ptr(vector);
	*cursor += (count + 1) * 4;
	for (int i = 0; i < count; i++) {
		size_t length = strlen(strings[i]) + 1;
		memcpy(r5_ptr(*cursor), strings[i], length);
		slots[i] = *cursor;
		*cursor += length;
	}
	slots[count] = 0;
	*cursor = (*cursor + 3) & ~3u;
	return vector;
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: r5run <R5 executable> [arguments...]\n"
			"       r5run --selftest [calls]\n");
		return 2;
	}
	const char* program = argv[1];
	const char* leaf = strrchr(program, '/') ? strrchr(program, '/') + 1
		: program;
	if (r5_cpu_init(strncmp(program, "--selftest", 10) == 0 ? "selftest" : leaf)
			!= 0) {
		fprintf(stderr, "r5run: can't set up the 32-bit side\n");
		return 1;
	}
	r5_register_stubs();
	r5_register_table();
	r5_register_net();

	if (strcmp(program, "--selftest-fast") == 0)
		r5_selftest_fast(argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0)
			: 1000000);
	if (strcmp(program, "--selftest") == 0)
		r5_selftest(argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 1000000);

	uint32_t entry;
	int32_t app = r5_load_program(program, &entry);
	if (app < 0) {
		fprintf(stderr, "r5run: can't load %s: %s\n", program, strerror(app));
		return 1;
	}

	/* argv and environment for _start(argc, argv, envp) */
	char** r5argv = malloc(sizeof(char*) * (argc + 1));
	int r5argc = argc - 1;
	char appPath[1024];
	const char* root = r5run_root();
	size_t rootLength = strlen(root);
	if (strncmp(program, root, rootLength) == 0 && program[rootLength] == '/')
		snprintf(appPath, sizeof(appPath), "/boot%s", program + rootLength);
	else
		strlcpy(appPath, program, sizeof(appPath));
	r5argv[0] = appPath;
	for (int i = 2; i < argc; i++)
		r5argv[i - 1] = argv[i];

	int envCount = 0, prefixed = 0;
	for (char** e = environ; *e; e++) {
		envCount++;
		if (strncmp(*e, "R5ENV_", 6) == 0)
			prefixed++;
	}
	char** r5env = malloc(sizeof(char*) * (envCount + 1));
	int r5envc = 0;
	for (char** e = environ; *e; e++) {
		if (!prefixed) {
			/* Renku's PATH names Renku's programs: R5 gets its own */
			if (strncmp(*e, "PATH=", 5) == 0)
				r5env[r5envc++] = "PATH=.:/boot/home/config/bin:/boot/beos/bin"
					":/boot/beos/apps:/boot/beos/preferences:/boot/apps";
			else if (strncmp(*e, "PWD=", 4) != 0)	/* a Renku path */
				r5env[r5envc++] = *e;
		}
		else if (strncmp(*e, "R5ENV_", 6) == 0)
			r5env[r5envc++] = *e + 6;
	}

	size_t bytes = 4096;
	for (int i = 0; i < r5argc; i++)
		bytes += strlen(r5argv[i]) + 8;
	for (int i = 0; i < r5envc; i++)
		bytes += strlen(r5env[i]) + 8;
	uint32_t block;
	if (r5_create_low_area("r5 args", 0xe0000000, bytes,
			B_READ_AREA | B_WRITE_AREA, &block) < 0) {
		fprintf(stderr, "r5run: no memory for arguments\n");
		return 1;
	}
	uint32_t cursor = block;
	uint32_t argvAddress = copy_vector(r5argv, r5argc, &cursor);
	uint32_t envAddress = copy_vector(r5env, r5envc, &cursor);
	r5_run_main(entry, r5argc, argvAddress, envAddress);
}
