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

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>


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
	return strncmp(name, "r5host", 6) == 0
		&& (name[6] == '\0' || name[6] == ' ');
}


/*!	R5's shutdown: ends the R5 world, never Renku. Kills every team running
	with this shim and the r5host window. On reboot, starts R5_BOOT (set by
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
		execl("/bin/sh", "sh", "-c", command, (char*)NULL);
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
	Such hints become B_ANY_ADDRESS: libbe keeps the address it gets.
*/
static uint32
r5_address_spec(void** address, uint32 spec)
{
	if (spec == B_BASE_ADDRESS && address != NULL
		&& (addr_t)*address >= 0x80000000)
		return B_ANY_ADDRESS;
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


area_id
create_area(const char* name, void** address, uint32 spec, size_t size,
	uint32 lock, uint32 protection)
{
	static area_id (*real)(const char*, void**, uint32, size_t, uint32,
		uint32);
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
	if (signal != 0 && (pid <= 0 ? pid != -getpid()
			: !may_kill_team(pid, "kill"))) {
		if (pid <= 0)
			fprintf(stderr, "r5shim: kill(%ld) refused\n", (long)pid);
		errno = EPERM;
		return -1;
	}
	if (real == NULL)
		real = (int (*)(pid_t, int))dlsym(RTLD_NEXT, "kill");
	return real(pid, signal);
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
