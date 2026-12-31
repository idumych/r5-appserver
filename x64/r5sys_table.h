/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The table of R5 kernel calls (r5sys_table.c).
 */
#ifndef R5SYS_TABLE_H
#define R5SYS_TABLE_H

#include "r5run.h"

enum {
	R5_OWNER_FS,
	R5_OWNER_KOBJ,
	R5_OWNER_CORE
};

typedef struct r5_syscall_entry {
	uint32_t		number;		/* %eax at the int $0x25 */
	const char*		name;		/* the stub's symbol in R5's libroot */
	int				args;		/* 32-bit stack words */
	int				owner;		/* R5_OWNER_* */
	r5_syscall_fn	fn;			/* r5sys_<name> */
	r5_syscall_fn	unimplemented;	/* the weak default */
} r5_syscall_entry;

extern const r5_syscall_entry r5_syscall_table[];
extern const int r5_syscall_count;

/*!	r5_register_table() (r5run.h) registers every entry. */
int r5_syscall_implemented(const r5_syscall_entry* entry);

#endif	/* R5SYS_TABLE_H */
