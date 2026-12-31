/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5's paths on Renku and the write guard, shared by the 32-bit shim
 * (libr5shim.so) and the 64-bit r5run (x64/): R5's layout mapped onto the
 * R5 tree (R5_ROOT, default /boot/r5) and back, and Renku's system files
 * read-only to R5. Only Renku's _kern_* calls here, never the POSIX ones
 * the shim interposes.
 */

#include <OS.h>
#include <Drivers.h>
#include <fs_info.h>

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "r5shim.h"


extern status_t	_kern_entry_ref_to_path(dev_t device, ino_t inode,
					const char* leaf, char* userPath, size_t pathLength);
extern int		_kern_open_dir(int fd, const char* path);
extern int		_kern_open_dir_entry_ref(dev_t device, ino_t inode,
					const char* name);
extern status_t	_kern_read_stat(int fd, const char* path, bool traverseLink,
					struct stat* stat, size_t statSize);
extern status_t	_kern_close(int fd);
extern status_t	_kern_ioctl(int fd, uint32 op, void* buffer, size_t length);


//	#pragma mark - paths


static const char* kTopNames[] = {
	"beos", "home", "apps", "preferences", "var", "demos", "optional", NULL
};


size_t
r5_top_name(const char* s)
{
	int i;
	for (i = 0; kTopNames[i] != NULL; i++) {
		size_t length = strlen(kTopNames[i]);
		if (strncmp(s, kTopNames[i], length) == 0
			&& (s[length] == '\0' || s[length] == '/'))
			return length;
	}
	return 0;
}


/*!	Renku's own entry of /boot that an R5 top directory hides (its home):
	R5 sees it as /boot/renku-home. If s starts with such a name followed
	by '/' or the end, that name's length, else 0. */
size_t
r5_renku_alias(const char* s)
{
	size_t length;
	if (strncmp(s, R5_RENKU_ALIAS, sizeof(R5_RENKU_ALIAS) - 1) != 0)
		return 0;
	length = r5_top_name(s + sizeof(R5_RENKU_ALIAS) - 1);
	return length > 0 ? length + sizeof(R5_RENKU_ALIAS) - 1 : 0;
}


/*!	A name in /boot that r5_path() maps: R5's or an alias. */
size_t
r5_boot_name(const char* s)
{
	size_t length = r5_renku_alias(s);
	return length > 0 ? length : r5_top_name(s);
}


/*!	R5's top directory number i (from 0), or NULL after the last. */
const char*
r5_top_name_at(int i)
{
	return i >= 0 && i < (int)(sizeof(kTopNames) / sizeof(kTopNames[0]))
		? kTopNames[i] : NULL;
}


const char*
r5_root(void)
{
	const char* root = getenv("R5_ROOT");
	return root != NULL ? root : "/boot/r5";
}


/*!	The formatted path in buffer; "" (no such file) if it doesn't fit, so a
	cut path can never name another file. */
const char*
r5_format_path(char* buffer, size_t size, const char* format, const char* a,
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
	if (path == NULL)
		return path;

	if (strncmp(path, "/dev/graphics", 13) == 0
		&& (path[13] == '\0' || path[13] == '/')) {
		return r5_format_path(buffer, size, "%s/dev/graphics%s", r5_root(),
			path + 13);
	}
	/* On R5, /system is /boot/beos/system (media_addon_server scans
	   /system/add-ons/media); on Renku it would be Renku's. */
	if (strncmp(path, "/system", 7) == 0
		&& (path[7] == '\0' || path[7] == '/')) {
		return r5_format_path(buffer, size, "%s/beos%s", r5_root(), path);
	}
	/* R5's sound drivers see only the R5 world's device (media.c). */
	if (strncmp(path, "/dev/audio", 10) == 0
		&& (path[10] == '\0' || path[10] == '/')) {
		return r5_format_path(buffer, size, "%s/dev/audio%s", r5_root(),
			path + 10);
	}
	/* R5's /tmp is a link to /boot/var/tmp; Renku's is in /boot/system. */
	if (strncmp(path, "/tmp", 4) == 0 && (path[4] == '\0' || path[4] == '/'))
		return r5_format_path(buffer, size, "%s/var%s", r5_root(), path);
	if (r5_unix_path(path, buffer, size) != NULL)
		return buffer;
	if (strncmp(path, "/boot/", 6) == 0 && r5_renku_alias(path + 6) > 0) {
		return r5_format_path(buffer, size, "/boot/%s%s", "",
			path + 6 + sizeof(R5_RENKU_ALIAS) - 1);
	}
	if (strncmp(path, "/boot/", 6) == 0 && r5_top_name(path + 6) > 0)
		return r5_format_path(buffer, size, "%s%s", r5_root(), path + 5);
	return path;
}


/*!	R5's file for "/bin/x" or "/etc/x" if R5 has one: in buffer, else NULL. */
const char*
r5_unix_path(const char* path, char* buffer, size_t size)
{
	struct stat st;

	if (strncmp(path, "/bin/", 5) != 0 && strncmp(path, "/etc/", 5) != 0)
		return NULL;
	if (path[5] == '\0')
		return NULL;
	if (snprintf(buffer, size, "%s/beos%s", r5_root(), path) >= (int)size)
		return NULL;
	if (_kern_read_stat(-1, buffer, true, &st, sizeof(st)) != B_OK)
		return NULL;
	return buffer;
}


/*!	The R5 path for a Renku path: R5_ROOT/X becomes /boot/X for R5's boot
	directories, Renku's /boot/X /boot/renku-X (r5_path() maps them
	forward again). */
const char*
r5_unmap_path(const char* path, char* buffer, size_t size)
{
	const char* root = r5_root();
	size_t length = strlen(root);

	if (path != NULL && strncmp(path, "/boot/", 6) == 0
		&& r5_top_name(path + 6) > 0) {
		/* Renku's own /boot/home */
		return r5_format_path(buffer, size, "/boot/" R5_RENKU_ALIAS "%s%s",
			path + 6, "");
	}
	if (path == NULL || strncmp(path, root, length) != 0
		|| path[length] != '/' || r5_top_name(path + length + 1) == 0)
		return path;
	snprintf(buffer, size, "/boot/%s", path + length + 1);
	return buffer;
}


static int sTrace = -1;

void
r5_trace(const char* format, ...)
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


/*!	R5's 60-byte struct stat from Renku's. */
void
r5_to_stat(const struct stat* st, r5_stat* r5)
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


//	#pragma mark - the write guard


/*	R5 programs may read all of Renku's files, but may not write, rename
	or delete anything in /boot/system (settings and non-packaged
	included) or in the /boot root itself. Other volumes are the user's data
	and stay open to R5's Tracker. Where an entry is is asked of the kernel
	(its directory's path), so "..", links and fd-relative paths can't get
	around it. fds opened through R5 libbe on such files are remembered,
	for attribute writes through them.
*/


#define PROTECTED_FD_MAX	1024
static int32 sProtectedFDs[PROTECTED_FD_MAX / 32];


/*!	Whether entries in the directory dir (an fd, closed here) are Renku's. */
static int
protected_dir(int dir)
{
	char path[B_PATH_NAME_LENGTH];
	struct stat st;
	int result = 0;
	if (dir < 0)
		return 0;
	if (_kern_read_stat(dir, NULL, false, &st, sizeof(st)) == B_OK
		&& _kern_entry_ref_to_path(st.st_dev, st.st_ino, NULL, path,
			sizeof(path)) == B_OK) {
		result = strcmp(path, "/boot") == 0
			|| strcmp(path, "/boot/system") == 0
			|| strncmp(path, "/boot/system/", 13) == 0;
	}
	_kern_close(dir);
	return result;
}


/*!	Whether the entry path (relative to fd, or fd's node without a path)
	is one of Renku's system files. */
int
r5_protected_entry(int fd, const char* path)
{
	char directory[B_PATH_NAME_LENGTH];
	const char* slash;
	size_t length;

	if (path == NULL)
		return r5_protected_fd(fd);
	slash = strrchr(path, '/');
	if (slash == NULL)
		return protected_dir(_kern_open_dir(fd, "."));
	length = slash == path ? 1 : (size_t)(slash - path);
	if (length >= sizeof(directory))
		return 0;
	memcpy(directory, path, length);
	directory[length] = '\0';
	return protected_dir(_kern_open_dir(fd, directory));
}


/*!	The same for an entry in the directory (device, directory). */
int
r5_protected_ref(dev_t device, ino_t directory)
{
	return protected_dir(_kern_open_dir_entry_ref(device, directory, NULL));
}


void
r5_set_protected_fd(int fd, int protect)
{
	if (fd < 0 || fd >= PROTECTED_FD_MAX)
		return;
	if (protect)
		atomic_or(&sProtectedFDs[fd / 32], 1 << (fd % 32));
	else if (atomic_get(&sProtectedFDs[fd / 32]) & (1 << (fd % 32)))
		atomic_and(&sProtectedFDs[fd / 32], ~(1 << (fd % 32)));
}


int
r5_protected_fd(int fd)
{
	return fd >= 0 && fd < PROTECTED_FD_MAX
		&& (atomic_get(&sProtectedFDs[fd / 32]) & (1 << (fd % 32))) != 0;
}


/*!	Logs a refused write; returns the error for it. Only the first few:
	R5 libbe's BNode tries read-write before read-only, so browsing
	/boot/system in Tracker refuses one open per file. */
status_t
r5_refuse_write(const char* what, const char* path)
{
	static int32 sLogged;
	if (atomic_add(&sLogged, 1) < 5 || getenv("R5SHIM_TRACE") != NULL) {
		fprintf(stderr, "r5shim: %s %s refused: Renku's system files are "
			"read-only to R5\n", what, path != NULL ? path : "(fd)");
	}
	return B_NOT_ALLOWED;
}


/*!	Whether device is a volume of the R5 world's own: one mounted at
	R5_ROOT. Only those may be renamed from R5. */
int
r5_own_volume(dev_t device)
{
	struct stat st;
	fs_info info;
	return _kern_read_stat(-1, r5_root(), true, &st, sizeof(st)) == B_OK
		&& st.st_dev == device && fs_stat_dev(device, &info) == B_OK
		&& info.root == st.st_ino;
}


/*!	Whether fd is a disk device open for writing. */
int
r5_is_written_disk(int fd)
{
	device_geometry geometry;
	int mode = fcntl(fd, F_GETFL);
	if (mode < 0 || (mode & O_ACCMODE) == O_RDONLY)
		return 0;
	return _kern_ioctl(fd, B_GET_GEOMETRY, &geometry, sizeof(geometry))
		== B_OK;
}
