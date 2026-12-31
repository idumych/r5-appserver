/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5 libbe's private VFS calls (_kopen_, _kread_attr_, _kopen_query_, ...),
 * mapped onto Renku's _kern_* syscalls.
 *
 * The signatures come from R5 libbe's call sites: gcc 2.95 pushes arguments
 * right to left and a bool as one 32-bit slot (only its low byte counts).
 * Error codes are the same on R5 and Renku. struct dirent, attr_info and
 * fs_info have the same layout on both; struct stat does not (R5's is
 * 60 bytes) and is converted.
 */

#include <OS.h>
#include <fs_attr.h>
#include <fs_info.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

#include "r5shim.h"


/* Renku's syscalls (headers/private/system/syscalls.h). */
extern int		_kern_open_entry_ref(dev_t device, ino_t inode,
					const char* name, int openMode, int perms);
extern int		_kern_open(int fd, const char* path, int openMode, int perms);
extern int		_kern_open_dir_entry_ref(dev_t device, ino_t inode,
					const char* name);
extern int		_kern_open_dir(int fd, const char* path);
extern off_t	_kern_seek(int fd, off_t pos, int seekType);
extern status_t	_kern_create_dir(int fd, const char* path, int perms);
extern status_t	_kern_remove_dir(int fd, const char* path);
extern status_t	_kern_read_link(int fd, const char* path, char* buffer,
					size_t* _bufferSize);
extern status_t	_kern_create_symlink(int fd, const char* path,
					const char* toPath, int mode);
extern status_t	_kern_unlink(int fd, const char* path);
extern status_t	_kern_rename(int oldDir, const char* oldPath, int newDir,
					const char* newPath);
extern int		_kern_open_attr_dir(int fd, const char* path,
					bool traverseLeafLink);
extern ssize_t	_kern_read_attr(int fd, const char* attribute, off_t pos,
					void* buffer, size_t readBytes);
extern ssize_t	_kern_write_attr(int fd, const char* attribute, uint32 type,
					off_t pos, const void* buffer, size_t readBytes);
extern status_t	_kern_stat_attr(int fd, const char* attribute,
					struct attr_info* attrInfo);
extern status_t	_kern_remove_attr(int fd, const char* name);
extern status_t	_kern_rename_attr(int fromFile, const char* fromName,
					int toFile, const char* toName);
extern int		_kern_open_query(dev_t device, const char* query,
					size_t queryLength, uint32 flags, port_id port, int32 token);
extern ssize_t	_kern_read(int fd, off_t pos, void* buffer, size_t bufferSize);
extern ssize_t	_kern_write(int fd, off_t pos, const void* buffer,
					size_t bufferSize);
extern ssize_t	_kern_read_dir(int fd, struct dirent* buffer, size_t bufferSize,
					uint32 maxCount);
extern status_t	_kern_rewind_dir(int fd);
extern status_t	_kern_read_stat(int fd, const char* path, bool traverseLink,
					struct stat* stat, size_t statSize);
extern status_t	_kern_write_stat(int fd, const char* path, bool traverseLink,
					const struct stat* stat, size_t statSize, int statMask);
extern status_t	_kern_write_fs_info(dev_t device, const struct fs_info* info,
					int mask);
extern status_t	_kern_close(int fd);
extern int		_kern_dup(int fd);
extern status_t	_kern_stop_notifying(port_id port, uint32 token);
extern status_t	_kern_start_watching(dev_t device, ino_t node, uint32 flags,
					port_id port, uint32 token);
extern status_t	_kern_stop_watching(dev_t device, ino_t node, port_id port,
					uint32 token);


#define R5_WATCH_MOUNT	0x10
#define R5_LIVE_QUERY	0x01
#define R5_OPEN_MASK	0x3fff	/* O_RDONLY .. O_NOTRAVERSE, as on Renku */


/*!	R5's 60-byte struct stat (see r5shim.c). */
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
to_r5(const struct stat* st, r5_stat* r5)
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


static void
from_r5(const r5_stat* r5, struct stat* st)
{
	memset(st, 0, sizeof(*st));
	st->st_mode = r5->st_mode;
	st->st_uid = r5->st_uid;
	st->st_gid = r5->st_gid;
	st->st_size = r5->st_size;
	st->st_atim.tv_sec = r5->r5_atime;
	st->st_mtim.tv_sec = r5->r5_mtime;
	st->st_ctim.tv_sec = r5->r5_ctime;
	st->st_crtim.tv_sec = r5->r5_crtime;
}


static void
trace(const char* format, ...)
{
	static int sTrace = -1;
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


//	#pragma mark - paths


static const char* kBootNames[] = {
	"beos", "home", "apps", "preferences", "var", "demos", "optional", NULL
};


/*!	Whether the first component of path (or path itself) is one of the R5
	directories in the boot volume's root. */
static int
is_r5_boot_name(const char* path)
{
	int i;
	for (i = 0; kBootNames[i] != NULL; i++) {
		size_t length = strlen(kBootNames[i]);
		if (strncmp(path, kBootNames[i], length) == 0
			&& (path[length] == '\0' || path[length] == '/'))
			return 1;
	}
	return 0;
}


static int
is_boot_root(dev_t device, ino_t node)
{
	static dev_t sDevice = -1;
	static ino_t sNode = -1;
	if (sDevice < 0) {
		struct stat st;
		if (_kern_read_stat(-1, "/boot", true, &st, sizeof(st)) != B_OK)
			return 0;
		sDevice = st.st_dev;
		sNode = st.st_ino;
	}
	return device == sDevice && node == sNode;
}


/*!	Maps an fd-relative R5 path. Absolute paths go through r5_path().
	A relative path that starts with "home", "beos", ... and is relative to
	the boot volume's root (R5 libbe splits "/boot/home" into "/boot" and
	"home") becomes the mapped absolute path, and *fd becomes -1.
*/
static const char*
map_at(int* fd, const char* path, char* buffer, size_t size)
{
	char full[B_PATH_NAME_LENGTH];
	struct stat st;

	if (path == NULL)
		return NULL;
	if (path[0] == '/')
		return r5_path(path, buffer, size);
	if (!is_r5_boot_name(path))
		return path;
	if (_kern_read_stat(*fd, *fd < 0 ? "." : NULL, true, &st, sizeof(st))
			!= B_OK
		|| !is_boot_root(st.st_dev, st.st_ino))
		return path;

	snprintf(full, sizeof(full), "/boot/%s", path);
	*fd = -1;
	path = r5_path(full, buffer, size);
	if (path == full) {
		strlcpy(buffer, full, size);
		path = buffer;
	}
	return path;
}


//	#pragma mark - opening


static int
writes(int openMode)
{
	return (openMode & O_ACCMODE) != O_RDONLY
		|| (openMode & (O_CREAT | O_TRUNC)) != 0;
}


static int
set_coe(int fd, int coe)
{
	if (fd >= 0)
		fcntl(fd, F_SETFD, (coe & 0xff) != 0 ? FD_CLOEXEC : 0);
	return fd;
}


/*!	R5 reads directories through any node FD; on Renku only directory FDs
	can be read, so an FD for a directory is reopened as one. Then sets
	close-on-exec. */
static int
finish_open(int fd, int coe)
{
	struct stat st;
	if (fd < 0)
		return fd;
	if (r5_is_written_disk(fd)) {
		_kern_close(fd);
		return B_READ_ONLY_DEVICE;
	}
	if (_kern_read_stat(fd, NULL, false, &st, sizeof(st)) == B_OK
		&& S_ISDIR(st.st_mode)) {
		int dir = _kern_open_dir(fd, NULL);
		if (dir >= 0) {
			_kern_close(fd);
			fd = dir;
		}
	}
	return set_coe(fd, coe);
}


int
_kopen_(int fd, const char* path, int openMode, int perms, int coe)
{
	char buffer[B_PATH_NAME_LENGTH];
	int result, protect;

	openMode &= R5_OPEN_MASK;
	if (path == NULL) {
		/* Reopen fd's node: Renku can't open a file by FD, so share it. */
		struct stat st;
		status_t status = _kern_read_stat(fd, NULL, false, &st, sizeof(st));
		if (status != B_OK)
			return status;
		result = set_coe(S_ISDIR(st.st_mode)
			? _kern_open_dir(fd, NULL) : _kern_dup(fd), coe);
		r5_set_protected_fd(result, r5_protected_fd(fd));
		return result;
	}
	path = map_at(&fd, path, buffer, sizeof(buffer));
	protect = r5_protected_entry(fd, path);
	if (protect && writes(openMode))
		return r5_refuse_write("open", path);
	result = finish_open(_kern_open(fd, path, openMode, perms), coe);
	r5_set_protected_fd(result, protect);
	trace("_kopen_ %d %s %#x %#o -> %d", fd, path, openMode, perms, result);
	return result;
}


int
_kopen_vn_(dev_t device, ino_t node, const char* name, int openMode, int coe)
{
	openMode &= R5_OPEN_MASK;
	trace("_kopen_vn_ %ld %Ld %s %#x", (long)device, node, name, openMode);
	if (name == NULL)
		return set_coe(_kern_open_dir_entry_ref(device, node, NULL), coe);
	if (is_r5_boot_name(name) && is_boot_root(device, node)) {
		char full[B_PATH_NAME_LENGTH], buffer[B_PATH_NAME_LENGTH];
		snprintf(full, sizeof(full), "/boot/%s", name);
		return finish_open(_kern_open(-1, r5_path(full, buffer,
			sizeof(buffer)), openMode, 0), coe);
	}
	{
		int protect = r5_protected_ref(device, node), result;
		if (protect && writes(openMode))
			return r5_refuse_write("open", name);
		result = finish_open(_kern_open_entry_ref(device, node, name,
			openMode, 0), coe);
		r5_set_protected_fd(result, protect);
		return result;
	}
}


int
_kopendir_(int fd, const char* path, int coe)
{
	char buffer[B_PATH_NAME_LENGTH];
	path = map_at(&fd, path, buffer, sizeof(buffer));
	trace("_kopendir_ %d %s", fd, path);
	return set_coe(_kern_open_dir(fd, path), coe);
}


int
_kopen_attr_dir_(int fd, const char* path, int coe)
{
	char buffer[B_PATH_NAME_LENGTH];
	path = map_at(&fd, path, buffer, sizeof(buffer));
	return set_coe(_kern_open_attr_dir(fd, path, true), coe);
}


int
_kopen_query_(dev_t device, const char* query, uint32 flags, port_id port,
	int32 token, int coe)
{
	if (query == NULL)
		return B_BAD_VALUE;
	if ((flags & R5_LIVE_QUERY) != 0)
		r5_notify_target(port, token, 1, &port, &token);
	return set_coe(_kern_open_query(device, query, strlen(query), flags,
		port, token), coe);
}


status_t _kclose_(int fd) { r5_set_protected_fd(fd, 0); return _kern_close(fd); }
status_t _kclosedir_(int fd) { return _kern_close(fd); }
status_t _kclose_attr_dir_(int fd) { return _kern_close(fd); }
status_t _kclose_query_(int fd) { return _kern_close(fd); }


//	#pragma mark - data


/*	The read/write calls return the bytes done, or an error; R5 libbe takes
	the error from the last argument when the result is short or negative. */

ssize_t
_kread_(int fd, void* buffer, size_t count, ssize_t* _result)
{
	ssize_t result = _kern_read(fd, -1, buffer, count);
	*_result = result;
	return result;
}


ssize_t
_kread_pos_(int fd, off_t pos, void* buffer, size_t count, ssize_t* _result)
{
	ssize_t result = _kern_read(fd, pos, buffer, count);
	*_result = result;
	return result;
}


ssize_t
_kwrite_(int fd, const void* buffer, size_t count, ssize_t* _result)
{
	ssize_t result = _kern_write(fd, -1, buffer, count);
	*_result = result;
	return result;
}


ssize_t
_kwrite_pos_(int fd, off_t pos, const void* buffer, size_t count,
	ssize_t* _result)
{
	ssize_t result = _kern_write(fd, pos, buffer, count);
	*_result = result;
	return result;
}


off_t
_klseek_(int fd, off_t pos, int whence)
{
	return _kern_seek(fd, pos, whence);
}


//	#pragma mark - directories


int
_kreaddir_(int fd, struct dirent* buffer, size_t size, int count)
{
	return _kern_read_dir(fd, buffer, size, count);
}


int
_kread_attr_dir_(int fd, struct dirent* buffer, size_t size, int count)
{
	return _kern_read_dir(fd, buffer, size, count);
}


int
_kread_query_(int fd, struct dirent* buffer, size_t size, int count)
{
	return _kern_read_dir(fd, buffer, size, count);
}


status_t _krewinddir_(int fd) { return _kern_rewind_dir(fd); }
status_t _krewind_attr_dir_(int fd) { return _kern_rewind_dir(fd); }


//	#pragma mark - entries


status_t
_kmkdir_(int fd, const char* path, int perms)
{
	char buffer[B_PATH_NAME_LENGTH];
	path = map_at(&fd, path, buffer, sizeof(buffer));
	if (r5_protected_entry(fd, path))
		return r5_refuse_write("mkdir", path);
	return _kern_create_dir(fd, path, perms);
}


status_t
_krmdir_(int fd, const char* path)
{
	char buffer[B_PATH_NAME_LENGTH];
	path = map_at(&fd, path, buffer, sizeof(buffer));
	if (r5_protected_entry(fd, path))
		return r5_refuse_write("rmdir", path);
	return _kern_remove_dir(fd, path);
}


status_t
_kunlink_(int fd, const char* path)
{
	char buffer[B_PATH_NAME_LENGTH];
	path = map_at(&fd, path, buffer, sizeof(buffer));
	if (r5_protected_entry(fd, path))
		return r5_refuse_write("unlink", path);
	return _kern_unlink(fd, path);
}


status_t
_krename_(int oldFD, const char* oldPath, int newFD, const char* newPath)
{
	char buffer1[B_PATH_NAME_LENGTH], buffer2[B_PATH_NAME_LENGTH];
	oldPath = map_at(&oldFD, oldPath, buffer1, sizeof(buffer1));
	newPath = map_at(&newFD, newPath, buffer2, sizeof(buffer2));
	if (r5_protected_entry(oldFD, oldPath))
		return r5_refuse_write("rename", oldPath);
	if (r5_protected_entry(newFD, newPath))
		return r5_refuse_write("rename to", newPath);
	return _kern_rename(oldFD, oldPath, newFD, newPath);
}


/*!	A link's contents are a Renku path, as the kernel follows them: an R5
	link to /boot/home/x would lead to Renku's home. Reading a link maps
	its contents back, so R5 reads what it wrote. */
static ssize_t
unmap_link(char* link, size_t length, char* buffer, size_t size)
{
	char unmapped[B_PATH_NAME_LENGTH];
	const char* result;
	link[length] = '\0';
	result = r5_unmap_path(link, unmapped, sizeof(unmapped));
	length = strlen(result);
	if (length > size)
		length = size;
	memcpy(buffer, result, length);
	return length;
}


/*!	Note the order: the link's contents first. */
status_t
_ksymlink_(const char* toPath, int fd, const char* path)
{
	char buffer[B_PATH_NAME_LENGTH], target[B_PATH_NAME_LENGTH];
	path = map_at(&fd, path, buffer, sizeof(buffer));
	if (r5_protected_entry(fd, path))
		return r5_refuse_write("symlink", path);
	return _kern_create_symlink(fd, path, r5_path(toPath, target,
		sizeof(target)), S_IRWXU | S_IRWXG | S_IRWXO);
}


/*!	Returns the link's length (not terminated). */
ssize_t
_kreadlink_(int fd, const char* path, char* buffer, size_t size)
{
	char pathBuffer[B_PATH_NAME_LENGTH], link[B_PATH_NAME_LENGTH];
	size_t length = sizeof(link) - 1;
	status_t status;
	path = map_at(&fd, path, pathBuffer, sizeof(pathBuffer));
	status = _kern_read_link(fd, path, link, &length);
	if (status != B_OK)
		return status;
	return unmap_link(link, length < sizeof(link) - 1 ? length
		: sizeof(link) - 1, buffer, size);
}


status_t
_krstat_(int fd, const char* path, r5_stat* r5, int traverse)
{
	char buffer[B_PATH_NAME_LENGTH];
	struct stat st;
	status_t status;
	path = map_at(&fd, path, buffer, sizeof(buffer));
	status = _kern_read_stat(fd, path, (traverse & 0xff) != 0, &st,
		sizeof(st));
	trace("_krstat_ %d %s %d -> %#x", fd, path, traverse & 0xff, status);
	if (status == B_OK)
		to_r5(&st, r5);
	return status;
}


/*!	The mask bits (B_STAT_MODE ... B_STAT_CHANGE_TIME) are the same. */
status_t
_kwstat_(int fd, const char* path, const r5_stat* r5, int mask, int traverse)
{
	char buffer[B_PATH_NAME_LENGTH];
	struct stat st;
	path = map_at(&fd, path, buffer, sizeof(buffer));
	trace("_kwstat_ %d %s mask %#x mode %#o", fd, path, mask, r5->st_mode);
	if (r5_protected_entry(fd, path))
		return r5_refuse_write("wstat", path);
	from_r5(r5, &st);
	return _kern_write_stat(fd, path, (traverse & 0xff) != 0, &st,
		sizeof(st), mask);
}


/*!	Renku's libroot has _kstatfs_, but ignores the cookie R5's
	BVolumeRoster::GetNextVolume() passes (with device, fd -1 and no path)
	to iterate the volumes, and doesn't map paths. */
status_t
_kstatfs_(dev_t device, int32* cookie, int fd, const char* path,
	struct fs_info* info)
{
	if (device < 0) {
		if (fd >= 0 || path != NULL) {
			char buffer[B_PATH_NAME_LENGTH];
			struct stat st;
			status_t status;
			path = map_at(&fd, path, buffer, sizeof(buffer));
			status = _kern_read_stat(fd, path, true, &st, sizeof(st));
			if (status != B_OK)
				return status;
			device = st.st_dev;
		} else if (cookie != NULL) {
			/* Renku's packagefs mounts (system, config) are no R5 volumes. */
			do {
				device = next_dev(cookie);
				if (device < 0)
					return device;
			} while (fs_stat_dev(device, info) == B_OK
				&& strcmp(info->fsh_name, "packagefs") == 0);
		}
	}
	if (device < 0)
		return B_BAD_VALUE;
	return fs_stat_dev(device, info);
}


/*!	Renaming a volume: only one of the R5 world's own. */
status_t
_kwfsstat_(dev_t device, const struct fs_info* info, int mask)
{
	if (!r5_own_volume(device))
		return r5_refuse_write("renaming volume", info->volume_name);
	return _kern_write_fs_info(device, info, mask);
}


//	#pragma mark - attributes


ssize_t
_kread_attr_(int fd, const char* name, uint32 type, off_t pos, void* buffer,
	size_t count)
{
	(void)type;
	return _kern_read_attr(fd, name, pos, buffer, count);
}


ssize_t
_kwrite_attr_(int fd, const char* name, uint32 type, off_t pos,
	const void* buffer, size_t count)
{
	if (r5_protected_fd(fd))
		return r5_refuse_write("write_attr", name);
	return _kern_write_attr(fd, name, type, pos, buffer, count);
}


status_t
_kstat_attr_(int fd, const char* name, struct attr_info* info)
{
	return _kern_stat_attr(fd, name, info);
}


status_t
_kremove_attr_(int fd, const char* name)
{
	if (r5_protected_fd(fd))
		return r5_refuse_write("remove_attr", name);
	return _kern_remove_attr(fd, name);
}


/*!	BFS on Renku can't rename attributes: copies and removes instead. */
status_t
_krename_attr_(int fd, const char* oldName, const char* newName)
{
	struct attr_info info;
	ssize_t length;
	void* data;
	status_t status;
	if (r5_protected_fd(fd))
		return r5_refuse_write("rename_attr", oldName);
	status = _kern_rename_attr(fd, oldName, fd, newName);
	if (status != B_NOT_SUPPORTED)
		return status;

	status = _kern_stat_attr(fd, oldName, &info);
	if (status != B_OK)
		return status;
	data = malloc(info.size > 0 ? info.size : 1);
	if (data == NULL)
		return B_NO_MEMORY;
	length = _kern_read_attr(fd, oldName, 0, data, info.size);
	if (length >= 0) {
		_kern_remove_attr(fd, newName);
		length = _kern_write_attr(fd, newName, info.type, 0, data, length);
	}
	free(data);
	if (length < 0)
		return length;
	return _kern_remove_attr(fd, oldName);
}


//	#pragma mark - node monitor


/*	Renku's kernel sends node monitor and live query messages in KMessage
	format, which R5's BLooper doesn't read: notify.c translates them. */

status_t
_kstart_watching_vnode_(dev_t device, ino_t node, uint32 flags, port_id port,
	int32 token)
{
	/* R5 asks for mount watching with node -1/-1 and no flags; Renku with
	   node -1/-1 and B_WATCH_MOUNT. */
	if (device == -1 && node == -1)
		flags |= R5_WATCH_MOUNT;
	r5_notify_target(port, token, 1, &port, &token);
	return _kern_start_watching(device, node, flags, port, token);
}


status_t
_kstop_watching_vnode_(dev_t device, ino_t node, port_id port, int32 token)
{
	r5_notify_target(port, token, 0, &port, &token);
	return _kern_stop_watching(device, node, port, token);
}


status_t
_kstop_notifying_(port_id port, int32 token)
{
	r5_notify_target(port, token, 0, &port, &token);
	return _kern_stop_notifying(port, token);
}


//	#pragma mark - POSIX path calls R5 tools use



/*!	A refused POSIX call: -1 with errno. */
static int
refused(const char* what, const char* path)
{
	errno = r5_refuse_write(what, path);
	return -1;
}


#define NEXT(name) \
	static void* sReal; \
	if (sReal == NULL) \
		sReal = dlsym(RTLD_NEXT, name)


int
chmod(const char* path, mode_t mode)
{
	char buffer[B_PATH_NAME_LENGTH];
	NEXT("chmod");
	path = r5_path(path, buffer, sizeof(buffer));
	if (r5_protected_entry(-1, path))
		return refused("chmod", path);
	return ((int (*)(const char*, mode_t))sReal)(path, mode);
}


int
chown(const char* path, uid_t owner, gid_t group)
{
	char buffer[B_PATH_NAME_LENGTH];
	NEXT("chown");
	path = r5_path(path, buffer, sizeof(buffer));
	if (r5_protected_entry(-1, path))
		return refused("chown", path);
	return ((int (*)(const char*, uid_t, gid_t))sReal)(path, owner, group);
}


int
utime(const char* path, const struct utimbuf* times)
{
	char buffer[B_PATH_NAME_LENGTH];
	NEXT("utime");
	path = r5_path(path, buffer, sizeof(buffer));
	if (r5_protected_entry(-1, path))
		return refused("utime", path);
	return ((int (*)(const char*, const struct utimbuf*))sReal)(path, times);
}


ssize_t
readlink(const char* path, char* target, size_t size)
{
	char buffer[B_PATH_NAME_LENGTH], link[B_PATH_NAME_LENGTH];
	ssize_t length;
	NEXT("readlink");
	length = ((ssize_t (*)(const char*, char*, size_t))sReal)(
		r5_path(path, buffer, sizeof(buffer)), link, sizeof(link) - 1);
	if (length < 0)
		return length;
	return unmap_link(link, length, target, size);
}


/*!	The link's contents are mapped, like _ksymlink_'s. */
int
symlink(const char* toPath, const char* path)
{
	char buffer[B_PATH_NAME_LENGTH], target[B_PATH_NAME_LENGTH];
	NEXT("symlink");
	path = r5_path(path, buffer, sizeof(buffer));
	if (r5_protected_entry(-1, path))
		return refused("symlink", path);
	return ((int (*)(const char*, const char*))sReal)(
		r5_path(toPath, target, sizeof(target)), path);
}
