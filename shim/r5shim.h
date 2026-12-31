/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 */
#ifndef R5SHIM_H
#define R5SHIM_H

#include <stddef.h>
#include <OS.h>

#include <sys/stat.h>

/*!	The R5 world's root: $R5_ROOT, or /boot/r5. */
const char* r5_root(void);

/*!	If s starts with one of R5's top directories (beos, home, apps, ...)
	followed by '/' or the end, that name's length, else 0. The only list
	of them in the shim. */
size_t r5_top_name(const char* s);

/*!	Renku's own /boot/home, hidden by R5's, is /boot/renku-home to R5. */
#define R5_RENKU_ALIAS	"renku-"
size_t r5_renku_alias(const char* s);
size_t r5_boot_name(const char* s);
const char* r5_top_name_at(int i);

/*!	snprintf of a path with two strings into buffer; "" if it doesn't fit,
	so a cut path never names another file. Returns buffer. */
const char* r5_format_path(char* buffer, size_t size, const char* format,
	const char* a, const char* b);

/*!	Returns the Renku path for an R5 path: in buffer, or path itself. */
const char* r5_path(const char* path, char* buffer, size_t size);

/*!	Maps an fd-relative R5 path (vfs.c): absolute ones through r5_path();
	"home", "beos", ... relative to /boot's root become absolute (*fd -1). */
const char* r5_map_at(int* fd, const char* path, char* buffer, size_t size);

/*!	Whether (device, node) is the boot volume's root, /boot (vfs.c). */
int r5_is_boot_root(dev_t device, ino_t node);

/*!	Logs to stderr when R5SHIM_TRACE is set. */
void r5_trace(const char* format, ...);

/*!	BeOS R5's struct stat: 60 bytes. Renku's is larger, so R5 callers get
	their own layout, converted from Renku's. */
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

void r5_to_stat(const struct stat* st, r5_stat* r5);

/*!	Port and token to give the kernel for an R5 app's node monitor or live
	query target (notify.c). With create 0, only existing mappings are used. */
void r5_notify_target(port_id port, int32 token, int create,
	port_id* kernelPort, int32* kernelToken);

/*!	The R5 path for a Renku path under R5_ROOT: in buffer, or path itself. */
const char* r5_unmap_path(const char* path, char* buffer, size_t size);

/*!	Renku's system files (/boot/system, the /boot root) are read-only to
	R5 (r5paths.c): whether an entry or an fd is one of them, remembering
	fds, logging a refusal (returns B_NOT_ALLOWED), R5's own volumes. */
int r5_protected_entry(int fd, const char* path);
int r5_protected_ref(dev_t device, ino_t directory);
void r5_set_protected_fd(int fd, int protect);
int r5_protected_fd(int fd);
status_t r5_refuse_write(const char* what, const char* path);
int r5_own_volume(dev_t device);

/*!	Converts device ioctls whose structures differ on Renku (apps.c):
	returns 1 with the result in *result, else 0. */
int r5_convert_ioctl(int fd, unsigned long op, void* buffer,
	int (*real)(int, unsigned long, ...), int* result);

/*!	Answers ioctls on the R5 world's sound device (media.c): returns 1 with
	the result in *result, else 0. */
int r5_media_ioctl(int fd, unsigned long op, void* buffer, int* result);

/*!	Converts R5's tty ioctls that Renku's tty doesn't know (tty.c):
	returns 1 with the result in *result, else 0. */
int r5_tty_ioctl(int fd, unsigned long op, void* buffer,
	int (*real)(int, unsigned long, ...), int* result);

/*!	Environment and bookkeeping for a child load_image() starts while fd 0
	is a tty: it becomes a session leader with that tty (tty.c). */
char** r5_tty_child_env(char** env);
void r5_tty_child_started(thread_id child, char** env, char** childEnv);

/*!	Whether fd is a disk device open for writing, which R5 programs must
	not have: R5 never writes Renku's disks (r5paths.c). */
int r5_is_written_disk(int fd);

/*!	R5's /bin or /etc file for path, in buffer, or NULL (r5paths.c). */
const char* r5_unix_path(const char* path, char* buffer, size_t size);

/*!	Environment for a program at path: without the shim for Renku programs. */
char** r5_exec_env(const char* path, char** env);

#endif	/* R5SHIM_H */
