/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5's threads, teams, images, time, signals and debugging, done with
 * Renku's. One R5 team is one r5run process; R5 thread ids are Renku
 * thread ids (R5 libroot's getpid() reads the thread id at %fs:4, which
 * _init_tls fills from _kfind_thread_(NULL)).
 *
 * The safety rules are the 32-bit shim's (shim/kernel.c): R5 code sees
 * only the R5 world's teams, may kill, signal, suspend or reprioritize only
 * those, and its shutdown ends the R5 world, never Renku.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <image.h>

#include "kobj.h"


extern char** environ;

/* Other agents' functions: weak, so kobj builds and tests alone. */
#pragma weak r5_thread_stack
#pragma weak r5_fork_child
#pragma weak r5_host_signal
#pragma weak r5_path
#pragma weak r5_unmap_path
#pragma weak r5_map_frame_buffer

extern status_t _kern_get_timezone(int32* offset, char* name,
	size_t nameLength);
extern void* __gCommPageAddress;


/*	#pragma mark - helpers */


const char*
r5_string(uint32 addr, char* buffer, size_t size)
{
	size_t i;
	if (addr == 0 || size == 0)
		return NULL;
	for (i = 0; i < size - 1; i++) {
		uint64 at = (uint64)addr + i;
		if (at >= 0x100000000ULL)
			return NULL;
		if ((i == 0 || (at & (B_PAGE_SIZE - 1)) == 0)
			&& r5_check_range((uint32)at, 1, 0) != 0)
			return NULL;
		buffer[i] = *(const char*)r5_ptr((uint32)at);
		if (buffer[i] == '\0')
			return buffer;
	}
	buffer[i] = '\0';
	return buffer;
}


/*!	R5 path to Renku path; without the fs part, the path itself. */
static const char*
map_path(const char* path, char* buffer, size_t size)
{
	if (r5_path != NULL)
		return r5_path(path, buffer, size);
	return path;
}


/*!	Renku path to R5 path (R5_ROOT/X is /boot/X for R5's directories), in
	place: path has room for size bytes. */
static void
unmap_in_place(char* path, size_t size)
{
	char buffer[B_PATH_NAME_LENGTH];
	const char* unmapped;
	if (r5_unmap_path == NULL)
		return;
	unmapped = r5_unmap_path(path, buffer, sizeof(buffer));
	if (unmapped != path)
		strlcpy(path, unmapped, size);
}


/*!	Whether a team's args start with r5run (any path, or $R5RUN). */
static int
args_are_r5run(const char* args)
{
	const char* end = strchr(args, ' ');
	size_t length = end != NULL ? (size_t)(end - args) : strlen(args);
	return length >= 5 && strncmp(args + length - 5, "r5run", 5) == 0
		&& (length == 5 || args[length - 6] == '/');
}


/*!	The program's name in a team's args: the leaf of the first word, or of
	the second if the first is r5run. */
static const char*
team_program(const char* args, char* buffer, size_t size)
{
	const char* start = args;
	const char* end;
	const char* slash;

	if (args_are_r5run(args) && strchr(args, ' ') != NULL)
		start = strchr(args, ' ') + 1;
	end = strchr(start, ' ');
	if (end == NULL)
		end = start + strlen(start);
	for (slash = end; slash > start && slash[-1] != '/'; slash--)
		;
	snprintf(buffer, size, "%.*s", (int)(end - slash), slash);
	return buffer;
}


/*	#pragma mark - the R5 world's teams */


int
kobj_is_r5_team(team_id team)
{
	team_info info;
	return get_team_info(team, &info) == B_OK && args_are_r5run(info.args);
}


/*!	r5host and r5audio: the R5 world's 64-bit helpers, which shutdown ends
	with it. */
static int
is_r5_host(const team_info* info)
{
	char name[B_OS_NAME_LENGTH];
	team_program(info->args, name, sizeof(name));
	return strcmp(name, "r5host") == 0 || strcmp(name, "r5audio") == 0;
}


int
kobj_may_touch_team(team_id team, const char* what)
{
	if (team == getpid() || team == B_CURRENT_TEAM || kobj_is_r5_team(team))
		return 1;
	fprintf(stderr, "r5run: %s of Renku team %ld refused\n", what,
		(long)team);
	return 0;
}


int
kobj_may_touch_thread(thread_id thread, const char* what)
{
	thread_info info;
	if (get_thread_info(thread, &info) != B_OK)
		return 1;	/* the call itself fails */
	return kobj_may_touch_team(info.team, what);
}


/*!	R5's shutdown: ends the R5 world, never Renku. Kills every r5run team,
	r5host and r5audio. On reboot, first starts $R5_BOOT (set by
	run-r5.sh) again, detached.
*/
void
kobj_shutdown(int reboot)
{
	team_id self = getpid();
	const char* boot = getenv("R5_BOOT");
	team_info info;
	int32 cookie = 0;
	pid_t child = -1;

	fprintf(stderr, "r5run: R5 %s\n", reboot ? "restart" : "shutdown");
	if (reboot && boot != NULL && (child = fork()) == 0) {
		char command[B_PATH_NAME_LENGTH + 32];
		char* argv[] = { "sh", "-c", command, NULL };
		sigset_t none;
		int fd;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		setsid();
		for (fd = 3; fd < 256; fd++)
			close(fd);
		snprintf(command, sizeof(command), "sleep 3; exec /bin/sh '%s'", boot);
		execve("/bin/sh", argv, environ);
		_exit(1);
	}

	while (get_next_team_info(&cookie, &info) == B_OK) {
		if (info.team != self && info.team != child
			&& (args_are_r5run(info.args) || is_r5_host(&info)))
			kill_team(info.team);
	}
	kill_team(self);
	for (;;)
		snooze(1000000);
}


/*!	For core, after a crash report: without the app_server or the
	registrar, the R5 world cannot go on. */
void r5_team_crashed(void);
void
r5_team_crashed(void)
{
	char name[B_OS_NAME_LENGTH];
	team_info info;
	if (get_team_info(B_CURRENT_TEAM, &info) != B_OK)
		return;
	team_program(info.args, name, sizeof(name));
	if (strcmp(name, "app_server") == 0 || strcmp(name, "registrar") == 0) {
		fprintf(stderr, "r5run: the R5 world cannot go on without %s\n",
			name);
		kobj_shutdown(0);
	}
}


/*	#pragma mark - threads */


KOBJ_CALL(_kspawn_thread_)
{
	char name[B_OS_NAME_LENGTH];
	r5_return(call, r5_spawn_thread(ARG(0), ARG(3),
		r5_string(ARG(1), name, sizeof(name)) ?: "R5 thread", SARG(2)));
}


KOBJ_CALL(_kexit_thread_)
{
	r5_exit_thread(SARG(0));
}


KOBJ_CALL(_kfind_thread_)
{
	char name[B_OS_NAME_LENGTH];
	if (ARG(0) == 0) {
		r5_return(call, find_thread(NULL));
		return;
	}
	if (r5_string(ARG(0), name, sizeof(name)) == NULL) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	r5_return(call, find_thread(name));
}


KOBJ_CALL(kill_thread)
{
	if (!kobj_may_touch_thread(SARG(0), "kill_thread")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, kill_thread(SARG(0)));
}


KOBJ_CALL(suspend_thread)
{
	if (!kobj_may_touch_thread(SARG(0), "suspend_thread")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, suspend_thread(SARG(0)));
}


KOBJ_CALL(resume_thread)
{
	r5_return(call, resume_thread(SARG(0)));
}


KOBJ_CALL(wait_for_thread)
{
	status_t result = B_OK, status;
	status = wait_for_thread(SARG(0), &result);
	if (ARG(1) != 0 && r5_out(ARG(1), sizeof(int32)))
		*(int32*)PTR(1) = result;
	r5_return(call, status);
}


KOBJ_CALL(set_thread_priority)
{
	if (!kobj_may_touch_thread(SARG(0), "set_thread_priority")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, set_thread_priority(SARG(0), SARG(1)));
}


KOBJ_CALL(rename_thread)
{
	char name[B_OS_NAME_LENGTH];
	if (!kobj_may_touch_thread(SARG(0), "rename_thread")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	if (r5_string(ARG(1), name, sizeof(name)) == NULL) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	r5_return(call, rename_thread(SARG(0), name));
}


KOBJ_CALL(_kset_thread_name_)
{
	char name[B_OS_NAME_LENGTH];
	if (r5_string(ARG(0), name, sizeof(name)) == NULL) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	r5_return(call, rename_thread(find_thread(NULL), name));
}


static void
to_r5_thread_info(const thread_info* info, r5_thread_info* r5)
{
	uint32 base, end;
	memset(r5, 0, sizeof(*r5));
	r5->thread = info->thread;
	r5->team = info->team;
	strlcpy(r5->name, info->name, sizeof(r5->name));
	r5->state = info->state;
	r5->priority = info->priority;
	r5->sem = info->sem;
	r5->user_time = info->user_time;
	r5->kernel_time = info->kernel_time;
	if (r5_thread_stack != NULL
		&& r5_thread_stack(info->thread, &base, &end) == 0) {
		r5->stack_base = base;
		r5->stack_end = end;
	} else if ((uint64)(addr_t)info->stack_end <= 0x100000000ULL) {
		r5->stack_base = r5_addr(info->stack_base);
		r5->stack_end = r5_addr(info->stack_end);
	}
}


KOBJ_CALL(_get_thread_info)
{
	thread_info info;
	status_t status;
	if (ARG(2) < sizeof(r5_thread_info)
		|| !r5_out(ARG(1), sizeof(r5_thread_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_thread_info(SARG(0), &info);
	if (status == B_OK)
		to_r5_thread_info(&info, (r5_thread_info*)PTR(1));
	r5_return(call, status);
}


KOBJ_CALL(_get_next_thread_info)
{
	thread_info info;
	status_t status;
	if (ARG(3) < sizeof(r5_thread_info) || !r5_out(ARG(1), sizeof(int32))
		|| !r5_out(ARG(2), sizeof(r5_thread_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_next_thread_info(SARG(0), (int32*)PTR(1), &info);
	if (status == B_OK)
		to_r5_thread_info(&info, (r5_thread_info*)PTR(2));
	r5_return(call, status);
}


KOBJ_CALL(_kget_thread_stacks_)
{
	r5_return(call, B_NOT_SUPPORTED);
}


KOBJ_CALL(_kget_thread_registers_)
{
	r5_return(call, B_NOT_SUPPORTED);
}


KOBJ_CALL(_kset_thread_register_flag_)
{
	r5_return(call, B_NOT_SUPPORTED);
}


/*	#pragma mark - teams */


static void
to_r5_team_info(const team_info* info, r5_team_info* r5)
{
	const char* args = info->args;
	memset(r5, 0, sizeof(*r5));
	r5->team = info->team;
	r5->thread_count = info->thread_count;
	r5->image_count = info->image_count;
	r5->area_count = info->area_count;
	r5->debugger_nub_thread = info->debugger_nub_thread;
	r5->debugger_nub_port = info->debugger_nub_port;
	r5->argc = info->argc;
	/* R5 sees its program's command line, not r5run's */
	if (args_are_r5run(args) && strchr(args, ' ') != NULL) {
		args = strchr(args, ' ') + 1;
		if (r5->argc > 1)
			r5->argc--;
	}
	{
		/* the program's path as R5 knows it */
		char buffer[B_PATH_NAME_LENGTH + 64];
		strlcpy(buffer, args, sizeof(buffer));
		if (buffer[0] == '/') {
			char* space = strchr(buffer, ' ');
			char rest[64];
			strlcpy(rest, space != NULL ? space : "", sizeof(rest));
			if (space != NULL)
				*space = '\0';
			unmap_in_place(buffer, B_PATH_NAME_LENGTH);
			strlcat(buffer, rest, sizeof(buffer));
		}
		strlcpy(r5->args, buffer, sizeof(r5->args));
	}
	r5->uid = info->uid;
	r5->gid = info->gid;
}


KOBJ_CALL(_get_team_info)
{
	team_info info;
	status_t status;
	if (ARG(2) < sizeof(r5_team_info)
		|| !r5_out(ARG(1), sizeof(r5_team_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_team_info(SARG(0), &info);
	if (status == B_OK)
		to_r5_team_info(&info, (r5_team_info*)PTR(1));
	r5_return(call, status);
}


/*!	The R5 world sees only its own teams: R5's registrar signals every
	team it finds at shutdown until it is gone, and Renku's never go. */
KOBJ_CALL(_get_next_team_info)
{
	team_info info;
	status_t status;
	if (ARG(2) < sizeof(r5_team_info) || !r5_out(ARG(0), sizeof(int32))
		|| !r5_out(ARG(1), sizeof(r5_team_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	while ((status = get_next_team_info((int32*)PTR(0), &info)) == B_OK) {
		if (info.team == getpid() || args_are_r5run(info.args))
			break;
	}
	if (status == B_OK)
		to_r5_team_info(&info, (r5_team_info*)PTR(1));
	r5_return(call, status);
}


KOBJ_CALL(_get_team_usage_info)
{
	team_usage_info info;
	status_t status;
	if (ARG(3) < 16 || !r5_out(ARG(2), 16)) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = get_team_usage_info(SARG(0), SARG(1), &info);
	if (status == B_OK)
		memcpy(PTR(2), &info, 16);
	r5_return(call, status);
}


KOBJ_CALL(kill_team)
{
	if (!kobj_may_touch_team(SARG(0), "kill_team")) {
		r5_return(call, B_NOT_ALLOWED);
		return;
	}
	r5_return(call, kill_team(SARG(0)));
}


KOBJ_CALL(_kexit_team_)
{
	_exit(SARG(0));
}


/*!	R5's fork: Renku's, from inside the trap. The child returns to R5 code
	with 0, and R5's __fork re-runs _init_tls for the child's thread id. */
KOBJ_CALL(_kfork_)
{
	pid_t child = fork();
	if (child == 0) {
		if (r5_fork_child != NULL)
			r5_fork_child();
		r5_return(call, 0);
		return;
	}
	r5_return(call, child < 0 ? errno : child);
}


/*!	R5's waitpid: (pid, flags, team_id* team, int32* reason, int32* value).
	R5 libroot's __waitpid makes the status word from reason and value:
	1 exited (value = exit status), 2 or 3 signal (value = signal),
	4 stopped (value = signal), 5 killed. With WNOHANG and no child that
	changed, B_WOULD_BLOCK. */
KOBJ_CALL(_kwait_for_team_)
{
	int status = 0;
	int32 reason, value;
	pid_t team = waitpid(SARG(0), &status, ARG(1) & (WNOHANG | WUNTRACED));
	if (team < 0) {
		r5_return(call, errno);
		return;
	}
	if (team == 0) {
		r5_return(call, B_WOULD_BLOCK);
		return;
	}
	if (WIFEXITED(status)) {
		reason = 1;
		value = WEXITSTATUS(status);
	} else if (WIFSIGNALED(status)) {
		reason = 2;
		value = WTERMSIG(status);
	} else if (WIFSTOPPED(status)) {
		reason = 4;
		value = WSTOPSIG(status);
	} else {
		reason = 1;
		value = 0;
	}
	if (r5_out(ARG(2), 4))
		*(int32*)PTR(2) = team;
	if (r5_out(ARG(3), 4))
		*(int32*)PTR(3) = reason;
	if (r5_out(ARG(4), 4))
		*(int32*)PTR(4) = value;
	r5_return(call, team);
}


KOBJ_CALL(getppid)
{
	r5_return(call, getppid());
}

KOBJ_CALL(getpgrp)
{
	r5_return(call, getpgrp());
}

/*!	The child load_image() made a session leader (start_program()) can't
	be put in a group, and needn't: it is its group's leader already. */
static thread_id sSessionChild = -1;

KOBJ_CALL(setpgid)
{
	if (SARG(0) > 0 && SARG(0) == SARG(1) && SARG(0) == sSessionChild) {
		r5_return(call, 0);
		return;
	}
	r5_return(call, setpgid(SARG(0), SARG(1)) == 0 ? 0 : errno);
}

KOBJ_CALL(setsid)
{
	pid_t session = setsid();
	r5_return(call, session >= 0 ? session : errno);
}

KOBJ_CALL(__getuid)
{
	r5_return(call, getuid());
}

KOBJ_CALL(geteuid)
{
	r5_return(call, geteuid());
}

KOBJ_CALL(__getgid)
{
	r5_return(call, getgid());
}

KOBJ_CALL(__getegid)
{
	r5_return(call, getegid());
}

KOBJ_CALL(setuid)
{
	r5_return(call, setuid(ARG(0)) == 0 ? 0 : errno);
}

KOBJ_CALL(setgid)
{
	r5_return(call, setgid(ARG(0)) == 0 ? 0 : errno);
}

KOBJ_CALL(tcgetpgrp)
{
	pid_t group = tcgetpgrp(SARG(0));
	r5_return(call, group >= 0 ? group : errno);
}

KOBJ_CALL(tcsetpgrp)
{
	r5_return(call, tcsetpgrp(SARG(0), SARG(1)) == 0 ? 0 : errno);
}

KOBJ_CALL(set_parent)
{
	r5_return(call, B_NOT_SUPPORTED);
}


/*	#pragma mark - starting programs */


/*!	The r5run to start R5 programs with: $R5RUN (run-r5.sh sets a short
	link, so team args stay readable in 63 characters), else this one. */
static const char*
r5run_path(void)
{
	static char sPath[B_PATH_NAME_LENGTH];
	image_info info;
	int32 cookie = 0;
	const char* path = getenv("R5RUN");
	if (path != NULL && path[0] != '\0')
		return path;
	if (sPath[0] != '\0')
		return sPath;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		if (info.type == B_APP_IMAGE) {
			strlcpy(sPath, info.name, sizeof(sPath));
			break;
		}
	}
	return sPath;
}


/*!	Whether path is a 64-bit ELF file: a Renku program, started as it
	is rather than through r5run. */
static int
is_renku_program(const char* path)
{
	unsigned char header[5];
	int fd = open(path, O_RDONLY);
	ssize_t length;
	if (fd < 0)
		return 0;
	length = read(fd, header, sizeof(header));
	close(fd);
	return length == 5 && memcmp(header, "\177ELF", 4) == 0 && header[4] == 2;
}


/*!	The Renku path of R5's program: a path as it is (mapped), a bare name
	looked up in the R5 environment's PATH. */
static const char*
find_program(const char* program, char** env, char* buffer, size_t size)
{
	const char* paths = NULL;
	char candidate[B_PATH_NAME_LENGTH];
	struct stat st;
	int i;

	if (strchr(program, '/') != NULL)
		return map_path(program, buffer, size);
	for (i = 0; env != NULL && env[i] != NULL; i++) {
		if (strncmp(env[i], "PATH=", 5) == 0)
			paths = env[i] + 5;
	}
	if (paths == NULL)
		paths = "/bin";
	while (*paths != '\0') {
		size_t length = strcspn(paths, ":");
		const char* mapped;
		snprintf(candidate, sizeof(candidate), "%.*s/%s", (int)length,
			length > 0 ? paths : ".", program);
		mapped = map_path(candidate, buffer, size);
		if (stat(mapped, &st) == 0 && S_ISREG(st.st_mode)) {
			if (mapped != buffer)
				strlcpy(buffer, mapped, size);
			return buffer;
		}
		paths += length;
		if (*paths == ':')
			paths++;
	}
	return NULL;
}


/*!	Copies R5's string vector (count words, or up to its NULL if count
	< 0) into a malloc()ed host vector, after first empty slots. */
static char**
copy_vector(uint32 addr, int32 count, int first, int* _count)
{
	char** vector;
	int i, n = 0;
	if (addr != 0) {
		while ((count < 0 || n < count) && r5_in(addr + n * 4, 4)
			&& ((uint32*)r5_ptr(addr))[n] != 0)
			n++;
	}
	vector = (char**)calloc(first + n + 1, sizeof(char*));
	if (vector == NULL)
		return NULL;
	for (i = 0; i < n; i++) {
		char* string = (char*)malloc(B_PATH_NAME_LENGTH * 4);
		if (string == NULL || r5_string(((uint32*)r5_ptr(addr))[i], string,
				B_PATH_NAME_LENGTH * 4) == NULL) {
			free(string);
			string = strdup("");
		}
		vector[first + i] = string;
	}
	if (_count != NULL)
		*_count = first + n;
	return vector;
}


static void
free_vector(char** vector)
{
	int i;
	if (vector == NULL)
		return;
	for (i = 0; vector[i] != NULL; i++)
		free(vector[i]);
	free(vector);
}


/*!	The signal mask R5 code had when it trapped, without the trap signals:
	what a new program must start with (exec and load_image inherit the
	calling thread's mask, and inside the trap the trap signal is
	blocked). */
static void
trap_free_mask(r5_call* call, sigset_t* mask)
{
	static const int kTraps[] = { SIGILL, SIGSEGV, SIGBUS, SIGFPE, SIGTRAP };
	int i;
	if (call->context != NULL)
		*mask = ((ucontext_t*)call->context)->uc_sigmask;
	else
		sigprocmask(SIG_SETMASK, NULL, mask);
	for (i = 0; i < 5; i++)
		sigdelset(mask, kTraps[i]);
}


/*!	The host argv for R5's argv: { r5run, program's Renku path, args },
	or { program, args } for a Renku program. Returns argc or an error. */
static int
host_args(uint32 argvAddr, int32 argc, char** env, char*** _argv)
{
	char path[B_PATH_NAME_LENGTH];
	const char* program;
	char** argv;
	int count;

	argv = copy_vector(argvAddr, argc, 1, &count);
	if (argv == NULL)
		return B_NO_MEMORY;
	argv[0] = strdup(r5run_path());
	if (count < 2) {
		free_vector(argv);
		return B_BAD_VALUE;
	}
	program = find_program(argv[1], env, path, sizeof(path));
	if (program == NULL) {
		free_vector(argv);
		return B_ENTRY_NOT_FOUND;
	}
	free(argv[1]);
	argv[1] = strdup(program);
	if (is_renku_program(program)) {
		free(argv[0]);
		memmove(argv, argv + 1, count * sizeof(char*));
		count--;
	}
	*_argv = argv;
	return count;
}


/*	R5's Terminal starts its shell with load_image() and then puts it in a
	group of its own, but Renku's tty takes a foreground group only from
	its controlling process, so Ctrl+C reached nobody (shim/tty.c). So a
	program started while fd 0 is a tty that isn't ours gets
	R5RUN_SETSID=1: its r5run makes itself a session leader with that tty
	as its controlling tty and its group in the foreground, before R5 code
	runs (kobj_init()), and the parent's setpgid() for it is skipped.
	('pgid' on the tty is a no-op, x64/r5dev.c.) */
#define SETSID_VARIABLE	"R5RUN_SETSID=1"


static char**
add_setsid(char** env, int* added)
{
	char** bigger;
	int count = 0;
	*added = 0;
	if (!isatty(0) || tcgetsid(0) >= 0)
		return env;
	while (env[count] != NULL)
		count++;
	bigger = (char**)realloc(env, (count + 2) * sizeof(char*));
	if (bigger == NULL)
		return env;
	bigger[count] = strdup(SETSID_VARIABLE);
	bigger[count + 1] = NULL;
	*added = 1;
	return bigger;
}


static void
become_tty_session_leader(void)
{
	const char* name;
	char** entry;
	int fd;

	if (getenv("R5RUN_SETSID") == NULL)
		return;
	/* removed in place: R5's environ is this array */
	for (entry = environ; *entry != NULL; entry++) {
		if (strcmp(*entry, SETSID_VARIABLE) == 0) {
			do
				entry[0] = entry[1];
			while (*entry++ != NULL);
			break;
		}
	}
	if (setsid() < 0) {
		fprintf(stderr, "r5run: setsid: %s\n", strerror(errno));
		return;
	}
	if (ioctl(0, TIOCSCTTY, 0) < 0 && (name = ttyname(0)) != NULL) {
		/* a session leader's first tty open makes it the controlling tty */
		fd = open(name, O_RDWR);
		if (fd >= 0)
			close(fd);
	}
	if (tcsetpgrp(0, getpgrp()) < 0)
		fprintf(stderr, "r5run: tcsetpgrp: %s\n", strerror(errno));
}


/*!	The environment a new r5run (or Renku program) runs with: r5run's own
	(Renku's LIBRARY_PATH and so on; R5's would break Renku's
	runtime_loader), with the R5 team's environment added as R5ENV_<entry>,
	which the new r5run gives its R5 team. Frees r5env. */
static char**
host_env(char** r5env)
{
	char** env;
	int hostCount = 0, r5Count = 0, i, n = 0;
	for (i = 0; environ[i] != NULL; i++)
		hostCount++;
	while (r5env[r5Count] != NULL)
		r5Count++;
	env = (char**)calloc(hostCount + r5Count + 1, sizeof(char*));
	if (env == NULL) {
		free_vector(r5env);
		return NULL;
	}
	for (i = 0; i < hostCount; i++) {
		if (strncmp(environ[i], "R5ENV_", 6) != 0)
			env[n++] = strdup(environ[i]);
	}
	for (i = 0; i < r5Count; i++) {
		size_t length = strlen(r5env[i]) + 7;
		env[n] = (char*)malloc(length);
		if (env[n] != NULL)
			snprintf(env[n++], length, "R5ENV_%s", r5env[i]);
	}
	free_vector(r5env);
	return env;
}


static thread_id
start_program(r5_call* call, int32 argc, uint32 argvAddr, uint32 envAddr)
{
	char** env = copy_vector(envAddr, -1, 0, NULL);
	char** argv = NULL;
	sigset_t mask, old;
	thread_id thread;
	int count, session;

	if (env == NULL)
		return B_NO_MEMORY;
	count = host_args(argvAddr, argc, env, &argv);
	if (count < 0) {
		free_vector(env);
		return count;
	}
	env = host_env(env);
	if (env == NULL) {
		free_vector(argv);
		return B_NO_MEMORY;
	}
	env = add_setsid(env, &session);
	trap_free_mask(call, &mask);
	sigprocmask(SIG_SETMASK, &mask, &old);
	thread = load_image(count, (const char**)argv, (const char**)env);
	sigprocmask(SIG_SETMASK, &old, NULL);
	if (session && thread >= 0)
		sSessionChild = thread;
	free_vector(argv);
	free_vector(env);
	return thread;
}


/*!	R5's load_image(argc, argv, envp): a new r5run process for an R5
	program (one R5 team), suspended like R5's. */
KOBJ_CALL(load_image)
{
	r5_return(call, start_program(call, SARG(0), ARG(1), ARG(2)));
}


/*!	R5's load_image with an error message: Tracker uses it to explain why
	an app does not start, so a team that loads is killed again and only
	the reason for a failure, if any, goes into the buffer. */
KOBJ_CALL(_kload_image_etc_)
{
	thread_id thread = start_program(call, SARG(0), ARG(1), ARG(2));
	uint32 buffer = ARG(3), size = ARG(4);
	if (buffer != 0 && size > 0 && r5_out(buffer, size)) {
		if (thread < 0) {
			char name[B_PATH_NAME_LENGTH];
			uint32 argv0 = r5_in(ARG(1), 4) ? *(uint32*)PTR(1) : 0;
			snprintf((char*)r5_ptr(buffer), size, "%s: %s",
				r5_string(argv0, name, sizeof(name)) ?: "", strerror(thread));
		} else
			*(char*)r5_ptr(buffer) = '\0';
	}
	if (thread >= 0)
		kill_thread(thread);
	r5_return(call, thread);
}


/*!	R5's execve(argc, argv, envp) (argv[0] is the path): r5run for the
	program in place of this one. */
KOBJ_CALL(_kexec_image_)
{
	char** env = copy_vector(ARG(2), -1, 0, NULL);
	char** argv = NULL;
	sigset_t mask, old;
	int count;

	if (env == NULL) {
		r5_return(call, B_NO_MEMORY);
		return;
	}
	count = host_args(ARG(1), SARG(0), env, &argv);
	if (count < 0) {
		free_vector(env);
		r5_return(call, count);
		return;
	}
	env = host_env(env);
	if (env == NULL) {
		free_vector(argv);
		r5_return(call, B_NO_MEMORY);
		return;
	}
	trap_free_mask(call, &mask);
	sigprocmask(SIG_SETMASK, &mask, &old);
	execve(argv[0], argv, env);
	sigprocmask(SIG_SETMASK, &old, NULL);
	r5_return(call, errno);
	free_vector(argv);
	free_vector(env);
}


/*	#pragma mark - images */


/*!	R5's load_add_on(path, LIBRARY_PATH, ADDON_PATH): R5 libroot runs the
	init routines itself. */
KOBJ_CALL(_kload_add_on_)
{
	char name[B_PATH_NAME_LENGTH], buffer[B_PATH_NAME_LENGTH];
	if (r5_string(ARG(0), name, sizeof(name)) == NULL) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	r5_return(call, r5_load_add_on(map_path(name, buffer, sizeof(buffer))));
}


KOBJ_CALL(_kunload_add_on_)
{
	r5_return(call, r5_unload_add_on(SARG(0)));
}


KOBJ_CALL(get_image_symbol)
{
	char name[512];
	uint32 address = 0;
	status_t status;
	if (r5_string(ARG(1), name, sizeof(name)) == NULL
		|| !r5_out(ARG(3), sizeof(uint32))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	status = r5_image_symbol(SARG(0), name, SARG(2), &address);
	if (status == B_OK)
		*(uint32*)PTR(3) = address;
	r5_return(call, status);
}


/*!	(image, n, char* name, int32* nameLength, int32* type, void** location):
	*nameLength is the buffer's size on the way in. */
KOBJ_CALL(get_nth_image_symbol)
{
	char name[1024];
	int32 length, size, type;
	uint32 address;
	status_t status;
	if (!r5_out(ARG(3), 4) || !r5_out(ARG(4), 4) || !r5_out(ARG(5), 4)) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	size = *(int32*)PTR(3);
	if (size < 0 || (size > 0 && !r5_out(ARG(2), size))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	length = sizeof(name);
	status = r5_nth_image_symbol(SARG(0), SARG(1), name, &length, &type,
		&address);
	if (status == B_OK) {
		if (size > 0)
			strlcpy((char*)PTR(2), name, size);
		*(int32*)PTR(3) = length;
		*(int32*)PTR(4) = type;
		*(uint32*)PTR(5) = address;
	}
	r5_return(call, status);
}


/*!	Only this team's images: R5 images of other teams live in other
	r5run processes. */
KOBJ_CALL(_get_next_image_info)
{
	team_id team = SARG(0);
	if (ARG(3) < sizeof(r5_image_info) || !r5_out(ARG(1), sizeof(int32))
		|| !r5_out(ARG(2), sizeof(r5_image_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	if (team != B_CURRENT_TEAM && team != getpid()) {
		r5_return(call, kobj_is_r5_team(team) ? B_NOT_SUPPORTED
			: B_BAD_TEAM_ID);
		return;
	}
	r5_return(call, r5_get_image_info(-1, (int32_t*)PTR(1),
		(r5_image_info*)PTR(2)));
}


KOBJ_CALL(_get_image_info)
{
	int32 cookie = 0;
	if (ARG(2) < sizeof(r5_image_info)
		|| !r5_out(ARG(1), sizeof(r5_image_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	r5_return(call, r5_get_image_info(SARG(0), &cookie,
		(r5_image_info*)PTR(1)));
}


/*	#pragma mark - time */


/*!	R5's system_time() is userland: ((rdtsc + offset) * factor) >> 32, with
	the factor and offset this call gives. Renku's x86_64 one is
	(rdtsc * factor) >> 32 with the factor in the commpage's real time
	data, so R5 gets that factor and offset 0: both clocks are the same,
	in every team. Measured only if the commpage has none. */
static uint32
time_conversion_factor(void)
{
	if (__gCommPageAddress != NULL) {
		addr_t table = (addr_t)__gCommPageAddress;
		/* struct real_time_data: bigtime_t offset, uint32 factor */
		addr_t data = table + ((addr_t*)table)[2];
		uint32 factor = *(uint32*)(data + 8);
		if (factor != 0)
			return factor;
	}
	{
		uint64 tsc0 = __builtin_ia32_rdtsc(), tsc1;
		bigtime_t time0 = system_time(), time1;
		snooze(20000);
		tsc1 = __builtin_ia32_rdtsc();
		time1 = system_time();
		return (uint32)(((uint64)(time1 - time0) << 32) / (tsc1 - tsc0));
	}
}


KOBJ_CALL(_kget_system_time_parms_)
{
	if (r5_out(ARG(0), 4))
		*(uint32*)PTR(0) = time_conversion_factor();
	if (r5_out(ARG(1), 8))
		*(int64*)PTR(1) = 0;
	r5_return(call, B_OK);
}


KOBJ_CALL(real_time_clock)
{
	r5_return(call, real_time_clock());
}


KOBJ_CALL(real_time_clock_usecs)
{
	r5_return64(call, real_time_clock_usecs());
}


/*!	The R5 world never sets Renku's clock or time zone. */
KOBJ_CALL(set_real_time_clock)
{
	r5_return(call, B_NOT_ALLOWED);
}


KOBJ_CALL(_kset_tzspecs_)
{
	r5_return(call, B_OK);
}


KOBJ_CALL(_kset_tzfilename_)
{
	r5_return(call, B_OK);
}


/*!	R5's tzset() without $TZ: the zone's file name, such as
	"Europe/Berlin", which R5's libroot reads from its own time zone
	files. Renku's time zones have the same names. 0 on success. */
KOBJ_CALL(_kget_tzfilename_)
{
	char name[B_FILE_NAME_LENGTH];
	int32 offset;
	if (!r5_out(ARG(0), B_FILE_NAME_LENGTH)
		|| _kern_get_timezone(&offset, name, sizeof(name)) != B_OK
		|| name[0] == '\0') {
		r5_return(call, B_ERROR);
		return;
	}
	strlcpy((char*)PTR(0), name, B_FILE_NAME_LENGTH);
	r5_return(call, B_OK);
}


/*!	gettimeofday()'s time zone: (uint32 time, bool is_gmt, int32 minutes
	west, int32 dst). GMT, as Renku's clock is. */
KOBJ_CALL(_kget_rtc_info_)
{
	uint32* info = (uint32*)PTR(0);
	if (!r5_out(ARG(0), 16)) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	info[0] = real_time_clock();
	info[1] = 1;
	info[2] = 0;
	info[3] = 0;
	r5_return(call, B_OK);
}


KOBJ_CALL(snooze)
{
	r5_return(call, snooze(ARG64(0)));
}


KOBJ_CALL(snooze_until)
{
	r5_return(call, snooze_until(ARG64(0), B_SYSTEM_TIMEBASE));
}


KOBJ_CALL(set_alarm)
{
	r5_return64(call, set_alarm(ARG64(0), ARG(2)));
}


/*	#pragma mark - signals */


/* R5's struct sigaction: handler, sigset_t (32 bits), flags, userdata */
typedef struct {
	uint32	handler;
	uint32	mask;
	uint32	flags;
	uint32	userdata;
} r5_sigaction;

#define R5_SIGNALS	32
static r5_sigaction sActions[R5_SIGNALS + 1];
static int32 sActionsLock;


static int
is_trap_signal(int sig)
{
	return sig == SIGILL || sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE
		|| sig == SIGTRAP;
}


static void
lock_actions(void)
{
	while (atomic_test_and_set(&sActionsLock, 1, 0) != 0)
		snooze(10);
}


static void
unlock_actions(void)
{
	atomic_set(&sActionsLock, 0);
}


uint32_t
r5_signal_handler(int sig, uint32_t* flags, uint32_t* userData)
{
	r5_sigaction action;
	if (sig < 1 || sig > R5_SIGNALS)
		return 0;
	lock_actions();
	action = sActions[sig];
	if ((action.flags & SA_RESETHAND) != 0 && action.handler > 1)
		sActions[sig].handler = 0;
	unlock_actions();
	if (flags != NULL)
		*flags = action.flags;
	if (userData != NULL)
		*userData = action.userdata;
	return action.handler;
}


/*!	R5's sigaction. The host action follows it: R5 handlers run through
	core's r5_host_signal(); the trap signals stay core's. */
KOBJ_CALL(__sigaction)
{
	int sig = SARG(0);
	r5_sigaction action, old;
	struct sigaction host;

	if (sig < 1 || sig > R5_SIGNALS
		|| (ARG(1) != 0 && (sig == SIGKILL || sig == SIGSTOP))
		|| (ARG(1) != 0 && !r5_in(ARG(1), sizeof(action)))
		|| (ARG(2) != 0 && !r5_out(ARG(2), sizeof(old)))) {
		r5_return(call, EINVAL);
		return;
	}
	if (ARG(1) != 0)
		memcpy(&action, PTR(1), sizeof(action));
	lock_actions();
	old = sActions[sig];
	if (ARG(1) != 0)
		sActions[sig] = action;
	unlock_actions();
	if (ARG(2) != 0)
		memcpy(PTR(2), &old, sizeof(old));
	if (ARG(1) == 0 || is_trap_signal(sig)) {
		r5_return(call, 0);
		return;
	}

	memset(&host, 0, sizeof(host));
	host.sa_mask = action.mask;
	if (action.handler == 0 || action.handler == 1) {
		host.sa_handler = action.handler == 0 ? SIG_DFL : SIG_IGN;
		host.sa_flags = action.flags & (SA_NOCLDSTOP | SA_NOCLDWAIT);
	} else if (r5_host_signal != NULL) {
		host.sa_sigaction
			= (void (*)(int, siginfo_t*, void*))r5_host_signal;
		host.sa_flags = SA_SIGINFO | SA_ONSTACK | (action.flags
			& (SA_NOCLDSTOP | SA_NOCLDWAIT | SA_RESETHAND | SA_NODEFER
				| SA_RESTART));
	} else {
		r5_return(call, 0);
		return;
	}
	r5_return(call, sigaction(sig, &host, NULL) == 0 ? 0 : errno);
}


/*!	R5's mask lives in the trap's saved context: changing the current mask
	would be undone when the trap returns. */
static sigset_t*
r5_mask(r5_call* call, sigset_t* fallback)
{
	if (call->context != NULL)
		return &((ucontext_t*)call->context)->uc_sigmask;
	sigprocmask(SIG_SETMASK, NULL, fallback);
	return fallback;
}


KOBJ_CALL(sigprocmask)
{
	sigset_t fallback, *mask = r5_mask(call, &fallback);
	sigset_t set;
	int i;

	if (ARG(2) != 0) {
		if (!r5_out(ARG(2), 4)) {
			r5_return(call, EINVAL);
			return;
		}
		*(uint32*)PTR(2) = (uint32)*mask;
	}
	if (ARG(1) != 0) {
		if (!r5_in(ARG(1), 4)) {
			r5_return(call, EINVAL);
			return;
		}
		set = *(uint32*)PTR(1);
		switch (ARG(0)) {
			case SIG_BLOCK:
				*mask |= set;
				break;
			case SIG_UNBLOCK:
				*mask &= ~set;
				break;
			case SIG_SETMASK:
				*mask = (*mask & ~(sigset_t)0xffffffff) | set;
				break;
			default:
				r5_return(call, EINVAL);
				return;
		}
		for (i = 1; i <= R5_SIGNALS; i++) {
			if (is_trap_signal(i) || i == SIGKILL || i == SIGSTOP)
				sigdelset(mask, i);
		}
		if (call->context == NULL)
			sigprocmask(SIG_SETMASK, mask, NULL);
	}
	r5_return(call, 0);
}


KOBJ_CALL(sigpending)
{
	sigset_t set;
	if (!r5_out(ARG(0), 4)) {
		r5_return(call, EINVAL);
		return;
	}
	sigpending(&set);
	*(uint32*)PTR(0) = (uint32)set;
	r5_return(call, 0);
}


KOBJ_CALL(__sigsuspend)
{
	sigset_t set = 0;
	int i;
	if (ARG(0) != 0 && r5_in(ARG(0), 4))
		set = *(uint32*)PTR(0);
	for (i = 1; i <= R5_SIGNALS; i++) {
		if (is_trap_signal(i))
			sigdelset(&set, i);
	}
	sigsuspend(&set);
	r5_return(call, EINTR);
}


/*!	R5's kill(pid, sig). For R5 code getpid() is a thread id, so pid may be
	one (R5's kill took threads too). A pid of 0 or below means process
	groups, which include Renku's shell that started the R5 world: only the
	team's own group may be signalled. */
KOBJ_CALL(__kill)
{
	pid_t pid = SARG(0);
	int sig = SARG(1);
	team_info team;

	if (sig != 0 && (pid <= 0 ? pid != -getpid()
			: !kobj_may_touch_thread(pid, "kill"))) {
		if (pid <= 0)
			fprintf(stderr, "r5run: kill(%ld) refused\n", (long)pid);
		r5_return(call, EPERM);
		return;
	}
	if (sig > 0 && sig <= R5_SIGNALS && !is_trap_signal(sig)
		&& (pid == getpid() || pid == find_thread(NULL))) {
		/* To ourselves: sent now, it would arrive in r5run's code and be
		   lost for R5. Blocked until the trap returns, it arrives in R5's
		   (the mask the trap returns with doesn't have it unless R5 blocks
		   it itself). */
		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, sig);
		sigprocmask(SIG_BLOCK, &set, NULL);
	}
	if (pid > 0 && get_team_info(pid, &team) != B_OK) {
		r5_return(call, send_signal(pid, sig) == 0 ? 0 : errno);
		return;
	}
	r5_return(call, kill(pid, sig) == 0 ? 0 : errno);
}


KOBJ_CALL(set_signal_stack)
{
	/* core gives every thread its own alternate stack */
	r5_return(call, B_OK);
}


KOBJ_CALL(copy_sighandlers)
{
	r5_return(call, B_OK);
}


KOBJ_CALL(_ksigactionvec_)
{
	/* only R5's libnet used it; the R5 world uses another network */
	r5_return(call, B_NOT_SUPPORTED);
}


/*	#pragma mark - debugging */


/*!	R5 code calling debugger() (libmidi2: "fRefCount is -1 in
	BMidiEndpoint destructor"): R5's debug_server showed its "crashed"
	alert and the team went away. Here it gets core's crash report, and
	with the app_server or the registrar the R5 world ends. */
KOBJ_CALL(_debugger)
{
	char message[256], why[300];
	snprintf(why, sizeof(why), "debugger(\"%s\")",
		r5_string(ARG(0), message, sizeof(message)) ?: "");
	r5_crash(why, call->context);
}


KOBJ_CALL(disable_debugger)
{
	r5_return(call, 0);
}


KOBJ_CALL(install_default_debugger)
{
	r5_return(call, B_NOT_SUPPORTED);
}


KOBJ_CALL(install_team_debugger)
{
	r5_return(call, B_NOT_SUPPORTED);
}


KOBJ_CALL(remove_team_debugger)
{
	r5_return(call, B_NOT_SUPPORTED);
}


KOBJ_CALL(debug_thread)
{
	r5_return(call, B_NOT_SUPPORTED);
}


/*!	Kernel dprintf: R5 servers' debug output goes to their log. */
KOBJ_CALL(_kdprintf_)
{
	char text[1024];
	if (r5_string(ARG(0), text, sizeof(text)) != NULL)
		fprintf(stderr, "R5 dprintf: %s", text);
	r5_return(call, B_OK);
}


KOBJ_CALL(_kset_dprintf_enabled_)
{
	r5_return(call, B_OK);
}


/*	#pragma mark - the machine */


KOBJ_CALL(_get_system_info)
{
	r5_system_info* r5 = (r5_system_info*)PTR(0);
	system_info info;
	cpu_info cpus[8];
	uint32 count, i;

	if (ARG(1) < sizeof(r5_system_info)
		|| !r5_out(ARG(0), sizeof(r5_system_info))) {
		r5_return(call, B_BAD_VALUE);
		return;
	}
	get_system_info(&info);
	memset(r5, 0, sizeof(*r5));
	r5->boot_time = info.boot_time;
	count = info.cpu_count < 8 ? info.cpu_count : 8;
	r5->cpu_count = count;
	/* 0, not an Intel or AMD type: with those, R5's _init_fast_syscall
	   makes find_thread(NULL) use sysenter or syscall, which compatibility
	   mode can't take; with 0 it uses int $0x26 (core). */
	r5->cpu_type = 0;
	if (get_cpu_info(0, count, cpus) == B_OK) {
		for (i = 0; i < count; i++)
			r5->cpu_active_time[i] = cpus[i].active_time;
		r5->cpu_clock_speed = cpus[0].current_frequency;
	}
	r5->bus_clock_speed = 100000000;
	r5->platform_type = 2;		/* B_AT_CLONE_PLATFORM */
	r5->max_pages = info.max_pages > 0x7fffffff ? 0x7fffffff : info.max_pages;
	r5->used_pages = info.used_pages > 0x7fffffff ? 0x7fffffff
		: info.used_pages;
	r5->page_faults = info.page_faults;
	r5->max_sems = info.max_sems;
	r5->used_sems = info.used_sems;
	r5->max_ports = info.max_ports;
	r5->used_ports = info.used_ports;
	r5->max_threads = info.max_threads;
	r5->used_threads = info.used_threads;
	r5->max_teams = info.max_teams;
	r5->used_teams = info.used_teams;
	strlcpy(r5->kernel_name, "kernel_intel", sizeof(r5->kernel_name));
	strlcpy(r5->kernel_build_date, info.kernel_build_date,
		sizeof(r5->kernel_build_date));
	strlcpy(r5->kernel_build_time, info.kernel_build_time,
		sizeof(r5->kernel_build_time));
	r5->kernel_version = info.kernel_version;
	r5_return(call, B_OK);
}


KOBJ_CALL(is_computer_on)
{
	r5_return(call, 1);
}


/*!	Returns a double in st(0) on R5; the trap can only set eax, so R5 code
	gets whatever st(0) held. */
KOBJ_CALL(is_computer_on_fire)
{
	/* R5 returns a double, in st(0) */
	call->set_st0 = 1;
	call->st0 = 0;
	r5_return(call, 0);
}


KOBJ_CALL(_kget_cpu_state_)
{
	system_info info;
	get_system_info(&info);
	r5_return(call, ARG(0) < info.cpu_count ? 1 : 0);
}


KOBJ_CALL(_kset_cpu_state_)
{
	r5_return(call, B_NOT_ALLOWED);
}


KOBJ_CALL(_kshutdown_)
{
	kobj_shutdown(ARG(0) & 0xff);
}


/*!	APM: the registrar asks it to power the machine off (2). That is
	Renku's business, not the R5 world's. */
KOBJ_CALL(_kapm_control_)
{
	fprintf(stderr, "r5run: ignoring APM request %lu\n",
		(unsigned long)ARG(0));
	r5_return(call, B_ERROR);
}


/*!	The R5 world never runs in safe mode. */
KOBJ_CALL(_kget_safemode_option_)
{
	r5_return(call, B_ENTRY_NOT_FOUND);
}


/*!	R5's generic syscall: the only user, app_server, sets the kernel
	debugger frame buffer (call 2). */
KOBJ_CALL(_kgeneric_syscall_)
{
	r5_return(call, B_OK);
}


/*!	The boot loader's frame buffer: there is none, so the app_server scans
	/dev/graphics instead of using its stub driver. */
KOBJ_CALL(_kget_default_screen_info_)
{
	r5_return(call, B_ERROR);
}


KOBJ_CALL(read_config_item)
{
	r5_return(call, B_NOT_SUPPORTED);
}

KOBJ_CALL(start_event_log)
{
	r5_return(call, B_NOT_SUPPORTED);
}

KOBJ_CALL(stop_event_log)
{
	r5_return(call, B_NOT_SUPPORTED);
}

KOBJ_CALL(waiton)
{
	r5_return(call, B_NOT_SUPPORTED);
}

KOBJ_CALL(_ksyslog_initialize_)
{
	r5_return(call, B_OK);
}

KOBJ_CALL(_kstrace_init_)
{
	r5_return(call, B_NOT_SUPPORTED);
}

KOBJ_CALL(_kgrant_)
{
	r5_return(call, B_NOT_SUPPORTED);
}


/*	#pragma mark - start-up */


/*!	Before any R5 code or image: r5host's frame buffer and the kernel area
	pool go to their fixed addresses before R5 areas can take them. */
static void __attribute__((constructor))
kobj_init(void)
{
	/* Started in R5_ROOT (run-r5.sh does), which is R5's /boot: R5 sees
	   Renku's /boot as its /boot (fs), and getcwd() finds no name for
	   R5_ROOT itself. Without a cwd, BApplication sends B_ARGV_RECEIVED
	   without "cwd", and R5's Tracker ignores it. */
	{
		const char* root = getenv("R5_ROOT");
		struct stat here, rootStat;
		if (root == NULL || root[0] == '\0')
			root = "/boot/r5";
		if (stat(".", &here) == 0 && stat(root, &rootStat) == 0
			&& here.st_dev == rootStat.st_dev
			&& here.st_ino == rootStat.st_ino)
			chdir("/boot");
	}
	become_tty_session_leader();
	if (r5_map_frame_buffer != NULL)
		r5_map_frame_buffer();
	kobj_karea_init();
}
