#ifndef GC_OSAL_H
#define GC_OSAL_H

#include <genicam/frame.h>
#include <genicam/status.h>

#define OSAL_INVALID_SOCKET UINTPTR_MAX
#define OSAL_UDP_BATCH_MAX 16

typedef uintptr_t osal_socket;

struct osal_endpoint {
	uint32_t address;
	uint16_t port;
};

struct osal_interface {
	uint32_t address;
	uint32_t netmask;
	uint32_t gateway;
	uint8_t mac[6];
};

struct osal_datagram {
	const uint8_t *data;
	struct osal_endpoint peer;
	size_t size;
	int truncated;
};

struct osal_udp_packet {
	const void *header;
	size_t header_size;
	const void *payload;
	size_t payload_size;
};

struct osal_mutex;
struct osal_cond;
struct osal_event;
struct osal_thread;
struct osal_udp_rx;
struct osal_wake;

void osal_global_lock(void);
void osal_global_unlock(void);
struct osal_mutex *osal_mutex_create(void);
void osal_mutex_destroy(struct osal_mutex *lock);
void osal_mutex_lock(struct osal_mutex *lock);
void osal_mutex_unlock(struct osal_mutex *lock);
struct osal_cond *osal_cond_create(void);
void osal_cond_destroy(struct osal_cond *cond);
void osal_cond_broadcast(struct osal_cond *cond);
/* Wait with the mutex held. UINT64_MAX denotes an infinite deadline. */
int osal_cond_wait(struct osal_cond *cond, struct osal_mutex *lock, uint64_t deadline);
struct osal_thread *osal_thread_create(void (*run)(void *), void *arg);
void osal_thread_join(struct osal_thread *thread);
struct osal_event *osal_event_create(void);
void osal_event_destroy(struct osal_event *event);
void osal_event_set(struct osal_event *event);
int osal_event_wait(struct osal_event *event, unsigned int timeout_ms);
uint64_t osal_monotonic_us(void);
void osal_msleep(unsigned int ms);
uint64_t osal_deadline(unsigned int ms);
unsigned int osal_remaining_ms(uint64_t deadline);
int osal_module_path(const void *address, char *path, size_t capacity);
int osal_ipv4_parse(const char *text, uint32_t *address);
void osal_ipv4_format(uint32_t address, char text[16]);
int osal_ipv4_interfaces(struct osal_interface *list, size_t capacity,
			 size_t *count);
int osal_udp_open(struct osal_endpoint local, int broadcast, int rx_buffer,
		  osal_socket *sock);
void osal_udp_close(osal_socket sock);
int osal_udp_connect(osal_socket sock, struct osal_endpoint peer);
int osal_udp_local(osal_socket sock, struct osal_endpoint *local);
int osal_udp_send(osal_socket sock, struct osal_endpoint peer,
		  const void *data, size_t length);
/* Send datagrams in order. The buffers are borrowed until return. */
int osal_udp_send_batch(osal_socket sock, struct osal_endpoint peer,
			const struct osal_udp_packet *packets, size_t count);
int osal_udp_receive(osal_socket sock, struct osal_endpoint *peer,
		     void *data, size_t capacity, size_t *size,
		     unsigned int timeout_ms);

struct osal_wake *osal_wake_create(void);
void osal_wake_destroy(struct osal_wake *wake);
void osal_wake_signal(struct osal_wake *wake);
void osal_wake_reset(struct osal_wake *wake);
/* A wake notification returns GC_STOPPED. */
int osal_udp_receive_wake(osal_socket sock, struct osal_wake *wake,
			  struct osal_endpoint *peer, void *data, size_t capacity,
			  size_t *size, unsigned int timeout_ms);

struct osal_udp_rx *osal_udp_rx_create(size_t capacity);
void osal_udp_rx_destroy(struct osal_udp_rx *rx);
/* A batch borrows storage until the next receive on rx. */
int osal_udp_receive_batch(osal_socket sock, struct osal_udp_rx *rx,
			   struct osal_wake *wake, const struct osal_datagram **packets,
			   size_t *count,
			   unsigned int timeout_ms);

#endif /* GC_OSAL_H */
