/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5shim: preloaded into BeOS R5 servers and apps running on Renku.
 * - Maps R5's file system layout onto an R5 tree (R5_ROOT, default /boot/r5):
 *   /boot/beos, /boot/home, /boot/apps, ... and /dev/graphics, /dev/audio.
 * - Answers find_directory() with R5's directories.
 * - Tells the app_server that the fake graphics device uses r5host.accelerant.
 * - Stubs R5 private calls Renku lacks (stubs.inc), logging each use.
 */

#include <OS.h>
#include <image.h>
#include <FindDirectory.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "r5shim.h"


#define R5_GET_ACCELERANT_SIGNATURE	0x206c
#define R5_DEVICE_NAME				"r5host"
#define R5_ACCELERANT				"r5host.accelerant"

static const char* kPrefixes[] = {
	"/boot/beos", "/boot/home", "/boot/apps", "/boot/preferences",
	"/boot/var", "/boot/demos", "/boot/optional", NULL
};


static const char*
r5_root(void)
{
	const char* root = getenv("R5_ROOT");
	return root != NULL ? root : "/boot/r5";
}


/*!	The mapped path in buffer; "" (no such file) if it doesn't fit, so a
	cut path can never name another file. */
static const char*
mapped(char* buffer, size_t size, const char* format, const char* a,
	const char* b)
{
	if ((size_t)snprintf(buffer, size, format, a, b) >= size)
		buffer[0] = '\0';
	return buffer;
}


/*!	Returns the Renku path for an R5 path: in buffer, or path itself. */
const char*
r5_path(const char* path, char* buffer, size_t size)
{
	int i;
	if (path == NULL)
		return path;

	if (strncmp(path, "/dev/graphics", 13) == 0
		&& (path[13] == '\0' || path[13] == '/')) {
		return mapped(buffer, size, "%s/dev/graphics%s", r5_root(), path + 13);
	}
	/* On R5, /system is /boot/beos/system (media_addon_server scans
	   /system/add-ons/media); on Renku it would be Renku's. */
	if (strncmp(path, "/system", 7) == 0
		&& (path[7] == '\0' || path[7] == '/')) {
		return mapped(buffer, size, "%s/beos%s", r5_root(), path);
	}
	/* R5's sound drivers see only the R5 world's device (media.c). */
	if (strncmp(path, "/dev/audio", 10) == 0
		&& (path[10] == '\0' || path[10] == '/')) {
		return mapped(buffer, size, "%s/dev/audio%s", r5_root(), path + 10);
	}
	if (r5_unix_path(path, buffer, size) != NULL)
		return buffer;
	for (i = 0; kPrefixes[i] != NULL; i++) {
		size_t length = strlen(kPrefixes[i]);
		if (strncmp(path, kPrefixes[i], length) == 0
			&& (path[length] == '\0' || path[length] == '/')) {
			return mapped(buffer, size, "%s%s", r5_root(), path + 5);
		}
	}
	return path;
}


static int sTrace = -1;

static void
trace(const char* format, ...)
{
	va_list args;
	if (sTrace < 0)
		sTrace = getenv("R5SHIM_TRACE") != NULL;
	if (!sTrace)
		return;
	va_start(args, format);
	fputs("r5shim: ", stderr);
	vfprintf(stderr, format, args);
	fputc('\n', stderr);
	va_end(args);
}


static void*
next(const char* name)
{
	void* function = dlsym(RTLD_NEXT, name);
	if (function == NULL)
		fprintf(stderr, "r5shim: no next %s\n", name);
	return function;
}


//	#pragma mark - files


static int sGraphicsFD = -1;

static int in_renku_image(void* address);


/*!	Refuses a write to Renku's system files (kernel.c): -1 and errno, or
	0. Renku's own libraries in R5 programs (libnetwork's settings) may. */
static int
write_refused(const char* what, const char* path, void* caller)
{
	if (path == NULL || in_renku_image(caller)
		|| !r5_protected_entry(-1, path))
		return 0;
	errno = r5_refuse_write(what, path);
	return -1;
}


static int
fopen_writes(const char* mode)
{
	return mode != NULL && (mode[0] != 'r' || strchr(mode, '+') != NULL);
}


int
open(const char* path, int flags, ...)
{
	static int (*real)(const char*, int, ...);
	char buffer[B_PATH_NAME_LENGTH];
	const char* mapped = r5_path(path, buffer, sizeof(buffer));
	mode_t mode = 0;
	int fd;

	if ((flags & O_CREAT) != 0) {
		va_list args;
		va_start(args, flags);
		mode = va_arg(args, int);
		va_end(args);
	}
	if (real == NULL)
		real = (int (*)(const char*, int, ...))next("open");
	if (((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC)) != 0)
		&& write_refused("open", mapped, __builtin_return_address(0)))
		return -1;

	fd = real(mapped, flags, mode);
	if (fd >= 0 && r5_is_written_disk(fd)) {
		close(fd);
		fd = real(mapped, (flags & ~O_ACCMODE) | O_RDONLY, mode);
	}
	trace("open %s -> %d", mapped, fd);
	if (fd >= 0 && mapped != path && strstr(mapped, "/dev/graphics/") != NULL)
		sGraphicsFD = fd;
	return fd;
}


/* Renku's unistd.h turns ioctl into a macro; R5 binaries import the plain symbol. */
#undef ioctl

int
ioctl(int fd, unsigned long op, ...)
{
	static int (*real)(int, unsigned long, ...);
	va_list args;
	void* buffer;
	size_t length;

	va_start(args, op);
	buffer = va_arg(args, void*);
	length = va_arg(args, size_t);
	va_end(args);

	trace("ioctl %d %#lx", fd, op);
	if (fd >= 0 && fd == sGraphicsFD && op == R5_GET_ACCELERANT_SIGNATURE) {
		strlcpy((char*)buffer, R5_ACCELERANT, length > 0 ? length : 64);
		return 0;
	}
	if (real == NULL)
		real = (int (*)(int, unsigned long, ...))next("ioctl");
	{
		int result;
		if (r5_media_ioctl(fd, op, buffer, &result))
			return result;
		if (r5_convert_ioctl(fd, op, buffer, real, &result))
			return result;
		if (r5_tty_ioctl(fd, op, buffer, real, &result))
			return result;
	}
	return real(fd, op, buffer, length);
}


#define MAPPED1(ret, name, type1)							\
	ret name(const char* path, type1 a)							\
	{															\
		static ret (*real)(const char*, type1);					\
		char buffer[B_PATH_NAME_LENGTH];						\
		if (real == NULL)										\
			real = (ret (*)(const char*, type1))next(#name);	\
		trace(#name " %s", path);								\
		return real(r5_path(path, buffer, sizeof(buffer)), a);	\
	}

/*!	BeOS R5's struct stat: 60 bytes. Renku's is larger, so R5 callers get
	their own layout, converted from Renku's.
*/
typedef struct r5_stat {
	int32		st_dev;
	int64		st_ino;
	uint32		st_mode;
	uint32		st_nlink;
	uint32		st_uid;
	uint32		st_gid;
	int64		st_size;
	int32		st_rdev;
	uint32		st_blksize;
	int32		r5_atime;
	int32		r5_mtime;
	int32		r5_ctime;
	int32		r5_crtime;
} _PACKED r5_stat;


static void
to_r5_stat(const struct stat* st, r5_stat* r5)
{
	r5->st_dev = st->st_dev;
	r5->st_ino = st->st_ino;
	r5->st_mode = st->st_mode;
	r5->st_nlink = st->st_nlink;
	r5->st_uid = st->st_uid;
	r5->st_gid = st->st_gid;
	r5->st_size = st->st_size;
	r5->st_rdev = st->st_rdev;
	r5->st_blksize = st->st_blksize;
	r5->r5_atime = st->st_atim.tv_sec;
	r5->r5_mtime = st->st_mtim.tv_sec;
	r5->r5_ctime = st->st_ctim.tv_sec;
	r5->r5_crtime = st->st_crtim.tv_sec;
}


/* Renku's sys/stat.h declares stat() with its own struct, so the wrappers get
   other C names and are exported as stat and lstat by assembler aliases. */
#define MAPPED_STAT(name)										\
	int r5shim_##name(const char* path, r5_stat* r5)			\
	{															\
		static int (*real)(const char*, struct stat*);			\
		char buffer[B_PATH_NAME_LENGTH];						\
		struct stat st;											\
		int result;												\
		if (real == NULL)										\
			real = (int (*)(const char*, struct stat*))next(#name);	\
		trace(#name " %s", path);								\
		result = real(r5_path(path, buffer, sizeof(buffer)), &st);	\
		if (result == 0)										\
			to_r5_stat(&st, r5);								\
		return result;											\
	}

MAPPED_STAT(stat)
MAPPED_STAT(lstat)
__asm__(".globl stat\n.set stat, r5shim_stat\n"
	".globl lstat\n.set lstat, r5shim_lstat\n");
/*	The same, for calls that write: refused for Renku's system files. */
#define WRITE1(ret, name, type1)								\
	ret name(const char* path, type1 a)							\
	{															\
		static ret (*real)(const char*, type1);					\
		char buffer[B_PATH_NAME_LENGTH];						\
		if (real == NULL)										\
			real = (ret (*)(const char*, type1))next(#name);	\
		path = r5_path(path, buffer, sizeof(buffer));			\
		if (write_refused(#name, path, __builtin_return_address(0)))	\
			return -1;											\
		return real(path, a);									\
	}

MAPPED1(int, access, int)
WRITE1(int, mkdir, mode_t)
WRITE1(int, mkfifo, mode_t)
MAPPED1(long, pathconf, int)


/*!	The generated name goes back into the caller's template: its last six
	characters, which are the same in the mapped path. */
int
mkstemp(char* template)
{
	static int (*real)(char*);
	char buffer[B_PATH_NAME_LENGTH];
	const char* path = r5_path(template, buffer, sizeof(buffer));
	size_t length;
	int fd;
	if (real == NULL)
		real = (int (*)(char*))next("mkstemp");
	if (write_refused("mkstemp", path, __builtin_return_address(0)))
		return -1;
	if (path == template)
		return real(template);
	fd = real(buffer);
	length = strlen(template);
	if (fd >= 0 && length >= 6 && strlen(buffer) >= 6)
		memcpy(template + length - 6, buffer + strlen(buffer) - 6, 6);
	return fd;
}


/*	More path calls R5 programs import. Unmapped, they reached Renku's
	files: rmdir("/boot/home/x") removed Renku's /boot/home/x. */

#define MAPPED0(ret, name)										\
	ret name(const char* path)									\
	{															\
		static ret (*real)(const char*);						\
		char buffer[B_PATH_NAME_LENGTH];						\
		if (real == NULL)										\
			real = (ret (*)(const char*))next(#name);			\
		return real(r5_path(path, buffer, sizeof(buffer)));		\
	}

#define WRITE0(ret, name)										\
	ret name(const char* path)									\
	{															\
		static ret (*real)(const char*);						\
		char buffer[B_PATH_NAME_LENGTH];						\
		if (real == NULL)										\
			real = (ret (*)(const char*))next(#name);			\
		path = r5_path(path, buffer, sizeof(buffer));			\
		if (write_refused(#name, path, __builtin_return_address(0)))	\
			return -1;											\
		return real(path);										\
	}

WRITE0(int, rmdir)
WRITE0(int, remove)
WRITE0(int, unlink)
MAPPED0(dev_t, dev_for_path)


int
creat(const char* path, mode_t mode)
{
	return open(path, O_CREAT | O_TRUNC | O_WRONLY, mode);
}


int
mknod(const char* path, mode_t mode, dev_t device)
{
	static int (*real)(const char*, mode_t, dev_t);
	char buffer[B_PATH_NAME_LENGTH];
	if (real == NULL)
		real = (int (*)(const char*, mode_t, dev_t))next("mknod");
	path = r5_path(path, buffer, sizeof(buffer));
	if (write_refused("mknod", path, __builtin_return_address(0)))
		return -1;
	return real(path, mode, device);
}


int
link(const char* from, const char* to)
{
	static int (*real)(const char*, const char*);
	char buffer1[B_PATH_NAME_LENGTH], buffer2[B_PATH_NAME_LENGTH];
	if (real == NULL)
		real = (int (*)(const char*, const char*))next("link");
	to = r5_path(to, buffer2, sizeof(buffer2));
	if (write_refused("link", to, __builtin_return_address(0)))
		return -1;
	return real(r5_path(from, buffer1, sizeof(buffer1)), to);
}


DIR*
opendir(const char* path)
{
	static DIR* (*real)(const char*);
	char buffer[B_PATH_NAME_LENGTH];
	if (real == NULL)
		real = (DIR* (*)(const char*))next("opendir");
	return real(r5_path(path, buffer, sizeof(buffer)));
}


FILE*
fopen(const char* path, const char* mode)
{
	static FILE* (*real)(const char*, const char*);
	char buffer[B_PATH_NAME_LENGTH];
	FILE* file;
	if (real == NULL)
		real = (FILE* (*)(const char*, const char*))next("fopen");
	path = r5_path(path, buffer, sizeof(buffer));
	if (fopen_writes(mode)
		&& write_refused("fopen", path, __builtin_return_address(0)))
		return NULL;
	file = real(path, mode);
	/* Renku's fopen() doesn't come through open() above. */
	if (file != NULL && r5_is_written_disk(fileno(file))) {
		fclose(file);
		file = real(path, "r");
	}
	return file;
}


FILE*
freopen(const char* path, const char* mode, FILE* stream)
{
	static FILE* (*real)(const char*, const char*, FILE*);
	char buffer[B_PATH_NAME_LENGTH];
	FILE* file;
	if (real == NULL)
		real = (FILE* (*)(const char*, const char*, FILE*))next("freopen");
	path = r5_path(path, buffer, sizeof(buffer));
	if (fopen_writes(mode)
		&& write_refused("freopen", path, __builtin_return_address(0)))
		return NULL;
	file = real(path, mode, stream);
	if (file != NULL && path != NULL && r5_is_written_disk(fileno(file)))
		file = real(path, "r", file);
	return file;
}


int
rename(const char* from, const char* to)
{
	static int (*real)(const char*, const char*);
	char buffer1[B_PATH_NAME_LENGTH], buffer2[B_PATH_NAME_LENGTH];
	if (real == NULL)
		real = (int (*)(const char*, const char*))next("rename");
	from = r5_path(from, buffer1, sizeof(buffer1));
	to = r5_path(to, buffer2, sizeof(buffer2));
	if (write_refused("rename", from, __builtin_return_address(0))
		|| write_refused("rename to", to, __builtin_return_address(0)))
		return -1;
	return real(from, to);
}


image_id
load_add_on(const char* path)
{
	static image_id (*real)(const char*);
	char buffer[B_PATH_NAME_LENGTH];
	image_id image;
	if (real == NULL)
		real = (image_id (*)(const char*))next("load_add_on");
	image = real(r5_path(path, buffer, sizeof(buffer)));
	trace("load_add_on %s -> %ld", path, (long)image);
	return image;
}


/*!	R5 programs start R5 programs by R5 paths; the app_server launches
	"/system/servers/input_server", which on Renku is Renku's own. On R5,
	/system is /boot/beos/system.
*/
thread_id
load_image(int32 argc, const char** argv, const char** env)
{
	static thread_id (*real)(int32, const char**, const char**);
	char buffer[B_PATH_NAME_LENGTH];
	const char* args[64];
	thread_id thread;
	int32 i;

	if (real == NULL)
		real = (thread_id (*)(int32, const char**, const char**))
			next("load_image");
	if (argc < 1 || argc > 63 || argv == NULL || argv[0] == NULL)
		return real(argc, argv, env);

	for (i = 0; i < argc; i++)
		args[i] = argv[i];
	args[argc] = NULL;
	if (strncmp(argv[0], "/system/", 8) == 0) {
		args[0] = mapped(buffer, sizeof(buffer), "%s/beos%s", r5_root(),
			argv[0]);
	} else
		args[0] = r5_path(argv[0], buffer, sizeof(buffer));
	{
		char** childEnv = r5_exec_env(args[0], (char**)env);
		char** ttyEnv = r5_tty_child_env(childEnv);
		thread = real(argc, args, (const char**)ttyEnv);
		r5_tty_child_started(thread, childEnv, ttyEnv);
	}
	trace("load_image %s -> %ld", args[0], (long)thread);
	return thread;
}


//	#pragma mark - find_directory


/*!	R5's directory for which, relative to R5_ROOT, or NULL. */
static const char*
r5_directory(int which)
{
	switch (which) {
		case 0:		return "/home/Desktop";
		case 1:		return "/home/Desktop/Trash";
		case 1000:	return "/beos";
		case 1001:	return "/beos/system";
		case 1002:	return "/beos/system/add-ons";
		case 1003:	return "/beos/system/boot";
		case 1004:	return "/beos/etc/fonts";
		case 1005:	return "/beos/system/lib";
		case 1006:	return "/beos/system/servers";
		case 1007:	return "/beos/apps";
		case 1008:	return "/beos/bin";
		case 1009:	return "/beos/etc";
		case 1010:	return "/beos/documentation";
		case 1011:	return "/beos/preferences";
		case 1012:	return "/beos/system/add-ons/Translators";
		case 1013:	return "/beos/system/add-ons/media";
		case 1014:	return "/beos/etc/sounds";
		// B_COMMON_*: on R5 the same as the user's config.
		case 2000:	return "/home/config";
		case 2001:	return "/home/config";
		case 2002:	return "/home/config/add-ons";
		case 2003:	return "/home/config/boot";
		case 2004:	return "/home/config/fonts";
		case 2005:	return "/home/config/lib";
		case 2006:	return "/home/config/servers";
		case 2007:	return "/home/config/bin";
		case 2008:	return "/home/config/etc";
		case 2009:	return "/home/config/documentation";
		case 2010:	return "/home/config/settings";
		case 2011:	return "/develop";
		case 2012:	return "/var/log";
		case 2013:	return "/var/spool";
		case 2014:	return "/var/tmp";
		case 2015:	return "/var";
		case 2016:	return "/home/config/add-ons/Translators";
		case 2017:	return "/home/config/add-ons/media";
		case 2018:	return "/home/config/sounds";
		case 3000:	return "/home";
		case 3001:	return "/home/config";
		case 3002:	return "/home/config/add-ons";
		case 3003:	return "/home/config/boot";
		case 3004:	return "/home/config/fonts";
		case 3005:	return "/home/config/lib";
		case 3006:	return "/home/config/settings";
		case 3007:	return "/home/config/be";
		case 3008:	return "/home/config/settings/printers";
		case 3009:	return "/home/config/add-ons/Translators";
		case 3010:	return "/home/config/add-ons/media";
		case 3011:	return "/home/config/sounds";
		case 4000:	return "/apps";
		case 4001:	return "/preferences";
		case 4002:	return "/utilities";
		default:	return NULL;
	}
}


/*!	Whether address is in an image under /boot/system: a Renku library
	loaded into an R5 program (libnetwork asks for its settings). */
static int
in_renku_image(void* address)
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(0, &cookie, &info) == B_OK) {
		if ((char*)address >= (char*)info.text
			&& (char*)address < (char*)info.text + info.text_size)
			return strncmp(info.name, "/boot/system/", 13) == 0;
	}
	return 0;
}


status_t
find_directory(directory_which which, dev_t volume, bool createIt,
	char* path, int32 length)
{
	const char* directory;
	if (in_renku_image(__builtin_return_address(0))) {
		static status_t (*real)(directory_which, dev_t, bool, char*, int32);
		if (real == NULL) {
			real = (status_t (*)(directory_which, dev_t, bool, char*, int32))
				next("find_directory");
		}
		return real(which, volume, createIt, path, length);
	}
	directory = r5_directory(which);
	trace("find_directory %d", (int)which);
	if (directory == NULL || path == NULL || length <= 0)
		return B_BAD_VALUE;
	if (snprintf(path, length, "%s%s", r5_root(), directory) >= length)
		return B_BUFFER_OVERFLOW;
	if (createIt) {
		static int (*realMkdir)(const char*, mode_t);
		if (realMkdir == NULL)
			realMkdir = (int (*)(const char*, mode_t))next("mkdir");
		realMkdir(path, 0755);
	}
	return B_OK;
}


//	#pragma mark - R5 private calls Renku lacks


#define STUB(name) \
	long name(void) { fprintf(stderr, "r5shim: stub %s\n", #name); return B_ERROR; }

#include "stubs.inc"
