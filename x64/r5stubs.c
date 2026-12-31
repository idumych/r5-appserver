/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Minimal R5 kernel calls, enough to run small R5 programs before the full
 * ones (fs: x64/r5sys_table.c and file calls, kobj: kernel objects) are in.
 * r5run registers these first; the table registered after them replaces
 * any of them it implements. Numbers are those of R5 libroot's stubs.
 */
#include "r5run.h"
#include "r5run_private.h"

#include <OS.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ARG(n) (call->args[n])


static int32_t
status_of(ssize_t result)
{
	return result < 0 ? (int32_t)errno : (int32_t)result;
}


static void
stub_read(r5_call* call)		/* _kread_(fd, buffer, count) */
{
	if (r5_check_range(ARG(1), ARG(2), 1) != 0) {
		call->eax = (uint32_t)B_BAD_ADDRESS;
		return;
	}
	call->eax = status_of(read(ARG(0), r5_ptr(ARG(1)), ARG(2)));
}


static void
stub_write(r5_call* call)		/* _kwrite_(fd, buffer, count) */
{
	if (r5_check_range(ARG(1), ARG(2), 0) != 0) {
		call->eax = (uint32_t)B_BAD_ADDRESS;
		return;
	}
	call->eax = status_of(write(ARG(0), r5_ptr(ARG(1)), ARG(2)));
}


static void
stub_close(r5_call* call)
{
	call->eax = close(ARG(0)) < 0 ? (uint32_t)errno : 0;
}


static void
stub_ioctl(r5_call* call)		/* _kioctl_(fd, op, buffer, size) */
{
	/* isatty() asks TCGETA (0x8000): answer from Renku's isatty */
	if (ARG(1) == 0x8000) {
		call->eax = isatty(ARG(0)) ? 0 : (uint32_t)ENOTTY;
		return;
	}
	call->eax = (uint32_t)B_DEV_INVALID_IOCTL;
}


static void
stub_exit_team(r5_call* call)	/* _kexit_team_(status) */
{
	fflush(stdout);
	_exit((int)ARG(0));
}


static void
stub_exit_thread(r5_call* call)	/* _kexit_thread_(status) */
{
	r5_exit_thread((int32_t)ARG(0));
}


static void
stub_find_thread(r5_call* call)	/* _kfind_thread_(name) */
{
	if (ARG(0) == 0) {
		call->eax = (uint32_t)find_thread(NULL);
		return;
	}
	call->eax = (uint32_t)find_thread((const char*)r5_ptr(ARG(0)));
}


static void
stub_create_sem(r5_call* call)	/* create_sem(count, name) */
{
	call->eax = (uint32_t)create_sem((int32)ARG(0),
		ARG(1) ? (const char*)r5_ptr(ARG(1)) : "r5 sem");
}


static void
stub_delete_sem(r5_call* call)
{
	call->eax = (uint32_t)delete_sem((sem_id)ARG(0));
}


static void
stub_acquire_sem(r5_call* call)
{
	call->eax = (uint32_t)acquire_sem((sem_id)ARG(0));
}


static void
stub_release_sem(r5_call* call)
{
	call->eax = (uint32_t)release_sem((sem_id)ARG(0));
}


/* R5's area_info: 0x48 bytes */
typedef struct r5_area_info {
	int32_t		area;
	char		name[32];
	uint32_t	size, lock, protection;
	int32_t		team;
	uint32_t	ram_size, copy_count, in_count, out_count;
	uint32_t	address;
} r5_area_info;


static void
stub_area_for(r5_call* call)		/* area_for(address) */
{
	call->eax = (uint32_t)area_for(r5_ptr(ARG(0)));
}


static void
stub_get_area_info(r5_call* call)	/* _get_area_info(area, info, size) */
{
	area_info info;
	status_t status = get_area_info((area_id)ARG(0), &info);
	if (status == B_OK && r5_check_range(ARG(1), sizeof(r5_area_info), 1)
			== 0) {
		r5_area_info* out = (r5_area_info*)r5_ptr(ARG(1));
		memset(out, 0, sizeof(*out));
		out->area = info.area;
		strlcpy(out->name, info.name, sizeof(out->name));
		out->size = (uint32_t)info.size;
		out->lock = info.lock;
		out->protection = info.protection & 0x7;
		out->team = info.team;
		out->ram_size = info.ram_size;
		out->address = (uint32_t)(uintptr_t)info.address;
	}
	call->eax = (uint32_t)status;
}


static void
stub_create_area(r5_call* call)
	/* create_area(name, &address, spec, size, lock, protection) */
{
	uint32_t* where = (uint32_t*)r5_ptr(ARG(1));
	uint32_t spec = ARG(2), size = ARG(3), base = 0, address = 0;
	if (spec == B_EXACT_ADDRESS || spec == B_BASE_ADDRESS)
		base = *where;
	r5_mem_lock();
	area_id area = B_NO_MEMORY;
	if (spec == B_EXACT_ADDRESS)
		address = base;
	if (spec == B_EXACT_ADDRESS
		|| r5_find_range(base ? base : 0x10000000, size, B_PAGE_SIZE,
			&address) == 0) {
		void* at = r5_ptr(address);
		area = create_area(ARG(0) ? (const char*)r5_ptr(ARG(0)) : "r5 area",
			&at, B_EXACT_ADDRESS, size, B_NO_LOCK, ARG(5) & 0x7);
		if (area >= 0)
			*where = address;
	}
	r5_mem_unlock();
	call->eax = (uint32_t)area;
}


static void
stub_delete_area(r5_call* call)
{
	call->eax = (uint32_t)delete_area((area_id)ARG(0));
}


static void
stub_resize_area(r5_call* call)
{
	call->eax = (uint32_t)resize_area((area_id)ARG(0), ARG(1));
}


static void
stub_get_system_info(r5_call* call)	/* _get_system_info(info, size) */
{
	uint32_t size = ARG(1);
	if (r5_check_range(ARG(0), size, 1) != 0) {
		call->eax = (uint32_t)B_BAD_ADDRESS;
		return;
	}
	/* zero: cpu_type 0 keeps R5's find_thread() on int $0x26 */
	memset(r5_ptr(ARG(0)), 0, size);
	call->eax = B_OK;
}


static uint64_t
read_tsc(void)
{
	uint32_t low, high;
	__asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
	return ((uint64_t)high << 32) | low;
}


/*!	_kget_system_time_parms_(&factor, &base): R5's system_time() is
	((rdtsc + base) * factor) >> 32, in microseconds. */
static void
stub_system_time_parms(r5_call* call)
{
	static uint32_t factor;
	if (factor == 0) {
		bigtime_t t0 = system_time();
		uint64_t c0 = read_tsc();
		snooze(20000);
		bigtime_t t1 = system_time();
		uint64_t c1 = read_tsc();
		double hz = (double)(c1 - c0) * 1e6 / (double)(t1 - t0);
		factor = (uint32_t)(4294967296.0 * 1e6 / hz);
	}
	bigtime_t now = system_time();
	uint64_t tsc = read_tsc();
	int64_t base = (int64_t)((double)now * 4294967296.0 / factor)
		- (int64_t)tsc;
	*(uint32_t*)r5_ptr(ARG(0)) = factor;
	memcpy(r5_ptr(ARG(1)), &base, 8);
	call->eax = B_OK;
}


static void
stub_get_next_image_info(r5_call* call)
	/* _get_next_image_info(team, &cookie, info, size) */
{
	call->eax = (uint32_t)r5_get_image_info(-1, (int32_t*)r5_ptr(ARG(1)),
		(r5_image_info*)r5_ptr(ARG(2)));
}


static void
stub_get_image_info(r5_call* call)	/* _get_image_info(image, info, size) */
{
	call->eax = (uint32_t)r5_get_image_info((int32_t)ARG(0), NULL,
		(r5_image_info*)r5_ptr(ARG(1)));
}


static void
stub_get_image_symbol(r5_call* call)
	/* get_image_symbol(image, name, type, &address) */
{
	call->eax = (uint32_t)r5_image_symbol((int32_t)ARG(0),
		(const char*)r5_ptr(ARG(1)), (int32_t)ARG(2),
		(uint32_t*)r5_ptr(ARG(3)));
}


static void
stub_spawn_thread(r5_call* call)
	/* _kspawn_thread_(entry, name, priority, arg) */
{
	call->eax = (uint32_t)r5_spawn_thread(ARG(0), ARG(3),
		ARG(1) ? (const char*)r5_ptr(ARG(1)) : NULL, (int32_t)ARG(2));
}


static void
stub_resume_thread(r5_call* call)
{
	call->eax = (uint32_t)resume_thread((thread_id)ARG(0));
}


static void
stub_wait_for_thread(r5_call* call)	/* wait_for_thread(thread, &status) */
{
	status_t result = 0;
	call->eax = (uint32_t)wait_for_thread((thread_id)ARG(0), &result);
	if (ARG(1) != 0)
		*(int32_t*)r5_ptr(ARG(1)) = result;
}


static void
stub_snooze(r5_call* call)		/* snooze(bigtime_t) */
{
	call->eax = (uint32_t)snooze(ARG(0) | ((bigtime_t)ARG(1) << 32));
}


/* Minimal R5 signals: R5's struct sigaction is { handler, mask, flags,
   userdata }, 4 bytes each. kobj's fuller version replaces these and
   r5_signal_handler (weak in r5cpu.c). */
static uint32_t sR5Actions[64][4];


__attribute__((weak)) uint32_t
r5_stub_signal_handler(int sig, uint32_t* flags, uint32_t* userData)
{
	if (sig <= 0 || sig >= 64)
		return 0;
	*flags = sR5Actions[sig][2];
	*userData = sR5Actions[sig][3];
	return sR5Actions[sig][0];
}


static void
stub_sigaction(r5_call* call)	/* __sigaction(sig, act, oldAct) */
{
	int sig = (int)ARG(0);
	if (sig <= 0 || sig >= 64 || sig == SIGKILL || sig == SIGSTOP) {
		call->eax = (uint32_t)-1;
		return;
	}
	if (ARG(2) != 0)
		memcpy(r5_ptr(ARG(2)), sR5Actions[sig], 16);
	if (ARG(1) != 0) {
		memcpy(sR5Actions[sig], r5_ptr(ARG(1)), 16);
		uint32_t handler = sR5Actions[sig][0];
		int trap = sig == SIGILL || sig == SIGSEGV || sig == SIGBUS
			|| sig == SIGFPE || sig == SIGTRAP;
		if (!trap) {
			struct sigaction action;
			memset(&action, 0, sizeof(action));
			if (handler == 0)
				action.sa_handler = SIG_DFL;
			else if (handler == 1)
				action.sa_handler = SIG_IGN;
			else {
				action.sa_sigaction
					= (void (*)(int, siginfo_t*, void*))r5_host_signal;
				action.sa_flags = SA_SIGINFO | SA_ONSTACK;
			}
			sigaction(sig, &action, NULL);
		}
	}
	call->eax = 0;
}


static void
stub_kill(r5_call* call)		/* __kill(pid, sig) */
{
	call->eax = send_signal((thread_id)ARG(0), ARG(1)) == B_OK ? 0
		: (uint32_t)-1;
}


void
r5_register_stubs(void)
{
	r5_register_syscall(0x70, "__sigaction", 3, stub_sigaction);
	r5_register_syscall(0x74, "__kill", 2, stub_kill);
	r5_register_syscall(0xe, "snooze", 2, stub_snooze);
	r5_register_syscall(0x1, "_kclose_", 1, stub_close);
	r5_register_syscall(0x2, "_kread_", 3, stub_read);
	r5_register_syscall(0x3, "_kwrite_", 3, stub_write);
	r5_register_syscall(0x4, "_kioctl_", 4, stub_ioctl);
	r5_register_syscall(0x8, "resize_area", 2, stub_resize_area);
	r5_register_syscall(0xd, "_kexit_thread_", 1, stub_exit_thread);
	r5_register_syscall(0x11, "resume_thread", 1, stub_resume_thread);
	r5_register_syscall(0x12, "acquire_sem", 1, stub_acquire_sem);
	r5_register_syscall(0x14, "create_area", 6, stub_create_area);
	r5_register_syscall(0x15, "delete_area", 1, stub_delete_area);
	r5_register_syscall(0x16, "get_image_symbol", 4, stub_get_image_symbol);
	r5_register_syscall(0x22, "wait_for_thread", 2, stub_wait_for_thread);
	r5_register_syscall(0x2b, "release_sem", 1, stub_release_sem);
	r5_register_syscall(0x2c, "delete_sem", 1, stub_delete_sem);
	r5_register_syscall(0x2d, "_kspawn_thread_", 4, stub_spawn_thread);
	r5_register_syscall(0x2f, "_kfind_thread_", 1, stub_find_thread);
	r5_register_syscall(0x3c, "_get_next_image_info", 4,
		stub_get_next_image_info);
	r5_register_syscall(0x3d, "_get_image_info", 3, stub_get_image_info);
	r5_register_syscall(0x3f, "_kexit_team_", 1, stub_exit_team);
	r5_register_syscall(0x54, "_get_area_info", 3, stub_get_area_info);
	r5_register_syscall(0x55, "area_for", 1, stub_area_for);
	r5_register_syscall(0x56, "_get_system_info", 2, stub_get_system_info);
	r5_register_syscall(0x5d, "create_sem", 2, stub_create_sem);
	r5_register_syscall(0xa5, "_kget_system_time_parms_", 2,
		stub_system_time_parms);
}
