/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The R5 kernel's file system calls, for r5run. The work is shim/vfs.c's
 * (the 32-bit shim's versions of the same calls, which R5 libbe called
 * there) and shim/r5paths.c's (R5's paths, the write guard), built in
 * through x64/fs_shim.c. This file takes the arguments off R5's 32-bit
 * stack, checks R5's pointers and converts the structures whose layout
 * differs on 64-bit Renku:
 *
 *   R5 (i386, 64-bit fields 4-aligned)    Renku x86_64
 *   struct stat     60 bytes, r5_stat     converted (as in the shim)
 *   struct dirent   26 + name             the same offsets; repacked
 *   fs_info         480                   488
 *   attr_info       12                    16
 *   index_info      28                    from Renku's struct stat
 *   struct flock    24                    32
 *   struct iovec    8                     16
 *
 * R5's paths: /boot/home, /boot/beos, ... are R5_ROOT/home, ... (r5_path).
 * R5 finds a path by walking up through ".." (getcwd, BEntry::GetPath), so
 * ".." of R5_ROOT/home is /boot here, and reading /boot lists home, beos,
 * ... as R5_ROOT's: R5 gets /boot/home/... back, never /boot/r5/home/....
 * Error codes are the same on R5 and Renku.
 */

#include <OS.h>
#include <fs_attr.h>
#include <fs_info.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include "r5run.h"
#include "../shim/r5shim.h"


/* shim/vfs.c, built with R5_X64 (x64/fs_shim.c). */
int _kopen_(int fd, const char* path, int openMode, int perms, int coe);
int _kopen_vn_(dev_t device, ino_t node, const char* name, int openMode,
	int coe);
int _kopendir_(int fd, const char* path, int coe);
int _kopen_attr_dir_(int fd, const char* path, int coe);
int _kopen_query_(dev_t device, const char* query, uint32 flags,
	port_id port, int32 token, int coe);
status_t _kclose_(int fd);
status_t _kmkdir_(int fd, const char* path, int perms);
status_t _krmdir_(int fd, const char* path);
status_t _kunlink_(int fd, const char* path);
status_t _krename_(int oldFD, const char* oldPath, int newFD,
	const char* newPath);
status_t _ksymlink_(const char* toPath, int fd, const char* path);
ssize_t _kreadlink_(int fd, const char* path, char* buffer, size_t size);
status_t _krstat_(int fd, const char* path, r5_stat* r5, int traverse);
status_t _kwstat_(int fd, const char* path, const r5_stat* r5, int mask,
	int traverse);
status_t _kstatfs_(dev_t device, int32* cookie, int fd, const char* path,
	struct fs_info* info);
status_t _kwfsstat_(dev_t device, const struct fs_info* info, int mask);
ssize_t _kread_attr_(int fd, const char* name, uint32 type, off_t pos,
	void* buffer, size_t count);
ssize_t _kwrite_attr_(int fd, const char* name, uint32 type, off_t pos,
	const void* buffer, size_t count);
status_t _kremove_attr_(int fd, const char* name);
status_t _krename_attr_(int fd, const char* oldName, const char* newName);
status_t _kstart_watching_vnode_(dev_t device, ino_t node, uint32 flags,
	port_id port, int32 token);
status_t _kstop_watching_vnode_(dev_t device, ino_t node, port_id port,
	int32 token);
status_t _kstop_notifying_(port_id port, int32 token);

/* Renku's syscalls (headers/private/system/syscalls.h). */
extern ssize_t	_kern_read(int fd, off_t pos, void* buffer, size_t size);
extern ssize_t	_kern_write(int fd, off_t pos, const void* buffer,
					size_t size);
extern ssize_t	_kern_readv(int fd, off_t pos, const struct iovec* vecs,
					size_t count);
extern ssize_t	_kern_writev(int fd, off_t pos, const struct iovec* vecs,
					size_t count);
extern off_t	_kern_seek(int fd, off_t pos, int seekType);
extern status_t	_kern_ioctl(int fd, uint32 op, void* buffer, size_t length);
extern int		_kern_dup2(int ofd, int nfd, int flags);
extern ssize_t	_kern_read_dir(int fd, struct dirent* buffer,
					size_t bufferSize, uint32 maxCount);
extern status_t	_kern_rewind_dir(int fd);
extern status_t	_kern_read_stat(int fd, const char* path, bool traverseLink,
					struct stat* stat, size_t statSize);
extern status_t	_kern_stat_attr(int fd, const char* attribute,
					struct attr_info* attrInfo);
extern status_t	_kern_setcwd(int fd, const char* path);
extern status_t	_kern_access(int fd, const char* path, int mode,
					bool effectiveUserGroup);
extern status_t	_kern_create_link(int pathFD, const char* path, int toFD,
					const char* toPath, bool traverseLeafLink);
extern status_t	_kern_sync(void);
extern status_t	_kern_fsync(int fd, bool dataOnly);
extern status_t	_kern_lock_node(int fd);
extern status_t	_kern_unlock_node(int fd);
extern int		_kern_open_index_dir(dev_t device);
extern status_t	_kern_create_index(dev_t device, const char* name,
					uint32 type, uint32 flags);
extern status_t	_kern_read_index_stat(dev_t device, const char* name,
					struct stat* stat);
extern status_t	_kern_remove_index(dev_t device, const char* name);


/*!	Until kobj's (x64/kobj_notify.c) is linked: R5's port and token as
	they are, so node monitor messages arrive untranslated. */
__attribute__((weak)) void
r5_notify_target(port_id port, int32 token, int create, port_id* kernelPort,
	int32* kernelToken)
{
	(void)create;
	*kernelPort = port;
	*kernelToken = token;
}


/*	Device emulation (x64/r5dev.c, host side): the ioctls and fcntls it
	answers (the graphics device's accelerant, the sound card, ttys,
	disks), and which fds are which device. Until it is linked, nothing. */
__attribute__((weak)) int
r5dev_ioctl(int fd, uint32_t op, uint32_t buffer, uint32_t length,
	int32_t* result)
{
	(void)fd; (void)op; (void)buffer; (void)length; (void)result;
	return 0;
}


__attribute__((weak)) int
r5dev_fcntl(int fd, uint32_t op, uint32_t arg, int32_t* result)
{
	(void)fd; (void)op; (void)arg; (void)result;
	return 0;
}


__attribute__((weak)) void
r5dev_opened(int fd, const char* r5path)
{
	(void)fd; (void)r5path;
}


__attribute__((weak)) void
r5dev_closed(int fd)
{
	(void)fd;
}


//	#pragma mark - R5's structures


typedef struct r5_fs_info {
	int32	dev;
	int64	root;
	uint32	flags;
	int64	block_size;
	int64	io_size;
	int64	total_blocks;
	int64	free_blocks;
	int64	total_nodes;
	int64	free_nodes;
	char	device_name[128];
	char	volume_name[B_FILE_NAME_LENGTH];
	char	fsh_name[B_OS_NAME_LENGTH];
} _PACKED r5_fs_info;

typedef struct r5_attr_info {
	uint32	type;
	int64	size;
} _PACKED r5_attr_info;

typedef struct r5_index_info {
	uint32	type;
	int64	size;
	int32	modification_time;
	int32	creation_time;
	uint32	uid;
	uint32	gid;
} _PACKED r5_index_info;

typedef struct r5_flock {
	int16	l_type;
	int16	l_whence;
	int64	l_start;
	int64	l_len;
	int32	l_pid;
} _PACKED r5_flock;

typedef struct r5_iovec {
	uint32	base;
	uint32	length;
} r5_iovec;

/* R5's dirent: d_dev, d_pdev (int32), d_ino, d_pino (int64), d_reclen,
   d_name: the same offsets as Renku's. */
#define DIRENT_NAME		26

_Static_assert(sizeof(r5_stat) == 60, "R5 stat");
_Static_assert(sizeof(r5_fs_info) == 480, "R5 fs_info");
_Static_assert(sizeof(r5_attr_info) == 12, "R5 attr_info");
_Static_assert(sizeof(r5_index_info) == 28, "R5 index_info");
_Static_assert(sizeof(r5_flock) == 24, "R5 flock");
_Static_assert(offsetof(struct dirent, d_name) == DIRENT_NAME, "dirent");

#define R5_F_GETLK		0x0020
#define R5_F_SETLK		0x0080
#define R5_F_SETLKW		0x0100

#define R5_MAX_STRING	65536	/* a query can be long */
#define FD_MAX			1024
#define MAX_TOPS		16


//	#pragma mark - arguments


#define ARG(i)		(call->args[i])
#define SARG(i)		((int32)call->args[i])


static int64
arg64(r5_call* call, int i)
{
	return (int64)((uint64)call->args[i] | ((uint64)call->args[i + 1] << 32));
}


static void
set_result(r5_call* call, int32 value)
{
	call->eax = (uint32)value;
	call->edx = value < 0 ? 0xffffffff : 0;
}


/*!	R5FS_TRACE set: prints opens, reads, seeks, attribute data and
	directory entries to stderr (debugging). */
static int
fs_tracing(void)
{
	static int sTracing = -1;
	if (sTracing < 0)
		sTracing = getenv("R5FS_TRACE") != NULL;
	return sTracing;
}


static void
set_result64(r5_call* call, int64 value)
{
	call->eax = (uint32)value;
	call->edx = (uint32)((uint64)value >> 32);
}


/*!	R5's string at address, checked readable up to its NUL; NULL for
	address 0. On a bad pointer, NULL with *status B_BAD_ADDRESS. */
static const char*
r5_string(uint32 address, status_t* status)
{
	uint32 at = address;
	*status = B_OK;
	if (address == 0)
		return NULL;
	while (at - address < R5_MAX_STRING) {
		uint32 chunk = B_PAGE_SIZE - (at % B_PAGE_SIZE);
		if (r5_check_range(at, chunk, 0) != 0)
			break;
		if (memchr(r5_ptr(at), '\0', chunk) != NULL)
			return (const char*)r5_ptr(address);
		if (at + (uint64)chunk >= 0x100000000ULL)
			break;
		at += chunk;
	}
	*status = B_BAD_ADDRESS;
	return NULL;
}


/*!	R5's buffer, checked; NULL for address 0 (an error if size > 0) or a
	bad pointer (*status). */
static void*
r5_buffer(uint32 address, size_t size, int write, status_t* status)
{
	*status = B_OK;
	if (address == 0) {
		if (size > 0)
			*status = B_BAD_ADDRESS;
		return NULL;
	}
	if (size > 0 && r5_check_range(address, size, write) != 0) {
		*status = B_BAD_ADDRESS;
		return NULL;
	}
	return r5_ptr(address);
}


#define STRING(var, i) \
	status_t var##Status; \
	const char* var = r5_string(ARG(i), &var##Status); \
	if (var##Status != B_OK) { \
		set_result(call, var##Status); \
		return; \
	}

#define BUFFER(var, i, size, write) \
	status_t var##Status; \
	void* var = r5_buffer(ARG(i), (size), (write), &var##Status); \
	if (var##Status != B_OK) { \
		set_result(call, var##Status); \
		return; \
	}


/*!	A POSIX result as R5's kernel gives it: the value, or the error. */
static int32
posix_result(int result)
{
	return result == -1 ? errno : result;
}


//	#pragma mark - R5's /boot


/*	R5 sees R5_ROOT's home, beos, ... in /boot, and /boot as their parent. */

static struct {
	dev_t	device;
	ino_t	node;
} sTopNodes[MAX_TOPS];
static int32 sTopNodesDone;


static void
find_top_nodes(void)
{
	const char* name;
	int i;
	if (atomic_get(&sTopNodesDone))
		return;
	for (i = 0; i < MAX_TOPS && (name = r5_top_name_at(i)) != NULL; i++) {
		char path[B_PATH_NAME_LENGTH];
		struct stat st;
		sTopNodes[i].device = -1;
		snprintf(path, sizeof(path), "%s/%s", r5_root(), name);
		if (_kern_read_stat(-1, path, true, &st, sizeof(st)) == B_OK) {
			sTopNodes[i].device = st.st_dev;
			sTopNodes[i].node = st.st_ino;
		}
	}
	atomic_set(&sTopNodesDone, 1);
}


/*!	Which R5 top directory (device, node) is, or -1. */
static int
top_index(dev_t device, ino_t node)
{
	int i;
	find_top_nodes();
	for (i = 0; i < MAX_TOPS && r5_top_name_at(i) != NULL; i++) {
		if (sTopNodes[i].device == device && sTopNodes[i].node == node)
			return i;
	}
	return -1;
}


/*!	Which R5 top directory name is exactly, or -1. */
static int
top_named(const char* name)
{
	int i;
	for (i = 0; i < MAX_TOPS && r5_top_name_at(i) != NULL; i++) {
		if (strcmp(r5_top_name_at(i), name) == 0)
			return i;
	}
	return -1;
}


/*!	An absolute path with ".." in it ("/boot/home/../renku-home"): R5's
	parent of /boot/home is /boot, so going up from an R5 top directory
	leads there, not to R5_ROOT. Returns the R5 path with those ".."
	resolved in buffer (r5_path() maps the rest), or path. */
static const char*
absolute_up(const char* path, char* buffer, size_t size)
{
	char mapped[B_PATH_NAME_LENGTH];
	const char* at = path;
	size_t length = 0;
	struct stat st;

	if (strstr(path, "/..") == NULL)
		return path;
	buffer[0] = '\0';
	while (*at != '\0') {
		const char* end;
		size_t componentLength;
		while (*at == '/')
			at++;
		if (*at == '\0')
			break;
		end = strchr(at, '/');
		componentLength = end != NULL ? (size_t)(end - at) : strlen(at);
		if (componentLength == 2 && at[0] == '.' && at[1] == '.'
			&& _kern_read_stat(-1, r5_path(length > 0 ? buffer : "/", mapped,
					sizeof(mapped)), false, &st, sizeof(st)) == B_OK
			&& top_index(st.st_dev, st.st_ino) >= 0) {
			length = strlcpy(buffer, "/boot", size);
		} else {
			if (length + 1 + componentLength >= size)
				return path;
			buffer[length++] = '/';
			memcpy(buffer + length, at, componentLength);
			length += componentLength;
			buffer[length] = '\0';
		}
		at += componentLength;
	}
	if (length == 0)
		strlcpy(buffer, "/", size);
	return buffer;
}


/*!	A path that starts with ".." components ("..", "./../..", "../../x",
	as R5's getcwd() makes them), relative to fd or the cwd: going up from
	R5_ROOT/home leads to /boot, and from /boot an R5 name (home, beos,
	renku-home, ...) leads to R5's. Then the absolute path in buffer, with
	*fd -1 (r5_path() maps it). Absolute paths: absolute_up(). Other paths
	are left alone. */
static const char*
up_from_top(int* fd, const char* path, char* buffer, size_t size)
{
	char up[B_PATH_NAME_LENGTH];
	const char* rest;
	size_t i, count = 0;
	struct stat st;

	if (path == NULL)
		return path;
	if (path[0] == '/')
		return absolute_up(path, buffer, size);
	rest = path;
	while (rest[0] == '.' && rest[1] == '/')
		rest += 2;
	while (rest[0] == '.' && rest[1] == '.'
		&& (rest[2] == '/' || rest[2] == '\0')) {
		count++;
		rest += rest[2] == '/' ? 3 : 2;
		while (rest[0] == '/')
			rest++;
	}
	if (count == 0)
		return path;

	/* Up one by one, until an R5 top directory. */
	strcpy(up, ".");
	for (i = 0; i <= count; i++) {
		size_t j;
		if (_kern_read_stat(*fd, up, false, &st, sizeof(st)) != B_OK)
			return path;
		if (i == count) {
			/* Arrived in /boot, and on to an R5 name? */
			if (!r5_is_boot_root(st.st_dev, st.st_ino)
				|| r5_boot_name(rest) == 0)
				return path;
			if (r5_format_path(buffer, size, "/boot/%s%s", rest, "")[0]
					== '\0')
				return path;
			*fd = -1;
			return buffer;
		}
		if (top_index(st.st_dev, st.st_ino) < 0) {
			if (strlcat(up, "/..", sizeof(up)) >= sizeof(up))
				return path;
			continue;
		}
		if (strlcpy(buffer, "/boot", size) >= size)
			return path;
		for (j = i + 1; j < count; j++) {
			if (strlcat(buffer, "/..", size) >= size)
				return path;
		}
		if (rest[0] != '\0' && (strlcat(buffer, "/", size) >= size
				|| strlcat(buffer, rest, size) >= size))
			return path;
		*fd = -1;
		return buffer;
	}
	return path;
}


//	#pragma mark - directories


/*	Per directory fd on /boot: which R5 top directories it has listed, so
	the ones Renku's /boot lacks come after its own entries. */
static uint32 sBootListed[FD_MAX];
static uint8 sBootDir[FD_MAX];


static void
forget_fd(int fd)
{
	if (fd >= 0 && fd < FD_MAX) {
		sBootDir[fd] = 0;
		sBootListed[fd] = 0;
	}
	r5_set_protected_fd(fd, 0);
}


/*!	Appends one R5 dirent; returns its size or 0 if it doesn't fit. */
static size_t
put_dirent(uint8* out, size_t space, int32 device, int32 parentDevice,
	int64 node, int64 parentNode, const char* name)
{
	size_t length = (DIRENT_NAME + strlen(name) + 1 + 3) & ~(size_t)3;
	uint16 reclen = (uint16)length;
	if (length > space || length > 0xffff)
		return 0;
	memcpy(out + 0, &device, 4);
	memcpy(out + 4, &parentDevice, 4);
	memcpy(out + 8, &node, 8);
	memcpy(out + 16, &parentNode, 8);
	memcpy(out + 24, &reclen, 2);
	strcpy((char*)out + DIRENT_NAME, name);
	return length;
}


/*!	Reads up to count entries of fd into R5's buffer in R5's layout. In
	/boot (boot), R5's top directories are R5_ROOT's. Returns the count
	or an error. */
static int32
read_dir(int fd, uint8* out, size_t size, int32 count, int boot)
{
	uint8* buffer;
	uint8* at;
	ssize_t read;
	size_t used = 0;
	int32 done = 0;
	struct stat rootSt;
	int i;

	if (count <= 0)
		return 0;
	buffer = malloc(size);
	if (buffer == NULL)
		return B_NO_MEMORY;
	read = _kern_read_dir(fd, (struct dirent*)buffer, size, count);
	if (read < 0) {
		free(buffer);
		return read;
	}
	if (boot) {
		find_top_nodes();
		/* R5_ROOT itself, /boot/r5, isn't part of R5's world */
		if (_kern_read_stat(-1, r5_root(), false, &rootSt, sizeof(rootSt))
				!= B_OK)
			rootSt.st_ino = -1;
	}
	at = buffer;
	for (i = 0; i < read; i++) {
		struct dirent* entry = (struct dirent*)at;
		int32 device = entry->d_dev;
		int64 node = entry->d_ino;
		size_t length;
		int top;
		if (boot && entry->d_dev == rootSt.st_dev
			&& entry->d_ino == rootSt.st_ino) {
			at += entry->d_reclen;
			continue;
		}
		if (boot && (top = top_named(entry->d_name)) >= 0
			&& sTopNodes[top].device >= 0) {
			device = sTopNodes[top].device;
			node = sTopNodes[top].node;
			sBootListed[fd] |= 1u << top;
		}
		if (fs_tracing())
			fprintf(stderr, "r5fs: readdir %d %s\n", fd, entry->d_name);
		length = put_dirent(out + used, size - used, device, entry->d_pdev,
			node, entry->d_pino, entry->d_name);
		if (length == 0)
			break;
		used += length;
		done++;
		at += entry->d_reclen;
	}
	free(buffer);
	if (done == 0 && read > 0)
		return read_dir(fd, out, size, count, boot);

	/* At the end, the R5 top directories Renku's /boot doesn't have. */
	if (boot && read == 0) {
		struct stat st;
		const char* name;
		if (_kern_read_stat(fd, NULL, false, &st, sizeof(st)) != B_OK)
			return 0;
		for (i = 0; i < MAX_TOPS && (name = r5_top_name_at(i)) != NULL
				&& done < count; i++) {
			size_t length;
			if ((sBootListed[fd] & (1u << i)) != 0
				|| sTopNodes[i].device < 0)
				continue;
			length = put_dirent(out + used, size - used,
				sTopNodes[i].device, st.st_dev, sTopNodes[i].node,
				st.st_ino, name);
			if (length == 0)
				break;
			sBootListed[fd] |= 1u << i;
			used += length;
			done++;
		}
		/* And Renku's own entries they hide, as renku-home, ... */
		for (i = 0; i < MAX_TOPS && (name = r5_top_name_at(i)) != NULL
				&& done < count; i++) {
			char path[B_FILE_NAME_LENGTH + 8];
			struct stat hidden;
			size_t length;
			if ((sBootListed[fd] & (1u << (i + MAX_TOPS))) != 0)
				continue;
			snprintf(path, sizeof(path), "/boot/%s", name);
			if (_kern_read_stat(-1, path, false, &hidden, sizeof(hidden))
					!= B_OK
				|| (hidden.st_dev == sTopNodes[i].device
					&& hidden.st_ino == sTopNodes[i].node))
				continue;
			snprintf(path, sizeof(path), R5_RENKU_ALIAS "%s", name);
			length = put_dirent(out + used, size - used, hidden.st_dev,
				st.st_dev, hidden.st_ino, st.st_ino, path);
			if (length == 0)
				break;
			sBootListed[fd] |= 1u << (i + MAX_TOPS);
			used += length;
			done++;
		}
	}
	return done;
}


static void
read_dir_call(r5_call* call, int maybeBoot)
{
	int fd = SARG(0);
	size_t size = ARG(2);
	BUFFER(buffer, 1, size, 1);
	if (size < DIRENT_NAME + 2) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	set_result(call, read_dir(fd, (uint8*)buffer, size, SARG(3),
		maybeBoot && fd >= 0 && fd < FD_MAX && sBootDir[fd]));
}


void r5sys__kreaddir_(r5_call* call) { read_dir_call(call, 1); }
void r5sys__kread_attr_dir_(r5_call* call) { read_dir_call(call, 0); }
void r5sys__kread_index_dir_(r5_call* call) { read_dir_call(call, 0); }
void r5sys__kread_query_(r5_call* call) { read_dir_call(call, 0); }


static void
rewind_dir(r5_call* call)
{
	int fd = SARG(0);
	if (fd >= 0 && fd < FD_MAX)
		sBootListed[fd] = 0;
	set_result(call, _kern_rewind_dir(fd));
}


void r5sys__krewinddir_(r5_call* call) { rewind_dir(call); }
void r5sys__krewind_attr_dir_(r5_call* call) { rewind_dir(call); }
void r5sys__krewind_index_dir_(r5_call* call) { rewind_dir(call); }


//	#pragma mark - opening and closing


/*!	A new fd: notes whether it is /boot (for reading it), and tells the
	device emulation. */
static int
opened(int fd, const char* path)
{
	struct stat st;
	if (fd < 0)
		return fd;
	if (fd < FD_MAX) {
		sBootListed[fd] = 0;
		sBootDir[fd] = _kern_read_stat(fd, NULL, false, &st, sizeof(st))
				== B_OK
			&& S_ISDIR(st.st_mode) && r5_is_boot_root(st.st_dev, st.st_ino);
	}
	r5dev_opened(fd, path);
	return fd;
}


static void
close_fd(r5_call* call)
{
	int fd = SARG(0);
	status_t status = _kclose_(fd);
	if (status == B_OK) {
		forget_fd(fd);
		r5dev_closed(fd);
	}
	set_result(call, status);
}


void r5sys__kclose_(r5_call* call) { close_fd(call); }
void r5sys__kclosedir_(r5_call* call) { close_fd(call); }
void r5sys__kclose_attr_dir_(r5_call* call) { close_fd(call); }
void r5sys__kclose_index_dir_(r5_call* call) { close_fd(call); }
void r5sys__kclose_query_(r5_call* call) { close_fd(call); }


/*	R5's pipe() opens "/pipe/<thread>-<time>" twice: with O_CREAT for the
	read end, then O_WRONLY for the write end (R5's pipefs). Here the
	first open makes a Renku pipe and keeps its write end for the second. */

#define R5_PIPES	8

static struct {
	char	name[32];
	int		writeFd;
} sPipes[R5_PIPES];
static int32 sPipeLock;


static void
lock_pipes(void)
{
	while (atomic_test_and_set(&sPipeLock, 1, 0) != 0)
		snooze(100);
}


static int
open_pipe(const char* name, int mode)
{
	int fds[2];
	int i, fd = B_ENTRY_NOT_FOUND;
	if (strlen(name) >= sizeof(sPipes[0].name))
		return B_NAME_TOO_LONG;
	lock_pipes();
	for (i = 0; i < R5_PIPES; i++) {
		if (sPipes[i].name[0] != '\0' && strcmp(sPipes[i].name, name) == 0) {
			fd = sPipes[i].writeFd;
			sPipes[i].name[0] = '\0';
			break;
		}
	}
	if (i == R5_PIPES && (mode & O_CREAT) != 0) {
		for (i = 0; i < R5_PIPES && sPipes[i].name[0] != '\0'; i++)
			;
		if (i == R5_PIPES)
			fd = B_NO_MORE_FDS;
		else if (pipe(fds) != 0)
			fd = errno;
		else {
			strcpy(sPipes[i].name, name);
			sPipes[i].writeFd = fds[1];
			fd = fds[0];
		}
	}
	atomic_set(&sPipeLock, 0);
	return fd;
}


void
r5sys__kopen_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(r5path, 1);
	if (fd < 0 && strncmp(r5path, "/pipe/", 6) == 0) {
		set_result(call, opened(open_pipe(r5path + 6, SARG(2)), NULL));
		return;
	}
	const char* path = up_from_top(&fd, r5path, upBuffer, sizeof(upBuffer));
	int result = opened(_kopen_(fd, path, SARG(2), SARG(3), ARG(4)), r5path);
	if (fs_tracing())
		fprintf(stderr, "r5fs: open %d %s -> %#x\n", fd, r5path, result);
	set_result(call, result);
}


void
r5sys__kopendir_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, opened(_kopendir_(fd, path, ARG(2)), NULL));
}


void
r5sys__kopen_vn_(r5_call* call)
{
	dev_t device = SARG(0);
	ino_t node = arg64(call, 1);
	STRING(name, 3);
	if (name != NULL && strcmp(name, "..") == 0
		&& top_index(device, node) >= 0) {
		set_result(call, opened(_kopen_(-1, "/boot", SARG(4), 0, ARG(5)),
			NULL));
		return;
	}
	{
		int result = opened(_kopen_vn_(device, node, name, SARG(4), ARG(5)),
			NULL);
		if (fs_tracing())
			fprintf(stderr, "r5fs: open_vn %lld %s -> %#x\n", (long long)node,
				name, result);
		set_result(call, result);
	}
}


void
r5sys__kopen_attr_dir_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, opened(_kopen_attr_dir_(fd, path, ARG(2)), NULL));
}


void
r5sys__kopen_index_dir_(r5_call* call)
{
	int fd = _kern_open_index_dir(SARG(0));
	if (fd >= 0)
		fcntl(fd, F_SETFD, (ARG(1) & 0xff) != 0 ? FD_CLOEXEC : 0);
	set_result(call, opened(fd, NULL));
}


void
r5sys__kopen_query_(r5_call* call)
{
	STRING(query, 1);
	set_result(call, opened(_kopen_query_(SARG(0), query, ARG(2), SARG(3),
		SARG(4), ARG(5)), NULL));
}


/*!	The new fd inherits what r5fs knows of the old one. */
static void
duplicated(int fd, int result)
{
	if (result < 0 || result == fd)
		return;
	forget_fd(result);
	r5dev_closed(result);
	r5_set_protected_fd(result, r5_protected_fd(fd));
	if (fd >= 0 && fd < FD_MAX && result < FD_MAX)
		sBootDir[result] = sBootDir[fd];
}


void
r5sys__kdup2_(r5_call* call)
{
	int result = _kern_dup2(SARG(0), SARG(1), 0);
	duplicated(SARG(0), result);
	set_result(call, result);
}


//	#pragma mark - data


/*	_kread_ and friends return the bytes done, or <= 0 with the error in
	their last argument (R5 libroot sets errno from it). */

static void
data_result(r5_call* call, ssize_t result, int errorArg)
{
	status_t status;
	int32* error = (int32*)r5_buffer(ARG(errorArg), 4, 1, &status);
	if (error != NULL)
		*error = result < 0 ? (int32)result : 0;
	set_result(call, (int32)result);
}


static void
read_write(r5_call* call, off_t pos, int first, int write)
{
	size_t count = ARG(first + 1);
	status_t status;
	void* buffer = r5_buffer(ARG(first), count, !write, &status);
	if (status != B_OK) {
		data_result(call, status, first + 2);
		return;
	}
	{
		ssize_t result = write ? _kern_write(SARG(0), pos, buffer, count)
			: _kern_read(SARG(0), pos, buffer, count);
		if (fs_tracing() && SARG(0) > 2)
			fprintf(stderr, "r5fs: %s %d %zu -> %zd\n", write ? "write" : "read",
				(int)SARG(0), count, result);
		data_result(call, result, first + 2);
	}
}


void r5sys__kread_(r5_call* call) { read_write(call, -1, 1, 0); }
void r5sys__kwrite_(r5_call* call) { read_write(call, -1, 1, 1); }
void r5sys__kread_pos_(r5_call* call) { read_write(call, arg64(call, 1), 3, 0); }
void r5sys__kwrite_pos_(r5_call* call) { read_write(call, arg64(call, 1), 3, 1); }


static void
read_write_vector(r5_call* call, int write)
{
	off_t pos = arg64(call, 1);
	uint32 count = ARG(4);
	struct iovec* vecs;
	const r5_iovec* r5vecs;
	status_t status;
	ssize_t result;
	uint32 i;

	if (count > 1024) {
		data_result(call, B_BAD_VALUE, 5);
		return;
	}
	r5vecs = (const r5_iovec*)r5_buffer(ARG(3), count * sizeof(r5_iovec), 0,
		&status);
	vecs = malloc((count > 0 ? count : 1) * sizeof(struct iovec));
	if (status != B_OK || vecs == NULL) {
		free(vecs);
		data_result(call, status != B_OK ? status : B_NO_MEMORY, 5);
		return;
	}
	for (i = 0; i < count; i++) {
		vecs[i].iov_base = r5_buffer(r5vecs[i].base, r5vecs[i].length,
			!write, &status);
		vecs[i].iov_len = r5vecs[i].length;
		if (status != B_OK) {
			free(vecs);
			data_result(call, status, 5);
			return;
		}
	}
	result = write ? _kern_writev(SARG(0), pos, vecs, count)
		: _kern_readv(SARG(0), pos, vecs, count);
	free(vecs);
	data_result(call, result, 5);
}


void r5sys__kreadv_pos_(r5_call* call) { read_write_vector(call, 0); }
void r5sys__kwritev_pos_(r5_call* call) { read_write_vector(call, 1); }


void
r5sys__klseek_(r5_call* call)
{
	off_t result = _kern_seek(SARG(0), arg64(call, 1), SARG(3));
	if (fs_tracing())
		fprintf(stderr, "r5fs: seek %d %lld %d -> %lld\n", (int)SARG(0),
			(long long)arg64(call, 1), (int)SARG(3), (long long)result);
	set_result64(call, result);
}


/*!	ioctl(fd, op, buffer): R5's ioctl() passes length 0, and the buffer's
	size depends on op, so only its first byte is checked. */
void
r5sys__kioctl_(r5_call* call)
{
	int fd = SARG(0);
	uint32 op = ARG(1);

	int32 result;

	if (r5dev_ioctl(fd, op, ARG(2), ARG(3), &result)) {
		set_result(call, result);
		return;
	}
	if (ARG(2) != 0 && r5_check_range(ARG(2), 1, 0) != 0) {
		set_result(call, B_BAD_ADDRESS);
		return;
	}
	set_result(call, _kern_ioctl(fd, op, r5_ptr(ARG(2)), ARG(3)));
}


/*!	The F_* numbers and O_* flags are the same on R5 and Renku; struct
	flock isn't. */
void
r5sys__kfcntl_(r5_call* call)
{
	int fd = SARG(0), op = SARG(1);
	int32 devResult;
	int result;

	if (r5dev_fcntl(fd, ARG(1), ARG(2), &devResult)) {
		set_result(call, devResult);
		return;
	}
	if (op == R5_F_GETLK || op == R5_F_SETLK || op == R5_F_SETLKW) {
		struct flock lock;
		r5_flock* r5;
		BUFFER(r5lock, 2, sizeof(r5_flock), op == R5_F_GETLK);
		r5 = (r5_flock*)r5lock;
		memset(&lock, 0, sizeof(lock));
		lock.l_type = r5->l_type;
		lock.l_whence = r5->l_whence;
		lock.l_start = r5->l_start;
		lock.l_len = r5->l_len;
		lock.l_pid = r5->l_pid;
		result = fcntl(fd, op, &lock);
		if (result == 0 && op == R5_F_GETLK) {
			r5->l_type = lock.l_type;
			r5->l_whence = lock.l_whence;
			r5->l_start = lock.l_start;
			r5->l_len = lock.l_len;
			r5->l_pid = lock.l_pid;
		}
		set_result(call, posix_result(result));
		return;
	}
	result = posix_result(fcntl(fd, op, (int)SARG(2)));
	if (op == F_DUPFD)
		duplicated(fd, result);
	set_result(call, result);
}


void r5sys_fsync(r5_call* call) { set_result(call, _kern_fsync(SARG(0), false)); }
void r5sys_sync(r5_call* call) { set_result(call, _kern_sync()); }
void r5sys__klock_node_(r5_call* call) { set_result(call, _kern_lock_node(SARG(0))); }
void r5sys__kunlock_node_(r5_call* call) { set_result(call, _kern_unlock_node(SARG(0))); }


//	#pragma mark - entries


void
r5sys__kmkdir_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _kmkdir_(fd, path, SARG(2)));
}


void
r5sys__krmdir_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _krmdir_(fd, path));
}


void
r5sys__kunlink_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _kunlink_(fd, path));
}


void
r5sys__krename_(r5_call* call)
{
	char upBuffer1[B_PATH_NAME_LENGTH], upBuffer2[B_PATH_NAME_LENGTH];
	int oldFD = SARG(0), newFD = SARG(2);
	STRING(oldPath, 1);
	STRING(newPath, 3);
	oldPath = up_from_top(&oldFD, oldPath, upBuffer1, sizeof(upBuffer1));
	newPath = up_from_top(&newFD, newPath, upBuffer2, sizeof(upBuffer2));
	set_result(call, _krename_(oldFD, oldPath, newFD, newPath));
}


void
r5sys__ksymlink_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(1);
	STRING(toPath, 0);
	STRING(path, 2);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _ksymlink_(toPath, fd, path));
}


void
r5sys__kreadlink_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	size_t size = ARG(3);
	STRING(path, 1);
	BUFFER(buffer, 2, size, 1);
	if (buffer == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _kreadlink_(fd, path, (char*)buffer, size));
}


/*!	A hard link: BFS has none (B_NOT_SUPPORTED, as on R5). */
void
r5sys__klink_(r5_call* call)
{
	char buffer1[B_PATH_NAME_LENGTH], buffer2[B_PATH_NAME_LENGTH];
	int fd = SARG(0), toFD = SARG(2);
	char upBuffer1[B_PATH_NAME_LENGTH], upBuffer2[B_PATH_NAME_LENGTH];
	STRING(oldPath, 1);
	STRING(newPath, 3);
	oldPath = up_from_top(&fd, oldPath, upBuffer1, sizeof(upBuffer1));
	newPath = up_from_top(&toFD, newPath, upBuffer2, sizeof(upBuffer2));
	oldPath = r5_map_at(&fd, oldPath, buffer1, sizeof(buffer1));
	newPath = r5_map_at(&toFD, newPath, buffer2, sizeof(buffer2));
	if (r5_protected_entry(toFD, newPath)) {
		set_result(call, r5_refuse_write("link", newPath));
		return;
	}
	set_result(call, _kern_create_link(toFD, newPath, fd, oldPath, true));
}


void
r5sys__krstat_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	BUFFER(stat, 2, sizeof(r5_stat), 1);
	if (stat == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _krstat_(fd, path, (r5_stat*)stat, ARG(3)));
}


void
r5sys__kwstat_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	BUFFER(stat, 2, sizeof(r5_stat), 0);
	if (stat == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	set_result(call, _kwstat_(fd, path, (const r5_stat*)stat, SARG(3),
		ARG(4)));
}


void
r5sys__kchdir_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	char buffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	path = r5_map_at(&fd, path, buffer, sizeof(buffer));
	set_result(call, _kern_setcwd(fd, path));
}


void
r5sys__kaccess_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	char buffer[B_PATH_NAME_LENGTH];
	int fd = SARG(0);
	STRING(path, 1);
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	path = r5_map_at(&fd, path, buffer, sizeof(buffer));
	set_result(call, _kern_access(fd, path, SARG(2), false));
}


//	#pragma mark - volumes


void
r5sys__kstatfs_(r5_call* call)
{
	char upBuffer[B_PATH_NAME_LENGTH];
	fs_info info;
	status_t status;
	r5_fs_info* r5;
	int fd = SARG(2);
	STRING(path, 3);
	BUFFER(cookie, 1, ARG(1) != 0 ? 4 : 0, 1);	/* optional */
	BUFFER(r5info, 4, sizeof(r5_fs_info), 1);
	if (r5info == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	path = up_from_top(&fd, path, upBuffer, sizeof(upBuffer));
	status = _kstatfs_(SARG(0), (int32*)cookie, fd, path, &info);
	if (status == B_OK) {
		r5 = (r5_fs_info*)r5info;
		memset(r5, 0, sizeof(*r5));
		r5->dev = info.dev;
		r5->root = info.root;
		r5->flags = info.flags;
		r5->block_size = info.block_size;
		r5->io_size = info.io_size;
		r5->total_blocks = info.total_blocks;
		r5->free_blocks = info.free_blocks;
		r5->total_nodes = info.total_nodes;
		r5->free_nodes = info.free_nodes;
		strlcpy(r5->device_name, info.device_name, sizeof(r5->device_name));
		strlcpy(r5->volume_name, info.volume_name, sizeof(r5->volume_name));
		strlcpy(r5->fsh_name, info.fsh_name, sizeof(r5->fsh_name));
	}
	set_result(call, status);
}


void
r5sys__kwfsstat_(r5_call* call)
{
	fs_info info;
	const r5_fs_info* r5;
	BUFFER(r5info, 1, sizeof(r5_fs_info), 0);
	r5 = (const r5_fs_info*)r5info;
	if (r5 == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	memset(&info, 0, sizeof(info));
	info.dev = r5->dev;
	info.root = r5->root;
	info.flags = r5->flags;
	strlcpy(info.volume_name, r5->volume_name, sizeof(info.volume_name));
	set_result(call, _kwfsstat_(SARG(0), &info, SARG(2)));
}


/*!	A mount would be system-wide: Renku mounts, and R5 sees the volume. */
void
r5sys__kmount_(r5_call* call)
{
	status_t status;
	set_result(call, r5_refuse_write("mount", r5_string(ARG(2), &status)));
}


void
r5sys__kunmount_(r5_call* call)
{
	status_t status;
	set_result(call, r5_refuse_write("unmount", r5_string(ARG(1), &status)));
}


//	#pragma mark - attributes


static void
attr_data(r5_call* call, int write)
{
	size_t count = ARG(6);
	ssize_t result;
	STRING(name, 1);
	BUFFER(buffer, 5, count, !write);
	result = write
		? _kwrite_attr_(SARG(0), name, ARG(2), arg64(call, 3), buffer, count)
		: _kread_attr_(SARG(0), name, ARG(2), arg64(call, 3), buffer, count);
	if (fs_tracing()) {
		struct stat st;
		fstat(SARG(0), &st);
		fprintf(stderr, "r5fs: %s_attr fd %d (dev %d ino %lld) %s -> %#lx\n",
			write ? "write" : "read", (int)SARG(0), (int)st.st_dev,
			(long long)st.st_ino, name, (long)result);
	}
	set_result(call, result);
}


void r5sys__kread_attr_(r5_call* call) { attr_data(call, 0); }
void r5sys__kwrite_attr_(r5_call* call) { attr_data(call, 1); }


void
r5sys__kstat_attr_(r5_call* call)
{
	attr_info info;
	status_t status;
	STRING(name, 1);
	BUFFER(r5info, 2, sizeof(r5_attr_info), 1);
	if (r5info == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	status = _kern_stat_attr(SARG(0), name, &info);
	if (status == B_OK) {
		((r5_attr_info*)r5info)->type = info.type;
		((r5_attr_info*)r5info)->size = info.size;
	}
	set_result(call, status);
}


void
r5sys__kremove_attr_(r5_call* call)
{
	STRING(name, 1);
	set_result(call, _kremove_attr_(SARG(0), name));
}


void
r5sys__krename_attr_(r5_call* call)
{
	STRING(oldName, 1);
	STRING(newName, 2);
	set_result(call, _krename_attr_(SARG(0), oldName, newName));
}


//	#pragma mark - indexes


/*	As in the shim, indexes may be made and removed on any volume: R5_ROOT
	is on Renku's boot volume, and R5's mail and Tracker index it. */

void
r5sys__kcreate_index_(r5_call* call)
{
	STRING(name, 1);
	set_result(call, _kern_create_index(SARG(0), name, ARG(2), ARG(3)));
}


void
r5sys__kremove_index_(r5_call* call)
{
	STRING(name, 1);
	set_result(call, _kern_remove_index(SARG(0), name));
}


void
r5sys__kstat_index_(r5_call* call)
{
	struct stat st;
	status_t status;
	STRING(name, 1);
	BUFFER(r5info, 2, sizeof(r5_index_info), 1);
	if (r5info == NULL) {
		set_result(call, B_BAD_VALUE);
		return;
	}
	status = _kern_read_index_stat(SARG(0), name, &st);
	if (status == B_OK) {
		r5_index_info* info = (r5_index_info*)r5info;
		info->type = st.st_type;
		info->size = st.st_size;
		info->modification_time = st.st_mtime;
		info->creation_time = st.st_crtime;
		info->uid = st.st_uid;
		info->gid = st.st_gid;
	}
	set_result(call, status);
}


/*!	Renku can't rename an index. */
void
r5sys__krename_index_(r5_call* call)
{
	set_result(call, B_NOT_SUPPORTED);
}


//	#pragma mark - node monitor and limits


void
r5sys__kstart_watching_vnode_(r5_call* call)
{
	set_result(call, _kstart_watching_vnode_(SARG(0), arg64(call, 1),
		ARG(3), SARG(4), SARG(5)));
}


void
r5sys__kstop_watching_vnode_(r5_call* call)
{
	set_result(call, _kstop_watching_vnode_(SARG(0), arg64(call, 1),
		SARG(3), SARG(4)));
}


void
r5sys__kstop_notifying_(r5_call* call)
{
	set_result(call, _kstop_notifying_(SARG(0), SARG(1)));
}


static void
set_limit(r5_call* call, int resource)
{
	struct rlimit limit;
	int result = getrlimit(resource, &limit);
	if (result == 0) {
		limit.rlim_cur = ARG(0);
		if (limit.rlim_max != RLIM_INFINITY && limit.rlim_cur > limit.rlim_max)
			limit.rlim_cur = limit.rlim_max;
		result = setrlimit(resource, &limit);
	}
	set_result(call, posix_result(result));
}


void r5sys__kset_fd_limit_(r5_call* call) { set_limit(call, RLIMIT_NOFILE); }
void r5sys__kset_mon_limit_(r5_call* call) { set_limit(call, RLIMIT_NOVMON); }
