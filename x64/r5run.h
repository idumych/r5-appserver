/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5run: one BeOS R5 team run natively on 64-bit Renku, in 32-bit
 * compatibility mode, with R5's own libroot and libraries. The interface
 * between the core (loader, CPU, traps: core agent) and the emulated R5
 * kernel calls (fs, kobj agents). R5 addresses are host addresses below
 * 4 GB: use r5_ptr() on a guest pointer.
 */
#ifndef R5RUN_H
#define R5RUN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*!	One emulated R5 kernel call. R5 libroot's stubs are
	`mov $number,%eax; int $0x25; ret`, so args[0] is the first argument of
	the C call (the 32-bit stack word above the return address). */
typedef struct r5_call {
	uint32_t	number;		/* %eax at the int $0x25 */
	uint32_t*	args;		/* the 32-bit stack words after the return address */
	uint32_t	eax, edx;	/* results; edx only for 64-bit results */
	int			set_st0;	/* nonzero: also return st0 in the x87 st(0)
							   (a double result: is_computer_on_fire) */
	double		st0;
	/* core-private from here */
	uint32_t	eip;		/* of the int $0x25 */
	void*		context;	/* the host ucontext_t of the trap */
} r5_call;

typedef void (*r5_syscall_fn)(r5_call* call);

/*!	Registers a call. A later registration replaces an earlier one; one
	with fn NULL only records name and nargs (unimplemented calls are logged
	with their name and fail with B_ERROR). x64/r5sys_table.c (fs agent)
	registers R5's table from r5_register_table(); x64/r5stubs.c (core)
	registers minimal stubs first, so fuller versions replace them. */
void r5_register_syscall(uint32_t number, const char* name, int nargs,
	r5_syscall_fn fn);
void r5_register_table(void);	/* weak; provided by r5sys_table.c */

/*!	Binds every relocation of any R5 image that resolves name (a libnet
	function, say) to a stub r5run generates below 4 GB:
	`mov $number,%eax; int $0x25`, then if the call left %edx != 0, R5's
	errno (*_errnop()) = %edx; returns %eax. Call before loading: from
	r5_register_net() (weak; x64/r5net.c), which r5run calls right after
	r5_register_table(). Calls a library bound to its own functions at
	link time have no relocation and aren't redirected. */
void r5_override_symbol(const char* name, uint32_t number);
void r5_register_net(void);
const char* r5_syscall_name(uint32_t number);

static inline void* r5_ptr(uint32_t addr) { return (void*)(uintptr_t)addr; }
static inline uint32_t r5_addr(const void* p) { return (uint32_t)(uintptr_t)p; }

/*!	0 if [addr, addr + len) is mapped below 4 GB (and writable if write),
	else -1. */
int r5_check_range(uint32_t addr, size_t len, int write);

/*!	Low 4 GB placement. Renku puts nothing of a 64-bit team below 4 GB
	unless asked with B_EXACT_ADDRESS (B_BASE_ADDRESS and B_ANY_ADDRESS go
	high), so R5 areas are created with B_EXACT_ADDRESS at an address found
	here: the lowest free, align-aligned range of size bytes at or above
	base (base 0 = anywhere, never below 0x10000). Hold r5_mem_lock() from
	the find to the create_area. Returns 0 or -1. */
int r5_find_range(uint32_t base, uint32_t size, uint32_t align,
	uint32_t* address);
void r5_mem_lock(void);
void r5_mem_unlock(void);

/*!	R5's root in Renku's file system: $R5_ROOT, or /boot/r5. */
const char* r5run_root(void);

/* Threads ------------------------------------------------------------ */

/*!	Starts an R5 thread: a Renku thread, created suspended (resume it with
	resume_thread), with its own stack area below 4 GB (256 KB, one area,
	so R5's _init_tls finds it with area_for), TLS block and %fs, entering
	32-bit code at entry with arg as its one argument and a return address
	to a stub that calls exit_thread with %eax. Returns the thread id or an
	error. */
int32_t r5_spawn_thread(uint32_t entry, uint32_t arg, const char* name,
	int32_t priority);
/*!	Ends the calling R5 thread: frees its TLS slot and alternate signal
	stack, then exit_thread(status). Its stack area goes with the thread. */
void r5_exit_thread(int32_t status) __attribute__((noreturn));
/*!	The R5 thread id of the calling thread (= the Renku thread id). */
int32_t r5_thread_id(void);
/*!	The number R5's exit_thread call has (set by the table; the exit stub
	of new threads uses it). Default 0xd. */
extern uint32_t r5_exit_thread_number;
/*!	The 32-bit stack of an R5 thread (for thread_info), 0 or -1. */
int r5_thread_stack(int32_t thread, uint32_t* base, uint32_t* end);
/*!	Called in the child of R5's fork, before it returns to 32-bit code:
	resets core's per-thread bookkeeping (the child has one thread). */
void r5_fork_child(void);

/*!	Ends the team because R5 code crashed or called debugger(): writes a
	report (registers, stack, images) to stderr and
	/tmp/r5/crash-<program>-<team>.log and exits with 128 + signal. */
void r5_crash(const char* why, void* context) __attribute__((noreturn));

/* Signals (kobj keeps R5's sigaction table and mask) ---------------- */

/*!	kobj: the R5 handler address for sig (0 = SIG_DFL, 1 = SIG_IGN), with
	R5's sa_flags and userdata. */
uint32_t r5_signal_handler(int sig, uint32_t* flags, uint32_t* userData);
/*!	core: the host handler kobj installs (SA_SIGINFO | SA_ONSTACK) for a
	signal R5 code handles; it delivers the signal into 32-bit code. The
	trap signals (SIGILL, SIGSEGV, SIGBUS, SIGFPE, SIGTRAP) are core's.
	Declared with void* so this header needs no <signal.h>:
	void r5_host_signal(int sig, siginfo_t* info, void* context). */
void r5_host_signal(int sig, void* info, void* context);

/* Images ---------------------------------------------------------------
	R5's image_info, 1076 bytes, as R5's _get_next_image_info fills it.
	libroot's _call_init_routines_ runs init_routine (DT_INIT) of each image
	of the app's sequence, by init_order, itself. */
typedef struct r5_image_info {
	int32_t		id;
	int32_t		type;		/* 1 app, 2 library, 3 add-on, 4 system */
	int32_t		sequence;
	int32_t		init_order;
	uint32_t	init_routine;
	uint32_t	term_routine;
	int32_t		device;
	int64_t		node;
	char		name[1024];
	uint32_t	text;
	uint32_t	data;
	int32_t		text_size;
	int32_t		data_size;
} __attribute__((packed)) r5_image_info;

/*!	Loads an add-on (and the libraries it needs) by Renku path, with
	relocations; libroot calls its init routines. Returns its image id or
	an R5 error. */
int32_t r5_load_add_on(const char* renkuPath);
int r5_unload_add_on(int32_t image);
/*!	type: 1 text, 2 data, 5 any (R5's B_SYMBOL_TYPE_*). */
int r5_image_symbol(int32_t image, const char* name, int32_t type,
	uint32_t* address);
int r5_nth_image_symbol(int32_t image, int32_t n, char* name,
	int32_t* nameLength, int32_t* type, uint32_t* address);
/*!	image >= 0: that image (cookie unused). image -1: the next image after
	*cookie (start with 0). Returns 0 (B_OK) or B_BAD_VALUE / B_ENTRY_NOT_FOUND
	style errors. */
int r5_get_image_info(int32_t image, int32_t* cookie, r5_image_info* out);

#ifdef __cplusplus
}
#endif

#endif	/* R5RUN_H */
