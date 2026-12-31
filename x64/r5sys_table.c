/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The BeOS R5 kernel calls: every "mov $n, %eax; int $0x25; ret" stub in
 * R5's libroot.so, by number (%eax), with the libroot symbol it is under
 * and the number of 32-bit stack words it takes (an off_t, ino_t or
 * bigtime_t is two words, low word first; a bool is one word, only its low
 * byte counts). The counts come from the stubs' callers in R5's libroot,
 * libbe and the other R5 libraries and servers (gcc 2.95 pushes arguments
 * right to left), checked against the public BeOS R5 headers. "no callers"
 * means no R5 library calls the stub, so the count is a guess.
 *
 * Numbers 98 and 109 have no stub. Not int $0x25: find_thread(NULL) is a
 * "fast syscall" (libroot's _init_fast_syscall picks sysenter, AMD's
 * syscall or int $0x26 by the CPU type _get_system_info reports, all with
 * %eax = 1, returning the thread id); core handles those.
 *
 * Owners: FS = the file system calls (x64/r5fs.c), KOBJ = kernel objects,
 * threads, signals, time (x64/kobj*.c), CORE = hardware calls R5 programs
 * on Renku never get (r5run refuses them).
 *
 * Every call's handler is void r5sys_<libroot symbol>(r5_call*). Each has
 * a weak default here, so a strong definition anywhere in r5run replaces
 * it at link time. Unimplemented calls are registered without a handler
 * (r5_register_syscall with fn NULL); called directly, the default logs
 * once and returns B_ERROR.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "r5run.h"
#include "r5sys_table.h"


#define R5_SYSCALLS(S) \
	S(  0, _kopen_,                     5, FS  ) /* (fd, path, omode, perms, bool coe) */ \
	S(  1, _kclose_,                    1, FS  ) /* (fd) */ \
	S(  2, _kread_,                     4, FS  ) /* (fd, buf, count, int32* err): bytes, or <= 0 with *err */ \
	S(  3, _kwrite_,                    4, FS  ) /* (fd, buf, count, int32* err) */ \
	S(  4, _kioctl_,                    4, FS  ) /* (fd, op, buf, len); ioctl() passes len 0 */ \
	S(  5, _klseek_,                    4, FS  ) /* (fd, off_t pos, whence): off_t in edx:eax */ \
	S(  6, copy_sighandlers,            2, KOBJ) /* no callers in R5's libs; count unknown */ \
	S(  7, real_time_clock,             0, KOBJ) /* () uint32 seconds */ \
	S(  8, resize_area,                 2, KOBJ) /* (area, size) */ \
	S(  9, set_real_time_clock,         1, KOBJ) /* (secs) */ \
	S( 10, _kload_add_on_,              3, KOBJ) /* (path, LIBRARY_PATH, ADDON_PATH) from load_add_on() */ \
	S( 11, _kfcntl_,                    3, FS  ) /* (fd, op, arg) */ \
	S( 12, _kopendir_,                  3, FS  ) /* (fd, path, bool coe) */ \
	S( 13, _kexit_thread_,              1, KOBJ) /* (status) */ \
	S( 14, snooze,                      2, KOBJ) /* (bigtime_t) */ \
	S( 15, _kclosedir_,                 1, FS  ) /* (fd) */ \
	S( 16, kill_thread,                 1, KOBJ) /* (thread) */ \
	S( 17, resume_thread,               1, KOBJ) /* (thread) */ \
	S( 18, acquire_sem,                 1, KOBJ) /* (sem) */ \
	S( 19, _kunload_add_on_,            1, KOBJ) /* (image) */ \
	S( 20, create_area,                 6, KOBJ) /* (name, void** addr, spec, size, lock, protection) */ \
	S( 21, delete_area,                 1, KOBJ) /* (area) */ \
	S( 22, get_image_symbol,            4, KOBJ) /* (image, name, type, void** location) */ \
	S( 23, _krewinddir_,                1, FS  ) /* (fd) */ \
	S( 24, _kshutdown_,                 1, KOBJ) /* (bool reboot): refused */ \
	S( 25, find_area,                   1, KOBJ) /* (name) */ \
	S( 26, rename_thread,               2, KOBJ) /* (thread, name) */ \
	S( 27, get_nth_image_symbol,        6, KOBJ) /* (image, n, name, int32* length, int32* type, void** location) */ \
	S( 28, _kreaddir_,                  4, FS  ) /* (fd, dirent* buf, size, count): entries read */ \
	S( 29, _get_thread_info,            3, KOBJ) /* (thread, info, size) */ \
	S( 30, _kmkdir_,                    3, FS  ) /* (fd, path, perms) */ \
	S( 31, _ksymlink_,                  3, FS  ) /* (contents, fd, path) */ \
	S( 32, _kset_cpu_state_,            2, KOBJ) /* (cpu, enabled): refused */ \
	S( 33, _kget_cpu_state_,            1, KOBJ) /* (cpu) */ \
	S( 34, wait_for_thread,             2, KOBJ) /* (thread, status_t* result) */ \
	S( 35, _kreadlink_,                 4, FS  ) /* (fd, path, buf, size): length */ \
	S( 36, _kset_dprintf_enabled_,      1, KOBJ) /* (bool) */ \
	S( 37, read_config_item,            2, KOBJ) /* no callers; count unknown */ \
	S( 38, _krename_,                   4, FS  ) /* (oldfd, oldpath, newfd, newpath) */ \
	S( 39, _kunlink_,                   2, FS  ) /* (fd, path) */ \
	S( 40, _get_port_info,              3, KOBJ) /* (port, info, size) */ \
	S( 41, has_data,                    1, KOBJ) /* (thread) */ \
	S( 42, _get_sem_info,               3, KOBJ) /* (sem, info, size) */ \
	S( 43, release_sem,                 1, KOBJ) /* (sem) */ \
	S( 44, delete_sem,                  1, KOBJ) /* (sem) */ \
	S( 45, _kspawn_thread_,             4, KOBJ) /* (entry wrapper, name, priority, {func, data}*) */ \
	S( 46, install_default_debugger,    1, KOBJ) /* (port) */ \
	S( 47, _kfind_thread_,              1, KOBJ) /* (name) */ \
	S( 48, _krstat_,                    4, FS  ) /* (fd, path, r5 stat*, bool traverse) */ \
	S( 49, _kmount_,                    7, FS  ) /* (fs name, fd, where, device, flags, params, len): refused */ \
	S( 50, set_sem_owner,               2, KOBJ) /* (sem, team) */ \
	S( 51, set_port_owner,              2, KOBJ) /* (port, team) */ \
	S( 52, load_image,                  3, KOBJ) /* (argc, argv, envp) */ \
	S( 53, install_team_debugger,       2, KOBJ) /* (team, port) */ \
	S( 54, remove_team_debugger,        1, KOBJ) /* (team) */ \
	S( 55, suspend_thread,              1, KOBJ) /* (thread) */ \
	S( 56, _debugger,                   1, KOBJ) /* (message) */ \
	S( 57, debug_thread,                1, KOBJ) /* (thread) */ \
	S( 58, kill_team,                   1, KOBJ) /* (team) */ \
	S( 59, _get_team_info,              3, KOBJ) /* (team, info, size) */ \
	S( 60, _get_next_image_info,        4, KOBJ) /* (team, int32* cookie, info, size) */ \
	S( 61, _get_image_info,             3, KOBJ) /* (image, info, size) */ \
	S( 62, write_config_item,           2, CORE) /* no callers; count unknown */ \
	S( 63, _kexit_team_,                1, KOBJ) /* (status) */ \
	S( 64, _kunmount_,                  2, FS  ) /* (fd, path): refused */ \
	S( 65, create_port,                 2, KOBJ) /* (capacity, name) */ \
	S( 66, write_port,                  4, KOBJ) /* (port, code, buf, size) */ \
	S( 67, read_port,                   4, KOBJ) /* (port, int32* code, buf, size) */ \
	S( 68, port_count,                  1, KOBJ) /* (port) */ \
	S( 69, _kfree_memory_,              2, KOBJ) /* no callers; count unknown */ \
	S( 70, start_event_log,             3, KOBJ) /* no callers; count unknown */ \
	S( 71, stop_event_log,              0, KOBJ) /* no callers */ \
	S( 72, set_thread_priority,         2, KOBJ) /* (thread, priority) */ \
	S( 73, delete_port,                 1, KOBJ) /* (port) */ \
	S( 74, _kdup2_,                     3, FS  ) /* (fd, fd2, 0) */ \
	S( 75, _kwstat_,                    5, FS  ) /* (fd, path, r5 stat*, mask, bool traverse) */ \
	S( 76, read_pci_config,             5, CORE) /* (bus, device, function, offset, size): refused */ \
	S( 77, write_pci_config,            6, CORE) /* (bus, device, function, offset, size, value): refused */ \
	S( 78, set_area_protection,         2, KOBJ) /* (area, protection) */ \
	S( 79, clone_area,                  5, KOBJ) /* (name, void** addr, spec, protection, source) */ \
	S( 80, get_nth_pci_info,            2, CORE) /* (index, info): refused */ \
	S( 81, _get_next_team_info,         3, KOBJ) /* (int32* cookie, info, size) */ \
	S( 82, _get_next_area_info,         4, KOBJ) /* (team, int32* cookie, info, size) */ \
	S( 83, read_port_etc,               7, KOBJ) /* (port, int32* code, buf, size, flags, bigtime_t timeout) */ \
	S( 84, _get_area_info,              3, KOBJ) /* (area, info, size) */ \
	S( 85, area_for,                    1, KOBJ) /* (address) */ \
	S( 86, _get_system_info,            2, KOBJ) /* (info, size) */ \
	S( 87, _kchdir_,                    2, FS  ) /* (fd, path) */ \
	S( 88, _kaccess_,                   3, FS  ) /* (fd, path, mode) */ \
	S( 89, send_data,                   4, KOBJ) /* (thread, code, buf, size) */ \
	S( 90, receive_data,                3, KOBJ) /* (thread_id* sender, buf, size) */ \
	S( 91, release_sem_etc,             3, KOBJ) /* (sem, count, flags) */ \
	S( 92, get_sem_count,               2, KOBJ) /* (sem, int32* count) */ \
	S( 93, create_sem,                  2, KOBJ) /* (count, name) */ \
	S( 94, write_port_etc,              7, KOBJ) /* (port, code, buf, size, flags, bigtime_t timeout) */ \
	S( 95, _kstatfs_,                   5, FS  ) /* (dev, int32* cookie, fd, path, fs_info*) */ \
	S( 96, _krmdir_,                    2, FS  ) /* (fd, path) */ \
	S( 97, is_computer_on,              0, KOBJ) /* () 1 */ \
	S( 99, _kcopy_area_,                2, KOBJ) /* no callers; count unknown */ \
	S(100, _get_next_thread_info,       4, KOBJ) /* (team, int32* cookie, info, size) */ \
	S(101, _get_next_port_info,         4, KOBJ) /* (team, int32* cookie, info, size) */ \
	S(102, _get_next_sem_info,          4, KOBJ) /* (team, int32* cookie, info, size) */ \
	S(103, find_port,                   1, KOBJ) /* (name) */ \
	S(104, _kdprintf_,                  1, KOBJ) /* (formatted string) */ \
	S(105, port_buffer_size,            1, KOBJ) /* (port) */ \
	S(106, acquire_sem_etc,             5, KOBJ) /* (sem, count, flags, bigtime_t timeout) */ \
	S(107, port_buffer_size_etc,        4, KOBJ) /* (port, flags, bigtime_t timeout) */ \
	S(108, _kopen_vn_,                  6, FS  ) /* (dev, ino_t node, name, omode, bool coe) */ \
	S(110, _klink_,                     4, FS  ) /* (fd, oldpath, fd, newpath) */ \
	S(111, sync,                        0, FS  ) /* () */ \
	S(112, __sigaction,                 3, KOBJ) /* (signal, action, old action) */ \
	S(113, sigpending,                  1, KOBJ) /* (sigset_t*) */ \
	S(114, __sigsuspend,                1, KOBJ) /* (sigset_t*) */ \
	S(115, sigprocmask,                 3, KOBJ) /* (how, set, old set) */ \
	S(116, __kill,                      2, KOBJ) /* (pid, signal) */ \
	S(117, __getegid,                   0, KOBJ) /* () */ \
	S(118, geteuid,                     0, KOBJ) /* () */ \
	S(119, __getgid,                    0, KOBJ) /* () */ \
	S(120, getpgrp,                     0, KOBJ) /* () */ \
	S(121, set_alarm,                   3, KOBJ) /* (bigtime_t when, mode) */ \
	S(122, getppid,                     0, KOBJ) /* () */ \
	S(123, __getuid,                    0, KOBJ) /* () */ \
	S(124, setgid,                      1, KOBJ) /* (gid) */ \
	S(125, setpgid,                     2, KOBJ) /* (pid, group) */ \
	S(126, setsid,                      0, KOBJ) /* () */ \
	S(127, setuid,                      1, KOBJ) /* (uid) */ \
	S(128, tcgetpgrp,                   1, KOBJ) /* (fd) */ \
	S(129, tcsetpgrp,                   2, KOBJ) /* (fd, group) */ \
	S(130, set_parent,                  2, KOBJ) /* no callers; count unknown */ \
	S(131, _ksyslog_initialize_,        0, KOBJ) /* no callers */ \
	S(132, _kget_thread_stacks_,        2, KOBJ) /* no callers; count unknown */ \
	S(133, _kread_attr_,                7, FS  ) /* (fd, name, type, off_t pos, buf, count) */ \
	S(134, _kwrite_attr_,               7, FS  ) /* (fd, name, type, off_t pos, buf, count) */ \
	S(135, _kstart_watching_vnode_,     6, FS  ) /* (dev, ino_t node, flags, port, token) */ \
	S(136, _kstop_watching_vnode_,      5, FS  ) /* (dev, ino_t node, port, token) */ \
	S(137, _kread_pos_,                 6, FS  ) /* (fd, off_t pos, buf, count, int32* err) */ \
	S(138, _kwrite_pos_,                6, FS  ) /* (fd, off_t pos, buf, count, int32* err) */ \
	S(139, _kget_default_screen_info_,  1, KOBJ) /* no callers; count unknown */ \
	S(140, fsync,                       1, FS  ) /* (fd) */ \
	S(141, is_computer_on_fire,         0, KOBJ) /* () double: 0 */ \
	S(142, _klock_node_,                1, FS  ) /* (fd) */ \
	S(143, _kunlock_node_,              1, FS  ) /* (fd) */ \
	S(144, _kremove_attr_,              2, FS  ) /* (fd, name) */ \
	S(145, _kstat_attr_,                3, FS  ) /* (fd, name, attr_info*) */ \
	S(146, _kread_attr_dir_,            4, FS  ) /* (fd, dirent* buf, size, count) */ \
	S(147, _krewind_attr_dir_,          1, FS  ) /* (fd) */ \
	S(148, _kopen_attr_dir_,            3, FS  ) /* (fd, path, bool coe) */ \
	S(149, _kclose_attr_dir_,           1, FS  ) /* (fd) */ \
	S(150, _kstop_notifying_,           2, FS  ) /* (port, token) */ \
	S(151, _kopen_index_dir_,           2, FS  ) /* (dev, bool coe) */ \
	S(152, _kclose_index_dir_,          1, FS  ) /* (fd) */ \
	S(153, _kread_index_dir_,           4, FS  ) /* (fd, dirent* buf, size, count) */ \
	S(154, _krewind_index_dir_,         1, FS  ) /* (fd) */ \
	S(155, _kcreate_index_,             4, FS  ) /* (dev, name, type, flags) */ \
	S(156, _kremove_index_,             2, FS  ) /* (dev, name) */ \
	S(157, _kstat_index_,               3, FS  ) /* (dev, name, index_info*) */ \
	S(158, _kopen_query_,               6, FS  ) /* (dev, query, flags, port, token, bool coe) */ \
	S(159, _kclose_query_,              1, FS  ) /* (fd) */ \
	S(160, _kread_query_,               4, FS  ) /* (fd, dirent* buf, size, count) */ \
	S(161, _kfork_,                     0, KOBJ) /* (): refused, R5 programs don't fork here */ \
	S(162, _kexec_image_,               3, KOBJ) /* (argc, argv, envp) */ \
	S(163, _kwait_for_team_,            5, KOBJ) /* (pid, flags, int32* team, int32* reason, int32* status) from waitpid */ \
	S(164, clear_caches,                3, KOBJ) /* (address, length, flags) */ \
	S(165, _kget_system_time_parms_,    2, KOBJ) /* (two pointers libroot's system_time() uses) */ \
	S(166, real_time_clock_usecs,       0, KOBJ) /* () bigtime_t */ \
	S(167, _kset_thread_name_,          1, KOBJ) /* (name) */ \
	S(168, _ksigactionvec_,             3, KOBJ) /* (signal handler table setup) */ \
	S(169, _kwfsstat_,                  3, FS  ) /* (dev, fs_info*, mask) */ \
	S(170, _kmap_pages_,                2, KOBJ) /* (address, size) */ \
	S(171, _krename_attr_,              3, FS  ) /* (fd, old name, new name) */ \
	S(172, _krename_index_,             3, FS  ) /* (dev, old name, new name) */ \
	S(173, _kset_tzspecs_,              2, KOBJ) /* (offset, dst) */ \
	S(174, _kset_tzfilename_,           3, KOBJ) /* (name, length, bool) */ \
	S(175, _kget_tzfilename_,           1, KOBJ) /* (buf) */ \
	S(176, _kget_rtc_info_,             1, KOBJ) /* (info) */ \
	S(177, _kget_thread_registers_,     2, KOBJ) /* no callers; count unknown */ \
	S(178, _kset_thread_register_flag_, 2, KOBJ) /* no callers; count unknown */ \
	S(179, read_isa_io,                 3, CORE) /* (bus, port, size): refused */ \
	S(180, write_isa_io,                4, CORE) /* (bus, port, size, value): refused */ \
	S(181, _klock_memory_,              3, KOBJ) /* (address, size, flags) */ \
	S(182, _kunlock_memory_,            3, KOBJ) /* (address, size, flags) */ \
	S(183, set_signal_stack,            2, KOBJ) /* (address, size) */ \
	S(184, disable_debugger,            1, KOBJ) /* (state) */ \
	S(185, snooze_until,                3, KOBJ) /* (bigtime_t time, timebase) */ \
	S(186, _kset_fd_limit_,             1, FS  ) /* (count) */ \
	S(187, _kset_mon_limit_,            1, FS  ) /* (count) */ \
	S(188, _kmap_physical_memory_,      5, KOBJ) /* no callers; refused */ \
	S(189, _kapm_control_,              1, KOBJ) /* (op): refused */ \
	S(190, waiton,                      2, KOBJ) /* no callers; count unknown */ \
	S(191, _kreadv_pos_,                6, FS  ) /* (fd, off_t pos, iovec*, count, int32* err) */ \
	S(192, _kwritev_pos_,               6, FS  ) /* (fd, off_t pos, iovec*, count, int32* err) */ \
	S(193, _kget_safemode_option_,      3, KOBJ) /* (name, buf, size_t* length) */ \
	S(194, _get_team_usage_info,        4, KOBJ) /* (team, who, info, size) */ \
	S(195, close_port,                  1, KOBJ) /* (port) */ \
	S(196, _kload_image_etc_,           5, KOBJ) /* (argc, argv, envp, char* error, size_t size), libtracker */ \
	S(197, _kgeneric_syscall_,          3, KOBJ) /* (op, buf, size) */ \
	S(198, _kstrace_init_,              0, KOBJ) /* no callers */ \
	S(199, _kgrant_,                    0, KOBJ) /* no callers */ \



static void
r5_unimplemented(r5_call* call, const char* name)
{
	static uint32_t sLogged[256 / 32];
	uint32_t number = call->number;
	if (number >= 256 || (sLogged[number / 32] & (1u << (number % 32))) == 0) {
		if (number < 256)
			sLogged[number / 32] |= 1u << (number % 32);
		if (getenv("R5RUN_QUIET") == NULL)
			fprintf(stderr, "r5run: R5 kernel call %u %s not implemented\n",
				(unsigned)number, name);
	}
	call->eax = (uint32_t)-1;	/* B_ERROR */
	call->edx = 0;
}


/*	r5sys_X is a weak alias of r5def_X: when nobody defines r5sys_X, the
	table registers the call with fn NULL (core's stub, if any, stays). */
#define WEAK_DEFAULT(number, name, args, owner) \
	static void r5def_##name(r5_call* call) \
		{ r5_unimplemented(call, #name); } \
	extern void r5sys_##name(r5_call* call) \
		__attribute__((weak, alias("r5def_" #name)));

R5_SYSCALLS(WEAK_DEFAULT)


#define ENTRY(number, name, args, owner) \
	{ number, #name, args, R5_OWNER_##owner, r5sys_##name, r5def_##name },

const r5_syscall_entry r5_syscall_table[] = {
	R5_SYSCALLS(ENTRY)
};

const int r5_syscall_count
	= sizeof(r5_syscall_table) / sizeof(r5_syscall_table[0]);


/*!	Registers every call; one nobody implements with fn NULL (name and
	argument count only), so the core's stub for it stays. */
void
r5_register_table(void)
{
	int i;
	for (i = 0; i < r5_syscall_count; i++) {
		const r5_syscall_entry* entry = &r5_syscall_table[i];
		r5_register_syscall(entry->number, entry->name, entry->args,
			entry->fn != entry->unimplemented ? entry->fn : NULL);
	}
}


/*!	Whether a call has a real handler. */
int
r5_syscall_implemented(const r5_syscall_entry* entry)
{
	return entry->fn != entry->unimplemented;
}
