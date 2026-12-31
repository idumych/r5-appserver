/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 */
#ifndef R5SHIM_H
#define R5SHIM_H

#include <stddef.h>
#include <OS.h>

/*!	Returns the Renku path for an R5 path: in buffer, or path itself. */
const char* r5_path(const char* path, char* buffer, size_t size);

/*!	Port and token to give the kernel for an R5 app's node monitor or live
	query target (notify.c). With create 0, only existing mappings are used. */
void r5_notify_target(port_id port, int32 token, int create,
	port_id* kernelPort, int32* kernelToken);

/*!	The R5 path for a Renku path under R5_ROOT: in buffer, or path itself
	(kernel.c). */
const char* r5_unmap_path(const char* path, char* buffer, size_t size);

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
	not have: R5 never writes Renku's disks (apps.c). */
int r5_is_written_disk(int fd);

/*!	R5's /bin or /etc file for path, in buffer, or NULL (apps.c). */
const char* r5_unix_path(const char* path, char* buffer, size_t size);

/*!	Environment for a program at path: without the shim for Renku programs. */
char** r5_exec_env(const char* path, char** env);

#endif	/* R5SHIM_H */
