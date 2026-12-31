/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Node monitor and live query messages for R5 apps (as shim/notify.c did
 * on 32-bit Renku).
 *
 * Renku's kernel sends these as KMessages (header magic 'kMsG') to the
 * target port with code 'pjpp'. R5's BLooper reads only R5's flattened
 * BMessage format ('FOB1'), so the kernel gets a port of r5run's own
 * instead of the app's: each (app port, app token) pair gets a token on
 * that port. A 64-bit thread reads the KMessages, writes each one as an R5
 * flattened message and sends it to the app's port, with R5's code
 * 'pjpp' and the app's token as the target, as R5's BMessage::_send_()
 * does.
 *
 * The R5 format: a header (magic 'FOB1', checksum, size, what, flags,
 * then the target token, -2 for the preferred handler: R5 libbe's
 * flatten_hdr), then per field a flags byte, type, item count (unless
 * single), data size, name length and name, then the data: fixed-size
 * items back to back, others each with an int32 size, padded to 8 bytes.
 * A zero flags byte ends it.
 *
 * Renku's field names and types are R5's (opcode, device, directory,
 * node, name, "from directory", ...); Renku adds a few ("from name",
 * "node device", "fields", "cause"), which are passed on.
 */

#include <NodeMonitor.h>
#include <TypeConstants.h>
#include <fs_info.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "kobj.h"


#define KMESSAGE_MAGIC		0x6b4d7347	/* 'kMsG' */
#define PORT_MESSAGE_CODE	0x706a7070	/* 'pjpp' */
#define R5_MESSAGE_MAGIC	0x464f4231	/* 'FOB1' */
#define R5_PREFERRED_TOKEN	(-2)
/* A busy app must not hold up the others: while the thread waits, the
   kernel drops messages once the port is full. */
#define SEND_TIMEOUT		100000LL
#define PORT_CAPACITY		1000

#define R5_MESSAGE_VALID			0x01
#define R5_MESSAGE_INCLUDE_TARGET	0x02
#define R5_FIELD_VALID				0x01
#define R5_FIELD_FIXED_SIZE			0x04
#define R5_FIELD_SINGLE_ITEM		0x08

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


/*	#pragma mark - the R5 format */


typedef struct {
	uint8*	data;
	size_t	size;
	size_t	capacity;
	int		failed;
} buffer;


static uint8*
reserve(buffer* out, size_t size)
{
	uint8* at;
	if (out->size + size > out->capacity) {
		size_t capacity = (out->size + size) * 2 + 256;
		uint8* data = (uint8*)realloc(out->data, capacity);
		if (data == NULL) {
			out->failed = 1;
			return NULL;
		}
		out->data = data;
		out->capacity = capacity;
	}
	at = out->data + out->size;
	out->size += size;
	return at;
}


static void
put(buffer* out, const void* data, size_t size)
{
	uint8* at = reserve(out, size);
	if (at != NULL)
		memcpy(at, data, size);
}


static void
put32(buffer* out, uint32 value)
{
	put(out, &value, 4);
}


/*!	R5 libbe's header checksum: big-endian words, then the remaining bytes
	shifted in, adding the running value after each byte. */
static uint32
r5_checksum(const uint8* data, int32 size)
{
	uint32 sum = 0, rest = 0;
	for (; size > 3; data += 4, size -= 4)
		sum += __builtin_bswap32(*(const uint32*)data);
	for (; size > 0; data++, size--) {
		rest = (rest << 8) + *data;
		sum += rest;
	}
	return sum;
}


/*!	Writes the KMessage in buffer as an R5 flattened message to token.
	Returns the size, or -1. */
size_t r5_flatten_kmessage(const uint8* kmessage, int32 size, int32 token,
	uint8** _out);
size_t
r5_flatten_kmessage(const uint8* kmessage, int32 size, int32 token,
	uint8** _out)
{
	const kmessage_header* header = (const kmessage_header*)kmessage;
	int32 offset = ALIGN4((int32)sizeof(kmessage_header));
	buffer out = { NULL, 0, 0, 0 };
	uint8 flags = R5_MESSAGE_VALID | R5_MESSAGE_INCLUDE_TARGET;
	size_t headerSize;

	put32(&out, R5_MESSAGE_MAGIC);
	put32(&out, 0);					/* checksum */
	put32(&out, 0);					/* flattened size */
	put32(&out, header->what);
	put(&out, &flags, 1);
	put32(&out, (uint32)token);
	headerSize = out.size;

	while (offset + (int32)sizeof(kmessage_field) <= size) {
		const kmessage_field* field
			= (const kmessage_field*)(kmessage + offset);
		const uint8* data = kmessage + offset + field->headerSize;
		const uint8* end = kmessage + offset + field->fieldSize;
		int32 count = field->elementCount, i;
		size_t nameLength, dataSizeAt;
		uint8 fieldFlags = R5_FIELD_VALID, length;

		if (field->fieldSize <= 0 || offset + field->fieldSize > size
			|| field->headerSize <= 0 || count <= 0)
			break;
		nameLength = strnlen(field->name, 255);
		if (count == 1)
			fieldFlags |= R5_FIELD_SINGLE_ITEM;
		if (field->elementSize >= 0)
			fieldFlags |= R5_FIELD_FIXED_SIZE;
		put(&out, &fieldFlags, 1);
		put32(&out, field->type);
		if (count != 1)
			put32(&out, count);
		dataSizeAt = out.size;
		put32(&out, 0);
		length = (uint8)nameLength;
		put(&out, &length, 1);
		put(&out, field->name, nameLength);

		for (i = 0; i < count; i++) {
			int32 elementSize = field->elementSize;
			const uint8* element = data;
			if (elementSize >= 0) {
				element = data + elementSize * i;
				if (element + elementSize > end)
					break;
				put(&out, element, elementSize);
			} else {
				static const uint8 kZeros[8] = { 0 };
				size_t padded;
				if (data + 4 > end)
					break;
				elementSize = *(const int32*)data;
				element = data + 4;
				if (elementSize < 0 || element + elementSize > end)
					break;
				data = element + ALIGN4(elementSize);
				put32(&out, elementSize);
				put(&out, element, elementSize);
				padded = ((size_t)elementSize + 4 + 7) & ~(size_t)7;
				put(&out, kZeros, padded - 4 - elementSize);
			}
		}
		if (out.failed)
			break;
		*(uint32*)(out.data + dataSizeAt)
			= (uint32)(out.size - dataSizeAt - 4 - 1 - nameLength);
		offset = ALIGN4(offset + field->fieldSize);
	}

	flags = 0;
	put(&out, &flags, 1);
	if (out.failed) {
		free(out.data);
		return (size_t)-1;
	}
	((uint32*)out.data)[2] = (uint32)out.size;
	((uint32*)out.data)[1] = r5_checksum(out.data + 8, headerSize - 8);
	*_out = out.data;
	return out.size;
}


/*	#pragma mark - forwarding */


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


/*!	Renku's packagefs mounts are no R5 volumes. */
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
	uint8* message;
	size_t length;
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
	if (to.port < 0 || is_packagefs_mount(buffer, header->size))
		return;

	length = r5_flatten_kmessage(buffer, header->size, to.token, &message);
	if (length == (size_t)-1)
		return;
	status = write_port_etc(to.port, PORT_MESSAGE_CODE, message, length,
		B_RELATIVE_TIMEOUT, SEND_TIMEOUT);
	free(message);

	if (status == B_BAD_PORT_ID)
		forget_target(header->targetToken);
	else if (status != B_OK)
		fprintf(stderr, "r5run: notification to port %ld: %s\n",
			(long)to.port, strerror(status));
}


static int32
translator(void* data)
{
	int32 capacity = 4096;
	uint8* buffer = (uint8*)malloc(capacity);
	sigset_t all;

	/* signals to the team are R5's: they must go to R5 threads */
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, NULL);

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
		/* a forked child: the port and thread are the parent's */
		sPort = -1;
		sTargetCount = 0;
	}
	if (sPort >= 0)
		return B_OK;
	sPort = create_port(PORT_CAPACITY, "r5run notifications");
	if (sPort < 0)
		return sPort;
	thread = spawn_thread(translator, "r5run notifications",
		B_NORMAL_PRIORITY, NULL);
	if (thread < 0 || resume_thread(thread) != B_OK) {
		delete_port(sPort);
		sPort = -1;
		return B_ERROR;
	}
	sTeam = getpid();
	return B_OK;
}


/*!	The port and token to give the kernel for an R5 app's port and token
	(the fs calls that start node monitors and live queries use it). With
	create 0, only existing mappings are used. */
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
	/* a slot whose port died is reused (forget_target() stopped its node
	   monitors) */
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
