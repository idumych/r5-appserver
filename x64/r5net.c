/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Networking for R5 programs in r5run. R5's libnet.so makes no kernel
 * calls: its sockets are requests over ports (_FastIPC, _Transacter) to
 * R5's net_server, which doesn't run here. So r5run binds R5 programs'
 * libnet socket calls (r5_override_symbol: any R5 image's use of the
 * name, libnet's own included) to these, on Renku's sockets. The rest of
 * libnet (inet_addr, getservbyname, the settings) stays R5's.
 *
 * What differs from Renku (from R5's libraries and programs, objdump):
 *   AF_INET 1 (the same); SOCK_DGRAM 1, SOCK_STREAM 2 (swapped);
 *   protocols UDP 1, TCP 2, ICMP 3; SOL_SOCKET 1 with SO_DEBUG 1,
 *   SO_REUSEADDR 2, SO_NONBLOCK 3, SO_REUSEPORT 4, SO_FIONREAD 5;
 *   struct sockaddr_in is 12 bytes, a 16-bit family and no sin_len;
 *   fd_set as long as select()'s count needs; 32-bit hostent and timeval.
 * Sockets are Renku fds, so closesocket() is close(), and R5 programs can
 * read() and write() them too (R5 couldn't). The handlers return their
 * result in %eax and R5's errno in %edx (0: none); r5run's stub for the
 * symbol stores it through R5's _errnop().
 */

#include <OS.h>

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "r5run.h"


#define R5_AF_INET			1
#define R5_SOCK_DGRAM		1
#define R5_SOCK_STREAM		2
#define R5_SOCK_RAW			3
#define R5_IPPROTO_UDP		1
#define R5_IPPROTO_TCP		2
#define R5_IPPROTO_ICMP		3
#define R5_SOL_SOCKET		1
#define R5_SO_DEBUG			1
#define R5_SO_REUSEADDR		2
#define R5_SO_NONBLOCK		3
#define R5_SO_REUSEPORT		4
#define R5_SO_FIONREAD		5
#define R5_SOCKADDR_SIZE	12
#define R5_MSG_FLAGS		0x7		/* MSG_OOB, MSG_PEEK, MSG_DONTROUTE */

#define NET_CALL_BASE		0x200


//	#pragma mark - results and arguments


#define ARG(i)		(call->args[i])
#define SARG(i)		((int32)call->args[i])


static void
done(r5_call* call, int32 result)
{
	call->eax = (uint32)result;
	call->edx = 0;
}


static void
failed(r5_call* call, int error)
{
	call->eax = (uint32)-1;
	call->edx = (uint32)error;
}


static void
posix(r5_call* call, int result)
{
	if (result < 0)
		failed(call, errno);
	else
		done(call, result);
}


/*!	R5's memory at address, or NULL; address 0 is NULL, an error unless
	optional. */
static void*
r5_memory(uint32 address, size_t size, int write, int optional, int* ok)
{
	*ok = 1;
	if (address == 0) {
		*ok = optional;
		return NULL;
	}
	if (size > 0 && r5_check_range(address, size, write) != 0) {
		*ok = 0;
		return NULL;
	}
	return r5_ptr(address);
}


#define MEMORY(var, i, size, write, optional) \
	int var##Ok; \
	void* var = r5_memory(ARG(i), (size), (write), (optional), &var##Ok); \
	if (!var##Ok) { \
		failed(call, B_BAD_ADDRESS); \
		return; \
	}


//	#pragma mark - addresses


/*!	R5's sockaddr_in to Renku's; 0 or an errno. */
static int
from_r5_address(uint32 address, uint32 length, struct sockaddr_in* out)
{
	uint8* r5;
	uint16 family;
	if (length < 8)
		return EINVAL;
	if (r5_check_range(address, 8, 0) != 0)
		return B_BAD_ADDRESS;
	r5 = (uint8*)r5_ptr(address);
	memcpy(&family, r5, 2);
	memset(out, 0, sizeof(*out));
	out->sin_len = sizeof(*out);
	out->sin_family = family == R5_AF_INET ? AF_INET : family;
	memcpy(&out->sin_port, r5 + 2, 2);
	memcpy(&out->sin_addr, r5 + 4, 4);
	return 0;
}


/*!	Renku's address to R5's buffer at address, with R5's int length at
	lengthAddress (in: the room, out: the size). 0 or an errno. */
static int
to_r5_address(const struct sockaddr_in* in, uint32 address,
	uint32 lengthAddress)
{
	uint8 r5[R5_SOCKADDR_SIZE];
	int32* length;
	uint16 family = in->sin_family == AF_INET ? R5_AF_INET : in->sin_family;
	if (address == 0)
		return 0;
	if (lengthAddress == 0 || r5_check_range(lengthAddress, 4, 1) != 0)
		return B_BAD_ADDRESS;
	length = (int32*)r5_ptr(lengthAddress);
	memset(r5, 0, sizeof(r5));
	memcpy(r5, &family, 2);
	memcpy(r5 + 2, &in->sin_port, 2);
	memcpy(r5 + 4, &in->sin_addr, 4);
	if (*length < 0)
		return EINVAL;
	if (*length > 0) {
		size_t size = *length < R5_SOCKADDR_SIZE ? *length : R5_SOCKADDR_SIZE;
		if (r5_check_range(address, size, 1) != 0)
			return B_BAD_ADDRESS;
		memcpy(r5_ptr(address), r5, size);
	}
	*length = R5_SOCKADDR_SIZE;
	return 0;
}


//	#pragma mark - sockets


/*	R5's ICMP sockets give the ICMP message; Renku's raw ones give the IP
	header too, which recv*() strip for these fds. */

#define ICMP_FDS	1024

static uint32 sIcmpFds[ICMP_FDS / 32];


static int
is_icmp(int fd)
{
	return fd >= 0 && fd < ICMP_FDS
		&& (sIcmpFds[fd / 32] & (1u << (fd % 32))) != 0;
}


static void
set_icmp(int fd, int icmp)
{
	if (fd < 0 || fd >= ICMP_FDS)
		return;
	if (icmp)
		atomic_or((int32*)&sIcmpFds[fd / 32], 1u << (fd % 32));
	else
		atomic_and((int32*)&sIcmpFds[fd / 32], ~(1u << (fd % 32)));
}


/*!	recvfrom() for an ICMP fd: without the IP header. */
static ssize_t
recv_icmp(int fd, void* buffer, size_t size, int flags,
	struct sockaddr* address, socklen_t* length)
{
	uint8 packet[65536];
	ssize_t result = recvfrom(fd, packet, sizeof(packet), flags, address,
		length);
	size_t header;
	if (result <= 0)
		return result;
	header = (packet[0] & 0xf) * 4;
	if ((packet[0] >> 4) != 4 || header > (size_t)result)
		header = 0;
	result -= header;
	if ((size_t)result > size)
		result = size;
	memcpy(buffer, packet + header, result);
	return result;
}


static void
net_socket(r5_call* call)
{
	int family = SARG(0) == R5_AF_INET ? AF_INET : SARG(0);
	int type, protocol;

	switch (SARG(1)) {
		case R5_SOCK_DGRAM:		type = SOCK_DGRAM; break;
		case R5_SOCK_STREAM:	type = SOCK_STREAM; break;
		case R5_SOCK_RAW:		type = SOCK_RAW; break;
		default:				failed(call, EPROTOTYPE); return;
	}
	switch (SARG(2)) {
		case 0:					protocol = 0; break;
		case R5_IPPROTO_UDP:	protocol = IPPROTO_UDP; break;
		case R5_IPPROTO_TCP:	protocol = IPPROTO_TCP; break;
		case R5_IPPROTO_ICMP:
			/* R5's ping: a datagram ICMP socket. Renku's are raw. */
			protocol = IPPROTO_ICMP;
			type = SOCK_RAW;
			break;
		default:				failed(call, EPROTONOSUPPORT); return;
	}
	{
		int fd = socket(family, type, protocol);
		if (fd >= 0)
			set_icmp(fd, protocol == IPPROTO_ICMP);
		posix(call, fd);
	}
}


static void
net_bind_connect(r5_call* call, int connecting)
{
	struct sockaddr_in address;
	int error = from_r5_address(ARG(1), ARG(2), &address);
	if (error != 0) {
		failed(call, error);
		return;
	}
	posix(call, connecting
		? connect(SARG(0), (struct sockaddr*)&address, sizeof(address))
		: bind(SARG(0), (struct sockaddr*)&address, sizeof(address)));
}


static void net_bind(r5_call* call) { net_bind_connect(call, 0); }
static void net_connect(r5_call* call) { net_bind_connect(call, 1); }
static void net_listen(r5_call* call) { posix(call, listen(SARG(0), SARG(1))); }
static void
net_closesocket(r5_call* call)
{
	set_icmp(SARG(0), 0);
	posix(call, close(SARG(0)));
}
static void net_shutdown(r5_call* call) { posix(call, shutdown(SARG(0), SARG(1))); }


static void
net_accept(r5_call* call)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int fd, error;
	memset(&address, 0, sizeof(address));
	fd = accept(SARG(0), (struct sockaddr*)&address, &length);
	if (fd < 0) {
		failed(call, errno);
		return;
	}
	error = to_r5_address(&address, ARG(1), ARG(2));
	if (error != 0) {
		close(fd);
		failed(call, error);
		return;
	}
	done(call, fd);
}


static void
net_name(r5_call* call, int peer)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int error;
	memset(&address, 0, sizeof(address));
	if ((peer ? getpeername(SARG(0), (struct sockaddr*)&address, &length)
			: getsockname(SARG(0), (struct sockaddr*)&address, &length))
		< 0) {
		failed(call, errno);
		return;
	}
	error = to_r5_address(&address, ARG(1), ARG(2));
	if (error != 0)
		failed(call, error);
	else
		done(call, 0);
}


static void net_getsockname(r5_call* call) { net_name(call, 0); }
static void net_getpeername(r5_call* call) { net_name(call, 1); }


/*	R5's ftpd accepts in two teams: _b_pre_accept() in the server waits
	for a connection, then the server starts a child (load_image), and
	_b_post_accept() in the child gets the connection. R5's net_server
	handed it over; here the connection is a Renku fd at a fixed number,
	which the child inherits and takes. */

#define HANDOVER_FD		250


static void
net_pre_accept(r5_call* call)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int fd, error;
	memset(&address, 0, sizeof(address));
	fd = accept(SARG(0), (struct sockaddr*)&address, &length);
	if (fd < 0) {
		failed(call, errno);
		return;
	}
	error = to_r5_address(&address, ARG(1), ARG(2));
	if (error == 0 && dup2(fd, HANDOVER_FD) < 0)
		error = errno;
	close(fd);
	if (error != 0) {
		failed(call, error);
		return;
	}
	done(call, 0);
}


/*!	(R5 address, its length, ...): the connection, with its peer in R5's
	address. */
static void
net_post_accept(r5_call* call)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	int32 r5Length = R5_SOCKADDR_SIZE;
	int fd = fcntl(HANDOVER_FD, F_DUPFD, 0);
	if (fd < 0) {
		failed(call, errno == EBADF ? EINVAL : errno);
		return;
	}
	close(HANDOVER_FD);
	fcntl(fd, F_SETFD, 0);
	memset(&address, 0, sizeof(address));
	if (ARG(0) != 0 && ARG(1) >= 8
		&& getpeername(fd, (struct sockaddr*)&address, &length) == 0
		&& r5_check_range(ARG(0), ARG(1) < R5_SOCKADDR_SIZE ? ARG(1)
			: R5_SOCKADDR_SIZE, 1) == 0) {
		uint8 r5[R5_SOCKADDR_SIZE];
		uint16 family = R5_AF_INET;
		memset(r5, 0, sizeof(r5));
		memcpy(r5, &family, 2);
		memcpy(r5 + 2, &address.sin_port, 2);
		memcpy(r5 + 4, &address.sin_addr, 4);
		if ((int32)ARG(1) < r5Length)
			r5Length = ARG(1);
		memcpy(r5_ptr(ARG(0)), r5, r5Length);
	}
	done(call, fd);
}


//	#pragma mark - data


static void
net_send(r5_call* call)
{
	MEMORY(buffer, 1, ARG(2), 0, 0);
	posix(call, send(SARG(0), buffer, ARG(2), ARG(3) & R5_MSG_FLAGS));
}


static void
net_recv(r5_call* call)
{
	MEMORY(buffer, 1, ARG(2), 1, 0);
	if (is_icmp(SARG(0))) {
		posix(call, recv_icmp(SARG(0), buffer, ARG(2),
			ARG(3) & R5_MSG_FLAGS, NULL, NULL));
		return;
	}
	posix(call, recv(SARG(0), buffer, ARG(2), ARG(3) & R5_MSG_FLAGS));
}


static void
net_sendto(r5_call* call)
{
	struct sockaddr_in address;
	int error;
	MEMORY(buffer, 1, ARG(2), 0, 0);
	if (ARG(4) == 0) {
		posix(call, send(SARG(0), buffer, ARG(2), ARG(3) & R5_MSG_FLAGS));
		return;
	}
	error = from_r5_address(ARG(4), ARG(5), &address);
	if (error != 0) {
		failed(call, error);
		return;
	}
	posix(call, sendto(SARG(0), buffer, ARG(2), ARG(3) & R5_MSG_FLAGS,
		(struct sockaddr*)&address, sizeof(address)));
}


static void
net_recvfrom(r5_call* call)
{
	struct sockaddr_in address;
	socklen_t length = sizeof(address);
	ssize_t result;
	int error;
	MEMORY(buffer, 1, ARG(2), 1, 0);
	memset(&address, 0, sizeof(address));
	result = (is_icmp(SARG(0)) ? recv_icmp : recvfrom)(SARG(0), buffer,
		ARG(2), ARG(3) & R5_MSG_FLAGS, (struct sockaddr*)&address, &length);
	if (result < 0) {
		failed(call, errno);
		return;
	}
	error = to_r5_address(&address, ARG(4), ARG(5));
	if (error != 0)
		failed(call, error);
	else
		done(call, (int32)result);
}


//	#pragma mark - options


/*!	R5's level and option to Renku's; 0 if Renku has no such option. */
static int
socket_option(int r5Level, int r5Option, int* level, int* option)
{
	if (r5Level == R5_SOL_SOCKET) {
		*level = SOL_SOCKET;
		switch (r5Option) {
			case R5_SO_DEBUG:		*option = SO_DEBUG; return 1;
			case R5_SO_REUSEADDR:	*option = SO_REUSEADDR; return 1;
			case R5_SO_NONBLOCK:	*option = SO_NONBLOCK; return 1;
			case R5_SO_REUSEPORT:	*option = SO_REUSEPORT; return 1;
			default:				return 0;
		}
	}
	if (r5Level == R5_IPPROTO_TCP && r5Option == TCP_NODELAY) {
		*level = IPPROTO_TCP;
		*option = TCP_NODELAY;
		return 1;
	}
	return 0;
}


/*!	Options Renku doesn't have (R5's IP options) are accepted and
	ignored: nothing a program depends on. */
static void
net_setsockopt(r5_call* call)
{
	int level, option, value;
	int32 r5Value = 0;
	MEMORY(buffer, 3, ARG(4), 0, 1);
	if (!socket_option(SARG(1), SARG(2), &level, &option)) {
		done(call, 0);
		return;
	}
	if (buffer != NULL && ARG(4) >= 4)
		memcpy(&r5Value, buffer, 4);
	if (option == SO_NONBLOCK) {
		int flags = fcntl(SARG(0), F_GETFL);
		posix(call, flags < 0 ? flags : fcntl(SARG(0), F_SETFL,
			r5Value != 0 ? flags | O_NONBLOCK : flags & ~O_NONBLOCK));
		return;
	}
	value = r5Value;
	posix(call, setsockopt(SARG(0), level, option, &value, sizeof(value)));
}


static void
net_getsockopt(r5_call* call)
{
	int level, option, value = 0;
	socklen_t length = sizeof(value);
	int32* r5Length;
	MEMORY(buffer, 3, 4, 1, 0);
	MEMORY(lengthBuffer, 4, 4, 1, 0);
	r5Length = (int32*)lengthBuffer;
	if (*r5Length < 4) {
		failed(call, EINVAL);
		return;
	}
	if (SARG(1) == R5_SOL_SOCKET && SARG(2) == R5_SO_FIONREAD) {
		if (ioctl(SARG(0), FIONREAD, &value, sizeof(value)) < 0) {
			failed(call, errno);
			return;
		}
	} else if (SARG(1) == R5_SOL_SOCKET && SARG(2) == R5_SO_NONBLOCK) {
		int flags = fcntl(SARG(0), F_GETFL);
		if (flags < 0) {
			failed(call, errno);
			return;
		}
		value = (flags & O_NONBLOCK) != 0;
	} else if (socket_option(SARG(1), SARG(2), &level, &option)) {
		if (getsockopt(SARG(0), level, option, &value, &length) < 0) {
			failed(call, errno);
			return;
		}
	}
	memcpy(buffer, &value, 4);
	*r5Length = 4;
	done(call, 0);
}


//	#pragma mark - select


static int32 sInterrupts;


/*!	R5's: wakes this team's threads that wait in select(). telnet ends
	its other thread so. */
static void
net_socket_interrupt(r5_call* call)
{
	atomic_add(&sInterrupts, 1);
	done(call, 0);
}


/*!	select() in slices of 100 ms, so that _socket_interrupt() can end it
	(EINTR). R5's fd_sets are as long as count needs. */
static void
net_select(r5_call* call)
{
	int count = SARG(0);
	fd_set sets[3];
	void* given[3];
	size_t bytes;
	int32 interrupts = atomic_get(&sInterrupts);
	bigtime_t end = 0;
	int i, result;

	if (count < 0 || count > FD_SETSIZE) {
		failed(call, EINVAL);
		return;
	}
	bytes = (count + 31) / 32 * 4;
	for (i = 0; i < 3; i++) {
		int ok;
		given[i] = r5_memory(ARG(1 + i), bytes, 1, 1, &ok);
		if (!ok) {
			failed(call, B_BAD_ADDRESS);
			return;
		}
	}
	if (ARG(4) != 0) {
		int32 timeval[2];
		if (r5_check_range(ARG(4), 8, 0) != 0) {
			failed(call, B_BAD_ADDRESS);
			return;
		}
		memcpy(timeval, r5_ptr(ARG(4)), 8);
		end = system_time() + (bigtime_t)timeval[0] * 1000000 + timeval[1];
	}

	for (;;) {
		struct timeval slice = { 0, 100000 };
		bigtime_t now = system_time();
		for (i = 0; i < 3; i++) {
			FD_ZERO(&sets[i]);
			if (given[i] != NULL)
				memcpy(&sets[i], given[i], bytes);
		}
		if (ARG(4) != 0 && end - now < 100000)
			slice.tv_usec = end > now ? end - now : 0;
		result = select(count, given[0] != NULL ? &sets[0] : NULL,
			given[1] != NULL ? &sets[1] : NULL,
			given[2] != NULL ? &sets[2] : NULL, &slice);
		if (result != 0 || (ARG(4) != 0 && system_time() >= end))
			break;
		if (atomic_get(&sInterrupts) != interrupts) {
			failed(call, EINTR);
			return;
		}
	}
	if (result < 0) {
		failed(call, errno);
		return;
	}
	for (i = 0; i < 3; i++) {
		if (given[i] != NULL)
			memcpy(given[i], &sets[i], bytes);
	}
	done(call, result);
}


//	#pragma mark - host names


/*	R5 gets a hostent and h_errno in its own memory: one area below 4 GB,
	as R5's libnet had one static hostent too. */

#define NET_AREA_SIZE	(B_PAGE_SIZE * 4)

typedef struct r5_hostent {
	uint32	h_name;
	uint32	h_aliases;
	int32	h_addrtype;
	int32	h_length;
	uint32	h_addr_list;
} r5_hostent;

static uint8* sNetArea;
static int32* sHostError;


static uint8*
net_area(void)
{
	static int32 sLock;
	if (sNetArea != NULL)
		return sNetArea;
	while (atomic_test_and_set(&sLock, 1, 0) != 0)
		snooze(1000);
	if (sNetArea == NULL) {
		uint32 address;
		r5_mem_lock();
		if (r5_find_range(0, NET_AREA_SIZE, B_PAGE_SIZE, &address) == 0) {
			void* pointer = r5_ptr(address);
			if (create_area("r5 net", &pointer, B_EXACT_ADDRESS,
					NET_AREA_SIZE, B_NO_LOCK,
					B_READ_AREA | B_WRITE_AREA) >= 0) {
				sHostError = (int32*)pointer;
				sNetArea = (uint8*)pointer;
			}
		}
		r5_mem_unlock();
	}
	atomic_set(&sLock, 0);
	return sNetArea;
}


/*!	Copies Renku's hostent into R5's memory; returns its R5 address. */
static uint32
to_r5_hostent(const struct hostent* host)
{
	uint8* area = net_area();
	uint8* at;
	uint8* end;
	r5_hostent* r5;
	uint32* list;
	int count = 0, i;
	size_t nameLength;

	if (area == NULL || host->h_addrtype != AF_INET || host->h_length != 4)
		return 0;
	while (host->h_addr_list[count] != NULL && count < 32)
		count++;
	at = area + 8;	/* h_errno first */
	end = area + NET_AREA_SIZE;
	r5 = (r5_hostent*)at;
	at += sizeof(r5_hostent);
	list = (uint32*)at;
	at += (count + 1) * 4;
	memset(at, 0, 4);	/* the empty alias list */
	r5->h_aliases = r5_addr(at);
	at += 4;
	for (i = 0; i < count; i++) {
		memcpy(at, host->h_addr_list[i], 4);
		list[i] = r5_addr(at);
		at += 4;
	}
	list[count] = 0;
	nameLength = strlen(host->h_name) + 1;
	if (at + nameLength > end)
		nameLength = end - at;
	memcpy(at, host->h_name, nameLength);
	at[nameLength - 1] = '\0';
	r5->h_name = r5_addr(at);
	r5->h_addrtype = R5_AF_INET;
	r5->h_length = 4;
	r5->h_addr_list = r5_addr(list);
	return r5_addr(r5);
}


static void
host_result(r5_call* call, const struct hostent* host)
{
	uint32 r5 = 0;
	if (net_area() != NULL)
		*sHostError = host != NULL ? 0 : h_errno;
	if (host != NULL)
		r5 = to_r5_hostent(host);
	done(call, (int32)r5);
}


/*!	R5's string at address, checked; NULL if it isn't readable. Host
	names are short: one page at most. */
static const char*
r5_string(uint32 address)
{
	const char* string;
	size_t length;
	if (address == 0 || r5_check_range(address, 1, 0) != 0)
		return NULL;
	string = (const char*)r5_ptr(address);
	length = strnlen(string, B_PAGE_SIZE - (address % B_PAGE_SIZE));
	if (r5_check_range(address, length + 1, 0) != 0)
		return NULL;
	return string;
}


static void
net_gethostbyname(r5_call* call)
{
	const char* name = r5_string(ARG(0));
	if (name == NULL) {
		failed(call, B_BAD_ADDRESS);
		return;
	}
	host_result(call, gethostbyname(name));
}


static void
net_gethostbyaddr(r5_call* call)
{
	int type = SARG(2) == R5_AF_INET ? AF_INET : SARG(2);
	MEMORY(address, 0, ARG(1), 0, 0);
	host_result(call, gethostbyaddr(address, ARG(1), type));
}


static void
net_gethostname(r5_call* call)
{
	MEMORY(buffer, 0, ARG(1), 1, 0);
	posix(call, gethostname((char*)buffer, ARG(1)));
}


static void
net_h_errnop(r5_call* call)
{
	done(call, net_area() != NULL ? (int32)r5_addr(sHostError) : 0);
}


static void
net_herror(r5_call* call)
{
	char line[512];
	const char* prefix = r5_string(ARG(0));
	int error = net_area() != NULL ? *sHostError : 0;
	if (prefix == NULL)
		prefix = "";
	snprintf(line, sizeof(line), "%.256s%s%s\n", prefix,
		prefix[0] != '\0' ? ": " : "", hstrerror(error));
	write(2, line, strlen(line));
	done(call, 0);
}


//	#pragma mark - registration


static const struct {
	const char*		name;
	int				args;
	r5_syscall_fn	fn;
} kNetCalls[] = {
	{ "socket", 3, net_socket },
	{ "bind", 3, net_bind },
	{ "connect", 3, net_connect },
	{ "listen", 2, net_listen },
	{ "accept", 3, net_accept },
	{ "_b_pre_accept", 3, net_pre_accept },
	{ "_b_post_accept", 4, net_post_accept },
	{ "closesocket", 1, net_closesocket },
	{ "shutdown", 2, net_shutdown },
	{ "getsockname", 3, net_getsockname },
	{ "getpeername", 3, net_getpeername },
	{ "send", 4, net_send },
	{ "recv", 4, net_recv },
	{ "sendto", 6, net_sendto },
	{ "recvfrom", 6, net_recvfrom },
	{ "setsockopt", 5, net_setsockopt },
	{ "getsockopt", 5, net_getsockopt },
	{ "select", 5, net_select },
	{ "_socket_interrupt", 0, net_socket_interrupt },
	{ "gethostbyname", 1, net_gethostbyname },
	{ "gethostbyaddr", 3, net_gethostbyaddr },
	{ "gethostname", 2, net_gethostname },
	{ "_h_errnop", 0, net_h_errnop },
	{ "herror", 1, net_herror },
};


/*!	Registers the calls and binds R5's libnet symbols to them; r5run
	calls it before loading the program. */
void
r5_register_net(void)
{
	uint32 i;
	for (i = 0; i < sizeof(kNetCalls) / sizeof(kNetCalls[0]); i++) {
		r5_register_syscall(NET_CALL_BASE + i, kNetCalls[i].name,
			kNetCalls[i].args, kNetCalls[i].fn);
		r5_override_symbol(kNetCalls[i].name, NET_CALL_BASE + i);
	}
}
