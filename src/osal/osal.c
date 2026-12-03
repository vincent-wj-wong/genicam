/*
 * Threading and clock primitives adapted from ipc_core/lib/osal.c.
 *
 * Copyright (C) 2025 - UNI-T Inc.
 * Author: Vincent Wong <vincent.wj.wong@gmail.com>
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "osal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#ifdef GC_OSAL_MODULE_PATH
#include <dlfcn.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#ifdef __linux__
#include <netpacket/packet.h>
#include <sys/eventfd.h>
#endif
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif

#ifdef GC_OSAL_MODULE_PATH
int osal_module_path(const void *address, char *path, size_t capacity)
{
#ifdef _WIN32
	HMODULE module;
	DWORD count;

	if (!address || !path || !capacity || capacity > UINT32_MAX)
		return GC_INVALID;
	if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
				GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				(const char *)address, &module))
		return GC_NOT_FOUND;
	count = GetModuleFileNameA(module, path, (DWORD)capacity);
	if (!count)
		return GC_IO;
	return count < capacity ? GC_OK : GC_BUFFER_SMALL;
#else
	Dl_info info;
	char *absolute;
	size_t size;

	if (!address || !path || !capacity)
		return GC_INVALID;
	if (!dladdr(address, &info) || !info.dli_fname)
		return GC_NOT_FOUND;
	absolute = realpath(info.dli_fname, NULL);
	if (!absolute)
		return GC_NOT_FOUND;
	size = strlen(absolute) + 1;
	if (size <= capacity)
		memcpy(path, absolute, size);
	free(absolute);
	return size <= capacity ? GC_OK : GC_BUFFER_SMALL;
#endif
}
#endif

#ifdef _WIN32
static SRWLOCK global_lock = SRWLOCK_INIT;
#else
static pthread_mutex_t global_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

void osal_global_lock(void)
{
#ifdef _WIN32
	AcquireSRWLockExclusive(&global_lock);
#else
	pthread_mutex_lock(&global_lock);
#endif
}

void osal_global_unlock(void)
{
#ifdef _WIN32
	ReleaseSRWLockExclusive(&global_lock);
#else
	pthread_mutex_unlock(&global_lock);
#endif
}

struct osal_mutex {
#ifdef _WIN32
	CRITICAL_SECTION native;
#else
	pthread_mutex_t native;
#endif
};

struct osal_thread {
#ifdef _WIN32
	HANDLE native;
#else
	pthread_t native;
#endif
	void (*run)(void *);
	void *arg;
};

struct osal_mutex *osal_mutex_create(void)
{
	struct osal_mutex *lock = malloc(sizeof(*lock));

	if (!lock)
		return NULL;
#ifdef _WIN32
	if (!InitializeCriticalSectionAndSpinCount(&lock->native, 0)) {
#else
	if (pthread_mutex_init(&lock->native, NULL)) {
#endif
		free(lock);
		return NULL;
	}
	return lock;
}

void osal_mutex_destroy(struct osal_mutex *lock)
{
#ifdef _WIN32
	DeleteCriticalSection(&lock->native);
#else
	pthread_mutex_destroy(&lock->native);
#endif
	free(lock);
}

void osal_mutex_lock(struct osal_mutex *lock)
{
#ifdef _WIN32
	EnterCriticalSection(&lock->native);
#else
	pthread_mutex_lock(&lock->native);
#endif
}

void osal_mutex_unlock(struct osal_mutex *lock)
{
#ifdef _WIN32
	LeaveCriticalSection(&lock->native);
#else
	pthread_mutex_unlock(&lock->native);
#endif
}

#ifndef _WIN32
static int init_cond(pthread_cond_t *cond)
{
	pthread_condattr_t attr;
	int rc;

	rc = pthread_condattr_init(&attr);
	if (rc)
		return rc;
#ifndef __APPLE__
	rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
	if (!rc)
		rc = pthread_cond_init(cond, &attr);
	pthread_condattr_destroy(&attr);
	return rc;
}
#endif

struct osal_cond {
#ifdef _WIN32
	CONDITION_VARIABLE native;
#else
	pthread_cond_t native;
#endif
};

struct osal_cond *osal_cond_create(void)
{
	struct osal_cond *cond = malloc(sizeof(*cond));

	if (!cond)
		return NULL;
#ifdef _WIN32
	InitializeConditionVariable(&cond->native);
#else
	if (init_cond(&cond->native)) {
		free(cond);
		return NULL;
	}
#endif
	return cond;
}

void osal_cond_destroy(struct osal_cond *cond)
{
	if (!cond)
		return;
#ifndef _WIN32
	pthread_cond_destroy(&cond->native);
#endif
	free(cond);
}

void osal_cond_broadcast(struct osal_cond *cond)
{
#ifdef _WIN32
	WakeAllConditionVariable(&cond->native);
#else
	pthread_cond_broadcast(&cond->native);
#endif
}

int osal_cond_wait(struct osal_cond *cond, struct osal_mutex *lock, uint64_t deadline)
{
#ifdef _WIN32
	DWORD delay = deadline == UINT64_MAX ? INFINITE : osal_remaining_ms(deadline);

	if (SleepConditionVariableCS(&cond->native, &lock->native, delay))
		return GC_OK;
	return GetLastError() == ERROR_TIMEOUT ? GC_TIMEOUT : GC_IO;
#else
	struct timespec end;
	int rc;

	if (deadline == UINT64_MAX) {
		rc = pthread_cond_wait(&cond->native, &lock->native);
	} else {
#ifdef __APPLE__
		uint64_t now = osal_monotonic_us();

		deadline = deadline > now ? deadline - now : 0;
#endif
		end.tv_sec = deadline / 1000000;
		end.tv_nsec = (deadline % 1000000) * 1000;
#ifdef __APPLE__
		rc = pthread_cond_timedwait_relative_np(&cond->native, &lock->native, &end);
#else
		rc = pthread_cond_timedwait(&cond->native, &lock->native, &end);
#endif
	}
	if (rc)
		return rc == ETIMEDOUT ? GC_TIMEOUT : GC_IO;
	return GC_OK;
#endif
}

#ifdef _WIN32
static DWORD WINAPI run_thread(void *arg)
#else
static void *run_thread(void *arg)
#endif
{
	struct osal_thread *thread = arg;

	thread->run(thread->arg);
#ifdef _WIN32
	return 0;
#else
	return NULL;
#endif
}

struct osal_thread *osal_thread_create(void (*run)(void *), void *arg)
{
	struct osal_thread *thread = malloc(sizeof(*thread));

	if (!thread)
		return NULL;
	thread->run = run;
	thread->arg = arg;
#ifdef _WIN32
	thread->native = CreateThread(NULL, 0, run_thread, thread, 0, NULL);
	if (!thread->native) {
#else
	if (pthread_create(&thread->native, NULL, run_thread, thread)) {
#endif
		free(thread);
		return NULL;
	}
	return thread;
}

void osal_thread_join(struct osal_thread *thread)
{
#ifdef _WIN32
	WaitForSingleObject(thread->native, INFINITE);
	CloseHandle(thread->native);
#else
	pthread_join(thread->native, NULL);
#endif
	free(thread);
}

struct osal_event {
#ifdef _WIN32
	HANDLE handle;
#else
	pthread_mutex_t lock;
	pthread_cond_t ready;
	int set;
#endif
};

struct osal_event *osal_event_create(void)
{
	struct osal_event *event = calloc(1, sizeof(*event));

	if (!event)
		return NULL;
#ifdef _WIN32
	event->handle = CreateEvent(NULL, TRUE, FALSE, NULL);
	if (!event->handle)
		goto error;
#else
	if (pthread_mutex_init(&event->lock, NULL))
		goto error;
	if (init_cond(&event->ready))
		goto destroy_lock;
#endif
	return event;

#ifndef _WIN32
destroy_lock:
	pthread_mutex_destroy(&event->lock);
#endif
error:
	free(event);
	return NULL;
}

void osal_event_destroy(struct osal_event *event)
{
	if (!event)
		return;
#ifdef _WIN32
	CloseHandle(event->handle);
#else
	pthread_cond_destroy(&event->ready);
	pthread_mutex_destroy(&event->lock);
#endif
	free(event);
}

void osal_event_set(struct osal_event *event)
{
#ifdef _WIN32
	SetEvent(event->handle);
#else
	pthread_mutex_lock(&event->lock);
	event->set = 1;
	pthread_cond_broadcast(&event->ready);
	pthread_mutex_unlock(&event->lock);
#endif
}

int osal_event_wait(struct osal_event *event, unsigned int timeout_ms)
{
#ifdef _WIN32
	DWORD delay = timeout_ms == INFINITE ? INFINITE - 1 : timeout_ms;
	DWORD result = WaitForSingleObject(event->handle, delay);

	if (result == WAIT_OBJECT_0)
		return GC_OK;
	return result == WAIT_TIMEOUT ? GC_TIMEOUT : GC_IO;
#else
	uint64_t deadline = osal_deadline(timeout_ms);
	uint64_t when = deadline;
	struct timespec end;
	int rc = 0;

	pthread_mutex_lock(&event->lock);
	while (!event->set && !rc) {
#ifdef __APPLE__
		uint64_t now = osal_monotonic_us();

		when = deadline > now ? deadline - now : 0;
#endif
		end.tv_sec = when / 1000000;
		end.tv_nsec = (when % 1000000) * 1000;
#ifdef __APPLE__
		rc = pthread_cond_timedwait_relative_np(&event->ready, &event->lock, &end);
#else
		rc = pthread_cond_timedwait(&event->ready, &event->lock, &end);
#endif
	}
	if (event->set)
		rc = 0;
	pthread_mutex_unlock(&event->lock);
	if (rc)
		return rc == ETIMEDOUT ? GC_TIMEOUT : GC_IO;
	return GC_OK;
#endif
}

uint64_t osal_monotonic_us(void)
{
#ifdef _WIN32
	LARGE_INTEGER freq;
	LARGE_INTEGER cnt;
	uint64_t f;
	uint64_t c;

	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&cnt);
	f = (uint64_t)freq.QuadPart;
	c = (uint64_t)cnt.QuadPart;
	return (c / f) * 1000000ULL + ((c % f) * 1000000ULL) / f;
#else
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000;
#endif
}

void osal_msleep(unsigned int ms)
{
#ifdef _WIN32
	Sleep(ms);
#else
	struct timespec ts = {
		.tv_sec = ms / 1000,
		.tv_nsec = (ms % 1000) * 1000000L,
	};

	while (nanosleep(&ts, &ts) && errno == EINTR)
		;
#endif
}

uint64_t osal_deadline(unsigned int ms)
{
	return osal_monotonic_us() + (uint64_t)ms * 1000;
}

unsigned int osal_remaining_ms(uint64_t deadline)
{
	uint64_t now = osal_monotonic_us();
	uint64_t ms;

	if (now >= deadline)
		return 0;
	ms = (deadline - now + 999) / 1000;
	return ms > INT_MAX ? INT_MAX : (unsigned int)ms;
}

int osal_ipv4_parse(const char *text, uint32_t *address)
{
	struct in_addr native;

	if (!text || inet_pton(AF_INET, text, &native) != 1)
		return GC_INVALID;
	*address = ntohl(native.s_addr);
	return GC_OK;
}

void osal_ipv4_format(uint32_t address, char text[16])
{
	snprintf(text, 16, "%u.%u.%u.%u", (unsigned int)(address >> 24),
		 (unsigned int)(address >> 16) & 255,
		 (unsigned int)(address >> 8) & 255,
		 (unsigned int)address & 255);
}

#ifdef _WIN32
int osal_ipv4_interfaces(struct osal_interface *list, size_t capacity,
			 size_t *count)
{
	IP_ADAPTER_ADDRESSES *adapters = NULL;
	IP_ADAPTER_ADDRESSES *adapter;
	IP_ADAPTER_UNICAST_ADDRESS *entry;
	IP_ADAPTER_GATEWAY_ADDRESS *gateway;
	ULONG size = 16384;
	ULONG rc;
	unsigned int attempt;

	*count = 0;
	for (attempt = 0; attempt < 3 && size <= 1024 * 1024; attempt++) {
		adapters = malloc(size);
		if (!adapters)
			return GC_NOMEM;
		rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST |
					  GAA_FLAG_SKIP_MULTICAST |
					  GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
					  NULL, adapters, &size);
		if (rc == NO_ERROR)
			break;
		free(adapters);
		adapters = NULL;
		if (rc != ERROR_BUFFER_OVERFLOW)
			return rc == ERROR_NO_DATA ? GC_OK : GC_IO;
	}
	if (!adapters)
		return GC_IO;
	for (adapter = adapters; adapter; adapter = adapter->Next) {
		if (adapter->OperStatus != IfOperStatusUp)
			continue;
		for (entry = adapter->FirstUnicastAddress; entry; entry = entry->Next) {
			const struct sockaddr_in *addr;
			struct osal_interface *item;
			unsigned int prefix = entry->OnLinkPrefixLength;

			addr = (const struct sockaddr_in *)entry->Address.lpSockaddr;
			if (!addr || addr->sin_family != AF_INET || prefix > 32)
				continue;
			if (*count == capacity)
				goto out;
			item = &list[(*count)++];
			*item = (struct osal_interface){
				.address = ntohl(addr->sin_addr.s_addr),
				.netmask = prefix ? UINT32_MAX << (32 - prefix) : 0,
			};
			if (adapter->PhysicalAddressLength == sizeof(item->mac))
				memcpy(item->mac, adapter->PhysicalAddress, sizeof(item->mac));
			for (gateway = adapter->FirstGatewayAddress; gateway; gateway = gateway->Next) {
				addr = (const struct sockaddr_in *)gateway->Address.lpSockaddr;
				if (addr && addr->sin_family == AF_INET) {
					item->gateway = ntohl(addr->sin_addr.s_addr);
					break;
				}
			}
		}
	}
out:
	free(adapters);
	return GC_OK;
}
#else
#ifdef __linux__
static uint32_t ipv4_gateway(FILE *routes, const char *name)
{
	char line[256];
	char interface[64];
	unsigned int destination, gateway, flags, metric, mask;
	unsigned int best_metric = UINT_MAX;
	uint32_t best = 0;

	if (!routes)
		return 0;
	rewind(routes);
	while (fgets(line, sizeof(line), routes)) {
		if (sscanf(line, "%63s %x %x %x %*u %*u %u %x", interface,
			   &destination, &gateway, &flags, &metric, &mask) != 6 ||
		    strcmp(interface, name) || destination || mask || (flags & 3) != 3 ||
		    metric >= best_metric)
			continue;
		best_metric = metric;
		best = ntohl(gateway);
	}
	return best;
}
#endif

int osal_ipv4_interfaces(struct osal_interface *list, size_t capacity,
			 size_t *count)
{
	struct ifaddrs *interfaces;
	struct ifaddrs *entry;
#ifdef __linux__
	FILE *routes;
#endif

	*count = 0;
	if (getifaddrs(&interfaces))
		return GC_IO;
#ifdef __linux__
	routes = fopen("/proc/net/route", "r");
#endif
	for (entry = interfaces; entry && *count < capacity; entry = entry->ifa_next) {
		const struct sockaddr_in *addr;
		const struct sockaddr_in *mask;
		struct osal_interface *item;

		if (!entry->ifa_addr || !entry->ifa_netmask ||
		    entry->ifa_addr->sa_family != AF_INET ||
		    !(entry->ifa_flags & IFF_UP))
			continue;
		addr = (const struct sockaddr_in *)entry->ifa_addr;
		mask = (const struct sockaddr_in *)entry->ifa_netmask;
		item = &list[(*count)++];
		*item = (struct osal_interface){
			.address = ntohl(addr->sin_addr.s_addr),
			.netmask = ntohl(mask->sin_addr.s_addr),
		};
#ifdef __linux__
		item->gateway = ipv4_gateway(routes, entry->ifa_name);
		for (const struct ifaddrs *link = interfaces; link; link = link->ifa_next) {
			const struct sockaddr_ll *address;

			if (!link->ifa_addr || link->ifa_addr->sa_family != AF_PACKET ||
			    strcmp(link->ifa_name, entry->ifa_name))
				continue;
			address = (const struct sockaddr_ll *)link->ifa_addr;
			if (address->sll_halen == sizeof(item->mac))
				memcpy(item->mac, address->sll_addr, sizeof(item->mac));
			break;
		}
#endif
	}
#ifdef __linux__
	if (routes)
		fclose(routes);
#endif
	freeifaddrs(interfaces);
	return GC_OK;
}
#endif

#ifdef _WIN32
typedef SOCKET native_socket;
typedef int native_socklen;
#else
typedef int native_socket;
typedef socklen_t native_socklen;
#endif

static struct sockaddr_in make_address(struct osal_endpoint endpoint)
{
	struct sockaddr_in addr = { 0 };

	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(endpoint.address);
	addr.sin_port = htons(endpoint.port);
	return addr;
}

int osal_udp_open(struct osal_endpoint local, int broadcast, int rx_buffer,
		  osal_socket *sock)
{
	struct sockaddr_in addr = make_address(local);
	native_socket fd;
#ifdef _WIN32
	WSADATA wsa;
	u_long nonblocking = 1;

	if (WSAStartup(MAKEWORD(2, 2), &wsa))
		return GC_IO;
#endif

	fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if ((osal_socket)fd == OSAL_INVALID_SOCKET) {
#ifdef _WIN32
		WSACleanup();
#endif
		return GC_IO;
	}
	if (broadcast && setsockopt(fd, SOL_SOCKET, SO_BROADCAST,
				    (const char *)&broadcast, sizeof(broadcast)))
		goto error;
	if (rx_buffer)
		setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char *)&rx_buffer,
			   sizeof(rx_buffer));
#ifdef _WIN32
	if (ioctlsocket(fd, FIONBIO, &nonblocking))
#else
	if (fcntl(fd, F_SETFL, O_NONBLOCK) == -1 ||
	    fcntl(fd, F_SETFD, FD_CLOEXEC) == -1)
#endif
		goto error;
	if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)))
		goto error;
	*sock = (osal_socket)fd;
	return GC_OK;

error:
	osal_udp_close((osal_socket)fd);
	return GC_IO;
}

void osal_udp_close(osal_socket sock)
{
	if (sock == OSAL_INVALID_SOCKET)
		return;
#ifdef _WIN32
	closesocket((native_socket)sock);
	WSACleanup();
#else
	close((native_socket)sock);
#endif
}

int osal_udp_connect(osal_socket sock, struct osal_endpoint peer)
{
	struct sockaddr_in addr = make_address(peer);

	if (connect((native_socket)sock, (const struct sockaddr *)&addr,
		    sizeof(addr)))
		return GC_IO;
	return GC_OK;
}

int osal_udp_local(osal_socket sock, struct osal_endpoint *local)
{
	struct sockaddr_in addr;
	native_socklen size = sizeof(addr);

	if (getsockname((native_socket)sock, (struct sockaddr *)&addr, &size))
		return GC_IO;
	local->address = ntohl(addr.sin_addr.s_addr);
	local->port = ntohs(addr.sin_port);
	return GC_OK;
}

int osal_udp_send(osal_socket sock, struct osal_endpoint peer,
		  const void *data, size_t length)
{
	struct sockaddr_in addr = make_address(peer);
	int sent;

	if (length > 65507)
		return GC_INVALID;
	if (peer.port)
		sent = (int)sendto((native_socket)sock, data, (int)length, 0,
				   (const struct sockaddr *)&addr, sizeof(addr));
	else
		sent = (int)send((native_socket)sock, data, (int)length, 0);
	return sent == (int)length ? GC_OK : GC_IO;
}

int osal_udp_send_batch(osal_socket sock, struct osal_endpoint peer,
			const struct osal_udp_packet *packets, size_t count)
{
	struct sockaddr_in addr = make_address(peer);
	native_socket fd = (native_socket)sock;
	size_t i;
#ifdef __linux__
	struct mmsghdr msgs[OSAL_UDP_BATCH_MAX] = { 0 };
	struct iovec vectors[OSAL_UDP_BATCH_MAX][2];
	size_t sent = 0;
	int rc;
#endif

	if (!count || count > OSAL_UDP_BATCH_MAX)
		return GC_INVALID;
	for (i = 0; i < count; i++) {
		const struct osal_udp_packet *packet = &packets[i];

		if (!packet->header || packet->header_size > 65507 ||
		    (packet->payload_size && !packet->payload) ||
		    packet->payload_size > 65507 - packet->header_size)
			return GC_INVALID;
	}
	for (i = 0; i < count; i++) {
		const struct osal_udp_packet *packet = &packets[i];
		unsigned int segments = packet->payload_size ? 2 : 1;
#ifdef _WIN32
		WSABUF vectors[] = {
			{ .len = (ULONG)packet->header_size, .buf = (char *)packet->header },
			{ .len = (ULONG)packet->payload_size, .buf = (char *)packet->payload },
		};
		DWORD bytes;

		if (WSASendTo(fd, vectors, segments, &bytes, 0,
			      peer.port ? (const struct sockaddr *)&addr : NULL,
			      peer.port ? sizeof(addr) : 0, NULL, NULL) ||
		    bytes != packet->header_size + packet->payload_size)
			return GC_IO;
#else
		struct iovec pieces[] = {
			{ .iov_base = (void *)packet->header, .iov_len = packet->header_size },
			{ .iov_base = (void *)packet->payload, .iov_len = packet->payload_size },
		};
		struct msghdr msg = {
			.msg_name = peer.port ? &addr : NULL,
			.msg_namelen = peer.port ? sizeof(addr) : 0,
			.msg_iov = pieces,
			.msg_iovlen = segments,
		};

#ifdef __linux__
		memcpy(vectors[i], pieces, sizeof(pieces));
		msg.msg_iov = vectors[i];
		msgs[i].msg_hdr = msg;
#else
		if (sendmsg(fd, &msg, 0) != (ssize_t)(packet->header_size + packet->payload_size))
			return GC_IO;
#endif
#endif
	}
#ifdef __linux__
	while (sent < count) {
		rc = sendmmsg(fd, msgs + sent, (unsigned int)(count - sent), MSG_DONTWAIT);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0)
			return GC_IO;
		sent += (size_t)rc;
	}
#endif
	return GC_OK;
}

struct osal_wake {
	native_socket read_fd;
#ifndef _WIN32
	int write_fd;
#endif
};

struct osal_wake *osal_wake_create(void)
{
	struct osal_wake *wake = malloc(sizeof(*wake));
#ifdef _WIN32
	struct osal_endpoint local = { .address = 0x7f000001 };
	osal_socket sock = OSAL_INVALID_SOCKET;
	int rc;
#elif !defined(__linux__)
	int ends[2];
	size_t i;
#endif

	if (!wake)
		return NULL;
#ifdef _WIN32
	rc = osal_udp_open(local, 0, 0, &sock);
	if (!rc)
		rc = osal_udp_local(sock, &local);
	if (!rc)
		rc = osal_udp_connect(sock, local);
	if (rc) {
		osal_udp_close(sock);
		goto error;
	}
	wake->read_fd = (native_socket)sock;
#elif defined(__linux__)
	wake->read_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (wake->read_fd < 0)
		goto error;
	wake->write_fd = wake->read_fd;
#else
	if (pipe(ends))
		goto error;
	for (i = 0; i < 2; i++) {
		if (fcntl(ends[i], F_SETFL, O_NONBLOCK) < 0 ||
		    fcntl(ends[i], F_SETFD, FD_CLOEXEC) < 0) {
			close(ends[0]);
			close(ends[1]);
			goto error;
		}
	}
	wake->read_fd = ends[0];
	wake->write_fd = ends[1];
#endif
	return wake;

error:
	free(wake);
	return NULL;
}

void osal_wake_destroy(struct osal_wake *wake)
{
	if (!wake)
		return;
#ifdef _WIN32
	osal_udp_close((osal_socket)wake->read_fd);
#else
	close(wake->read_fd);
	if (wake->write_fd != wake->read_fd)
		close(wake->write_fd);
#endif
	free(wake);
}

void osal_wake_signal(struct osal_wake *wake)
{
#ifdef _WIN32
	const char byte = 0;

	send(wake->read_fd, &byte, sizeof(byte), 0);
#else
	const uint64_t value = 1;
	ssize_t size;

	do {
		size = write(wake->write_fd, &value, sizeof(value));
	} while (size < 0 && errno == EINTR);
#endif
}

void osal_wake_reset(struct osal_wake *wake)
{
#ifdef _WIN32
	char byte;

	while (recv(wake->read_fd, &byte, sizeof(byte), 0) > 0)
		;
#else
	uint64_t value;
	ssize_t size;

	do {
		size = read(wake->read_fd, &value, sizeof(value));
	} while (size > 0 || (size < 0 && errno == EINTR));
#endif
}

static int udp_wait(native_socket fd, struct osal_wake *wake, unsigned int ms)
{
	int rc;
	int signaled;

#ifdef _WIN32
	struct timeval tv = { (long)(ms / 1000), (long)(ms % 1000) * 1000 };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	if (wake)
		FD_SET(wake->read_fd, &set);
	rc = select(0, &set, NULL, NULL, &tv);
	signaled = rc > 0 && wake && FD_ISSET(wake->read_fd, &set);
#else
	struct pollfd descriptors[] = {
		{ .fd = fd, .events = POLLIN },
		{ .fd = wake ? wake->read_fd : -1, .events = POLLIN },
	};

	rc = poll(descriptors, wake ? 2 : 1, (int)ms);
	if (rc < 0 && errno == EINTR)
		return GC_BUSY;
	signaled = rc > 0 && (descriptors[1].revents & POLLIN);
#endif
	if (rc <= 0)
		return rc ? GC_IO : GC_TIMEOUT;
	if (signaled) {
		osal_wake_reset(wake);
		return GC_STOPPED;
	}
	return GC_OK;
}

static int udp_try_receive(native_socket fd, struct osal_endpoint *peer,
			   void *data, size_t capacity, size_t *size)
{
	struct sockaddr_in addr;
	native_socklen addr_size = sizeof(addr);
	int received;
	int error;

#ifdef _WIN32
	received = recvfrom(fd, data, (int)capacity, 0, (struct sockaddr *)&addr, &addr_size);
	if (received < 0) {
		error = WSAGetLastError();
		if (error == WSAEMSGSIZE)
			return GC_BUFFER_SMALL;
		return error == WSAEWOULDBLOCK ? GC_TIMEOUT : GC_IO;
	}
#else
	received = (int)recvfrom(fd, data, capacity, MSG_TRUNC,
				 (struct sockaddr *)&addr, &addr_size);
	if (received < 0) {
		error = errno;
		if (error == EINTR)
			return GC_BUSY;
		return error == EAGAIN || error == EWOULDBLOCK ? GC_TIMEOUT : GC_IO;
	}
#endif
	if ((size_t)received > capacity)
		return GC_BUFFER_SMALL;
	if (peer) {
		peer->address = ntohl(addr.sin_addr.s_addr);
		peer->port = ntohs(addr.sin_port);
	}
	*size = (size_t)received;
	return GC_OK;
}

int osal_udp_receive_wake(osal_socket sock, struct osal_wake *wake,
			  struct osal_endpoint *peer, void *data, size_t capacity,
			  size_t *size, unsigned int timeout_ms)
{
	native_socket fd = (native_socket)sock;
	uint64_t deadline;
	unsigned int remaining;
	int rc;

	if (!timeout_ms) {
		rc = udp_try_receive(fd, peer, data, capacity, size);
		return rc == GC_BUSY ? GC_TIMEOUT : rc;
	}
	deadline = osal_deadline(timeout_ms);
	do {
		remaining = osal_remaining_ms(deadline);
		rc = udp_wait(fd, wake, remaining);
		if (rc == GC_BUSY)
			continue;
		if (rc)
			return rc;
		rc = udp_try_receive(fd, peer, data, capacity, size);
		if (rc != GC_TIMEOUT && rc != GC_BUSY)
			return rc;
	} while (osal_remaining_ms(deadline));
	return GC_TIMEOUT;
}

int osal_udp_receive(osal_socket sock, struct osal_endpoint *peer,
		     void *data, size_t capacity, size_t *size,
		     unsigned int timeout_ms)
{
	return osal_udp_receive_wake(sock, NULL, peer, data, capacity, size, timeout_ms);
}

struct osal_udp_rx {
	size_t capacity;
	struct osal_datagram packets[OSAL_UDP_BATCH_MAX];
#ifdef __linux__
	struct mmsghdr msgs[OSAL_UDP_BATCH_MAX];
	struct sockaddr_in addr[OSAL_UDP_BATCH_MAX];
	struct iovec vectors[OSAL_UDP_BATCH_MAX];
#endif
	uint8_t data[];
};

struct osal_udp_rx *osal_udp_rx_create(size_t capacity)
{
	struct osal_udp_rx *rx;
	size_t i;

	if (!capacity || capacity > 65507)
		return NULL;
	rx = calloc(1, sizeof(*rx) + capacity * OSAL_UDP_BATCH_MAX);
	if (!rx)
		return NULL;
	rx->capacity = capacity;
	for (i = 0; i < OSAL_UDP_BATCH_MAX; i++) {
		uint8_t *data = rx->data + i * capacity;

		rx->packets[i].data = data;
#ifdef __linux__
		rx->vectors[i] = (struct iovec){ .iov_base = data, .iov_len = capacity };
		rx->msgs[i].msg_hdr = (struct msghdr){
			.msg_name = &rx->addr[i],
			.msg_namelen = sizeof(rx->addr[i]),
			.msg_iov = &rx->vectors[i],
			.msg_iovlen = 1,
		};
#endif
	}
	return rx;
}

void osal_udp_rx_destroy(struct osal_udp_rx *rx)
{
	free(rx);
}

#ifdef __linux__
static int udp_try_batch(native_socket fd, struct osal_udp_rx *rx, size_t *count)
{
	struct osal_datagram *datagram;
	size_t i;
	int received;

	received = recvmmsg(fd, rx->msgs, OSAL_UDP_BATCH_MAX, MSG_DONTWAIT, NULL);
	if (received < 0) {
		if (errno == EINTR)
			return GC_BUSY;
		return errno == EAGAIN || errno == EWOULDBLOCK ? GC_TIMEOUT : GC_IO;
	}
	for (i = 0; i < (size_t)received; i++) {
		datagram = &rx->packets[i];
		datagram->peer.address = ntohl(rx->addr[i].sin_addr.s_addr);
		datagram->peer.port = ntohs(rx->addr[i].sin_port);
		datagram->size = rx->msgs[i].msg_len;
		datagram->truncated = !!(rx->msgs[i].msg_hdr.msg_flags & MSG_TRUNC);
	}
	*count = (size_t)received;
	return received ? GC_OK : GC_TIMEOUT;
}
#else
static int udp_try_batch(native_socket fd, struct osal_udp_rx *rx, size_t *count)
{
	struct osal_datagram *datagram;
	size_t i;
	int rc = GC_TIMEOUT;

	for (i = 0; i < OSAL_UDP_BATCH_MAX; i++) {
		datagram = &rx->packets[i];
		datagram->size = 0;
		rc = udp_try_receive(fd, &datagram->peer, rx->data + i * rx->capacity,
				     rx->capacity, &datagram->size);
		if (rc && rc != GC_BUFFER_SMALL)
			break;
		datagram->truncated = rc == GC_BUFFER_SMALL;
	}
	*count = i;
	return i ? GC_OK : rc;
}
#endif

int osal_udp_receive_batch(osal_socket sock, struct osal_udp_rx *rx,
			   struct osal_wake *wake, const struct osal_datagram **packets,
			   size_t *count, unsigned int timeout_ms)
{
	native_socket fd = (native_socket)sock;
	uint64_t deadline;
	int rc;

	*count = 0;
	*packets = rx->packets;
	rc = udp_try_batch(fd, rx, count);
	if (rc != GC_TIMEOUT && rc != GC_BUSY)
		return rc;
	if (!timeout_ms)
		return GC_TIMEOUT;

	deadline = osal_deadline(timeout_ms);
	do {
		rc = udp_wait(fd, wake, osal_remaining_ms(deadline));
		if (rc == GC_BUSY)
			continue;
		if (rc)
			return rc;
		rc = udp_try_batch(fd, rx, count);
		if (rc != GC_TIMEOUT && rc != GC_BUSY)
			return rc;
	} while (osal_remaining_ms(deadline));
	return GC_TIMEOUT;
}
