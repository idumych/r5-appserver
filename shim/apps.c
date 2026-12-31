/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Fixes for R5 applications (Tracker, the bundled apps and preferences)
 * running on Renku.
 *
 * Device ioctls: the opcodes are the same on R5 and Renku, but two
 * structures grew on Renku. R5 callers pass R5's size, so Renku's driver
 * wrote past their buffers (Tracker's automounter smashed its stack in
 * DeviceList::ScanDirectory):
 *   B_GET_GEOMETRY        R5 device_geometry is 20 bytes; Renku appends
 *                         bytes_per_physical_sector (24).
 *   B_GET_PARTITION_INFO  R5 partition_info is offset, size,
 *                         logical_block_size, session, partition, device[256];
 *                         Renku inserts physical_block_size after
 *                         logical_block_size.
 *
 * Programs started by R5 programs (load_image, execve):
 * - "/bin/x" and "/etc/x" are R5's /boot/beos/bin/x and /boot/beos/etc/x
 *   when R5 has that file: R5's Terminal runs /bin/sh -login, which is R5's
 *   bash 2.03 with R5's /etc/profile, and the R5 tools are its /bin.
 * - A Renku program started from the R5 world doesn't get the shim:
 *   LD_PRELOAD and LIBRARY_PATH are dropped from its environment (the shim's
 *   R5 stat layout and R5 paths broke Renku's ls and bash).
 */

#include <OS.h>
#include <Drivers.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "r5shim.h"


typedef struct r5_partition_info {
	off_t	offset;
	off_t	size;
	int32	logical_block_size;
	int32	session;
	int32	partition;
	char	device[256];
} r5_partition_info;


/*!	Handles ioctl op on fd for an R5 caller, if it needs converting:
	returns 1 with the result in *_result, else 0. real is Renku's ioctl.
*/
int
r5_convert_ioctl(int fd, unsigned long op, void* buffer,
	int (*real)(int, unsigned long, ...), int* _result)
{
	switch (op) {
		case B_GET_GEOMETRY:
		{
			device_geometry geometry;
			if (buffer == NULL)
				return 0;
			memset(&geometry, 0, sizeof(geometry));
			*_result = real(fd, op, &geometry, sizeof(geometry));
			if (*_result == 0)
				memcpy(buffer, &geometry, 20);
			return 1;
		}

		case B_GET_PARTITION_INFO:
		{
			partition_info info;
			r5_partition_info* r5 = (r5_partition_info*)buffer;
			if (buffer == NULL)
				return 0;
			memset(&info, 0, sizeof(info));
			*_result = real(fd, op, &info, sizeof(info));
			if (*_result == 0) {
				r5->offset = info.offset;
				r5->size = info.size;
				r5->logical_block_size = info.logical_block_size;
				r5->session = info.session;
				r5->partition = info.partition;
				memcpy(r5->device, info.device, sizeof(r5->device));
			}
			return 1;
		}
	}
	return 0;
}


//	#pragma mark - programs started from the R5 world


static const char*
root(void)
{
	const char* r5Root = getenv("R5_ROOT");
	return r5Root != NULL ? r5Root : "/boot/r5";
}


/*!	R5's file for "/bin/x" or "/etc/x" if R5 has one: in buffer, else NULL. */
const char*
r5_unix_path(const char* path, char* buffer, size_t size)
{
	static int (*realAccess)(const char*, int);

	if (strncmp(path, "/bin/", 5) != 0 && strncmp(path, "/etc/", 5) != 0)
		return NULL;
	if (path[5] == '\0')
		return NULL;
	if (snprintf(buffer, size, "%s/beos%s", root(), path) >= (int)size)
		return NULL;
	if (realAccess == NULL)
		realAccess = (int (*)(const char*, int))dlsym(RTLD_NEXT, "access");
	if (realAccess == NULL || realAccess(buffer, F_OK) != 0)
		return NULL;
	return buffer;
}


/*!	The environment for a program the R5 world starts at path (a Renku
	path): env itself for an R5 program, else a copy without LD_PRELOAD and
	LIBRARY_PATH, so Renku programs run without the shim. The copy is never
	freed: it is small, and execve doesn't return when it works.
*/
char**
r5_exec_env(const char* path, char** env)
{
	size_t length = strlen(root()), count = 0, i, j;
	char** copy;

	if (env == NULL || path == NULL
		|| (strncmp(path, root(), length) == 0 && path[length] == '/'))
		return env;

	while (env[count] != NULL)
		count++;
	copy = (char**)malloc((count + 1) * sizeof(char*));
	if (copy == NULL)
		return env;
	for (i = j = 0; i < count; i++) {
		if (strncmp(env[i], "LD_PRELOAD=", 11) == 0
			|| strncmp(env[i], "LIBRARY_PATH=", 13) == 0)
			continue;
		copy[j++] = env[i];
	}
	copy[j] = NULL;
	return copy;
}


int
execve(const char* path, char* const argv[], char* const env[])
{
	static int (*real)(const char*, char* const[], char* const[]);
	char buffer[B_PATH_NAME_LENGTH];
	const char* mapped = r5_path(path, buffer, sizeof(buffer));

	if (real == NULL) {
		real = (int (*)(const char*, char* const[], char* const[]))
			dlsym(RTLD_NEXT, "execve");
	}
	return real(mapped, argv, r5_exec_env(mapped, (char**)env));
}
