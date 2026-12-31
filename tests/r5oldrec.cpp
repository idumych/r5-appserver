// SPDX-License-Identifier: MIT
// r5oldrec.cpp: records through R5's old sound API (BADCStream and
// BSubscriber, served by R5's audio_server) and prints the level and the
// frequency (zero crossings) of what came in, for input tests.
//   r5oldrec SECONDS [RAW_FILE]
// RAW_FILE gets the recording: 16-bit stereo at the stream's rate.
// Runs in the R5 world; built and called like r5oldtone.cpp:
//   g++ -o r5oldrec tests/r5oldrec.cpp /boot/r5/lib/libbe.so /boot/r5/lib/libmedia.so
#include <Application.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef bool (*enter_hook)(void*, char*, size_t, void*);
typedef status_t (*exit_hook)(void*, status_t);

extern "C" {
void* __10BADCStream(void* self);
void* __11BSubscriberPCc(void* self, const char* name);
status_t Subscribe__11BSubscriberP21BAbstractBufferStream(void* self,
	void* stream);
status_t Unsubscribe__11BSubscriber(void* self);
status_t EnterStream__11BSubscriberP9_sub_infobPvPFPvPcUlPv_bPFPvl_lT2(
	void* self, void* neighbor, bool before, void* cookie, enter_hook enter,
	exit_hook exit, bool background);
status_t ExitStream__11BSubscriberb(void* self, bool synch);
status_t SamplingRate__C10BADCStreamPf(void* self, float* rate);
}

static FILE* sFile;
static double sSum;
static long sFrames, sCrossings, sBuffers;
static short sLast;

static bool
Take(void*, char* buffer, size_t size, void*)
{
	short* in = (short*)buffer;
	for (size_t i = 0; i < size / 4; i++) {
		short s = in[2 * i];
		sSum += (double)s * s;
		if ((sLast < 0) != (s < 0))
			sCrossings++;
		sLast = s;
		sFrames++;
	}
	if (sFile != NULL)
		fwrite(buffer, 1, size, sFile);
	sBuffers++;
	return true;
}

int
main(int argc, char** argv)
{
	if (argc < 2)
		return 2;
	if (argc > 2)
		sFile = fopen(argv[2], "wb");
	BApplication app("application/x-vnd.idumych-r5oldrec");
	static char adc[1024], subscriber[1024];
	__10BADCStream(adc);
	__11BSubscriberPCc(subscriber, "r5oldrec");
	status_t status = Subscribe__11BSubscriberP21BAbstractBufferStream(
		subscriber, adc);
	printf("Subscribe: %s\n", strerror(status));
	float rate = 0;
	SamplingRate__C10BADCStreamPf(adc, &rate);
	status = EnterStream__11BSubscriberP9_sub_infobPvPFPvPcUlPv_bPFPvl_lT2(
		subscriber, NULL, true, NULL, Take, NULL, true);
	printf("EnterStream: %s\n", strerror(status));
	sleep(atoi(argv[1]));
	ExitStream__11BSubscriberb(subscriber, true);
	Unsubscribe__11BSubscriber(subscriber);
	if (sFile != NULL)
		fclose(sFile);
	double seconds = rate > 0 ? sFrames / rate : 0;
	printf("%ld buffers, %ld frames at %g Hz: rms %.0f, %.0f Hz\n", sBuffers,
		sFrames, rate, sFrames > 0 ? sqrt(sSum / sFrames) : 0.0,
		seconds > 0 ? sCrossings / 2 / seconds : 0.0);
	return 0;
}
