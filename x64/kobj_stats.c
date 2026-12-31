/*
 * SPDX-License-Identifier: MIT
 *
 * R5 kernel call statistics: with R5RUN_STATS=DIR, every R5 kernel call is
 * counted per call number, with the time its handler took (wall time:
 * a blocking call counts its wait). Once a second
 * a thread appends that second's busiest calls to DIR/<program>-<pid>.txt,
 * and the totals go there when r5run exits. For finding the calls worth a
 * faster path than the trap.
 */
#include "kobj.h"

#include <OS.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CALLS		0x10000
#define TOP			12

uint32_t* r5_call_counts;		/* NULL: not counting */
uint64_t* r5_call_cycles;
uint32_t r5_fast_find_thread_count;

static uint32_t* sLastCounts;
static uint64_t* sLastCycles;
static uint32_t sLastFast;
static FILE* sFile;
static double sCyclesPerMicro;


static inline uint64_t
rdtsc(void)
{
	uint32_t low, high;
	__asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
	return ((uint64_t)high << 32) | low;
}


uint64_t
r5_stats_now(void)
{
	return rdtsc();
}


/*!	Counts one call (dispatch() calls this when r5_call_counts is set). */
void
r5_stats_count(uint32_t number, uint64_t cycles)
{
	if (number >= CALLS)
		return;
	__atomic_fetch_add(&r5_call_counts[number], 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(&r5_call_cycles[number], cycles, __ATOMIC_RELAXED);
}


typedef struct {
	uint32_t	number;
	uint32_t	count;
	uint64_t	cycles;
} entry;


static int
by_count(const void* a, const void* b)
{
	uint32_t x = ((const entry*)a)->count, y = ((const entry*)b)->count;
	return x < y ? 1 : x > y ? -1 : 0;
}


/*!	Writes the TOP busiest calls of counts/cycles (minus last/lastCycles if
	given) as one block; seconds is the period. */
static void
write_top(const char* title, const uint32_t* counts, const uint64_t* cycles,
	const uint32_t* last, const uint64_t* lastCycles, uint32_t fast,
	double seconds)
{
	static entry entries[CALLS];
	uint64_t total = 0, totalCycles = 0;
	int found = 0, i;

	for (i = 0; i < CALLS; i++) {
		uint32_t n = counts[i] - (last ? last[i] : 0);
		if (n == 0)
			continue;
		entries[found].number = i;
		entries[found].count = n;
		entries[found].cycles = cycles[i] - (lastCycles ? lastCycles[i] : 0);
		total += n;
		totalCycles += entries[found++].cycles;
	}
	if (total == 0 && fast == 0)
		return;
	qsort(entries, found, sizeof(entry), by_count);
	fprintf(sFile, "%s: %.0f calls/s, in handlers %.1f%% (wall time, waits "
		"included), traps ~%.2f%% of a CPU at 2.06 us; find_thread fast path "
		"%.0f/s\n", title,
		total / seconds, totalCycles / sCyclesPerMicro / seconds / 1e4,
		total * 2.06 / seconds / 1e4, fast / seconds);
	for (i = 0; i < found && i < TOP; i++) {
		fprintf(sFile, "  %8.0f/s %7.2f us  %#06x %s\n",
			entries[i].count / seconds,
			entries[i].cycles / sCyclesPerMicro / entries[i].count,
			entries[i].number, r5_syscall_name(entries[i].number));
	}
	fflush(sFile);
}


static void*
stats_thread(void* unused)
{
	sigset_t all;
	bigtime_t start = system_time(), last = start;
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, NULL);
	for (;;) {
		bigtime_t now;
		char title[64];
		uint32_t fast;
		snooze(1000000);
		now = system_time();
		fast = r5_fast_find_thread_count;
		snprintf(title, sizeof(title), "t=%.0fs", (now - start) / 1e6);
		write_top(title, r5_call_counts, r5_call_cycles, sLastCounts,
			sLastCycles, fast - sLastFast, (now - last) / 1e6);
		memcpy(sLastCounts, r5_call_counts, CALLS * sizeof(uint32_t));
		memcpy(sLastCycles, r5_call_cycles, CALLS * sizeof(uint64_t));
		sLastFast = fast;
		last = now;
	}
	return NULL;
}


static bigtime_t sStart;


static void
write_totals(void)
{
	write_top("total", r5_call_counts, r5_call_cycles, NULL, NULL,
		r5_fast_find_thread_count, (system_time() - sStart) / 1e6);
}


__attribute__((constructor)) static void
stats_init(void)
{
	const char* dir = getenv("R5RUN_STATS");
	char path[B_PATH_NAME_LENGTH], name[B_OS_NAME_LENGTH];
	team_info team;
	const char* program = "r5run";
	pthread_t thread;
	uint64_t cycles;
	bigtime_t time;

	if (dir == NULL || dir[0] == '\0')
		return;
	/* "r5run /path/program ...": the program's name */
	if (get_team_info(B_CURRENT_TEAM, &team) == B_OK) {
		char* space = strchr(team.args, ' ');
		if (space != NULL) {
			char* end = strchr(space + 1, ' ');
			if (end != NULL)
				*end = '\0';
			program = strrchr(space + 1, '/') ? strrchr(space + 1, '/') + 1
				: space + 1;
		}
	}
	strlcpy(name, program, sizeof(name));
	snprintf(path, sizeof(path), "%s/%s-%d.txt", dir, name, (int)getpid());
	sFile = fopen(path, "a");
	r5_call_counts = calloc(CALLS, sizeof(uint32_t));
	r5_call_cycles = calloc(CALLS, sizeof(uint64_t));
	sLastCounts = calloc(CALLS, sizeof(uint32_t));
	sLastCycles = calloc(CALLS, sizeof(uint64_t));
	if (sFile == NULL || !r5_call_counts || !r5_call_cycles || !sLastCounts
		|| !sLastCycles) {
		r5_call_counts = NULL;
		return;
	}
	/* the TSC rate, against system_time() */
	time = system_time();
	cycles = rdtsc();
	snooze(20000);
	sCyclesPerMicro = (double)(rdtsc() - cycles) / (system_time() - time);
	sStart = system_time();
	atexit(write_totals);
	pthread_create(&thread, NULL, stats_thread, NULL);
	pthread_detach(thread);
}
