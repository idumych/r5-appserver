/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5retag: the C version of mark-gcc295.py, for Renku systems without Python.
 * Retags BeOS R5 binaries as gcc 2.95 BeOS ones so that Renku's runtime
 * loader resolves their symbols globally (and so sees libr5shim).
 * usage: r5retag FILE...
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char kOld[] = "GCC: (GNU) 2.9-beos-991026";
static const char kNew[] = "GCC: (GNU) 2.95-beos-99102";

int
main(int argc, char** argv)
{
	int i;
	for (i = 1; i < argc; i++) {
		FILE* file = fopen(argv[i], "r+b");
		long size, at, count = 0;
		char* data;
		if (file == NULL)
			continue;
		fseek(file, 0, SEEK_END);
		size = ftell(file);
		data = malloc(size);
		rewind(file);
		if (data == NULL || fread(data, 1, size, file) != (size_t)size
			|| size < 4 || memcmp(data, "\177ELF", 4) != 0) {
			free(data);
			fclose(file);
			continue;
		}
		for (at = 0; at + (long)sizeof(kOld) - 1 <= size; at++) {
			if (memcmp(data + at, kOld, sizeof(kOld) - 1) == 0) {
				fseek(file, at, SEEK_SET);
				fwrite(kNew, 1, sizeof(kNew) - 1, file);
				count++;
			}
		}
		if (count > 0)
			printf("retagged %s (%ld)\n", argv[i], count);
		free(data);
		fclose(file);
	}
	return 0;
}
