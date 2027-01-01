/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Tests of r5run's emulated R5 kernel objects, as an R5 program: threads,
 * teams, areas, ports, semaphores, time, signals, load_image, fork.
 * Build on the 32-bit VM with gcc 2.95 (it uses only calls R5's libroot
 * has; R5's own for _kshutdown_):
 *   gcc -O -o kobjtest tests/x64/kobjtest.c /boot/r5/beos/system/lib/libroot.so
 * Run on 64-bit Renku: R5ENV_KOBJTEST_VAR=yes
 *   R5ENV_LIBRARY_PATH=/boot/beos/system/lib R5ENV_PATH=/bin
 *   r5run /path/to/kobjtest
 * "kobjtest shutdown" (by hand) ends the whole R5 world.
 * Prints one line per check, "ok" or "FAIL", and exits with the failures.
 */

#include <OS.h>
#include <image.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int sFailures;

/* R5's system_info is 508 bytes, not Renku's: only cpu_count (at 16) and
   max_threads (at 148) are looked at. */
extern status_t r5_get_system_info(void* info, size_t size)
	__asm__("_get_system_info");

#define CHECK(what, condition) do { \
	int _ok = (condition); \
	printf("%s %s\n", _ok ? "ok  " : "FAIL", what); \
	if (!_ok) sFailures++; \
} while (0)

#define PING_COUNT		1000
#define AREA_SIZE		(64 * 1024)
#define R5_ANY_KERNEL	4


static int32
first_thread(void* data)
{
	int32* value = (int32*)data;
	*value = find_thread(NULL);
	snooze(10000);
	return 42;
}


static int32
data_thread(void* data)
{
	thread_id sender;
	char buffer[32];
	int32 code = receive_data(&sender, buffer, sizeof(buffer));
	return code == 7 && strcmp(buffer, "hello") == 0 ? 1 : 0;
}


static volatile int sSignalled;
static volatile thread_id sIntThread;
static volatile int sIntCount;
static sem_id sIntSem;


static void
int_handler(int sig)
{
	sIntThread = find_thread(NULL);
	sIntCount++;
}


/*!	Waits for SIGINT in one of three ways: in snooze, busy, in acquire_sem. */
static int32
int_target(void* data)
{
	int mode = (int)(long)data;
	bigtime_t end = system_time() + 2000000;
	int before = sIntCount;
	while (sIntCount == before && system_time() < end) {
		if (mode == 0)
			snooze(500000);
		else if (mode == 2)
			acquire_sem_etc(sIntSem, 1, B_RELATIVE_TIMEOUT, 500000);
	}
	return sIntCount != before;
}

static void
usr1_handler(int sig)
{
	sSignalled = sig;
}


/*!	The second team: answers PING_COUNT pings on its port by releasing the
	parent's semaphore, then fills a clonable area. */
static int
server(void)
{
	port_id port = create_port(10, "kobjtest server");
	int32 code, i;
	int32 setup[2];
	sem_id sem;
	port_id reply;
	area_id area;
	void* address = NULL;
	char* text;

	if (port < 0)
		return 10;
	/* the parent sends its semaphore and reply port first */
	if (read_port(port, &code, setup, sizeof(setup)) != sizeof(setup))
		return 11;
	sem = setup[0];
	reply = setup[1];
	for (i = 0; i < PING_COUNT; i++) {
		int32 value;
		if (read_port(port, &code, &value, sizeof(value)) < 0
			|| value != i)
			return 12;
		release_sem(sem);
	}
	area = create_area("kobjtest shared", &address, B_ANY_ADDRESS,
		AREA_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (area < 0)
		return 13;
	text = (char*)address;
	strcpy(text, "written by the server team");
	write_port(reply, 'area', &area, sizeof(area));
	/* wait for the parent to have checked the clone */
	read_port(port, &code, &i, sizeof(i));
	strcpy(text, "changed");
	write_port(reply, 'chng', &area, sizeof(area));
	read_port(port, &code, &i, sizeof(i));
	return 0;
}


static void
test_cross_team(const char* self)
{
	const char* args[] = { self, "server", NULL };
	extern char** environ;
	thread_id team;
	port_id port = -1;
	sem_id sem = create_sem(0, "kobjtest pong");
	port_id reply = create_port(10, "kobjtest reply");
	bigtime_t start, end;
	status_t result = -1;
	int32 i, code, ok = 1;
	area_id source = -1, clone;
	void* address = NULL;
	int tries;

	team = load_image(2, args, (const char**)environ);
	CHECK("load_image starts a second R5 team", team > 0);
	if (team <= 0)
		return;
	CHECK("resume_thread on the new team", resume_thread(team) == B_OK);
	for (tries = 0; tries < 500 && port < 0; tries++) {
		port = find_port("kobjtest server");
		if (port < 0)
			snooze(10000);
	}
	CHECK("find_port finds the other team's port", port >= 0);
	if (port < 0) {
		kill_team(team);
		return;
	}
	{
		int32 setup[2];
		setup[0] = sem;
		setup[1] = reply;
		write_port(port, 'setp', setup, sizeof(setup));
	}
	start = system_time();
	for (i = 0; i < PING_COUNT; i++) {
		if (write_port(port, 'ping', &i, sizeof(i)) != B_OK
			|| acquire_sem_etc(sem, 1, B_RELATIVE_TIMEOUT, 2000000) != B_OK) {
			ok = 0;
			break;
		}
	}
	end = system_time();
	CHECK("port/semaphore ping-pong between two R5 teams", ok);
	printf("     %d round trips in %lld us (%lld us each)\n", (int)i,
		end - start, i > 0 ? (end - start) / i : 0);

	read_port_etc(reply, &code, &source, sizeof(source),
		B_RELATIVE_TIMEOUT, 2000000);
	CHECK("got the other team's area id", source >= 0 && code == 'area');
	clone = clone_area("kobjtest clone", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, source);
	CHECK("clone_area across teams", clone >= 0);
	if (clone >= 0) {
		CHECK("clone is below 4 GB and shows the other team's data",
			strcmp((char*)address, "written by the server team") == 0);
		write_port(port, 'next', &i, sizeof(i));
		read_port_etc(reply, &code, &i, sizeof(i), B_RELATIVE_TIMEOUT,
			2000000);
		CHECK("the other team's writes show in the clone",
			strcmp((char*)address, "changed") == 0);
		delete_area(clone);
	}
	write_port(port, 'done', &i, sizeof(i));
	CHECK("wait_for_thread on the team's main thread",
		wait_for_thread(team, &result) == B_OK);
	CHECK("its exit status comes back", result == 0);
	delete_sem(sem);
	delete_port(reply);
}


/*!	The value of name in env (main()'s envp, so it doesn't depend on
	libroot's environ). */
static const char*
env_value(char** env, const char* name)
{
	size_t length = strlen(name);
	for (; env != NULL && *env != NULL; env++) {
		if (strncmp(*env, name, length) == 0 && (*env)[length] == '=')
			return *env + length + 1;
	}
	return NULL;
}


int
main(int argc, char** argv, char** envp)
{
	thread_id thread;
	status_t result;
	int32 value = 0;
	thread_info threadInfo;
	team_info teamInfo;
	area_info areaInfo;
	char systemInfo[508];
	void* address;
	area_id area, area2;
	sem_id sem;
	port_id port;
	bigtime_t start, slept;
	int32 cookie;
	int count;

	if (argc > 1 && strcmp(argv[1], "server") == 0)
		return server();
	if (argc > 1 && strcmp(argv[1], "debugger") == 0) {
		debugger("kobjtest asked for it");
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "shutdown") == 0) {
		/* run by hand: ends every R5 team (and r5host), not Renku's */
		extern status_t _kshutdown_(int reboot);
		_kshutdown_(false);
		return 99;
	}
	if (argc > 1 && strcmp(argv[1], "cwd") == 0) {
		/* started in R5_ROOT (cd /boot/r5; r5run kobjtest cwd) */
		char cwd[B_PATH_NAME_LENGTH];
		const char* got = getcwd(cwd, sizeof(cwd));
		printf("%s   started in R5_ROOT, getcwd is /boot (%s)\n",
			got != NULL && strcmp(got, "/boot") == 0 ? "ok " : "FAIL",
			got != NULL ? got : "none");
		return got != NULL && strcmp(got, "/boot") == 0 ? 0 : 1;
	}
	if (argc > 1 && strcmp(argv[1], "env") == 0) {
		const char* value = env_value(envp, "KOBJTEST_VAR");
		return value != NULL && strcmp(value, "yes") == 0 ? 0 : 3;
	}
	if (argc > 1 && strcmp(argv[1], "exec") == 0) {
		/* R5's path, mapped into the R5 world */
		execl("/boot/beos/bin/sh", "sh", "-c", "exit 7", NULL);
		return 99;
	}

	/* identity */
	CHECK("getpid() is the thread id", getpid() == find_thread(NULL));
	CHECK("get_thread_info", get_thread_info(find_thread(NULL), &threadInfo)
		== B_OK && threadInfo.team == getpid());
	CHECK("main thread's stack is below 4 GB and holds us",
		(uint32)threadInfo.stack_base < (uint32)&value
		&& (uint32)&value < (uint32)threadInfo.stack_end);
	CHECK("get_team_info shows the R5 command line",
		get_team_info(B_CURRENT_TEAM, &teamInfo) == B_OK
		&& strstr(teamInfo.args, "kobjtest") != NULL
		&& strstr(teamInfo.args, "r5run") == NULL);
	printf("     args \"%s\" argc %ld\n", teamInfo.args, teamInfo.argc);
	CHECK("argv[0] and team args are R5 paths",
		strncmp(argv[0], "/boot/r5/", 9) != 0
		&& strncmp(teamInfo.args, "/boot/r5/", 9) != 0);
	{
		image_info image;
		int32 imageCookie = 0;
		int found = 0;
		while (get_next_image_info(0, &imageCookie, &image) == B_OK) {
			printf("     image %ld %s\n", (long)image.type, image.name);
			if (image.type == B_APP_IMAGE)
				found = strcmp(image.name, argv[0]) == 0;
			if (strncmp(image.name, "/boot/r5/", 9) == 0)
				found = 0;
		}
		CHECK("image names are R5 paths, the app's is argv[0]", found);
		printf("     argv[0] %s\n", argv[0]);
	}
	count = 0;
	cookie = 0;
	while (get_next_team_info(&cookie, &teamInfo) == B_OK) {
		if (strstr(teamInfo.args, "kobjtest") == NULL)
			count++;
	}
	printf("     %d other R5 teams visible\n", count);
	CHECK("get_system_info", r5_get_system_info(systemInfo, 508) == B_OK
		&& *(int32*)(systemInfo + 16) > 0
		&& *(int32*)(systemInfo + 148) > 0);

	/* threads */
	thread = spawn_thread(first_thread, "kobjtest thread",
		B_NORMAL_PRIORITY, &value);
	CHECK("spawn_thread", thread > 0);
	CHECK("new thread is suspended", get_thread_info(thread, &threadInfo)
		== B_OK && threadInfo.state == B_THREAD_SUSPENDED);
	CHECK("rename_thread", rename_thread(thread, "renamed") == B_OK
		&& get_thread_info(thread, &threadInfo) == B_OK
		&& strcmp(threadInfo.name, "renamed") == 0);
	CHECK("resume_thread", resume_thread(thread) == B_OK);
	CHECK("wait_for_thread", wait_for_thread(thread, &result) == B_OK
		&& result == 42);
	CHECK("the thread saw its own id", value == thread);
	thread = spawn_thread(data_thread, "kobjtest data", B_NORMAL_PRIORITY,
		NULL);
	resume_thread(thread);
	CHECK("send_data", send_data(thread, 7, "hello", 6) == B_OK);
	CHECK("receive_data in the other thread",
		wait_for_thread(thread, &result) == B_OK && result == 1);

	/* semaphores */
	sem = create_sem(1, "kobjtest sem");
	CHECK("create_sem", sem >= 0);
	CHECK("acquire_sem", acquire_sem(sem) == B_OK);
	start = system_time();
	CHECK("acquire_sem_etc times out",
		acquire_sem_etc(sem, 1, B_RELATIVE_TIMEOUT, 100000) == B_TIMED_OUT);
	slept = system_time() - start;
	CHECK("... after about 100 ms", slept >= 95000 && slept < 400000);
	CHECK("acquire_sem_etc B_ABSOLUTE_TIMEOUT",
		acquire_sem_etc(sem, 1, B_ABSOLUTE_TIMEOUT, system_time() + 20000)
			== B_TIMED_OUT);
	CHECK("release_sem_etc", release_sem_etc(sem, 3, 0) == B_OK
		&& get_sem_count(sem, &value) == B_OK && value == 3);
	CHECK("delete_sem", delete_sem(sem) == B_OK
		&& acquire_sem(sem) == B_BAD_SEM_ID);

	/* ports */
	port = create_port(2, "kobjtest port");
	CHECK("create_port", port >= 0);
	CHECK("write_port", write_port(port, 1, "a", 2) == B_OK
		&& write_port(port, 2, "bc", 3) == B_OK);
	CHECK("port_count", port_count(port) == 2);
	CHECK("full port times out", write_port_etc(port, 3, "d", 2,
		B_RELATIVE_TIMEOUT, 10000) == B_TIMED_OUT);
	CHECK("port_buffer_size", port_buffer_size(port) == 2);
	{
		char buffer[8];
		int32 code;
		CHECK("read_port", read_port(port, &code, buffer, sizeof(buffer)) == 2
			&& code == 1 && strcmp(buffer, "a") == 0);
	}
	CHECK("delete_port", delete_port(port) == B_OK);

	/* areas */
	address = (void*)0x30000000;
	area = create_area("kobjtest exact", &address, B_EXACT_ADDRESS,
		AREA_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	CHECK("create_area B_EXACT_ADDRESS", area >= 0
		&& address == (void*)0x30000000);
	address = (void*)0x31000000;
	area2 = create_area("kobjtest base", &address, B_BASE_ADDRESS,
		AREA_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	CHECK("create_area B_BASE_ADDRESS at or above the base", area2 >= 0
		&& (uint32)address >= 0x31000000);
	delete_area(area2);
	address = NULL;
	area2 = create_area("kobjtest any", &address, B_ANY_ADDRESS,
		AREA_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	CHECK("create_area B_ANY_ADDRESS", area2 >= 0 && address != NULL);
	strcpy((char*)address, "same memory");
	CHECK("area_for", area_for((char*)address + 100) == area2);
	CHECK("get_area_info", get_area_info(area2, &areaInfo) == B_OK
		&& areaInfo.address == address && areaInfo.size == AREA_SIZE
		&& strcmp(areaInfo.name, "kobjtest any") == 0);
	CHECK("resize_area", resize_area(area2, 2 * AREA_SIZE) == B_OK
		&& get_area_info(area2, &areaInfo) == B_OK
		&& areaInfo.size == 2 * AREA_SIZE);
	{
		void* cloneAddress = NULL;
		area_id clone = clone_area("kobjtest clone", &cloneAddress,
			B_ANY_ADDRESS, B_READ_AREA, area2);
		CHECK("clone_area in the team", clone >= 0
			&& strcmp((char*)cloneAddress, "same memory") == 0);
		delete_area(clone);
	}
	count = 0;
	cookie = 0;
	while (get_next_area_info(0, &cookie, &areaInfo) == B_OK) {
		if (areaInfo.area == area || areaInfo.area == area2)
			count++;
	}
	CHECK("get_next_area_info lists them", count == 2);
	CHECK("find_area", find_area("kobjtest exact") == area);
	CHECK("set_area_protection", set_area_protection(area, B_READ_AREA)
		== B_OK && get_area_info(area, &areaInfo) == B_OK
		&& areaInfo.protection == B_READ_AREA);
	CHECK("delete_area", delete_area(area) == B_OK
		&& delete_area(area2) == B_OK);
	address = NULL;
	area = create_area("kobjtest kernel", &address, R5_ANY_KERNEL,
		AREA_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	CHECK("B_ANY_KERNEL_ADDRESS area from the shared pool", area >= 0
		&& (uint32)address >= 0x60000000 && (uint32)address < 0x60800000);
	CHECK("... and delete_area on it", delete_area(area) == B_OK);

	/* time */
	start = system_time();
	snooze(50000);
	slept = system_time() - start;
	CHECK("snooze 50 ms", slept >= 49000 && slept < 300000);
	CHECK("real_time_clock is now",
		real_time_clock() > 1700000000UL
		&& (bigtime_t)real_time_clock() == real_time_clock_usecs() / 1000000);

	{
		/* R5's /boot is R5_ROOT: getcwd there is what BApplication puts in
		   B_ARGV_RECEIVED's "cwd", which Tracker needs to open a folder */
		char here[B_PATH_NAME_LENGTH], cwd[B_PATH_NAME_LENGTH];
		const char* atBoot;
		const char* atBeos;
		getcwd(here, sizeof(here));
		atBoot = chdir("/boot") == 0 ? getcwd(cwd, sizeof(cwd)) : NULL;
		CHECK("getcwd in R5's /boot is /boot",
			atBoot != NULL && strcmp(atBoot, "/boot") == 0);
		{
			struct stat st;
			CHECK("in /boot, relative beos/bin is R5's",
				stat("beos/bin/ls", &st) == 0);
		}
		atBeos = chdir("/boot/beos") == 0 ? getcwd(cwd, sizeof(cwd)) : NULL;
		CHECK("getcwd in /boot/beos is /boot/beos",
			atBeos != NULL && strcmp(atBeos, "/boot/beos") == 0);
		chdir(here);
	}

	/* signals and teams */
	signal(SIGUSR1, usr1_handler);
	kill(getpid(), SIGUSR1);
	snooze(10000);
	CHECK("SIGUSR1 handler runs", sSignalled == SIGUSR1);
	{
		/* R5 telnet signals its own tty thread */
		static const char* kModes[] = { "in snooze", "busy", "in acquire_sem" };
		int mode;
		signal(SIGINT, int_handler);
		sIntSem = create_sem(0, "int sem");
		for (mode = 0; mode < 3; mode++) {
			char what[96];
			int32 got = 0;
			thread_id thread = spawn_thread(int_target, "int target",
				B_NORMAL_PRIORITY, (void*)(long)mode);
			resume_thread(thread);
			snooze(100000);
			sIntThread = -1;
			send_signal(thread, SIGINT);
			wait_for_thread(thread, &got);
			snprintf(what, sizeof(what),
				"SIGINT to another thread %s runs its handler there",
				kModes[mode]);
			CHECK(what, got == 1 && sIntThread == thread);
		}
		delete_sem(sIntSem);
		signal(SIGINT, SIG_DFL);
	}
	CHECK("kill_team of a Renku team is refused",
		kill_team(getppid()) == B_NOT_ALLOWED);
	{
		pid_t child = fork(), waited;
		int status = 0;
		if (child == 0)
			_exit(5);
		CHECK("fork", child > 0);
		waited = waitpid(child, &status, 0);
		CHECK("waitpid gets the child's exit status",
			waited == child && WIFEXITED(status)
			&& WEXITSTATUS(status) == 5);
		printf("     child %d waited %d status %#x\n", (int)child,
			(int)waited, status);
	}

	test_cross_team(argv[0]);
	{
		extern char** environ;
		const char* args[] = { argv[0], "debugger", NULL };
		status_t result = 0;
		thread_id team = load_image(2, args, (const char**)environ);
		resume_thread(team);
		CHECK("debugger() ends the team with a failure",
			team > 0 && wait_for_thread(team, &result) == B_OK
			&& result != 0);
		args[1] = "exec";
		team = load_image(2, args, (const char**)environ);
		resume_thread(team);
		CHECK("execl() of an R5 program by its R5 path",
			team > 0 && wait_for_thread(team, &result) == B_OK
			&& result == 7);
		printf("     exec'd team's status %ld\n", (long)result);
		/* run with KOBJTEST_VAR=yes and an R5 LIBRARY_PATH, which would
		   break r5run itself if the child got it as its own */
		if (env_value(envp, "KOBJTEST_VAR") != NULL) {
			args[1] = "env";
			team = load_image(2, args, (const char**)envp);
			resume_thread(team);
			CHECK("load_image passes the R5 environment, not as r5run's",
				team > 0 && wait_for_thread(team, &result) == B_OK
				&& result == 0);
		}
		args[0] = "true";	/* a bare name: R5's PATH */
		args[1] = NULL;
		team = load_image(1, args, (const char**)environ);
		resume_thread(team);
		CHECK("load_image of a name in PATH",
			team > 0 && wait_for_thread(team, &result) == B_OK
			&& result == 0);
	}

	printf("%d failure(s)\n", sFailures);
	return sFailures;
}
