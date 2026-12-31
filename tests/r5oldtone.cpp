// SPDX-License-Identifier: MIT
// r5oldtone.cpp: plays a sine through R5's old sound API (BDACStream and
// BSubscriber, served by R5's audio_server), for audio tests.
//   r5oldtone FREQ SECONDS
// Runs in the R5 world. Renku has no headers for the old API, so the calls
// go to R5 libmedia's exported functions by their gcc 2.95 names (the API
// itself is the one the Be Book documents). Build against R5 libs:
//   g++ -o r5oldtone tests/r5oldtone.cpp /boot/r5/lib/libbe.so /boot/r5/lib/libmedia.so
#include <Application.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef bool (*enter_hook)(void*, char*, size_t, void*);
typedef status_t (*exit_hook)(void*, status_t);

extern "C" {
void* __10BDACStream(void* self);
void* __11BSubscriberPCc(void* self, const char* name);
status_t Subscribe__11BSubscriberP21BAbstractBufferStream(void* self,
	void* stream);
status_t Unsubscribe__11BSubscriber(void* self);
status_t EnterStream__11BSubscriberP9_sub_infobPvPFPvPcUlPv_bPFPvl_lT2(
	void* self, void* neighbor, bool before, void* cookie, enter_hook enter,
	exit_hook exit, bool background);
status_t ExitStream__11BSubscriberb(void* self, bool synch);
status_t SamplingRate__C10BDACStreamPf(void* self, float* rate);
}

static double sFreq, sPhase, sRate = 44100;
static long sCalls;

static bool
Fill(void*, char* buffer, size_t size, void*)
{
	short* out = (short*)buffer;
	for (size_t i = 0; i < size / 4; i++) {
		short s = (short)(8000 * sin(sPhase));
		sPhase += 2 * M_PI * sFreq / sRate;
		out[2 * i] = s;
		out[2 * i + 1] = s;
	}
	sCalls++;
	return true;
}

int
main(int argc, char** argv)
{
	if (argc < 3)
		return 2;
	sFreq = atof(argv[1]);
	BApplication app("application/x-vnd.idumych-r5oldtone");
	static char dac[1024], subscriber[1024];
	__10BDACStream(dac);
	__11BSubscriberPCc(subscriber, "r5oldtone");
	status_t status = Subscribe__11BSubscriberP21BAbstractBufferStream(
		subscriber, dac);
	printf("Subscribe: %s\n", strerror(status));
	float rate = 0;
	SamplingRate__C10BDACStreamPf(dac, &rate);
	if (rate > 0)
		sRate = rate;
	printf("sampling rate %g\n", rate);
	status = EnterStream__11BSubscriberP9_sub_infobPvPFPvPcUlPv_bPFPvl_lT2(
		subscriber, NULL, true, NULL, Fill, NULL, true);
	printf("EnterStream: %s\n", strerror(status));
	sleep(atoi(argv[2]));
	ExitStream__11BSubscriberb(subscriber, true);
	Unsubscribe__11BSubscriber(subscriber);
	printf("%ld buffers filled\n", sCalls);
	return 0;
}
