#ifndef GC_HOST_TRANSPORT_H
#define GC_HOST_TRANSPORT_H

#include <genicam/host.h>

#define GC_TRANSPORT_ID_SIZE	128
#define GC_TRANSPORT_NAME_SIZE	64
#define GC_TRANSPORT_URL_SIZE	1024
#define GC_TRANSPORT_EVENT_MAX	4096

enum gc_transport_type {
	GC_TRANSPORT_GEV = 1,
	GC_TRANSPORT_U3V,
	GC_TRANSPORT_MIXED,
	GC_TRANSPORT_CUSTOM,
};

enum gc_transport_access {
	GC_TRANSPORT_READONLY,
	GC_TRANSPORT_CONTROL,
	GC_TRANSPORT_EXCLUSIVE,
};

enum gc_stream_blob {
	GC_STREAM_FLOW_TABLE,
	GC_STREAM_PREFETCH_DESCRIPTOR,
};

struct gc_host_transport;

struct gc_transport_network {
	uint64_t mac;
	uint32_t address;
	uint32_t netmask;
	uint32_t gateway;
};

struct gc_transport_interface {
	const struct gc_host_transport *transport;
	char id[GC_TRANSPORT_ID_SIZE];	/* Unique across the registry. */
	struct gc_transport_network network;
};

struct gc_transport_device {
	char id[GC_TRANSPORT_ID_SIZE];
	char manufacturer[GC_TRANSPORT_NAME_SIZE];
	char model[GC_TRANSPORT_NAME_SIZE];
	char serial[GC_TRANSPORT_NAME_SIZE];
	char version[GC_TRANSPORT_NAME_SIZE];
	char user_name[GC_TRANSPORT_NAME_SIZE];
	struct gc_transport_network network;
	uint16_t version_major;
	uint16_t version_minor;
};

struct gc_transport_chunk {
	uint64_t id;
	size_t offset;
	size_t size;
};

struct gc_host_transport {
	enum gc_transport_type type;
	const char *name;
	uint16_t version_major;
	uint16_t version_minor;
	int big_endian_port;
	size_t event_size;
	int (*interfaces)(struct gc_transport_interface *interfaces, size_t capacity,
			  size_t *count, unsigned int timeout);
	int (*discover)(const char *interface, struct gc_transport_device *devices,
			 size_t capacity, size_t *count, unsigned int timeout);
	int (*open)(const char *interface, const char *id, enum gc_transport_access access,
		     struct gc_device **device);
	int (*stream_count)(struct gc_device *device, uint32_t *count);
	int (*timestamp_frequency)(struct gc_device *device, uint64_t *hz);
	int (*read_identity)(struct gc_device *device, int user_name, char *text, size_t size);
	int (*read_url)(struct gc_device *device, uint32_t index, char *url, size_t size);
	int (*legacy_port_big_endian)(struct gc_device *device);
	/* NULL data queries remaining size. A read consumes the requested bytes. */
	int (*stream_blob)(struct gc_device *device, enum gc_stream_blob blob,
			    size_t offset, void *data, size_t *size);
	int (*chunk_next)(const void *data, size_t *cursor, struct gc_transport_chunk *chunk);
	int (*event_open)(struct gc_device *device, void **channel);
	int (*event_receive)(void *channel, void *data, size_t *size, unsigned int timeout);
	int (*event_id)(const void *data, size_t size, uint64_t *id);
	void (*event_close)(void *channel);
};

extern const struct gc_host_transport *const gc_host_transports[];

#endif /* GC_HOST_TRANSPORT_H */
