/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5run's CPU side: R5 threads in 32-bit compatibility mode, their TLS
 * (an LDT data segment per thread, loaded in %fs), and the traps.
 *
 * R5 libroot calls the kernel with `int $0x25`. On x86_64 Renku that is a
 * general protection fault (the IDT gate isn't open to user mode), which
 * the kernel reports as SIGILL with trap 13. The handler runs on the
 * thread's alternate stack, with Renku's TLS, decodes `cd 25` at EIP,
 * dispatches the call by %eax, writes %eax/%edx and steps EIP past the
 * instruction; sigreturn goes back to 32-bit code. A call may block inside
 * the handler: host signals still come (they aren't masked), and blocking
 * calls return B_INTERRUPTED as R5's did.
 *
 * The Renku kernel interfaces (THREAD_SET_LDT_ENTRY, the segment selectors
 * and trap details the kernel keeps in the tail of a signal context's
 * FXSAVE image) come from RenkuOS PRs #2251/#2259 and were first used by
 * Neo98's Renku direct-CPU backend (~/Projects/neo98-cpu/tools/), whose
 * approach this follows.
 */
#include "r5run.h"
#include "r5run_private.h"

#include <OS.h>
#include <image.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

extern status_t _kern_generic_syscall(const char* subsystem, uint32 function,
	void* buffer, size_t size);

/* Renku's GDT */
#define CODE32	0x1b
#define CODE64	0x2b
#define DATA	0x23

/* "thread" generic syscall functions (arch_thread_defs.h, PR #2251) */
#define THREAD_SET_LDT_ENTRY 2

/* The tail of the FXSAVE image in a signal context (bytes 464-511), which
   FXSAVE/XSAVE never touch: Renku keeps the fault and the interrupted
   segment registers there, and sigreturn loads them. */
typedef struct trap_tail {
	uint64_t	fault_address;
	uint64_t	error_code;
	uint16_t	cs, ss;
	uint8_t		trap_number, reserved;
	uint16_t	fs;
	uint64_t	dr6;
	uint16_t	ds, es, gs;
} trap_tail;
#define TAIL_OFFSET 464

static trap_tail*
tail_of(ucontext_t* context)
{
	return (trap_tail*)((char*)&context->uc_mcontext.fpu + TAIL_OFFSET);
}


/* the call table ------------------------------------------------------ */

#define R5_CALLS 0x10000
typedef struct call_entry {
	const char*		name;
	r5_syscall_fn	fn;
	int				nargs;
	int				warned;
} call_entry;
static call_entry* sCalls;

uint32_t r5_exit_thread_number = 0xd;
int r5_trace_calls;
uint64_t r5_trap_count;


void
r5_register_syscall(uint32_t number, const char* name, int nargs,
	r5_syscall_fn fn)
{
	if (number >= R5_CALLS)
		return;
	if (sCalls == NULL)
		sCalls = calloc(R5_CALLS, sizeof(call_entry));
	if (name != NULL)
		sCalls[number].name = name;
	sCalls[number].nargs = nargs;
	if (fn != NULL)
		sCalls[number].fn = fn;
}


const char*
r5_syscall_name(uint32_t number)
{
	if (number < R5_CALLS && sCalls != NULL && sCalls[number].name != NULL)
		return sCalls[number].name;
	return "?";
}


/*!	Pushes value onto the interrupted code's x87 stack, as a function
	returning a double leaves it. In the FXSAVE image of the context the
	ST(i) are in stack order, 16 bytes each from byte 32; TOP is in the
	status word; the abridged tag has a bit per physical register. */
static void
push_st0(ucontext_t* context, double value)
{
	uint8_t* fx = (uint8_t*)&context->uc_mcontext.fpu;
	uint16_t* status = (uint16_t*)(fx + 2);
	uint8_t* tag = fx + 4;
	uint8_t* st = fx + 32;
	memmove(st + 16, st, 7 * 16);
	memset(st, 0, 16);
	__asm__ volatile("fldl %1; fstpt %0" : "=m"(*(long double*)st)
		: "m"(value));
	unsigned top = ((*status >> 11) - 1) & 7;
	*status = (uint16_t)((*status & ~(7 << 11)) | (top << 11));
	*tag |= 1 << top;
	/* XSTATE_BV bit 0: x87 state in use, so sigreturn loads it */
	*(uint64_t*)(fx + 512) |= 1;
}


/* R5-caught signals that came while r5run served an R5 call */
static __thread int sInCall;
static __thread uint32_t sPendingSignals;

/* kobj_stats.c: R5RUN_STATS counters */
extern uint32_t* r5_call_counts;
extern uint32_t r5_fast_find_thread_count;
uint64_t r5_stats_now(void);
void r5_stats_count(uint32_t number, uint64_t cycles);


static void
dispatch(ucontext_t* context)
{
	struct vregs* r = &context->uc_mcontext;
	r5_call call;
	call.number = (uint32_t)r->rax;
	call.args = (uint32_t*)r5_ptr((uint32_t)r->rsp + 4);
	call.eax = (uint32_t)B_ERROR;
	call.edx = 0;
	call.eip = (uint32_t)r->rip;
	call.context = context;
	call.set_st0 = 0;
	call.st0 = 0;
	r5_trap_count++;

	call_entry* entry = call.number < R5_CALLS && sCalls != NULL
		? &sCalls[call.number] : NULL;
	static int heapDiff = -1;
	static uint8_t* snapshot;
	uint32_t heapStart = 0, heapSize = 0;
	if (heapDiff < 0)
		heapDiff = getenv("R5RUN_HEAPDIFF") != NULL;
	if (heapDiff) {
		/* debug: which calls change R5's heap ("heap" area), and where */
		area_info info;
		ssize_t cookie = 0;
		while (get_next_area_info(0, &cookie, &info) == B_OK) {
			if (strcmp(info.name, "heap") == 0
				&& (uintptr_t)info.address < 0x100000000ull) {
				heapStart = (uint32_t)(uintptr_t)info.address;
				heapSize = info.size;
				break;
			}
		}
		if (heapSize != 0) {
			snapshot = realloc(snapshot, heapSize);
			memcpy(snapshot, r5_ptr(heapStart), heapSize);
		}
	}
	if (entry != NULL && entry->fn != NULL) {
		if (r5_trace_calls) {
			char line[256];
			int length = snprintf(line, sizeof(line), "[%d] %s(",
				(int)find_thread(NULL), r5_syscall_name(call.number));
			for (int i = 0; i < entry->nargs && i < 8 && length < 200; i++)
				length += snprintf(line + length, sizeof(line) - length, "%s%#x",
					i ? ", " : "", call.args[i]);
			if (r5_trace_calls > 1) {
				/* the caller: the return address under the args */
				char where[160];
				r5_describe_address(call.args[-1], where, sizeof(where));
				fprintf(stderr, "%s) from %#x%s", line, call.args[-1], where);
			} else
				fprintf(stderr, "%s)\n", line);
		}
		if (r5_call_counts != NULL) {
			uint64_t start = r5_stats_now();
			entry->fn(&call);
			r5_stats_count(call.number, r5_stats_now() - start);
		} else
			entry->fn(&call);
		if (r5_trace_calls)
			fprintf(stderr, "[%d]   = %#x\n", (int)find_thread(NULL), call.eax);
	} else if (entry == NULL || !entry->warned) {
		if (entry != NULL)
			entry->warned = 1;
		fprintf(stderr, "r5run: unimplemented R5 call %#x (%s) at %#x\n",
			call.number, r5_syscall_name(call.number), call.eip);
	}
	if (heapDiff && heapSize != 0) {
		area_info info;
		area_id area = area_for(r5_ptr(heapStart));
		uint32_t size = heapSize;
		if (area >= 0 && get_area_info(area, &info) == B_OK
			&& info.size < size)
			size = info.size;
		const uint8_t* now = (const uint8_t*)r5_ptr(heapStart);
		for (uint32_t i = 0; i < size; i++) {
			if (now[i] == snapshot[i])
				continue;
			uint32_t j = i;
			while (j < size && (now[j] != snapshot[j] || (j + 16 < size
					&& memcmp(now + j, snapshot + j, 16) != 0)))
				j++;
			fprintf(stderr, "[%d] heapdiff %s wrote %#x-%#x (%u bytes)\n",
				(int)find_thread(NULL), r5_syscall_name(call.number),
				heapStart + i, heapStart + j, j - i);
			i = j;
		}
	}
	if (call.set_st0)
		push_st0(context, call.st0);
	r->rax = call.eax;
	r->rdx = call.edx;
	r->rip = (uint32_t)(r->rip + 2);
}


/* threads ------------------------------------------------------------ */

/* Per-thread TLS blocks, each with its LDT data segment: slot i has its
   block at sTlsBase + i * TLS_BYTES and LDT entry i + 1. */
#define TLS_SLOTS	4096
#define TLS_BYTES	1024
#define ALT_STACK	(256 * 1024)
#define THREAD_STACK (256 * 1024)
#define MAIN_STACK	(16 * 1024 * 1024)

static uint32_t sTlsBase;
static uint32_t sExitStub;
static uint32_t sSelftest;
static uint32_t sKernel32;
static int32 sSlotLock;
static uint8_t sSlotUsed[TLS_SLOTS];

typedef struct r5_thread {
	thread_id	id;
	int			slot;
	area_id		stack;
	uint32_t	stack_base, stack_end;
	void*		alt_stack;
} r5_thread;

static r5_thread sThreads[TLS_SLOTS];
static __thread r5_thread* sCurrent;
static void* sFreeAltStacks[64];
static thread_id sFreeAltOwners[64];	/* reusable once this thread is gone */
static int sFreeAltCount;


static void
spin_lock(int32* lock)
{
	while (atomic_test_and_set(lock, 1, 0) != 0)
		snooze(10);
}


static void
spin_unlock(int32* lock)
{
	atomic_set(lock, 0);
}


static uint16_t
tls_selector(int slot)
{
	return (uint16_t)(((slot + 1) << 3) | 4 | 3);
}


static status_t
set_tls_segment(int slot)
{
	uint64_t base = sTlsBase + (uint64_t)slot * TLS_BYTES;
	uint64_t limit = 0xfffff;	/* 4 GB in pages, so any %fs:x works */
	uint64_t value = (limit & 0xffff) | ((base & 0xffffff) << 16)
		| (3ull << 40)		/* data, writable, accessed */
		| (1ull << 44)		/* code/data */
		| (3ull << 45)		/* DPL 3 */
		| (1ull << 47)		/* present */
		| ((limit >> 16) << 48)
		| (1ull << 54)		/* 32-bit */
		| (1ull << 55)		/* 4 KB granularity */
		| ((base >> 24) << 56);
	struct { uint32 index; uint32 descriptor[2]; } entry
		= { (uint32)slot + 1, { (uint32)value, (uint32)(value >> 32) } };
	return _kern_generic_syscall("thread", THREAD_SET_LDT_ENTRY, &entry,
		sizeof(entry));
}


static int
alloc_slot(void)
{
	spin_lock(&sSlotLock);
	int slot = -1;
	for (int i = 0; i < TLS_SLOTS; i++) {
		if (!sSlotUsed[i]) {
			sSlotUsed[i] = 1;
			slot = i;
			break;
		}
	}
	spin_unlock(&sSlotLock);
	if (slot >= 0) {
		memset(r5_ptr(sTlsBase + slot * TLS_BYTES), 0, TLS_BYTES);
		memset(&sThreads[slot], 0, sizeof(r5_thread));
		sThreads[slot].slot = slot;
		sThreads[slot].stack = -1;
		status_t status = set_tls_segment(slot);
		if (status != B_OK) {
			fprintf(stderr, "r5run: THREAD_SET_LDT_ENTRY: %s\n",
				strerror(status));
			sSlotUsed[slot] = 0;
			return -1;
		}
	}
	return slot;
}


static void*
alloc_alt_stack(void)
{
	/* An exiting thread gives its stack back while still running on it:
	   take only stacks whose thread has ended. */
	void* stack = NULL;
	spin_lock(&sSlotLock);
	for (int i = sFreeAltCount - 1; i >= 0; i--) {
		thread_info info;
		if (get_thread_info(sFreeAltOwners[i], &info) == B_OK)
			continue;
		stack = sFreeAltStacks[i];
		sFreeAltStacks[i] = sFreeAltStacks[--sFreeAltCount];
		sFreeAltOwners[i] = sFreeAltOwners[sFreeAltCount];
		break;
	}
	spin_unlock(&sSlotLock);
	return stack != NULL ? stack : malloc(ALT_STACK);
}


/*!	Low memory for one R5 thing: a Renku area at an exact address below
	4 GB, found from base up. */
area_id
r5_create_low_area(const char* name, uint32_t base, uint32_t size,
	uint32_t protection, uint32_t* address)
{
	size = (size + B_PAGE_SIZE - 1) & ~(uint32_t)(B_PAGE_SIZE - 1);
	r5_mem_lock();
	area_id area = B_NO_MEMORY;
	uint32_t found;
	if (r5_find_range(base, size, B_PAGE_SIZE, &found) == 0) {
		void* where = r5_ptr(found);
		area = create_area(name, &where, B_EXACT_ADDRESS, size, B_NO_LOCK,
			protection);
		if (area >= 0)
			*address = found;
	}
	r5_mem_unlock();
	return area;
}


/*!	Sets up the calling host thread to run 32-bit code in its slot:
	alternate signal stack, TLS slots 0 (R5: stack base + 4 KB, as
	_init_tls has it) and 1 (thread id). */
static void
become_r5_thread(r5_thread* thread)
{
	thread->id = find_thread(NULL);
	thread->alt_stack = alloc_alt_stack();
	stack_t alt = { thread->alt_stack, ALT_STACK, 0 };
	sigaltstack(&alt, NULL);
	uint32_t* tls = (uint32_t*)r5_ptr(sTlsBase + thread->slot * TLS_BYTES);
	tls[0] = thread->stack_base + 0x1000;
	tls[1] = (uint32_t)thread->id;
	sCurrent = thread;
}


int32_t
r5_thread_id(void)
{
	return find_thread(NULL);
}


int
r5_thread_stack(int32_t id, uint32_t* base, uint32_t* end)
{
	for (int i = 0; i < TLS_SLOTS; i++) {
		if (sSlotUsed[i] && sThreads[i].id == id) {
			*base = sThreads[i].stack_base;
			*end = sThreads[i].stack_end;
			return 0;
		}
	}
	return -1;
}


typedef struct thread_start {
	r5_thread*	thread;
	uint32_t	entry;
	uint32_t	esp;
} thread_start;


static status_t
host_thread_entry(void* data)
{
	thread_start start = *(thread_start*)data;
	free(data);
	/* We were spawned from inside a trap handler, which blocks SIGILL: a
	   new thread inherits that mask, and a blocked SIGILL would make the
	   first int $0x25 fault forever. R5 threads start with no signals
	   blocked. */
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	become_r5_thread(start.thread);
	if (r5_trace_calls)
		fprintf(stderr, "[%d] enters 32-bit code at %#x, esp %#x, fs %#x\n",
			(int)find_thread(NULL), start.entry, start.esp,
			tls_selector(start.thread->slot));
	r5_enter32(start.entry, start.esp, tls_selector(start.thread->slot));
	return 0;
}


int32_t
r5_spawn_thread(uint32_t entry, uint32_t arg, const char* name,
	int32_t priority)
{
	int slot = alloc_slot();
	if (slot < 0)
		return B_NO_MORE_THREADS;
	r5_thread* thread = &sThreads[slot];
	uint32_t stack;
	char areaName[B_OS_NAME_LENGTH];
	snprintf(areaName, sizeof(areaName), "%.20s_stack", name ? name : "r5");
	thread->stack = r5_create_low_area(areaName, 0xe0000000, THREAD_STACK,
		B_READ_AREA | B_WRITE_AREA, &stack);
	if (thread->stack < 0) {
		status_t error = thread->stack;
		sSlotUsed[slot] = 0;
		return error;
	}
	thread->stack_base = stack;
	thread->stack_end = stack + THREAD_STACK;
	uint32_t* sp = (uint32_t*)r5_ptr(thread->stack_end - 16);
	sp[0] = sExitStub;
	sp[1] = arg;

	thread_start* start = malloc(sizeof(thread_start));
	start->thread = thread;
	start->entry = entry;
	start->esp = thread->stack_end - 16;
	thread_id id = spawn_thread(host_thread_entry, name ? name : "r5 thread",
		priority, start);
	if (id < 0) {
		free(start);
		delete_area(thread->stack);
		sSlotUsed[slot] = 0;
		return id;
	}
	thread->id = id;
	return id;
}


void
r5_exit_thread(int32_t status)
{
	r5_thread* thread = sCurrent;
	if (thread != NULL) {
		/* We run on the alternate stack (inside the trap handler): keep it
		   for the next thread rather than freeing it under our feet. The
		   32-bit stack isn't in use any more. */
		stack_t off = { NULL, 0, SS_DISABLE };
		sigaltstack(&off, NULL);
		spin_lock(&sSlotLock);
		if (sFreeAltCount < 64) {
			sFreeAltOwners[sFreeAltCount] = find_thread(NULL);
			sFreeAltStacks[sFreeAltCount++] = thread->alt_stack;
		}
		spin_unlock(&sSlotLock);
		if (thread->stack >= 0)
			delete_area(thread->stack);
		thread->id = -1;
		sSlotUsed[thread->slot] = 0;
		sCurrent = NULL;
	}
	exit_thread(status);
	for (;;)
		;
}


void
r5_fork_child(void)
{
	/* The child has only the calling thread. */
	for (int i = 0; i < TLS_SLOTS; i++) {
		if (sSlotUsed[i] && &sThreads[i] != sCurrent)
			sSlotUsed[i] = 0;
	}
	sFreeAltCount = 0;
	if (sCurrent != NULL) {
		sCurrent->id = find_thread(NULL);
		/* A forked team starts with an empty LDT: the child's %fs
		   selector needs its entry again before sigreturn loads it. */
		set_tls_segment(sCurrent->slot);
		uint32_t* tls = (uint32_t*)r5_ptr(sTlsBase
			+ sCurrent->slot * TLS_BYTES);
		tls[1] = (uint32_t)sCurrent->id;
	}
}


/* faults ---------------------------------------------------------------- */

static const char* sProgram = "r5";


/*!	"image+offset" for a host (64-bit) code address. */
static int
describe_host_address(uint64_t address, char* text, int size)
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		uint64_t text0 = (uint64_t)(uintptr_t)info.text;
		if (address >= text0 && address < text0 + info.text_size) {
			const char* name = strrchr(info.name, '/');
			return snprintf(text, size, "  in %s+%#lx\n",
				name != NULL ? name + 1 : info.name,
				(unsigned long)(address - text0));
		}
	}
	return snprintf(text, size, "  (not in an image)\n");
}


/*!	A fault in r5run's own code: rip, then the code addresses found on the
	64-bit stack from the top (return addresses and leftovers; the first
	few are the call chain, e.g. the caller of a null function pointer). */
static int
describe_host_stack(struct vregs* r, char* text, int size)
{
	int length = 0;
	uint64_t* sp = (uint64_t*)r->rsp;
	area_info area;
	area_id id = area_for(sp);
	uint64_t end;
	int shown = 0;

	length += snprintf(text + length, size - length, "  rip %#lx",
		(unsigned long)r->rip);
	length += describe_host_address(r->rip, text + length, size - length);
	if (id < 0 || get_area_info(id, &area) != B_OK)
		return length;
	end = (uint64_t)(uintptr_t)area.address + area.size;
	for (int i = 0; (uint64_t)(uintptr_t)(sp + i + 1) <= end && i < 512
			&& shown < 16 && length < size - 200; i++) {
		image_info info;
		int32 cookie = 0;
		uint64_t value = sp[i];
		while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
			uint64_t text0 = (uint64_t)(uintptr_t)info.text;
			if (value >= text0 && value < text0 + info.text_size) {
				length += snprintf(text + length, size - length,
					"  rsp+%#x: %#lx", i * 8, (unsigned long)value);
				length += describe_host_address(value, text + length,
					size - length);
				shown++;
				break;
			}
		}
	}
	return length;
}


static int
describe_context(char* text, int size, const char* what, const char* why,
	ucontext_t* context)
{
	int length = snprintf(text, size, "r5run: %s %s: %s\n", sProgram, what,
		why);
	if (context != NULL) {
		struct vregs* r = &context->uc_mcontext;
		trap_tail* tail = tail_of(context);
		length += snprintf(text + length, size - length,
			"  thread %d, cs %#x trap %d error %#lx address %#lx\n"
			"  eip %08lx eflags %08lx\n"
			"  eax %08lx ebx %08lx ecx %08lx edx %08lx\n"
			"  esi %08lx edi %08lx ebp %08lx esp %08lx\n",
			(int)find_thread(NULL), tail->cs, tail->trap_number,
			(unsigned long)tail->error_code,
			(unsigned long)tail->fault_address,
			r->rip, r->rflags, r->rax, r->rbx, r->rcx, r->rdx, r->rsi, r->rdi,
			r->rbp, r->rsp);
		if (tail->cs == CODE32) {
			length += r5_describe_address((uint32_t)r->rip, text + length,
				size - length);
			/* return addresses along the frame chain */
			uint32_t frame = (uint32_t)r->rbp;
			for (int i = 0; i < 16 && frame != 0
					&& r5_check_range(frame, 8, 0) == 0; i++) {
				uint32_t* f = (uint32_t*)r5_ptr(frame);
				length += snprintf(text + length, size - length,
					"  frame %08x ret %08x", frame, f[1]);
				length += r5_describe_address(f[1], text + length,
					size - length);
				if (f[0] <= frame || length > (int)size - 200)
					break;
				frame = f[0];
			}
		} else
			length += describe_host_stack(r, text + length, size - length);
	}
	if (length > size)
		length = size;
	return length;
}


/* kobj: ends the R5 world if the crashed team was one of its servers */
__attribute__((weak)) void
r5_team_crashed(void)
{
}


void
r5_crash(const char* why, void* opaque)
{
	ucontext_t* context = (ucontext_t*)opaque;
	char text[4096];
	int length = describe_context(text, sizeof(text), "crashed", why,
		(ucontext_t*)opaque);
	write(2, text, length);
	mkdir("/tmp/r5", 0755);
	char path[256];
	snprintf(path, sizeof(path), "/tmp/r5/crash-%s-%d.log", sProgram,
		(int)getpid());
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		write(fd, text, length);
		close(fd);
	}
	/* R5RUN_DUMP=<register>,<offset>,<bytes>: memory at a register (debug) */
	const char* dump = getenv("R5RUN_DUMP");
	if (dump != NULL && context != NULL) {
		struct vregs* r = &context->uc_mcontext;
		char name[8] = "";
		long offset = 0, bytes = 64;
		sscanf(dump, "%3[a-z],%li,%li", name, &offset, &bytes);
		unsigned long base = !strcmp(name, "edi") ? r->rdi
			: !strcmp(name, "esi") ? r->rsi : !strcmp(name, "ebx") ? r->rbx
			: !strcmp(name, "ebp") ? r->rbp : !strcmp(name, "esp") ? r->rsp
			: r->rax;
		uint32_t at = (uint32_t)(base + offset);
		for (long i = 0; i < bytes && r5_check_range(at + i, 16, 0) == 0;
				i += 16) {
			uint32_t* w = (uint32_t*)r5_ptr(at + i);
			fprintf(stderr, "  %08x: %08x %08x %08x %08x\n", at + (uint32_t)i,
				w[0], w[1], w[2], w[3]);
		}
	}
	r5_team_crashed();
	_exit(128 + SIGSEGV);
}


uint32_t r5_stub_signal_handler(int sig, uint32_t* flags,
	uint32_t* userData);


/* kobj's replaces this; until then the minimal one of r5stubs.c */
__attribute__((weak)) uint32_t
r5_signal_handler(int sig, uint32_t* flags, uint32_t* userData)
{
	return r5_stub_signal_handler(sig, flags, userData);
}


/* R5's struct vregs (x86) as its handlers get it; the layout BeOS's
   signal.h had, which Haiku's x86 signal.h keeps. */
typedef struct r5_vregs {
	uint32_t	eip, eflags, eax, ecx, edx, esp, ebp, reserved;
	uint8_t		xregs[512];
	uint32_t	edi, esi, ebx;
} r5_vregs;


/*!	Delivers signal sig to the interrupted 32-bit code of context, if R5
	has a handler for it: handler(sig, userData, &vregs) on the 32-bit
	stack, returning to a stub that restores the registers. Returns 1 if
	delivered, 0 for SIG_DFL, -1 for SIG_IGN. */
static int
deliver_r5_signal(int sig, ucontext_t* context)
{
	uint32_t flags, userData;
	uint32_t handler = r5_signal_handler(sig, &flags, &userData);
	if (handler == 0)
		return 0;
	if (handler == 1)
		return -1;
	struct vregs* r = &context->uc_mcontext;
	uint32_t esp = ((uint32_t)r->rsp - sizeof(r5_vregs) - 64) & ~15u;
	r5_vregs* saved = (r5_vregs*)r5_ptr(esp + 16);
	saved->eip = (uint32_t)r->rip;
	saved->eflags = (uint32_t)r->rflags;
	saved->eax = (uint32_t)r->rax;
	saved->ecx = (uint32_t)r->rcx;
	saved->edx = (uint32_t)r->rdx;
	saved->esp = (uint32_t)r->rsp;
	saved->ebp = (uint32_t)r->rbp;
	saved->edi = (uint32_t)r->rdi;
	saved->esi = (uint32_t)r->rsi;
	saved->ebx = (uint32_t)r->rbx;
	memcpy(saved->xregs, &r->fpu, 464);
	uint32_t* frame = (uint32_t*)r5_ptr(esp);
	frame[0] = sExitStub + R5_SIGRETURN_STUB;	/* return address */
	frame[1] = (uint32_t)sig;
	frame[2] = userData;
	frame[3] = esp + 16;
	r->rsp = esp;
	r->rip = handler;
	return 1;
}


/*!	R5's handler returned to the sigreturn stub: back to the registers it
	interrupted (the handler may have changed them in its vregs). */
static void
r5_sigreturn(ucontext_t* context)
{
	struct vregs* r = &context->uc_mcontext;
	/* esp is past the return address: at sig, userData, &vregs */
	uint32_t* frame = (uint32_t*)r5_ptr((uint32_t)r->rsp);
	r5_vregs* saved = (r5_vregs*)r5_ptr(frame[2]);
	r->rip = saved->eip;
	r->rflags = (r->rflags & ~0xcd5ul) | (saved->eflags & 0xcd5);
	r->rax = saved->eax;
	r->rcx = saved->ecx;
	r->rdx = saved->edx;
	r->rsp = saved->esp;
	r->rbp = saved->ebp;
	r->rdi = saved->edi;
	r->rsi = saved->esi;
	r->rbx = saved->ebx;
	memcpy(&r->fpu, saved->xregs, 160);	/* x87 and MXCSR */
}


void
r5_host_signal(int sig, void* info, void* opaque)
{
	(void)info;
	ucontext_t* context = (ucontext_t*)opaque;
	/* First, before any other syscall: a fault of the interrupted R5 code
	   (the SIGILL of an int $0x25) may be queued behind this signal, and
	   would otherwise be delivered here, in 64-bit code, at the next
	   syscall's return. The sigreturn unblocks them. */
	sigset_t faults;
	sigemptyset(&faults);
	sigaddset(&faults, SIGILL);
	sigaddset(&faults, SIGSEGV);
	sigaddset(&faults, SIGBUS);
	sigaddset(&faults, SIGFPE);
	sigaddset(&faults, SIGTRAP);
	sigprocmask(SIG_BLOCK, &faults, NULL);
	if (tail_of(context)->cs != CODE32) {
		/* In r5run's own code. During an R5 call the trap handler delivers
		   it into R5's context when the call is done (a blocking call is
		   interrupted by this handler having run). Sending it again to be
		   delivered after the trap handler's sigreturn broke R5's
		   registers on this kernel (telnet's SIGINT to its select thread).
		   Elsewhere (thread start): block it for the rest of that code and
		   send it again. Only R5-caught signals get here; the others keep
		   their default action at any time. */
		if (sInCall && sig > 0 && sig < 32) {
			sPendingSignals |= 1u << sig;
			return;
		}
		sigaddset(&context->uc_sigmask, sig);
		send_signal(find_thread(NULL), sig);
		return;
	}
	/* At an int $0x25/$0x26 whose SIGILL may already be queued behind this
	   signal: moving eip to R5's handler would turn that SIGILL into a
	   "crash" at the handler's first instruction. Wait for the trap, which
	   comes next either way, and deliver after its call. */
	uint32_t eip = (uint32_t)context->uc_mcontext.rip;
	const uint8_t* op = (const uint8_t*)r5_ptr(eip);
	if (sig > 0 && sig < 32 && r5_check_range(eip, 2, 0) == 0
		&& op[0] == 0xcd && (op[1] == 0x25 || op[1] == 0x26)) {
		sPendingSignals |= 1u << sig;
		return;
	}
	deliver_r5_signal(sig, context);
}


/*!	Delivers the signals that waited for an R5 call into R5's context.
	Signals stay blocked until the trap handler's sigreturn restores the
	mask, so none can slip in between. */
static void
deliver_pending(ucontext_t* context)
{
	sigset_t all;
	sigfillset(&all);
	sigprocmask(SIG_BLOCK, &all, NULL);
	sInCall = 0;
	while (sPendingSignals != 0) {
		int pending = __builtin_ctz(sPendingSignals);
		sPendingSignals &= ~(1u << pending);
		deliver_r5_signal(pending, context);
	}
}


static void
trap_handler(int sig, siginfo_t* info, void* opaque)
{
	ucontext_t* context = (ucontext_t*)opaque;
	trap_tail* tail = tail_of(context);
	struct vregs* r = &context->uc_mcontext;
	if (tail->cs != CODE32) {
		char why[128];
		snprintf(why, sizeof(why), "signal %d in r5run's 64-bit code at %#lx",
			sig, r->rip);
		r5_crash(why, context);
	}
	uint32_t eip = (uint32_t)r->rip;
	const uint8_t* op = (const uint8_t*)r5_ptr(eip);
	/* trap 13: the #GP of int $0x25. 99: the same SIGILL, delivered late
	   (behind another signal) at a syscall's return. */
	if (sig == SIGILL && (tail->trap_number == 13 || tail->trap_number == 99)
		&& r5_check_range(eip, 2, 0) == 0 && op[0] == 0xcd) {
		if (op[1] == 0x25) {
			if ((uint32_t)r->rax == 0xfff1) {
				/* R5RUN_LOGFREE's stub: free(ptr) from the caller */
				uint32_t* sp = (uint32_t*)r5_ptr((uint32_t)r->rsp);
				fprintf(stderr, "[%d] free(%#x) from %#x\n",
					(int)find_thread(NULL), sp[1], sp[0]);
				r->rip = eip + 2;
				deliver_pending(context);
				return;
			}
			if ((uint32_t)r->rax == R5RUN_SIGRETURN) {
				r5_sigreturn(context);
				deliver_pending(context);
			} else {
				sInCall = 1;
				dispatch(context);
				/* signals that came during the call, into R5's context;
				   the sigreturn restores the mask */
				deliver_pending(context);
			}
			return;
		}
		if (op[1] == 0x26) {
			/* find_thread(NULL)'s fast path (eax 1) */
			if (r5_call_counts != NULL)
				r5_fast_find_thread_count++;
			r->rax = (uint32_t)find_thread(NULL);
			r->rip = eip + 2;
			deliver_pending(context);
			return;
		}
	}
	/* A real fault in R5 code: an R5 handler, or the end of the team. */
	if (deliver_r5_signal(sig, context) > 0)
		return;
	char why[128];
	snprintf(why, sizeof(why), "signal %d (code %d) at %#x", sig,
		info->si_code, eip);
	r5_crash(why, context);
}


uint32_t
r5_kernel_symbol(const char* name)
{
	if (strcmp(name, "memcpy_internal") == 0)
		return sKernel32 + (r5_memcpy32 - r5_kernel32);
	if (strcmp(name, "memset_internal") == 0)
		return sKernel32 + (r5_memset32 - r5_kernel32);
	return 0;
}


/*!	SIGQUIT (R5RUN_TRACE set): where is this thread? For hangs. */
static void
dump_handler(int sig, siginfo_t* info, void* opaque)
{
	char text[4096];
	int length = describe_context(text, sizeof(text), "thread",
		"SIGQUIT dump", (ucontext_t*)opaque);
	write(2, text, length);
}


/* setup ----------------------------------------------------------------- */

int
r5_cpu_init(const char* program)
{
	sProgram = program;
	if (getenv("R5RUN_TRACE") != NULL)
		r5_trace_calls = atoi(getenv("R5RUN_TRACE")) > 1 ? 2 : 1;

	/* The 32-bit stubs, and the TLS blocks */
	uint32_t low;
	if (r5_create_low_area("r5run stubs", 0x10000, B_PAGE_SIZE,
			B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA, &low) < 0)
		return -1;
	uint8_t* code = (uint8_t*)r5_ptr(low);
	/* exit stub: push %eax; push %eax; mov $exit,%eax; int $0x25; ud2 */
	uint8_t exitStub[] = { 0x50, 0x50, 0xb8, 0, 0, 0, 0, 0xcd, 0x25, 0x0f,
		0x0b };
	memcpy(exitStub + 3, &r5_exit_thread_number, 4);
	memcpy(code, exitStub, sizeof(exitStub));
	/* sigreturn stub: mov $R5RUN_SIGRETURN,%eax; int $0x25; ud2 */
	uint8_t sigStub[] = { 0xb8, 0, 0, 0, 0, 0xcd, 0x25, 0x0f, 0x0b };
	uint32_t number = R5RUN_SIGRETURN;
	memcpy(sigStub + 1, &number, 4);
	memcpy(code + R5_SIGRETURN_STUB, sigStub, sizeof(sigStub));
	sExitStub = low;
	sSelftest = low + 0x100;
	memcpy(code + 0x100, r5_selftest32, r5_selftest32_end - r5_selftest32);
	sKernel32 = low + 0x400;
	memcpy(code + 0x400, r5_kernel32, r5_kernel32_end - r5_kernel32);

	if (r5_create_low_area("r5run tls", 0x100000, TLS_SLOTS * TLS_BYTES,
			B_READ_AREA | B_WRITE_AREA, &sTlsBase) < 0)
		return -1;

	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = trap_handler;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&action.sa_mask);
	int traps[] = { SIGILL, SIGSEGV, SIGBUS, SIGFPE, SIGTRAP };
	for (unsigned i = 0; i < sizeof(traps) / sizeof(traps[0]); i++)
		sigaction(traps[i], &action, NULL);
	if (r5_trace_calls) {
		action.sa_sigaction = dump_handler;
		sigaction(SIGQUIT, &action, NULL);
	}
	return 0;
}


/*!	Runs the team's main thread; never returns. The stack holds _start's
	arguments (argc, argv, envp) above a return address to the exit stub. */
void
r5_run_main(uint32_t entry, uint32_t argc, uint32_t argv, uint32_t envp)
{
	int slot = alloc_slot();
	if (slot < 0)
		_exit(1);
	r5_thread* thread = &sThreads[slot];
	uint32_t stack;
	thread->stack = r5_create_low_area("main_stack", 0xe0000000, MAIN_STACK,
		B_READ_AREA | B_WRITE_AREA, &stack);
	if (thread->stack < 0) {
		fprintf(stderr, "r5run: no main stack\n");
		_exit(1);
	}
	thread->stack_base = stack;
	thread->stack_end = stack + MAIN_STACK;
	uint32_t* sp = (uint32_t*)r5_ptr(thread->stack_end - 32);
	sp[0] = sExitStub;
	sp[1] = argc;
	sp[2] = argv;
	sp[3] = envp;
	become_r5_thread(thread);
	r5_enter32(entry, thread->stack_end - 32, tls_selector(slot));
}


/* r5run --selftest: milestone 1 and the cost of one trap -------------- */

static bigtime_t sSelftestStart;
static uint32_t sSelftestCount;


static void
selftest_add(r5_call* call)
{
	call->eax = call->args[0] + call->args[1];
}


static void
selftest_exit(r5_call* call)
{
	bigtime_t elapsed = system_time() - sSelftestStart;
	uint32_t expected = 41 + sSelftestCount - 1;
	printf("selftest: 32-bit code made %u int $0x25 calls, last result %u "
		"(expected %u)\n", sSelftestCount, call->args[0], expected);
	printf("selftest: %lld us in all, %.3f us per trapped call\n",
		(long long)elapsed, (double)elapsed / sSelftestCount);
	fflush(stdout);
	_exit(call->args[0] == expected ? 0 : 1);
}


void
r5_selftest(uint32_t count)
{
	r5_register_syscall(0x7fff, "selftest_add", 2, selftest_add);
	r5_register_syscall(0x7ffe, "selftest_exit", 1, selftest_exit);
	int slot = alloc_slot();
	if (slot < 0)
		_exit(1);
	r5_thread* thread = &sThreads[slot];
	uint32_t stack;
	thread->stack = r5_create_low_area("selftest_stack", 0xe0000000, 65536,
		B_READ_AREA | B_WRITE_AREA, &stack);
	thread->stack_base = stack;
	thread->stack_end = stack + 65536;
	become_r5_thread(thread);
	/* the loop count, which the test compares with %fs:0 */
	((uint32_t*)r5_ptr(sTlsBase + slot * TLS_BYTES))[0] = count;
	sSelftestCount = count;
	sSelftestStart = system_time();
	r5_enter32(sSelftest, thread->stack_end - 16, tls_selector(slot));
}


/* r5run --selftest-fast: what a trap-free call path would cost --------- */

extern const unsigned char r5_fasttest32[], r5_fasttest32_end[],
	r5_fastgate64[], r5_fastgate64_end[];
static uint16_t sFastSelector;


uint64_t r5_fast_dispatch(uint32_t number, uint32_t* args);

uint64_t
r5_fast_dispatch(uint32_t number, uint32_t* args)
{
	/* the host TLS back in the FS base: THREAD_SET_FS_BASE (3) */
	uint64_t zero = 0;
	_kern_generic_syscall("thread", 3, &zero, sizeof(zero));
	r5_call call;
	call.number = number;
	call.args = args;
	call.eax = (uint32_t)B_ERROR;
	call.edx = 0;
	call.eip = 0;
	call.context = NULL;
	if (number < R5_CALLS && sCalls[number].fn != NULL)
		sCalls[number].fn(&call);
	return call.eax | ((uint64_t)sFastSelector << 32);
}


void
r5_selftest_fast(uint32_t count)
{
	r5_register_syscall(0x7fff, "selftest_add", 2, selftest_add);
	r5_register_syscall(0x7ffe, "selftest_exit", 1, selftest_exit);
	uint32_t low;
	if (r5_create_low_area("r5run fast test", 0x10000, 2 * B_PAGE_SIZE,
			B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA, &low) < 0)
		_exit(1);
	uint8_t* code = (uint8_t*)r5_ptr(low);
	memcpy(code, r5_fasttest32, r5_fasttest32_end - r5_fasttest32);
	memcpy(code + 0x100, r5_fastgate64, r5_fastgate64_end - r5_fastgate64);
	uint32_t far[2] = { low + 0x100, CODE64 };
	memcpy(code + 0xf8, far, 6);
	int slot = alloc_slot();
	r5_thread* thread = &sThreads[slot];
	uint32_t stack;
	thread->stack = r5_create_low_area("selftest_stack", 0xe0000000, 65536,
		B_READ_AREA | B_WRITE_AREA, &stack);
	thread->stack_base = stack;
	thread->stack_end = stack + 65536;
	become_r5_thread(thread);
	uint32_t* tls = (uint32_t*)r5_ptr(sTlsBase + slot * TLS_BYTES);
	tls[0] = count;
	void* hostStack = malloc(65536);
	uint64_t top = ((uintptr_t)hostStack + 65536) & ~15ull;
	memcpy(&tls[1008 / 4], &top, 8);
	sFastSelector = tls_selector(slot);
	sSelftestCount = count;
	sSelftestStart = system_time();
	r5_enter32(low, thread->stack_end - 16, tls_selector(slot));
}
