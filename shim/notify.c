/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Node monitor and live query messages for R5 apps.
 *
 * Renku's kernel sends these as KMessages (header magic 'kMsG'), which
 * Renku's registrar writes to the target port with code 'pjpp'. R5's BLooper
 * only reads R5's flattened BMessage format, so the shim gives the kernel a
 * port of its own instead of the app's: each (app port, app token) pair gets
 * a token on that port. A thread reads the KMessages, rebuilds each one as an
 * R5 BMessage with R5 libbe's own BMessage (loaded in the process) and sends
 * it to the app's port and token with R5's BMessage::_send_(), so the format
 * on the app's port is R5's own.
 *
 * Renku's field names and types are R5's (opcode, device, directory, node,
 * name, "from directory", "to directory", "new device", ...); Renku adds a
 * few ("from name", "node device", "fields", "cause"), which are passed on.
 */

#include <OS.h>
#include <NodeMonitor.h>
#include <TypeConstants.h>
#include <fs_info.h>

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "r5shim.h"


#define KMESSAGE_MAGIC		0x6b4d7347	/* 'kMsG' */
#define PORT_MESSAGE_CODE	0x706a7070	/* 'pjpp' */
#define R5_PREFERRED_TOKEN	(-2)
/* A busy app must not hold up the others: while the thread waits, the
   kernel drops messages once the port is full. */
#define SEND_TIMEOUT		100000LL
#define PORT_CAPACITY		1000
#define R5_MESSAGE_SIZE		0x48		/* new BMessage in R5 libbe */

/* Renku's KMessage buffer layout; everything 4-byte aligned. */
typedef struct {
	uint32	magic;
	int32	size;
	uint32	what;
	int32	sender;
	int32	targetToken;
	int32	replyPort;
	int32	replyToken;
} kmessage_header;

typedef struct {
	uint32	type;
	int32	elementSize;	/* < 0: each element has its own size */
	int32	elementCount;
	int32	fieldSize;
	int16	headerSize;
	char	name[1];
} kmessage_field;

#define ALIGN4(x) (((x) + 3) & ~3)

/* R5 libbe's BMessage and BMessenger (gcc 2.95 mangled; this first). */
typedef void* (*message_ctor)(void* self, uint32 what);
typedef void (*message_dtor)(void* self, int flags);
typedef status_t (*message_add_data)(void* self, const char* name,
	uint32 type, const void* data, ssize_t size, int fixedSize, int32 count);
typedef status_t (*message_send)(const void* self, port_id port, int32 token,
	int preferred, bigtime_t timeout, int replyRequired, void* replyTo);
typedef void* (*messenger_ctor)(void* self);
typedef void (*messenger_dtor)(void* self, int flags);

static struct {
	message_ctor		ctor;
	message_dtor		dtor;
	message_add_data	addData;
	message_send		send;
	messenger_ctor		messengerCtor;
	messenger_dtor		messengerDtor;
} sR5;

typedef struct {
	port_id	port;
	int32	token;
} target;

static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
static port_id sPort = -1;
static pid_t sTeam = -1;
static target* sTargets;
static int32 sTargetCount;
static int32 sTargetCapacity;

extern status_t _kern_stop_notifying(port_id port, uint32 token);


static int
resolve_r5_libbe(void)
{
	sR5.ctor = (message_ctor)dlsym(RTLD_DEFAULT, "__8BMessageUl");
	sR5.dtor = (message_dtor)dlsym(RTLD_DEFAULT, "_._8BMessage");
	sR5.addData = (message_add_data)dlsym(RTLD_DEFAULT,
		"AddData__8BMessagePCcUlPCvlbl");
	sR5.send = (message_send)dlsym(RTLD_DEFAULT,
		"_send___C8BMessagellbxT3R10BMessenger");
	sR5.messengerCtor = (messenger_ctor)dlsym(RTLD_DEFAULT, "__10BMessenger");
	sR5.messengerDtor = (messenger_dtor)dlsym(RTLD_DEFAULT, "_._10BMessenger");
	return sR5.ctor != NULL && sR5.dtor != NULL && sR5.addData != NULL
		&& sR5.send != NULL && sR5.messengerCtor != NULL
		&& sR5.messengerDtor != NULL;
}


/*!	Adds the KMessage's fields to the R5 BMessage. */
static void
add_fields(void* message, const uint8* buffer, int32 size)
{
	int32 offset = ALIGN4((int32)sizeof(kmessage_header));

	while (offset + (int32)sizeof(kmessage_field) <= size) {
		const kmessage_field* field = (const kmessage_field*)(buffer + offset);
		const uint8* data = buffer + offset + field->headerSize;
		int32 i;

		if (field->fieldSize <= 0 || offset + field->fieldSize > size)
			break;
		for (i = 0; i < field->elementCount; i++) {
			int32 elementSize = field->elementSize;
			const uint8* element = data;
			if (elementSize >= 0)
				element = data + elementSize * i;
			else {
				elementSize = *(const int32*)data;
				element = data + ALIGN4(4);
				data = element + ALIGN4(elementSize);
			}
			if (element + elementSize > buffer + size)
				break;
			sR5.addData(message, field->name, field->type, element,
				elementSize, field->elementSize >= 0, 1);
		}
		offset = ALIGN4(offset + field->fieldSize);
	}
}


/*!	Returns the first int32 named name in the KMessage, or -1. */
static int32
find_int32(const uint8* buffer, int32 size, const char* name)
{
	int32 offset = ALIGN4((int32)sizeof(kmessage_header));

	while (offset + (int32)sizeof(kmessage_field) <= size) {
		const kmessage_field* field = (const kmessage_field*)(buffer + offset);
		if (field->fieldSize <= 0 || offset + field->fieldSize > size)
			break;
		if (field->type == B_INT32_TYPE && field->elementCount > 0
			&& strcmp(field->name, name) == 0)
			return *(const int32*)(buffer + offset + field->headerSize);
		offset = ALIGN4(offset + field->fieldSize);
	}
	return -1;
}


/*!	Renku's packagefs mounts are no R5 volumes (see _kstatfs_). */
static int
is_packagefs_mount(const uint8* buffer, int32 size)
{
	fs_info info;
	dev_t device;
	if (find_int32(buffer, size, "opcode") != B_DEVICE_MOUNTED)
		return 0;
	device = find_int32(buffer, size, "new device");
	return device >= 0 && fs_stat_dev(device, &info) == B_OK
		&& strcmp(info.fsh_name, "packagefs") == 0;
}


static void
forget_target(int32 token)
{
	pthread_mutex_lock(&sLock);
	if (token < sTargetCount)
		sTargets[token].port = -1;
	pthread_mutex_unlock(&sLock);
	_kern_stop_notifying(sPort, token);
}


static void
forward(const uint8* buffer, ssize_t size)
{
	const kmessage_header* header = (const kmessage_header*)buffer;
	uint8 message[R5_MESSAGE_SIZE + 64];
	uint8 messenger[64];
	target to;
	status_t status;

	if (size < (ssize_t)sizeof(kmessage_header)
		|| header->magic != KMESSAGE_MAGIC || header->size > size)
		return;

	pthread_mutex_lock(&sLock);
	to.port = -1;
	if (header->targetToken >= 0 && header->targetToken < sTargetCount)
		to = sTargets[header->targetToken];
	pthread_mutex_unlock(&sLock);
	if (to.port < 0)
		return;
	if (is_packagefs_mount(buffer, header->size))
		return;

	sR5.ctor(message, header->what);
	add_fields(message, buffer, header->size);
	sR5.messengerCtor(messenger);
	status = sR5.send(message, to.port, to.token,
		to.token == R5_PREFERRED_TOKEN, SEND_TIMEOUT, 0, messenger);
	sR5.messengerDtor(messenger, 2);
	sR5.dtor(message, 2);

	if (status == B_BAD_PORT_ID)
		forget_target(header->targetToken);
	else if (status != B_OK)
		fprintf(stderr, "r5shim: notification to port %ld: %s\n",
			(long)to.port, strerror(status));
}


static int32
translator(void* data)
{
	int32 capacity = 4096;
	uint8* buffer = (uint8*)malloc(capacity);

	while (buffer != NULL) {
		int32 code;
		ssize_t size = port_buffer_size(sPort);
		if (size == B_INTERRUPTED)
			continue;
		if (size < 0)
			break;
		if (size > capacity) {
			uint8* bigger = (uint8*)realloc(buffer, size);
			if (bigger == NULL)
				break;
			buffer = bigger;
			capacity = size;
		}
		size = read_port(sPort, &code, buffer, capacity);
		if (size == B_INTERRUPTED)
			continue;
		if (size < 0)
			break;
		if (code == PORT_MESSAGE_CODE)
			forward(buffer, size);
	}
	free(buffer);
	return 0;
}


/*!	Called with sLock held. */
static status_t
start_translator(void)
{
	thread_id thread;

	if (sPort >= 0 && sTeam != getpid()) {
		/* A forked child: the port and thread are the parent's. */
		sPort = -1;
		sTargetCount = 0;
	}
	if (sPort >= 0)
		return B_OK;
	if (!resolve_r5_libbe())
		return B_ERROR;
	sPort = create_port(PORT_CAPACITY, "r5shim notifications");
	if (sPort < 0)
		return sPort;
	thread = spawn_thread(translator, "r5shim notifications",
		B_NORMAL_PRIORITY, NULL);
	if (thread < 0 || resume_thread(thread) != B_OK) {
		delete_port(sPort);
		sPort = -1;
		return B_ERROR;
	}
	sTeam = getpid();
	return B_OK;
}


/*!	Returns the port and token to give the kernel for an R5 app's port and
	token. With create false, only existing mappings are used. If R5 libbe
	isn't loaded, the app's own port and token are returned.
*/
void
r5_notify_target(port_id port, int32 token, int create, port_id* kernelPort,
	int32* kernelToken)
{
	int32 i;

	*kernelPort = port;
	*kernelToken = token;
	if (port < 0)
		return;

	pthread_mutex_lock(&sLock);
	if (start_translator() != B_OK)
		goto out;
	for (i = 0; i < sTargetCount; i++) {
		if (sTargets[i].port == port && sTargets[i].token == token) {
			*kernelPort = sPort;
			*kernelToken = i;
			goto out;
		}
	}
	if (!create)
		goto out;
	/* A slot whose port died is reused (forget_target() stopped its node
	   monitors; a live query of a dead looper could still send one stray
	   message to the new owner). */
	for (i = 0; i < sTargetCount; i++) {
		if (sTargets[i].port < 0) {
			sTargets[i].port = port;
			sTargets[i].token = token;
			*kernelPort = sPort;
			*kernelToken = i;
			goto out;
		}
	}
	if (sTargetCount == sTargetCapacity) {
		int32 capacity = sTargetCapacity > 0 ? sTargetCapacity * 2 : 32;
		target* targets = (target*)realloc(sTargets,
			capacity * sizeof(target));
		if (targets == NULL)
			goto out;
		sTargets = targets;
		sTargetCapacity = capacity;
	}
	sTargets[sTargetCount].port = port;
	sTargets[sTargetCount].token = token;
	*kernelPort = sPort;
	*kernelToken = sTargetCount++;

out:
	pthread_mutex_unlock(&sLock);
}
