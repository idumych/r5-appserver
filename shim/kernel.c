/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5 private kernel calls other than the VFS ones (vfs.c), done on Renku.
 *
 * The signatures come from the R5 binaries' call sites (gcc 2.95, arguments
 * pushed right to left, a bool as one 32-bit slot):
 *   app_server sam_thread_setR:     _kmap_pages_(address, size)
 *   libmedia realtime init:         _kmap_pages_(address, size),
 *                                   _klock_memory_(address, size, flags)
 *   app_server SetMode:             _kgeneric_syscall_(2, buffer, 0x1c)
 *   app_server PickDevice:          _kget_default_screen_info_(info[28])
 *   input_server InputServer():     _kget_safemode_option_(name, buf, &len)
 *   registrar MessageReceived:      _kapm_control_(2)
 *   registrar TShutdownWindow:      _kshutdown_(bool reboot), never returns
 *   libtracker LoaderErrorDetails:  _kload_image_etc_(argc, argv, env,
 *                                   errorBuffer, bufferSize)
 *   libnet (R5's, not used here):   _ksigactionvec_, _wprintf(format, ...)
 *   libatalk:                       _any_socket_open, _any_socket_get_trans
 */

#include <OS.h>
#include <image.h>
#include <fs_info.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/stat.h>

#include "r5shim.h"
#include "../accelerant/r5host_shared.h"


extern char** environ;


/*!	Commits the pages of [address, address + size): R5's app_server and
	libmedia call it so a thread's stack is in memory before it runs at
	real-time priority. Renku faults pages in on demand; touching them
	does the same now.
*/
status_t
_kmap_pages_(void* address, size_t size)
{
	volatile const uint8* page = (const uint8*)
		((addr_t)address & ~(addr_t)(B_PAGE_SIZE - 1));
	const uint8* end = (const uint8*)address + size;

	for (; (const uint8*)page < end; page += B_PAGE_SIZE)
		(void)*page;
	return B_OK;
}


/*!	Wires memory, for R5 libmedia's real-time threads. Renku has no user
	lock_memory(); mlock() does the same (the flags only matter in drivers).
*/
status_t
_klock_memory_(void* address, size_t size, uint32 flags)
{
	return mlock(address, size) == 0 ? B_OK : errno;
}


/*!	R5's generic syscall. The only user, app_server, sets the kernel debugger
	frame buffer (call 2); the R5 world has no kernel of its own.
*/
status_t
_kgeneric_syscall_(uint32 call, void* buffer, size_t size)
{
	return B_OK;
}


/*!	Kernel dprintf: R5 servers' debug output goes to their log (stderr). */
void
_kdprintf_(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	fputs("R5 dprintf: ", stderr);
	vfprintf(stderr, format, args);
	va_end(args);
}


/*!	R5 libnet's debug printf. Returns 1, like R5's. */
int
_wprintf(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	return 1;
}


/*!	The boot loader's frame buffer. There is none in the R5 world, so the
	app_server scans /dev/graphics instead of using its stub driver.
*/
status_t
_kget_default_screen_info_(void* info)
{
	return B_ERROR;
}


/*!	The R5 world never runs in safe mode. */
status_t
_kget_safemode_option_(const char* name, char* buffer, size_t* _length)
{
	return B_ENTRY_NOT_FOUND;
}


/*!	APM: the registrar asks it to power the machine off (2). That is Renku's
	business, not the R5 world's.
*/
status_t
_kapm_control_(uint32 op)
{
	fprintf(stderr, "r5shim: ignoring APM request %lu\n", (unsigned long)op);
	return B_ERROR;
}


static status_t real_kill_team(team_id team);
static status_t real_next_team_info(int32* cookie, team_info* info,
	size_t size);


static bool
is_r5_team(team_id team)
{
	image_info info;
	int32 cookie = 0;

	while (get_next_image_info(team, &cookie, &info) == B_OK) {
		if (strstr(info.name, "libr5shim.so") != NULL)
			return true;
	}
	return false;
}


static bool
is_r5_host(const team_info* info)
{
	const char* name = strrchr(info->args, '/');
	name = name != NULL ? name + 1 : info->args;
	if (strncmp(name, "r5host", 6) != 0 && strncmp(name, "r5audio", 7) != 0)
		return false;
	name += name[2] == 'h' ? 6 : 7;
	return *name == '\0' || *name == ' ';
}


/*!	R5's shutdown: ends the R5 world, never Renku. Kills every team running
	with this shim, the r5host window and r5audio. On reboot, starts R5_BOOT (set by
	run-r5.sh) again. Does not return.
*/
status_t
_kshutdown_(bool reboot)
{
	team_id self = getpid();
	const char* boot = getenv("R5_BOOT");
	team_info info;
	int32 cookie = 0;
	pid_t child = -1;
	int execed[2];

	fprintf(stderr, "r5shim: R5 %s\n", reboot ? "restart" : "shutdown");
	/* The child runs this shim until it execs, so it is waited for: a pipe
	   that closes on exec tells when. */
	if (reboot && boot != NULL && pipe(execed) == 0
		&& (child = fork()) == 0) {
		char command[B_PATH_NAME_LENGTH + 32];
		int fd;
		setsid();
		for (fd = 3; fd < 256; fd++) {
			if (fd != execed[1])
				close(fd);
		}
		fcntl(execed[1], F_SETFD, FD_CLOEXEC);
		/* The new world must not inherit the old one's shim. */
		unsetenv("LD_PRELOAD");
		snprintf(command, sizeof(command), "sleep 3; exec /bin/sh '%s'", boot);
		{
			/* Renku's sh, not R5's: past the shim's exec wrappers. */
			char* argv[] = { "sh", "-c", command, NULL };
			int (*realExecve)(const char*, char* const[], char* const[])
				= (int (*)(const char*, char* const[], char* const[]))
					dlsym(RTLD_NEXT, "execve");
			if (realExecve != NULL)
				realExecve("/bin/sh", argv, environ);
		}
		_exit(1);
	}
	if (child > 0) {
		char c;
		close(execed[1]);
		while (read(execed[0], &c, 1) > 0)
			;
		close(execed[0]);
	}

	/* All teams, with r5host, not only those _get_next_team_info() shows. */
	while (real_next_team_info(&cookie, &info, sizeof(info)) == B_OK) {
		if (info.team != self && info.team != child
			&& (is_r5_team(info.team) || is_r5_host(&info)))
			real_kill_team(info.team);
	}
	real_kill_team(self);
	for (;;)
		snooze(1000000);
	return B_ERROR;
}


/*!	R5's load_image with an error message: Tracker uses it to explain why an
	app does not start, so a team that loads is killed again
	and only the reason for a failure, if any, goes into errorBuffer.
*/
thread_id
_kload_image_etc_(int32 argc, const char** argv, const char** env,
	char* errorBuffer, size_t bufferSize)
{
	thread_id thread = load_image(argc, argv,
		env != NULL ? env : (const char**)environ);
	if (errorBuffer != NULL && bufferSize > 0) {
		if (thread < 0) {
			snprintf(errorBuffer, bufferSize, "%s: %s",
				argc > 0 ? argv[0] : "", strerror(thread));
		} else
			errorBuffer[0] = '\0';
	}
	if (thread >= 0)
		kill_thread(thread);
	return thread;
}


/*!	R5 libnet's sigaction syscall. Only R5's libnet imports it, and the R5
	world uses Renku's libnet instead.
*/
status_t
_ksigactionvec_(void)
{
	return B_NOT_SUPPORTED;
}


/*!	R5 libnet's socket internals, imported only by libatalk (AppleTalk),
	which Renku's libnet cannot back.
*/
int
_any_socket_open(void)
{
	errno = B_NOT_SUPPORTED;
	return -1;
}


int
_any_socket_get_trans(void)
{
	errno = B_NOT_SUPPORTED;
	return -1;
}


/*	#pragma mark - areas */


/*!	R5 put user areas up to 0xe0000000; Renku's 32-bit kernel starts at
	0x80000000. R5 libbe clones the app_server's heaps with B_BASE_ADDRESS
	hints of 0xd0000000, 0xde000000 and 0xdf000000, which Renku refuses.
	Such hints move down by 0x80000000 (0x50000000, 0x5e000000,
	0x5f000000; nothing else lives there, and karea.c's pool starts at
	0x60000000). The room matters: the app_server grows an app's heap with
	resize_area, which fails when the app's clone can't grow in place; an
	anywhere clone sat among the libraries and stopped at about 1.4 MB, so
	SoundRecorder's bitmaps got no memory. libbe keeps the address it gets.
*/
static uint32
r5_address_spec(void** address, uint32 spec)
{
	if (spec == B_BASE_ADDRESS && address != NULL
		&& (addr_t)*address >= 0x80000000) {
		if ((addr_t)*address >= 0xe0000000)
			return B_ANY_ADDRESS;
		*address = (void*)((addr_t)*address - 0x80000000);
	}
	return spec;
}


area_id
clone_area(const char* name, void** address, uint32 spec, uint32 protection,
	area_id source)
{
	static area_id (*real)(const char*, void**, uint32, uint32, area_id);
	area_id area;
	if (real == NULL) {
		real = (area_id (*)(const char*, void**, uint32, uint32, area_id))
			dlsym(RTLD_NEXT, "clone_area");
	}
	area = real(name, address, r5_address_spec(address, spec), protection,
		source);
	if (area < 0)
		fprintf(stderr, "r5shim: clone_area %s from %ld: %s\n", name,
			(long)source, strerror(area));
	return area;
}


/*!	R5 libmedia's B_ANY_KERNEL_ADDRESS areas come from a pool that every R5
	team maps at the same address (karea.c). */
area_id r5_kernel_area(const char* name, void** address, size_t size);


area_id
create_area(const char* name, void** address, uint32 spec, size_t size,
	uint32 lock, uint32 protection)
{
	static area_id (*real)(const char*, void**, uint32, size_t, uint32,
		uint32);
	if (spec == B_ANY_KERNEL_ADDRESS)
		return r5_kernel_area(name, address, size);
	if (real == NULL) {
		real = (area_id (*)(const char*, void**, uint32, size_t, uint32,
			uint32))dlsym(RTLD_NEXT, "create_area");
	}
	return real(name, address, r5_address_spec(address, spec), size, lock,
		protection);
}


/*	#pragma mark - volumes */


/*!	R5's registrar unmounts every volume when the R5 world shuts down. The
	volumes are Renku's, so the R5 world may neither unmount nor mount any.
*/
int
unmount(const char* path)
{
	fprintf(stderr, "r5shim: not unmounting %s\n", path);
	errno = B_NOT_ALLOWED;
	return -1;
}


int
mount(const char* filesystem, const char* where, const char* device,
	ulong flags, void* parameters, size_t length)
{
	fprintf(stderr, "r5shim: not mounting %s at %s\n", device, where);
	errno = B_NOT_ALLOWED;
	return -1;
}


/*	#pragma mark - teams */


/*!	R5's registrar kills every team left over at shutdown, and any R5 app
	may kill or signal a team or thread by id. All teams on the machine are
	visible to the R5 world, so only R5 teams (those running this shim) may
	be killed or signalled from it.
*/
static bool
may_kill_team(team_id team, const char* what)
{
	if (team == getpid() || is_r5_team(team))
		return true;
	fprintf(stderr, "r5shim: %s of Renku team %ld refused\n", what,
		(long)team);
	return false;
}


static bool
may_kill_thread(thread_id thread, const char* what)
{
	thread_info info;
	if (get_thread_info(thread, &info) != B_OK)
		return true;
	return may_kill_team(info.team, what);
}


static status_t
real_kill_team(team_id team)
{
	static status_t (*real)(team_id);
	if (real == NULL)
		real = (status_t (*)(team_id))dlsym(RTLD_NEXT, "kill_team");
	return real(team);
}


status_t
kill_team(team_id team)
{
	if (!may_kill_team(team, "kill_team"))
		return B_NOT_ALLOWED;
	return real_kill_team(team);
}


status_t
kill_thread(thread_id thread)
{
	static status_t (*real)(thread_id);
	if (!may_kill_thread(thread, "kill_thread"))
		return B_NOT_ALLOWED;
	if (real == NULL)
		real = (status_t (*)(thread_id))dlsym(RTLD_NEXT, "kill_thread");
	return real(thread);
}


int
send_signal(thread_id thread, unsigned int signal)
{
	static int (*real)(thread_id, unsigned int);
	if (signal != 0 && !may_kill_thread(thread, "send_signal")) {
		errno = EPERM;
		return -1;
	}
	if (real == NULL)
		real = (int (*)(thread_id, unsigned int))dlsym(RTLD_NEXT, "send_signal");
	return real(thread, signal);
}


/*!	A pid of 0 or below means process groups, which include Renku's shell
	that started the R5 world, so those signals are refused too.
*/
int
kill(pid_t pid, int signal)
{
	static int (*real)(pid_t, int);
	/* For R5 code getpid() is a thread id (apps.c), so pid may be one. */
	if (signal != 0 && (pid <= 0 ? pid != -getpid()
			: !may_kill_thread(pid, "kill"))) {
		if (pid <= 0)
			fprintf(stderr, "r5shim: kill(%ld) refused\n", (long)pid);
		errno = EPERM;
		return -1;
	}
	if (pid > 0) {
		/* Renku's kill() takes only teams; R5's took threads too. */
		team_info team;
		thread_info thread;
		if (get_team_info(pid, &team) != B_OK
			&& get_thread_info(pid, &thread) == B_OK)
			return send_signal(pid, signal);
	}
	if (real == NULL)
		real = (int (*)(pid_t, int))dlsym(RTLD_NEXT, "kill");
	return real(pid, signal);
}


/*!	Suspending or reprioritizing a Renku thread, or deleting a Renku port
	or semaphore, would hurt Renku programs; Renku allows all of them
	across teams. */
status_t
suspend_thread(thread_id thread)
{
	static status_t (*real)(thread_id);
	if (!may_kill_thread(thread, "suspend_thread"))
		return B_NOT_ALLOWED;
	if (real == NULL)
		real = (status_t (*)(thread_id))dlsym(RTLD_NEXT, "suspend_thread");
	return real(thread);
}


status_t
set_thread_priority(thread_id thread, int32 priority)
{
	static status_t (*real)(thread_id, int32);
	if (!may_kill_thread(thread, "set_thread_priority"))
		return B_NOT_ALLOWED;
	if (real == NULL) {
		real = (status_t (*)(thread_id, int32))dlsym(RTLD_NEXT,
			"set_thread_priority");
	}
	return real(thread, priority);
}


status_t
delete_port(port_id port)
{
	static status_t (*real)(port_id);
	port_info info;
	if (get_port_info(port, &info) == B_OK
		&& !may_kill_team(info.team, "delete_port"))
		return B_NOT_ALLOWED;
	if (real == NULL)
		real = (status_t (*)(port_id))dlsym(RTLD_NEXT, "delete_port");
	return real(port);
}


status_t
delete_sem(sem_id sem)
{
	static status_t (*real)(sem_id);
	sem_info info;
	if (get_sem_info(sem, &info) == B_OK
		&& !may_kill_team(info.team, "delete_sem"))
		return B_NOT_ALLOWED;
	if (real == NULL)
		real = (status_t (*)(sem_id))dlsym(RTLD_NEXT, "delete_sem");
	return real(sem);
}


/*!	The R5 world sees only its own teams: R5's registrar signals every team
	it finds at shutdown until it is gone, and Renku's never go.
*/
static status_t
real_next_team_info(int32* cookie, team_info* info, size_t size)
{
	static status_t (*real)(int32*, team_info*, size_t);
	if (real == NULL) {
		real = (status_t (*)(int32*, team_info*, size_t))
			dlsym(RTLD_NEXT, "_get_next_team_info");
	}
	return real(cookie, info, size);
}


status_t
_get_next_team_info(int32* cookie, team_info* info, size_t size)
{
	status_t status;
	while ((status = real_next_team_info(cookie, info, size)) == B_OK) {
		if (info->team == getpid() || is_r5_team(info->team))
			break;
	}
	return status;
}


/*	#pragma mark - crashes */


/*!	Writes "image + offset" for address, or the bare address. */
static void
print_address(FILE* out, addr_t address)
{
	image_info image;
	int32 cookie = 0;

	while (get_next_image_info(0, &cookie, &image) == B_OK) {
		addr_t text = (addr_t)image.text;
		if (address >= text && address < text + image.text_size) {
			const char* name = strrchr(image.name, '/');
			fprintf(out, "  %#010lx  %s + %#lx\n", (unsigned long)address,
				name != NULL ? name + 1 : image.name,
				(unsigned long)(address - text));
			return;
		}
	}
	fprintf(out, "  %#010lx\n", (unsigned long)address);
}


static bool
readable(addr_t address)
{
	area_info info;
	area_id area = area_for((void*)address);
	return area >= 0 && get_area_info(area, &info) == B_OK
		&& (info.protection & B_READ_AREA) != 0
		&& address + 8 <= (addr_t)info.address + info.size;
}


static void
print_stack(FILE* out, addr_t frame)
{
	int depth;
	for (depth = 0; depth < 64 && frame != 0 && readable(frame); depth++) {
		addr_t next = ((addr_t*)frame)[0];
		addr_t returnAddress = ((addr_t*)frame)[1];
		if (returnAddress == 0)
			break;
		print_address(out, returnAddress);
		if (next <= frame)
			break;
		frame = next;
	}
}


/*!	The program's name, from the team's args, in buffer. */
static const char*
program_name(char* buffer, size_t size)
{
	team_info team;
	const char* program;
	char* space;

	get_team_info(B_CURRENT_TEAM, &team);
	program = strrchr(team.args, '/');
	program = program != NULL ? program + 1 : team.args;
	strlcpy(buffer, program, size);
	space = strchr(buffer, ' ');
	if (space != NULL)
		*space = '\0';
	return buffer;
}


/*!	After a crash report: the team goes away, and with the app_server or the
	registrar the whole R5 world. */
static void
end_crashed_team(const char* program)
{
	if (strcmp(program, "app_server") == 0
		|| strcmp(program, "registrar") == 0) {
		fprintf(stderr, "r5shim: the R5 world cannot go on without %s\n",
			program);
		_kshutdown_(false);
	}
	real_kill_team(getpid());
}


static void
write_report(FILE* out, const char* program, int signal, void* faultAddress,
	const ucontext_t* context)
{
	thread_info thread;
	addr_t frame = context->uc_mcontext.ebp;

	get_thread_info(find_thread(NULL), &thread);
	fprintf(out, "%s (team %ld), thread %ld \"%s\": signal %d (%s) at %p\n",
		program, (long)getpid(), (long)thread.thread, thread.name, signal,
		strsignal(signal), faultAddress);
	fprintf(out, "eip %#lx esp %#lx ebp %#lx eax %#lx ebx %#lx ecx %#lx "
		"edx %#lx esi %#lx edi %#lx\nstack:\n",
		context->uc_mcontext.eip, context->uc_mcontext.esp, frame,
		context->uc_mcontext.eax, context->uc_mcontext.ebx,
		context->uc_mcontext.ecx, context->uc_mcontext.edx,
		context->uc_mcontext.esi, context->uc_mcontext.edi);
	print_address(out, context->uc_mcontext.eip);
	print_stack(out, frame);
}


/*!	A crash in an R5 program: no Renku Debugger alert (the debug_server is
	only called for signals without a handler). The report goes to
	/tmp/r5/crash-<program>-<team>.log and the program's log, then the team
	goes away. Without the app_server or the registrar the R5 world cannot
	go on, so their crash ends the world.
*/
static void
crash_handler(int signal, siginfo_t* info, void* _context)
{
	static int32 sCrashing = 0;
	char path[B_PATH_NAME_LENGTH];
	char name[B_OS_NAME_LENGTH];
	const char* program;
	FILE* out;

	if (atomic_add(&sCrashing, 1) > 0) {
		/* another thread crashed while reporting */
		for (;;)
			snooze(1000000);
	}

	program = program_name(name, sizeof(name));

	mkdir("/tmp/r5", 0755);
	snprintf(path, sizeof(path), "/tmp/r5/crash-%s-%ld.log", program,
		(long)getpid());
	out = fopen(path, "w");
	if (out != NULL) {
		write_report(out, program, signal, info->si_addr, _context);
		fclose(out);
	}
	fprintf(stderr, "r5shim: crashed, report in %s\n", path);
	write_report(stderr, program, signal, info->si_addr, _context);
	end_crashed_team(program);
}


/*!	R5 code calling debugger() itself (libmidi2: "fRefCount is -1 in
	BMidiEndpoint destructor"). With no debugger running, R5's debug_server
	showed its "crashed" alert and the team went away. Here Renku's
	debug_server would put up an alert outside the R5 window, so it gets
	the same report and ending as a crash instead.
*/
void
debugger(const char* message)
{
	char path[B_PATH_NAME_LENGTH];
	char name[B_OS_NAME_LENGTH];
	const char* program;
	thread_info thread;
	FILE* out;
	int i;

	if (getenv("R5SHIM_DEBUGGER") != NULL) {
		void (*real)(const char*)
			= (void (*)(const char*))dlsym(RTLD_NEXT, "debugger");
		if (real != NULL) {
			real(message);
			return;
		}
	}

	program = program_name(name, sizeof(name));
	get_thread_info(find_thread(NULL), &thread);
	mkdir("/tmp/r5", 0755);
	snprintf(path, sizeof(path), "/tmp/r5/crash-%s-%ld.log", program,
		(long)getpid());
	out = fopen(path, "w");
	for (i = 0; i < 2; i++) {
		FILE* to = i == 0 ? out : stderr;
		if (to == NULL)
			continue;
		if (to == stderr)
			fprintf(stderr, "r5shim: debugger() called, report in %s\n",
				path);
		fprintf(to, "%s (team %ld), thread %ld \"%s\": debugger(\"%s\")\n"
			"stack:\n", program, (long)getpid(), (long)thread.thread,
			thread.name, message != NULL ? message : "");
		print_address(to, (addr_t)__builtin_return_address(0));
		print_stack(to, (addr_t)__builtin_frame_address(1));
	}
	if (out != NULL)
		fclose(out);
	end_crashed_team(program);
}


__attribute__((constructor)) static void
install_crash_handlers(void)
{
	static const int kSignals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE };
	struct sigaction action;
	int i;

	if (getenv("R5SHIM_DEBUGGER") != NULL)
		return;		/* leave crashes to Renku's Debugger */
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = crash_handler;
	action.sa_flags = SA_SIGINFO;
	for (i = 0; i < 4; i++)
		sigaction(kSignals[i], &action, NULL);
}


/*	R5 paths for entries. R5 libbe's BEntry::GetPath() walks up through ".."
	and ends with BPath::SetTo(path, NULL, false) (libbe 0x14c2c6), so an
	entry in R5_ROOT/home shows as /boot/r5/home/... in Tracker. That one
	call is redirected here and the path is mapped back: R5_ROOT/X becomes
	/boot/X for R5's boot directories (r5_path() maps them forward again).
	Image paths are left alone.
*/
#define GETPATH_SET_TO	0x14c2c6
#define BPATH_SET_TO	0x156800

typedef status_t (*set_to_func)(void* path, const char* dir,
	const char* leaf, int normalize);
static set_to_func sBPathSetTo;


const char*
r5_unmap_path(const char* path, char* buffer, size_t size)
{
	static const char* kNames[] = { "beos", "home", "apps", "preferences",
		"var", "demos", "optional", NULL };
	const char* root = getenv("R5_ROOT");
	const char* rest;
	size_t length;
	int i;

	if (root == NULL)
		root = "/boot/r5";
	length = strlen(root);
	if (path == NULL || strncmp(path, root, length) != 0
		|| path[length] != '/')
		return path;
	rest = path + length + 1;
	for (i = 0; kNames[i] != NULL; i++) {
		size_t n = strlen(kNames[i]);
		if (strncmp(rest, kNames[i], n) == 0
			&& (rest[n] == '\0' || rest[n] == '/')) {
			snprintf(buffer, size, "/boot/%s", rest);
			return buffer;
		}
	}
	return path;
}


/*!	getcwd() for R5 programs (R5 libbe uses it too): the same reverse map,
	so the R5 shell and libbe see /boot/home rather than /boot/r5/home. */
char*
getcwd(char* buffer, size_t size)
{
	static char* (*real)(char*, size_t);
	char path[B_PATH_NAME_LENGTH], mapped[B_PATH_NAME_LENGTH];
	const char* result;
	size_t length;

	if (real == NULL)
		real = (char* (*)(char*, size_t))dlsym(RTLD_NEXT, "getcwd");
	if (real(path, sizeof(path)) == NULL)
		return NULL;
	result = r5_unmap_path(path, mapped, sizeof(mapped));
	length = strlen(result) + 1;
	if (buffer == NULL) {
		if (size < length)
			size = length;
		buffer = malloc(size);
		if (buffer == NULL) {
			errno = ENOMEM;
			return NULL;
		}
	} else if (size < length) {
		errno = ERANGE;
		return NULL;
	}
	memcpy(buffer, result, length);
	return buffer;
}


/*!	chdir() maps R5 paths like open() does, so "cd /boot/home/x" in the R5
	shell goes to R5_ROOT/home/x. */
int
chdir(const char* path)
{
	static int (*real)(const char*);
	char buffer[B_PATH_NAME_LENGTH];
	if (real == NULL)
		real = (int (*)(const char*))dlsym(RTLD_NEXT, "chdir");
	return real(r5_path(path, buffer, sizeof(buffer)));
}


static status_t
getpath_set_to(void* path, const char* dir, const char* leaf, int normalize)
{
	char buffer[B_PATH_NAME_LENGTH];
	return sBPathSetTo(path, r5_unmap_path(dir, buffer, sizeof(buffer)),
		leaf, normalize);
}


static void __attribute__((constructor))
patch_libbe_get_path(void)
{
	image_info info;
	int32 cookie = 0;
	uint8* call;
	int32 target;
	uintptr_t page;

	while (get_next_image_info(0, &cookie, &info) == B_OK) {
		size_t length = strlen(info.name);
		if (length >= 9 && strcmp(info.name + length - 9, "/libbe.so") == 0)
			break;
		info.name[0] = '\0';
	}
	if (info.name[0] == '\0' || info.text_size < BPATH_SET_TO + 16)
		return;

	call = (uint8*)info.text + GETPATH_SET_TO;
	memcpy(&target, call + 1, 4);
	if (call[0] != 0xe8 || GETPATH_SET_TO + 5 + target != BPATH_SET_TO
		|| call[-4] != 0x8b || call[-1] != 0x52)
		return;	/* not R5's libbe */

	sBPathSetTo = (set_to_func)((uint8*)info.text + BPATH_SET_TO);
	target = (int32)((uint8*)getpath_set_to - (call + 5));
	page = (uintptr_t)call & ~(uintptr_t)(B_PAGE_SIZE - 1);
	if (mprotect((void*)page, 2 * B_PAGE_SIZE,
			PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
		return;
	memcpy(call + 1, &target, 4);
	mprotect((void*)page, 2 * B_PAGE_SIZE, PROT_READ | PROT_EXEC);
}


/*	R5's frame buffer was in kernel space, at one address in every team, and
	the app_server hands that address to BDirectWindow clients. Every R5
	team maps r5host's frame buffer at R5HOST_FB_BASE, and r5host.accelerant
	uses this mapping when it finds it.
*/
static void __attribute__((constructor))
map_frame_buffer(void)
{
	void* address = R5HOST_FB_BASE;
	area_id source = find_area(R5HOST_AREA_NAME);
	area_id area;
	if (source < 0)
		return;
	area = clone_area(R5HOST_FB_CLONE, &address, B_EXACT_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	if (area < 0 && getenv("R5SHIM_TRACE") != NULL)
		fprintf(stderr, "r5shim: frame buffer not mapped: %s\n",
			strerror(area));
}


/*	#pragma mark - starting programs */


/*	Renku's exec*(), system() and popen() call execve() inside libroot,
	past the shim's execve() (apps.c): "/bin/sh" was Renku's bash, run with
	the shim preloaded. These go through the shim's execve(), which runs
	R5's /bin and /etc files and drops the shim for Renku programs.
*/

#define MAX_EXEC_ARGS	256


int
execv(const char* path, char* const argv[])
{
	return execve(path, argv, environ);
}


int
execvp(const char* file, char* const argv[])
{
	const char* paths = getenv("PATH");
	char path[B_PATH_NAME_LENGTH];
	int error = ENOENT;

	if (file == NULL || file[0] == '\0') {
		errno = ENOENT;
		return -1;
	}
	if (strchr(file, '/') != NULL)
		return execv(file, argv);
	if (paths == NULL)
		paths = "/bin";
	while (*paths != '\0') {
		size_t length = strcspn(paths, ":");
		if ((size_t)snprintf(path, sizeof(path), "%.*s/%s", (int)length,
				paths, file) < sizeof(path)) {
			execv(length > 0 ? path : file, argv);
			if (errno != ENOENT && errno != ENOTDIR)
				error = errno;
		}
		paths += length;
		if (*paths == ':')
			paths++;
	}
	errno = error;
	return -1;
}


static int
collect_args(const char* first, va_list args, char** argv)
{
	int count = 0;
	argv[count++] = (char*)first;
	while (argv[count - 1] != NULL) {
		if (count == MAX_EXEC_ARGS) {
			errno = E2BIG;
			return -1;
		}
		argv[count++] = va_arg(args, char*);
	}
	return 0;
}


int
execl(const char* path, const char* arg, ...)
{
	char* argv[MAX_EXEC_ARGS];
	va_list args;
	int result;
	va_start(args, arg);
	result = collect_args(arg, args, argv);
	va_end(args);
	return result < 0 ? -1 : execv(path, argv);
}


int
execlp(const char* file, const char* arg, ...)
{
	char* argv[MAX_EXEC_ARGS];
	va_list args;
	int result;
	va_start(args, arg);
	result = collect_args(arg, args, argv);
	va_end(args);
	return result < 0 ? -1 : execvp(file, argv);
}


/*!	Starts "sh -c command" with fd 0 or 1 replaced by childFD (if >= 0),
	closing closeFD in the child. */
static pid_t
start_shell(const char* command, int childFD, int target, int closeFD)
{
	pid_t child = fork();
	if (child == 0) {
		if (childFD >= 0 && childFD != target) {
			dup2(childFD, target);
			close(childFD);
		}
		if (closeFD >= 0)
			close(closeFD);
		execl("/bin/sh", "sh", "-c", command, (char*)NULL);
		_exit(127);
	}
	return child;
}


static int
wait_for(pid_t child)
{
	int status;
	while (waitpid(child, &status, 0) < 0) {
		if (errno != EINTR)
			return -1;
	}
	return status;
}


int
system(const char* command)
{
	pid_t child;
	if (command == NULL)
		return 1;
	child = start_shell(command, -1, -1, -1);
	return child < 0 ? -1 : wait_for(child);
}


/* popen()ed streams and their shells, for pclose(). */
static struct {
	FILE*	file;
	pid_t	child;
} sPopened[32];
static pthread_mutex_t sPopenLock = PTHREAD_MUTEX_INITIALIZER;


FILE*
popen(const char* command, const char* mode)
{
	int fds[2], reading = mode != NULL && mode[0] == 'r', i;
	pid_t child;
	FILE* file;

	if (command == NULL || mode == NULL || (mode[0] != 'r' && mode[0] != 'w')
		|| pipe(fds) != 0)
		return NULL;
	child = start_shell(command, fds[reading ? 1 : 0], reading ? 1 : 0,
		fds[reading ? 0 : 1]);
	close(fds[reading ? 1 : 0]);
	if (child < 0) {
		close(fds[reading ? 0 : 1]);
		return NULL;
	}
	file = fdopen(fds[reading ? 0 : 1], reading ? "r" : "w");
	if (file == NULL) {
		close(fds[reading ? 0 : 1]);
		wait_for(child);
		return NULL;
	}
	pthread_mutex_lock(&sPopenLock);
	for (i = 0; i < 32 && sPopened[i].file != NULL; i++)
		;
	if (i < 32) {
		sPopened[i].file = file;
		sPopened[i].child = child;
	}
	pthread_mutex_unlock(&sPopenLock);
	if (i == 32) {
		fclose(file);
		wait_for(child);
		errno = EMFILE;
		return NULL;
	}
	return file;
}


int
pclose(FILE* file)
{
	pid_t child = -1;
	int i;
	pthread_mutex_lock(&sPopenLock);
	for (i = 0; i < 32; i++) {
		if (sPopened[i].file == file && file != NULL) {
			child = sPopened[i].child;
			sPopened[i].file = NULL;
			break;
		}
	}
	pthread_mutex_unlock(&sPopenLock);
	if (child < 0) {
		errno = ECHILD;
		return -1;
	}
	fclose(file);
	return wait_for(child);
}


/*	#pragma mark - Renku's system files */


/*	R5 programs may read all of Renku's files, but may not write, rename
	or delete anything in /boot/system (settings and non-packaged
	included) or in the /boot root itself. Other volumes are the user's data
	and stay open to R5's Tracker. Where an entry is is asked of the kernel
	(its directory's path), so "..", links and fd-relative paths can't get
	around it. fds opened through R5 libbe on such files are remembered,
	for attribute writes through them.
*/

extern status_t	_kern_entry_ref_to_path(dev_t device, ino_t inode,
					const char* leaf, char* userPath, size_t pathLength);
extern int		_kern_open_dir(int fd, const char* path);
extern int		_kern_open_dir_entry_ref(dev_t device, ino_t inode,
					const char* name);
extern status_t	_kern_read_stat(int fd, const char* path, bool traverseLink,
					struct stat* stat, size_t statSize);
extern status_t	_kern_close(int fd);

#define PROTECTED_FD_MAX	1024
static int32 sProtectedFDs[PROTECTED_FD_MAX / 32];


/*!	Whether entries in the directory dir (an fd, closed here) are Renku's. */
static int
protected_dir(int dir)
{
	char path[B_PATH_NAME_LENGTH];
	struct stat st;
	int result = 0;
	if (dir < 0)
		return 0;
	if (_kern_read_stat(dir, NULL, false, &st, sizeof(st)) == B_OK
		&& _kern_entry_ref_to_path(st.st_dev, st.st_ino, NULL, path,
			sizeof(path)) == B_OK) {
		result = strcmp(path, "/boot") == 0
			|| strcmp(path, "/boot/system") == 0
			|| strncmp(path, "/boot/system/", 13) == 0;
	}
	_kern_close(dir);
	return result;
}


/*!	Whether the entry path (relative to fd, or fd's node without a path)
	is one of Renku's system files. */
int
r5_protected_entry(int fd, const char* path)
{
	char directory[B_PATH_NAME_LENGTH];
	const char* slash;
	size_t length;

	if (path == NULL)
		return r5_protected_fd(fd);
	slash = strrchr(path, '/');
	if (slash == NULL)
		return protected_dir(_kern_open_dir(fd, "."));
	length = slash == path ? 1 : (size_t)(slash - path);
	if (length >= sizeof(directory))
		return 0;
	memcpy(directory, path, length);
	directory[length] = '\0';
	return protected_dir(_kern_open_dir(fd, directory));
}


/*!	The same for an entry in the directory (device, directory). */
int
r5_protected_ref(dev_t device, ino_t directory)
{
	return protected_dir(_kern_open_dir_entry_ref(device, directory, NULL));
}


void
r5_set_protected_fd(int fd, int protect)
{
	if (fd < 0 || fd >= PROTECTED_FD_MAX)
		return;
	if (protect)
		atomic_or(&sProtectedFDs[fd / 32], 1 << (fd % 32));
	else if (atomic_get(&sProtectedFDs[fd / 32]) & (1 << (fd % 32)))
		atomic_and(&sProtectedFDs[fd / 32], ~(1 << (fd % 32)));
}


int
r5_protected_fd(int fd)
{
	return fd >= 0 && fd < PROTECTED_FD_MAX
		&& (atomic_get(&sProtectedFDs[fd / 32]) & (1 << (fd % 32))) != 0;
}


int
close(int fd)
{
	static int (*real)(int);
	r5_set_protected_fd(fd, 0);
	if (real == NULL)
		real = (int (*)(int))dlsym(RTLD_NEXT, "close");
	return real(fd);
}


/*!	Logs a refused write; returns the error for it. Only the first few:
	R5 libbe's BNode tries read-write before read-only, so browsing
	/boot/system in Tracker refuses one open per file. */
status_t
r5_refuse_write(const char* what, const char* path)
{
	static int32 sLogged;
	if (atomic_add(&sLogged, 1) < 5 || getenv("R5SHIM_TRACE") != NULL) {
		fprintf(stderr, "r5shim: %s %s refused: Renku's system files are "
			"read-only to R5\n", what, path != NULL ? path : "(fd)");
	}
	return B_NOT_ALLOWED;
}


/*!	Whether device is a volume of the R5 world's own: one mounted at
	R5_ROOT. Only those may be renamed from R5. */
int
r5_own_volume(dev_t device)
{
	const char* root = getenv("R5_ROOT");
	struct stat st;
	fs_info info;
	if (root == NULL)
		root = "/boot/r5";
	return _kern_read_stat(-1, root, true, &st, sizeof(st)) == B_OK
		&& st.st_dev == device && fs_stat_dev(device, &info) == B_OK
		&& info.root == st.st_ino;
}
