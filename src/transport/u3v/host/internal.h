#ifndef GC_U3V_HOST_INTERNAL_H
#define GC_U3V_HOST_INTERNAL_H

#include <genicam/u3v/host.h>

#include "host/internal.h"
#include "osal/osal.h"

enum u3v_pipe {
	U3V_COMMAND_OUT,
	U3V_ACK_IN,
	U3V_IMAGE_IN,
};

#define U3V_RX_BATCH_MAX 8

struct u3v_rx {
	void *data;
	size_t size;
	size_t actual;
};

struct u3v_link {
	void *context;
	void (*close)(void *context);
	int (*bulk)(void *context, enum u3v_pipe pipe, void *data, size_t size,
		    size_t *actual, unsigned int timeout);
	int (*reset_stream)(void *context);
	int (*read_image)(void *context, struct u3v_rx *rx, size_t count,
			  unsigned int timeout);
	void (*cancel_image)(void *context);
};

struct u3v_device {
	struct gc_device device;
	struct u3v_link link;
	struct osal_mutex *lock;
	uint64_t sirm;
	uint64_t xml_address;
	size_t xml_size;
	size_t read_max;
	size_t write_max;
	unsigned int timeout;
	uint16_t request;
	int zipped;
	int monitor;
	int stream_open;
};

int u3v_host_open(struct u3v_link link, int monitor, struct gc_device **device);
int u3v_usb_open(const char *id, int monitor, struct gc_device **device);
struct u3v_device *u3v_host_device(struct gc_device *device);
int u3v_stream_open(void *context, struct gc_stream **stream);

#endif /* GC_U3V_HOST_INTERNAL_H */
