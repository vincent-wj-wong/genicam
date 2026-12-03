/* USB3 Vision host adapter for the GenTL transport registry. */
#include "internal.h"
#include "host/transport.h"
#include "transport/u3v/wire/u3vcp.h"
#include "transport/u3v/wire/u3vsp.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define U3V_INTERFACE_ID "usb3vision"

extern const struct gc_host_transport gc_u3v_transport;

static int interfaces(struct gc_transport_interface *items, size_t capacity,
		       size_t *count, unsigned int timeout)
{
	(void)timeout;
	*count = 0;
	if (!capacity)
		return GC_OK;
	items[0] = (struct gc_transport_interface){
		.transport = &gc_u3v_transport, .id = U3V_INTERFACE_ID,
	};
	*count = 1;
	return GC_OK;
}

static int discover(const char *interface, struct gc_transport_device *devices,
		     size_t capacity, size_t *count, unsigned int timeout)
{
	struct gc_u3v_device_info *found;
	size_t i;
	int rc;

	(void)timeout;
	*count = 0;
	if (strcmp(interface, U3V_INTERFACE_ID))
		return GC_NOT_FOUND;
	if (!capacity)
		return GC_OK;
	found = calloc(capacity, sizeof(*found));
	if (!found)
		return GC_NOMEM;
	rc = gc_u3v_discover(found, capacity, count);
	if (rc == GC_BUFFER_SMALL)
		rc = GC_OK;
	if (!rc) {
		for (i = 0; i < *count; i++) {
			strcpy(devices[i].id, found[i].id);
			strcpy(devices[i].manufacturer, found[i].manufacturer);
			strcpy(devices[i].model, found[i].model);
			strcpy(devices[i].serial, found[i].serial);
		}
	}
	free(found);
	return rc;
}

static int open_device(const char *interface, const char *id, enum gc_transport_access access,
			struct gc_device **device)
{
	if (strcmp(interface, U3V_INTERFACE_ID))
		return GC_NOT_FOUND;
	return u3v_usb_open(id, access == GC_TRANSPORT_READONLY, device);
}

static int stream_count(struct gc_device *device, uint32_t *count)
{
	if (!u3v_host_device(device))
		return GC_INVALID;
	*count = 1;
	return GC_OK;
}

static int timestamp_frequency(struct gc_device *device, uint64_t *frequency)
{
	if (!u3v_host_device(device))
		return GC_NOT_FOUND;
	*frequency = U3V_TIMESTAMP_HZ;
	return GC_OK;
}

static int read_identity(struct gc_device *device, int user, char *text, size_t size)
{
	uint8_t bytes[64];
	int rc;

	if (size < sizeof(bytes))
		return GC_BUFFER_SMALL;
	rc = gc_device_read(device, user ? U3V_ABRM_USER : 0x00c4, bytes, sizeof(bytes));
	if (!rc) {
		memcpy(text, bytes, sizeof(bytes));
		text[sizeof(bytes) - 1] = '\0';
	}
	return rc;
}

static int read_url(struct gc_device *device, uint32_t index, char *url, size_t size)
{
	struct u3v_device *dev = u3v_host_device(device);
	int written;

	if (!dev || index)
		return GC_NOT_FOUND;
	written = snprintf(url, size, "Local:camera.%s;%" PRIx64 ";%zx",
			   dev->zipped ? "zip" : "xml", dev->xml_address, dev->xml_size);
	return written < 0 || (size_t)written >= size ? GC_BUFFER_SMALL : GC_OK;
}

const struct gc_host_transport gc_u3v_transport = {
	.type = GC_TRANSPORT_U3V,
	.name = "U3V",
	.version_major = 1,
	.version_minor = 0,
	.interfaces = interfaces,
	.discover = discover,
	.open = open_device,
	.stream_count = stream_count,
	.timestamp_frequency = timestamp_frequency,
	.read_identity = read_identity,
	.read_url = read_url,
};
