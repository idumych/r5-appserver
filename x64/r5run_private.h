/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5run core internals (not for the fs/kobj call code: use r5run.h).
 */
#ifndef R5RUN_PRIVATE_H
#define R5RUN_PRIVATE_H

#include <stddef.h>
#include <stdint.h>

/* r5run's own call: an R5 signal handler returned. Above R5's numbers. */
#define R5RUN_SIGRETURN		0xfff0
/* offset of the sigreturn stub in the stub page */
#define R5_SIGRETURN_STUB	0x40

int r5_cpu_init(const char* program);
void r5_run_main(uint32_t entry, uint32_t argc, uint32_t argv, uint32_t envp)
	__attribute__((noreturn));
void r5_selftest(uint32_t count) __attribute__((noreturn));
void r5_selftest_fast(uint32_t count) __attribute__((noreturn));
void r5_enter32(uint32_t eip, uint32_t esp, uint32_t fsSelector)
	__attribute__((noreturn));
extern const unsigned char r5_selftest32[], r5_selftest32_end[];
extern const unsigned char r5_kernel32[], r5_kernel32_end[],
	r5_memcpy32[], r5_memset32[];
/*!	Address of a symbol R5's kernel image exported (memcpy_internal...),
	or 0. */
uint32_t r5_kernel_symbol(const char* name);

int32_t r5_create_low_area(const char* name, uint32_t base, uint32_t size,
	uint32_t protection, uint32_t* address);

/* r5load.c */
int32_t r5_load_program(const char* path, uint32_t* entry);
int r5_describe_address(uint32_t address, char* buffer, size_t size);

/* r5stubs.c */
void r5_register_stubs(void);

extern int r5_trace_calls;
extern uint64_t r5_trap_count;

#endif
