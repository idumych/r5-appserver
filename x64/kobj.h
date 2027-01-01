/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The kobj part of r5run's emulated R5 kernel: threads, teams, areas,
 * ports, semaphores, images, time, signals, debugging and node monitor
 * messages. Each R5 call is a strong r5sys_<libroot symbol>(r5_call*)
 * that replaces the weak default in r5sys_table.c.
 */
#ifndef KOBJ_H
#define KOBJ_H

#include <OS.h>

#include "r5run.h"

#define ARG(i)		(call->args[i])
#define SARG(i)		((int32)call->args[i])
#define ARG64(i)	((int64)((uint64)call->args[i] \
						| ((uint64)call->args[(i) + 1] << 32)))
#define PTR(i)		r5_ptr(call->args[i])

#define KOBJ_CALL(name)	void r5sys_##name(r5_call* call); \
	void r5sys_##name(r5_call* call)

static inline void
r5_return(r5_call* call, int32 value)
{
	call->eax = (uint32)value;
}

static inline void
r5_return64(r5_call* call, int64 value)
{
	call->eax = (uint32)value;
	call->edx = (uint32)((uint64)value >> 32);
}

/*!	Whether R5 memory of size bytes at addr may be written (out) or read
	(in). NULL may not. */
static inline int
r5_out(uint32 addr, size_t size)
{
	return addr != 0 && r5_check_range(addr, size, 1) == 0;
}

static inline int
r5_in(uint32 addr, size_t size)
{
	return addr != 0 && r5_check_range(addr, size, 0) == 0;
}

/*!	An R5 string argument copied into buffer (truncated to size), or NULL
	if addr is NULL or not readable. */
const char* r5_string(uint32 addr, char* buffer, size_t size);

/*	R5's structures, as R5's gcc 2.95 laid them out: 32-bit fields, int64
	on 4-byte boundaries. */
typedef struct {
	int32	thread;
	int32	team;
	char	name[32];
	int32	state;
	int32	priority;
	int32	sem;
	int64	user_time;
	int64	kernel_time;
	uint32	stack_base;
	uint32	stack_end;
} _PACKED r5_thread_info;		/* 76 bytes */

typedef struct {
	int32	team;
	int32	thread_count;
	int32	image_count;
	int32	area_count;
	int32	debugger_nub_thread;
	int32	debugger_nub_port;
	int32	argc;
	char	args[64];
	uint32	uid;
	uint32	gid;
} _PACKED r5_team_info;			/* 100 bytes */

typedef struct {
	int32	area;
	char	name[32];
	uint32	size;
	uint32	lock;
	uint32	protection;
	int32	team;
	uint32	ram_size;
	uint32	copy_count;
	uint32	in_count;
	uint32	out_count;
	uint32	address;
} _PACKED r5_area_info;			/* 72 bytes */

typedef struct {
	int32	port;
	int32	team;
	char	name[32];
	int32	capacity;
	int32	queue_count;
	int32	total_count;
} _PACKED r5_port_info;			/* 52 bytes */

typedef struct {
	int32	sem;
	int32	team;
	char	name[32];
	int32	count;
	int32	latest_holder;
} _PACKED r5_sem_info;			/* 48 bytes */

typedef struct {
	int32	id[2];
	int64	boot_time;
	int32	cpu_count;
	int32	cpu_type;
	int32	cpu_revision;
	int64	cpu_active_time[8];
	int64	cpu_clock_speed;
	int64	bus_clock_speed;
	int32	platform_type;
	int32	max_pages;
	int32	used_pages;
	int32	page_faults;
	int32	max_sems;
	int32	used_sems;
	int32	max_ports;
	int32	used_ports;
	int32	max_threads;
	int32	used_threads;
	int32	max_teams;
	int32	used_teams;
	char	kernel_name[256];
	char	kernel_build_date[32];
	char	kernel_build_time[32];
	int64	kernel_version;
	int64	busy_wait_time;
	int32	pad[4];
} _PACKED r5_system_info;		/* 508 bytes */

/*	The R5 world's teams are those running r5run (kobj_team.c). Renku's
	own teams and threads must not be killed, signalled, suspended or
	reprioritized from R5, nor their ports and semaphores deleted. */
int kobj_is_r5_team(team_id team);
int kobj_may_touch_team(team_id team, const char* what);
int kobj_may_touch_thread(thread_id thread, const char* what);

/*	R5 path to Renku path and back: the fs agent's (shim/r5paths.c). */
const char* r5_path(const char* path, char* buffer, size_t size);
const char* r5_unmap_path(const char* path, char* buffer, size_t size);

/*	R5's "kernel" areas (B_ANY_KERNEL_ADDRESS), from a pool every R5 team
	maps at the same address (kobj_area.c). */
void kobj_karea_init(void);

/*	The frame buffer at 0x6c000000 (the host agent's x64/r5fb.c). */
area_id r5_map_frame_buffer(void);

/*	Ends the R5 world, never Renku (kobj_team.c). */
void kobj_drag_check(port_id port, int32 code, const void* buffer,
	size_t size);
/*	Window wake-ups for seamless mode, in the app_server (kobj_windows.c). */
void kobj_windows_check(port_id port, int32 code, const void* buffer,
	size_t size);
void kobj_shutdown(int reboot) __attribute__((noreturn));

#endif	/* KOBJ_H */
