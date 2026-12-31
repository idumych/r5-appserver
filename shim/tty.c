/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * R5's tty ioctls on Renku.
 *
 * From the R5 binaries: stty and sh use TCGETA 0x8000, TCSETA* 0x8001-3,
 * TCFLSH 0x8006, TIOCGWINSZ 0x800c and TIOCSWINSZ 0x800d, the same numbers
 * as Renku's, and R5's struct termios (four 32-bit flag words, c_line,
 * two speed bytes, c_cc[11] at 19) lines up with Renku's (16-bit flag
 * words with the speeds in the high halves): flags, c_line and c_cc sit at
 * the same offsets with the same bits, and R5 programs read speeds through
 * Renku's cfget/cfsetspeed. Those pass through.
 *
 * What differs are two ioctls R5's Terminal sends to the pty master
 * (BShell::Obj and BShell::Ctl::MessageReceived), from R5's own pty driver:
 *   'pgid' (pgid by value): the foreground process group, set to the
 *          shell's after load_image() and setpgid(child, child).
 *   'wsiz' (struct winsize*): the window size after a resize: Renku's
 *          TIOCSWINSZ.
 *
 * Renku's tty only takes a foreground group (TIOCSPGRP) from a process
 * whose controlling tty it is, and R5's shell never gets one: the
 * Terminal puts it in a new group of its own session. So Ctrl+C reached
 * nobody. Instead, a program R5 starts with load_image() while its fd 0 is
 * a tty that isn't the caller's controlling tty gets R5SHIM_SETSID in its
 * environment, the parent's setpgid() for it is skipped, and the child's
 * shim makes it a session leader with that tty as controlling tty and its
 * group in the foreground. 'pgid' is then a no-op.
 *
 * Ctrl+C never writes ^C: BTermView::KeyDown sends 'sig2' to the shell
 * object (BShell::Data), which makes the master O_NONBLOCK so the reader
 * and writer threads come back idle; then BShell::Obj::sigproc flushes
 * input (TCFLSH) and sends 0x800a with a 1 to the master: TCSETDTR on both
 * systems, but R5's pty master interrupts the foreground group on it.
 * Renku doesn't wake a read() that is already blocked when O_NONBLOCK is
 * set, so the reader never came back and sigproc never ran. So when R5
 * code turns on O_NONBLOCK on a pty master without a TCFLSH just before
 * (the other path, which isn't an interrupt, flushes first), the shim
 * writes VINTR to the master: Renku's tty signals the foreground group
 * when ISIG is set, and the echo wakes the reader. 0x800a on a master is
 * then a no-op.
 *
 * R5's telnet (tty_select()) polls fds with 'ichr' and 'ochr' (int*,
 * zeroed): > 0 back means the fd can be read or written. On any fd, not
 * only ttys, so stdin from a pipe works too: FIONREAD's count where Renku
 * has one, else 1 when poll() says the fd is ready (EOF and hangup count
 * as readable).
 *
 * telnet waits in two threads, one in select() on the socket, one on the
 * tty, and when one returns it stops the other with R5's
 * _socket_interrupt(), which wakes the threads of the team that are in
 * select(); SIGINT is ignored there, so its kill() after that doesn't.
 * Renku's _socket_interrupt() does nothing, so telnet hung as soon as its
 * input ended. The shim's select() waits in slices of 100 ms and fails
 * with EINTR once _socket_interrupt() was called since it started.
 */

#include <OS.h>

#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "r5shim.h"


#define R5_TTY_SET_PGID		0x70676964	/* 'pgid' */
#define R5_TTY_SET_WINSIZE	0x7773697a	/* 'wsiz' */
#define R5_TTY_INTERRUPT	0x800a		/* TCSETDTR on a pty master */
#define R5_TTY_INPUT_COUNT	0x69636872	/* 'ichr' */
#define R5_TTY_OUTPUT_COUNT	0x6f636872	/* 'ochr' */
#define SETSID_VARIABLE		"R5SHIM_SETSID=1"

static thread_id sSessionChild = -1;
static int sFlushedFd = -1;


static int32 sSocketInterrupts;


/*!	R5's: wakes this team's threads that wait in select(). */
int
_socket_interrupt(void)
{
	atomic_add(&sSocketInterrupts, 1);
	return 0;
}


/*!	Renku's select(), in slices, so that _socket_interrupt() can end it. */
int
select(int count, fd_set* readSet, fd_set* writeSet, fd_set* errorSet,
	struct timeval* timeout)
{
	static int (*real)(int, fd_set*, fd_set*, fd_set*, struct timeval*);
	fd_set sets[3];
	fd_set* given[3];
	int32 interrupts = atomic_get(&sSocketInterrupts);
	bigtime_t end = timeout != NULL ? system_time()
		+ (bigtime_t)timeout->tv_sec * 1000000 + timeout->tv_usec : 0;
	size_t bytes;
	int i;

	if (real == NULL) {
		real = (int (*)(int, fd_set*, fd_set*, fd_set*, struct timeval*))
			dlsym(RTLD_NEXT, "select");
	}
	if (count < 0 || count > FD_SETSIZE)
		return real(count, readSet, writeSet, errorSet, timeout);
	// R5's fd_set is shorter: copy only the bits in use.
	bytes = (count + 31) / 32 * 4;
	given[0] = readSet;
	given[1] = writeSet;
	given[2] = errorSet;
	for (i = 0; i < 3; i++) {
		if (given[i] != NULL)
			memcpy(&sets[i], given[i], bytes);
	}

	for (;;) {
		bigtime_t slice = 100000;
		struct timeval wait;
		int result;

		if (timeout != NULL) {
			bigtime_t left = end - system_time();
			if (left < slice)
				slice = left > 0 ? left : 0;
		}
		wait.tv_sec = slice / 1000000;
		wait.tv_usec = slice % 1000000;
		for (i = 0; i < 3; i++) {
			if (given[i] != NULL)
				memcpy(given[i], &sets[i], bytes);
		}
		result = real(count, readSet, writeSet, errorSet, &wait);
		if (result != 0)
			return result;
		if (atomic_get(&sSocketInterrupts) != interrupts) {
			errno = EINTR;
			return -1;
		}
		if (timeout != NULL && system_time() >= end)
			return 0;
	}
}


/*!	Whether fd is a pty master. */
static int
is_pty_master(int fd)
{
	char name[B_PATH_NAME_LENGTH];
	return ttyname_r(fd, name, sizeof(name)) == 0
		&& strncmp(name, "/dev/pt/", 8) == 0;
}


/*!	Writes fd's VINTR to it, if ISIG is set: fd is a pty master. */
static int
interrupt_pty(int fd)
{
	struct termios settings;
	if (tcgetattr(fd, &settings) != 0 || (settings.c_lflag & ISIG) == 0)
		return 0;
	return write(fd, &settings.c_cc[VINTR], 1) == 1 ? 0 : -1;
}


/*!	R5's Terminal interrupts by making its pty master non-blocking (see
	the top of this file).
*/
int
fcntl(int fd, int op, ...)
{
	static int (*real)(int, int, ...);
	va_list args;
	long argument;
	int flushed = sFlushedFd == fd;

	va_start(args, op);
	argument = va_arg(args, long);
	va_end(args);
	if (real == NULL)
		real = (int (*)(int, int, ...))dlsym(RTLD_NEXT, "fcntl");

	sFlushedFd = -1;
	if (op == F_SETFL && (argument & O_NONBLOCK) != 0 && !flushed) {
		int flags = real(fd, F_GETFL);
		if (flags >= 0 && (flags & O_NONBLOCK) == 0 && is_pty_master(fd)) {
			int result = real(fd, op, argument);
			if (result == 0)
				interrupt_pty(fd);
			return result;
		}
	}
	return real(fd, op, argument);
}


/*!	The environment for a program load_image() starts: with
	R5SHIM_SETSID when fd 0 is a tty. Returns env or a new array for this
	call only, which r5_tty_child_started() frees.
*/
char**
r5_tty_child_env(char** env)
{
	char** childEnv;
	int count = 0;

	// Only for a tty that isn't ours already: R5's sh starts commands with
	// load_image() too, and they stay in its session and group.
	if (!isatty(0) || tcgetsid(0) >= 0)
		return env;
	while (env != NULL && env[count] != NULL)
		count++;
	childEnv = (char**)malloc((count + 2) * sizeof(char*));
	if (childEnv == NULL)
		return env;
	if (count > 0)
		memcpy(childEnv, env, count * sizeof(char*));
	childEnv[count] = (char*)SETSID_VARIABLE;
	childEnv[count + 1] = NULL;
	return childEnv;
}


/*!	Remembers the child that got R5SHIM_SETSID, and frees the array
	r5_tty_child_env() made (load_image() has copied it).
*/
void
r5_tty_child_started(thread_id child, char** env, char** childEnv)
{
	if (childEnv == env)
		return;
	if (child >= 0)
		sSessionChild = child;
	free(childEnv);
}


/*!	R5's Terminal puts its shell in a new group; that child makes itself a
	session (and so a group) leader instead, which it can't once it is a
	group leader.
*/
int
setpgid(pid_t pid, pid_t group)
{
	static int (*real)(pid_t, pid_t);
	if (pid > 0 && pid == group && pid == sSessionChild)
		return 0;
	if (real == NULL)
		real = (int (*)(pid_t, pid_t))dlsym(RTLD_NEXT, "setpgid");
	return real(pid, group);
}


/*!	In the child: a new session whose controlling tty is fd 0's, with this
	process's group in the foreground.
*/
static void __attribute__((constructor))
become_tty_session_leader(void)
{
	const char* name;
	int fd;

	char** entry;

	if (getenv("R5SHIM_SETSID") == NULL)
		return;
	// Removed in place: R5's bash takes main()'s envp, the same array.
	for (entry = environ; *entry != NULL; entry++) {
		if (strcmp(*entry, SETSID_VARIABLE) == 0) {
			do
				entry[0] = entry[1];
			while (*entry++ != NULL);
			break;
		}
	}
	if (setsid() < 0) {
		fprintf(stderr, "r5shim: setsid: %s\n", strerror(errno));
		return;
	}
	if (ioctl(0, TIOCSCTTY, 0) < 0 && (name = ttyname(0)) != NULL) {
		// a session leader's first tty open makes it the controlling tty
		fd = open(name, O_RDWR);
		if (fd >= 0)
			close(fd);
	}
	if (tcsetpgrp(0, getpgrp()) < 0)
		fprintf(stderr, "r5shim: tcsetpgrp: %s\n", strerror(errno));
}


int
r5_tty_ioctl(int fd, unsigned long op, void* buffer,
	int (*real)(int, unsigned long, ...), int* result)
{
	switch (op) {
		case R5_TTY_SET_PGID:
			// The child sets its own (become_tty_session_leader()).
			*result = 0;
			return 1;
		case R5_TTY_SET_WINSIZE:
			*result = real(fd, TIOCSWINSZ, buffer, sizeof(struct winsize));
			return 1;
		case R5_TTY_INPUT_COUNT:
		case R5_TTY_OUTPUT_COUNT:
		{
			int input = op == R5_TTY_INPUT_COUNT;
			struct pollfd pfd;
			int count = 0;

			if (buffer == NULL)
				return 0;
			if (input && real(fd, FIONREAD, &count, sizeof(count)) == 0
				&& count > 0) {
				*(int*)buffer = count;
				*result = 0;
				return 1;
			}
			pfd.fd = fd;
			pfd.events = input ? POLLIN : POLLOUT;
			pfd.revents = 0;
			*result = poll(&pfd, 1, 0);
			if (*result < 0)
				return 1;
			*(int*)buffer = (pfd.revents & (pfd.events | POLLHUP | POLLERR))
				!= 0 ? 1 : 0;
			*result = 0;
			return 1;
		}
		case R5_TTY_INTERRUPT:
			if (!is_pty_master(fd))
				return 0;	// a real TCSETDTR
			// Done when O_NONBLOCK was set (fcntl()).
			*result = 0;
			return 1;
		case TCFLSH:
			sFlushedFd = fd;
			return 0;
	}
	return 0;
}
