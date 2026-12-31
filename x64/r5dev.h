/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5-visible devices in r5run (x64/r5dev.c): the hooks the fs side calls.
 * fds are Renku fds (R5's fd numbers are Renku's); addresses are R5's.
 */
#ifndef R5DEV_H
#define R5DEV_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*!	Called first by R5's ioctl (_kioctl_) with R5's arguments as they are.
	Returns 1 when r5dev answered, with an R5 status in *result; 0 to let
	the caller do its default (Renku's ioctl on R5's buffer). */
int r5dev_ioctl(int fd, uint32_t op, uint32_t buffer, uint32_t length,
	int32_t* result);

/*!	Called first by R5's fcntl (_kfcntl_). Same contract as r5dev_ioctl:
	1 with *result when r5dev did the call itself. */
int r5dev_fcntl(int fd, uint32_t op, uint32_t arg, int32_t* result);

/*!	After every successful open: r5path is the path as R5 gave it, or NULL
	for opens by entry_ref and reopens. After every successful close, and
	for an fd that dup2 replaced. */
void r5dev_opened(int fd, const char* r5path);
void r5dev_closed(int fd);

#ifdef __cplusplus
}
#endif

#endif	/* R5DEV_H */
