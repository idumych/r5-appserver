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
 *
 * Time preferences: R5 kept the time zone file name and the RTC's GMT flag
 * in the kernel (_kget_tzfilename_, _kset_tzfilename_, _kget_rtc_info_).
 * The R5 world keeps its own, in R5's settings (r5shim_timezone), and
 * never changes Renku's clock or time zone: set_timezone and stime only
 * record or log. Signatures from Time's call sites:
 *   _kget_tzfilename_(char buffer[B_PATH_NAME_LENGTH]): B_NO_INIT if none
 *   _kset_tzfilename_(const char* name, size_t length, bool isGMT);
 *     Time passes (NULL, 0, isGMT) after writing RTC_time_settings
 *   _kget_rtc_info_(rtc_info*): 16 bytes, unused by Time
 *
 * getpid(): R5's returns the calling thread's id (libroot: mov %fs:4,%eax);
 * Renku's returns the team id. app_server's xgetpid() falls back to
 * getpid() when its cache lock is busy, so a window thread sometimes got
 * the main thread's id: it took the window lock for write as "main", then
 * asked for a read lock as itself (grLock uses the RenderContext's owner
 * thread), didn't count as the owner and waited on itself. Every other
 * window lock user then waited too: the R5 desktop froze (found with the
 * boot agent: lock at 0x1231b4, owner = main thread, recursion 4, while
 * main sat idle in dequeue_message). The shim's getpid() returns the
 * thread id when called from an R5 image, the team id otherwise.
 * NetPositive, libdevice, libatalk and syslog_daemon call getpid() too.
 *
 * xgetpid() also caches one (stack page, thread id) pair, and Renku hands a
 * dead thread's stack to the next new thread at once, so a new thread could
 * get a dead thread's id. The cache hit branch is patched in memory to
 * always read the id from TLS, after checking the bytes.
 */

#include <OS.h>
#include <Drivers.h>
#include <image.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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


//	#pragma mark - time zone


static void
timezone_file(char* path, size_t size)
{
	snprintf(path, size, "%s/home/config/settings/r5shim_timezone", root());
}


status_t
_kget_tzfilename_(char* buffer)
{
	char path[B_PATH_NAME_LENGTH];
	ssize_t length;
	int fd;

	timezone_file(path, sizeof(path));
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return B_NO_INIT;
	length = read(fd, buffer, B_PATH_NAME_LENGTH - 1);
	close(fd);
	if (length <= 0)
		return B_NO_INIT;
	buffer[length] = '\0';
	return B_OK;
}


static status_t
save_timezone(const char* name)
{
	char path[B_PATH_NAME_LENGTH];
	int fd;

	timezone_file(path, sizeof(path));
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return B_ERROR;
	write(fd, name, strlen(name));
	close(fd);
	return B_OK;
}


status_t
_kset_tzfilename_(const char* name, size_t length, bool isGMT)
{
	if (name != NULL && name[0] != '\0')
		return save_timezone(name);
	return B_OK;
}


status_t
_kget_rtc_info_(void* info)
{
	memset(info, 0, 16);
	*(uint32*)info = (uint32)real_time_clock();
	return B_OK;
}


/*!	R5's set_timezone(path to a time zone file): the R5 world's own. */
status_t
set_timezone(const char* name)
{
	if (name == NULL)
		return B_BAD_VALUE;
	return save_timezone(name);
}


/*!	R5's Time sets the clock with stime(); the R5 world leaves Renku's
	clock alone.
*/
int
stime(const time_t* t)
{
	fprintf(stderr, "r5shim: not setting Renku's clock\n");
	return 0;
}


//	#pragma mark - app_server's thread id cache


static void __attribute__((constructor))
patch_app_server_xgetpid(void)
{
	/* xgetpid at 0x6fca8: push %ebp; mov %esp,%ebp; sub $4,%esp;
	   lea -4(%ebp),%eax; shr $12,%eax ... cmp %eax,cache (0x6fccd);
	   jne miss (0x6fcd3, 75 1b) */
	static const uint8 kPrologue[] = { 0x55, 0x89, 0xe5, 0x83, 0xec, 0x04,
		0x8d, 0x45, 0xfc, 0xc1, 0xe8, 0x0c };
	image_info info;
	int32 cookie = 0;
	uint8* text;
	size_t length;

	while (get_next_image_info(0, &cookie, &info) == B_OK) {
		if (info.type == B_APP_IMAGE)
			break;
	}
	if (info.type != B_APP_IMAGE)
		return;
	length = strlen(info.name);
	if (length < 11 || strcmp(info.name + length - 11, "/app_server") != 0
		|| info.text_size < 0x6fcd5)
		return;

	text = (uint8*)info.text;
	if (memcmp(text + 0x6fca8, kPrologue, sizeof(kPrologue)) != 0
		|| text[0x6fccd] != 0x39 || text[0x6fcce] != 0x05
		|| text[0x6fcd3] != 0x75 || text[0x6fcd4] != 0x1b) {
		fprintf(stderr, "r5shim: unknown app_server, xgetpid not patched\n");
		return;
	}
	text[0x6fcd3] = 0xeb;
	if (getenv("R5SHIM_TRACE") != NULL)
		fprintf(stderr, "r5shim: app_server xgetpid patched\n");
}


//	#pragma mark - getpid


/*!	Whether address is in an image loaded from R5_ROOT (not the shim). */
static bool
is_r5_code(addr_t address)
{
	size_t length = strlen(root());
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(0, &cookie, &info) == B_OK) {
		if (address < (addr_t)info.text
			|| address >= (addr_t)info.text + info.text_size)
			continue;
		return strncmp(info.name, root(), length) == 0
			&& info.name[length] == '/'
			&& strstr(info.name, "libr5shim") == NULL;
	}
	return false;
}


pid_t
getpid(void)
{
	static pid_t (*real)(void);
	if (is_r5_code((addr_t)__builtin_return_address(0)))
		return find_thread(NULL);
	if (real == NULL)
		real = (pid_t (*)(void))dlsym(RTLD_NEXT, "getpid");
	return real();
}


//	#pragma mark - libnet


/*!	R5 libnet's _start_thread(function, name, data), imported by PoorMan:
	runs function(data) on a started thread (B_NORMAL_PRIORITY) and returns
	its id. R5's keeps a pool of finished threads for reuse; a new thread
	each time behaves the same for the caller. */
thread_id
_start_thread(thread_func function, const char* name, void* data)
{
	thread_id thread = spawn_thread(function, name, B_NORMAL_PRIORITY, data);
	if (thread >= 0)
		resume_thread(thread);
	return thread;
}


//	#pragma mark - disks


int
r5_is_written_disk(int fd)
{
	static int (*realIoctl)(int, unsigned long, void*, size_t);
	device_geometry geometry;
	int mode = fcntl(fd, F_GETFL);
	if (mode < 0 || (mode & O_ACCMODE) == O_RDONLY)
		return 0;
	if (realIoctl == NULL)
		realIoctl = (int (*)(int, unsigned long, void*, size_t))
			dlsym(RTLD_NEXT, "ioctl");
	return realIoctl(fd, B_GET_GEOMETRY, &geometry, sizeof(geometry)) == 0;
}
