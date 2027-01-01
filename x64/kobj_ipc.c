/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5's ports, semaphores and thread data, done with Renku's own: the ids
 * are Renku's, so R5 teams (each one an r5run process) talk to each other
 * through the kernel as on BeOS. Buffers the kernel reads or writes are
 * passed as they are (R5 addresses are host addresses; the kernel checks
 * them). R5's flag values are Renku's.
 */

#include <string.h>

#include "kobj.h"


/* R5's timeout flags: B_CAN_INTERRUPT, B_DO_NOT_RESCHEDULE,
   B_CHECK_PERMISSION, B_(RELATIVE_)TIMEOUT, B_ABSOLUTE_TIMEOUT. */
#define R5_TIMEOUT_FLAGS	0x1f


/*	#pragma mark - ports */


static void
to_r5_port_info(const port_info* info, r5_port_info* r5)
{
	memset(r5, 0, sizeof(*r5));
	r5->port = info->port;
	r5->team = info->team;
	strlcpy(r5->name, info->name, sizeof(r5->name));
	r5->capacity = info->capacity;
	r5->queue_count = info->queue_count;
	r5->total_count = info->total_count;
}


KOBJ_CALL(create_port)
{
	char name[B_OS_NAME_LENGTH];
	r5_return(call, create_port(SARG(0),
		r5_string(ARG(1), name, sizeof(name)) ?: "unnamed port"));
}


KOBJ_CALL(find_port)
{
	char name[B_OS_NAME_LENGTH];
	const char* string = r5_string(ARG(0), name, sizeof(name));
	r5_return(call, string != NULL ? find_port(string) : B_BAD_VALUE);
}


KOBJ_CALL(write_port)
{
	kobj_drag_check(SARG(0), SARG(1), PTR(2), ARG(3));
	kobj_windows_check(SARG(0), SARG(1), PTR(2), ARG(3));
	r5_return(call, write_port(SARG(0), SARG(1), PTR(2), ARG(3)));
}


KOBJ_CALL(write_port_etc)
{
	kobj_drag_check(SARG(0), SARG(1), PTR(2), ARG(3));
	kobj_windows_check(SARG(0), SARG(1), PTR(2), ARG(3));
	r5_return(call, write_port_etc(SARG(0), SARG(1), PTR(2), ARG(3),
		ARG(4) & R5_TIMEOUT_FLAGS, ARG64(5)));
}


KOBJ_CALL(read_port)
{
	r5_return(call, read_port(SARG(0), (int32*)PTR(1), PTR(2), ARG(3)));
}


KOBJ_CALL(read_port_etc)
{
	r5_return(call, read_port_etc(SARG(0), (int32*)PTR(1), PTR(2), ARG(3),
		ARG(4) & R5_TIMEOUT_FLAGS, ARG64(5)));
}


KOBJ_CALL(port_buffer_size)
{
	r5_return(call, port_buffer_size(SARG(0)));
}


KOBJ_CALL(port_buffer_size_etc)
{
	r5_return(call, port_buffer_size_etc(SARG(0), ARG(1) & R5_TIMEOUT_FLAGS,
		ARG64(2)));
}


KOBJ_CALL(port_count)
{
	r5_return(call, port_count(SARG(0)));
}


KOBJ_CALL(close_port)
{
	port_info info;
	if (get_port_info(SARG(0), &info) == B_OK
		&& !kobj_may_touch_team(info.team, "close_port")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, close_port(SARG(0)));
}


KOBJ_CALL(delete_port)
{
	port_info info;
	if (get_port_info(SARG(0), &info) == B_OK
		&& !kobj_may_touch_team(info.team, "delete_port")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, delete_port(SARG(0)));
}


KOBJ_CALL(set_port_owner)
{
	port_info info;
	if (get_port_info(SARG(0), &info) == B_OK
		&& !kobj_may_touch_team(info.team, "set_port_owner")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, set_port_owner(SARG(0), SARG(1)));
}


KOBJ_CALL(_get_port_info)
{
	port_info info;
	status_t status;
	if (ARG(2) < sizeof(r5_port_info) || !r5_out(ARG(1), sizeof(r5_port_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_port_info(SARG(0), &info);
	if (status == B_OK)
		to_r5_port_info(&info, (r5_port_info*)PTR(1));
	r5_return(call, status);
}


KOBJ_CALL(_get_next_port_info)
{
	port_info info;
	status_t status;
	if (ARG(3) < sizeof(r5_port_info) || !r5_out(ARG(1), sizeof(int32))
		|| !r5_out(ARG(2), sizeof(r5_port_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_next_port_info(SARG(0), (int32*)PTR(1), &info);
	if (status == B_OK)
		to_r5_port_info(&info, (r5_port_info*)PTR(2));
	r5_return(call, status);
}


/*	#pragma mark - semaphores */


static void
to_r5_sem_info(const sem_info* info, r5_sem_info* r5)
{
	memset(r5, 0, sizeof(*r5));
	r5->sem = info->sem;
	r5->team = info->team;
	strlcpy(r5->name, info->name, sizeof(r5->name));
	r5->count = info->count;
	r5->latest_holder = info->latest_holder;
}


KOBJ_CALL(create_sem)
{
	char name[B_OS_NAME_LENGTH];
	r5_return(call, create_sem(SARG(0),
		r5_string(ARG(1), name, sizeof(name)) ?: "unnamed sem"));
}


KOBJ_CALL(delete_sem)
{
	sem_info info;
	if (get_sem_info(SARG(0), &info) == B_OK
		&& !kobj_may_touch_team(info.team, "delete_sem")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, delete_sem(SARG(0)));
}


KOBJ_CALL(acquire_sem)
{
	r5_return(call, acquire_sem(SARG(0)));
}


KOBJ_CALL(acquire_sem_etc)
{
	r5_return(call, acquire_sem_etc(SARG(0), SARG(1),
		ARG(2) & R5_TIMEOUT_FLAGS, ARG64(3)));
}


KOBJ_CALL(release_sem)
{
	r5_return(call, release_sem(SARG(0)));
}


KOBJ_CALL(release_sem_etc)
{
	/* R5 knew only B_DO_NOT_RESCHEDULE (and B_CHECK_PERMISSION). */
	r5_return(call, release_sem_etc(SARG(0), SARG(1),
		ARG(2) & (B_DO_NOT_RESCHEDULE | B_CHECK_PERMISSION)));
}


KOBJ_CALL(get_sem_count)
{
	r5_return(call, get_sem_count(SARG(0), (int32*)PTR(1)));
}


KOBJ_CALL(set_sem_owner)
{
	sem_info info;
	if (get_sem_info(SARG(0), &info) == B_OK
		&& !kobj_may_touch_team(info.team, "set_sem_owner")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, set_sem_owner(SARG(0), SARG(1)));
}


KOBJ_CALL(_get_sem_info)
{
	sem_info info;
	status_t status;
	if (ARG(2) < sizeof(r5_sem_info) || !r5_out(ARG(1), sizeof(r5_sem_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_sem_info(SARG(0), &info);
	if (status == B_OK)
		to_r5_sem_info(&info, (r5_sem_info*)PTR(1));
	r5_return(call, status);
}


KOBJ_CALL(_get_next_sem_info)
{
	sem_info info;
	status_t status;
	if (ARG(3) < sizeof(r5_sem_info) || !r5_out(ARG(1), sizeof(int32))
		|| !r5_out(ARG(2), sizeof(r5_sem_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_next_sem_info(SARG(0), (int32*)PTR(1), &info);
	if (status == B_OK)
		to_r5_sem_info(&info, (r5_sem_info*)PTR(2));
	r5_return(call, status);
}


/*	#pragma mark - thread data */


KOBJ_CALL(send_data)
{
	r5_return(call, send_data(SARG(0), SARG(1), PTR(2), ARG(3)));
}


KOBJ_CALL(receive_data)
{
	r5_return(call, receive_data((thread_id*)PTR(0), PTR(1), ARG(2)));
}


KOBJ_CALL(has_data)
{
	r5_return(call, has_data(SARG(0)));
}
