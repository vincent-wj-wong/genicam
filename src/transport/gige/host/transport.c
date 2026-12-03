/* GigE Vision 1.2/2.x discovery and control, 3.0.00 events and GenDC registers. */
#include "host/transport.h"

#include <genicam/gige/chunk.h>
#include <genicam/gige/event.h>

#include "gige.h"
#include "transport/gige/wire/gvcp.h"
#include "transport/gige/wire/gvcp_event.h"

#include <stdlib.h>
#include <string.h>

extern const struct gc_host_transport gc_gige_transport;

static int interfaces(struct gc_transport_interface *out, size_t capacity,
		       size_t *count, unsigned int timeout)
{
	struct osal_interface *list;
	size_t found;
	size_t i;
	int rc;

	(void)timeout;
	if (!capacity)
		return GC_BUFFER_SMALL;
	list = calloc(capacity, sizeof(*list));
	if (!list)
		return GC_NOMEM;
	rc = osal_ipv4_interfaces(list, capacity, &found);
	if (!rc) {
		for (i = 0; i < found; i++) {
			const uint8_t *mac = list[i].mac;

			out[i].transport = &gc_gige_transport;
			osal_ipv4_format(list[i].address, out[i].id);
			out[i].network = (struct gc_transport_network){
				.mac = (uint64_t)gc_be16(mac) << 32 | gc_be32(mac + 2),
				.address = list[i].address,
				.netmask = list[i].netmask,
				.gateway = list[i].gateway,
			};
		}
		*count = found;
	}
	free(list);
	return rc;
}

static int discover(const char *interface, struct gc_transport_device *devices,
		     size_t capacity, size_t *count, unsigned int timeout)
{
	struct gc_gige_options options = { .interface = interface, .timeout_ms = timeout };
	struct gc_transport_network *network;
	struct gc_gige_device_info *found;
	size_t i;
	int rc;

	found = calloc(capacity, sizeof(*found));
	network = calloc(capacity, sizeof(*network));
	if (!found || !network) {
		rc = GC_NOMEM;
		goto out;
	}
	rc = gige_discover(&options, found, network, capacity, count);
	if (rc && rc != GC_BUFFER_SMALL && rc != GC_NOT_FOUND)
		goto out;
	for (i = 0; i < *count; i++) {
		strcpy(devices[i].id, found[i].address);
		strcpy(devices[i].manufacturer, found[i].manufacturer);
		strcpy(devices[i].model, found[i].model);
		strcpy(devices[i].serial, found[i].serial);
		strcpy(devices[i].version, found[i].device_version);
		strcpy(devices[i].user_name, found[i].user_name);
		devices[i].version_major = found[i].version_major;
		devices[i].version_minor = found[i].version_minor;
		devices[i].network = network[i];
	}
out:
	free(network);
	free(found);
	return rc == GC_NOT_FOUND ? GC_OK : rc;
}

static int open_device(const char *interface, const char *id, enum gc_transport_access access,
			struct gc_device **device)
{
	const struct gc_gige_options options = {
		.address = id,
		.interface = interface,
		.monitor = access == GC_TRANSPORT_READONLY,
		.exclusive = access == GC_TRANSPORT_EXCLUSIVE,
		.enable_gendc = GC_GIGE_GENDC_IF_AVAILABLE,
		.enable_multipart = 1,
		.enable_legacy_chunks = 1,
	};

	return gc_gige_open(&options, device);
}

static int stream_count(struct gc_device *device, uint32_t *count)
{
	int rc = gc_device_read_register(device, GEV_STREAM_CHANNELS, count);

	if (!rc && *count > 1)
		*count = 1;
	return rc;
}

static int timestamp_frequency(struct gc_device *device, uint64_t *hz)
{
	struct gige_device *dev = gige_get_device(device);

	if (!dev || !dev->timestamp_hz)
		return GC_NOT_FOUND;
	*hz = dev->timestamp_hz;
	return GC_OK;
}

static int legacy_port_big_endian(struct gc_device *device)
{
	uint32_t mode;

	if (gc_device_read_register(device, GEV_DEVICE_MODE, &mode))
		return 1;
	return !!(mode & (UINT32_C(1) << 31));
}

static int read_identity(struct gc_device *device, int user_name, char *text, size_t size)
{
	const size_t length = user_name ? 16 : 32;
	int rc;

	if (size <= length)
		return GC_BUFFER_SMALL;
	rc = gc_device_read(device, user_name ? GEV_USER_NAME : GEV_DEVICE_VERSION, text, length);
	if (!rc)
		text[length] = '\0';
	return rc;
}

static int read_url(struct gc_device *device, uint32_t index, char *url, size_t size)
{
	uint32_t slot;
	int rc;

	if (size <= GEV_XML_URL_SIZE)
		return GC_BUFFER_SMALL;
	for (slot = 0; slot < 2; slot++) {
		rc = gc_device_read(device, slot ? GEV_XML_URL1 : GEV_XML_URL0,
				    url, GEV_XML_URL_SIZE);
		if (rc && rc != GC_NOT_FOUND && rc != GC_UNSUPPORTED)
			return rc;
		if (!rc && *url) {
			if (!index) {
				url[GEV_XML_URL_SIZE] = '\0';
				return GC_OK;
			}
			index--;
		}
	}
	return GC_NOT_FOUND;
}

static int stream_blob(struct gc_device *device, enum gc_stream_blob blob, size_t offset,
			void *data, size_t *size)
{
	uint32_t extended;
	uint32_t capability;
	uint32_t address;
	uint32_t length;
	unsigned int reg;
	int rc;

	reg = blob == GC_STREAM_FLOW_TABLE ? GEV_GENDC_FLOW_ADDRESS : GEV_GENDC_DESC_ADDRESS;
	rc = gc_device_read_register(device, GEV_STREAM_CAPABILITY, &capability);
	if (rc)
		return rc;
	if (!(capability & GEV_GENDC_MODE))
		return GC_NOT_FOUND;
	rc = gc_device_read_register(device, GEV_STREAM_EXTENDED, &extended);
	if (rc)
		return rc;
	if (!extended || extended % 4)
		return GC_PROTOCOL;
	rc = gc_device_read_register(device, (uint64_t)extended + reg, &address);
	if (!rc)
		rc = gc_device_read_register(device, (uint64_t)extended + reg + 4, &length);
	if (rc)
		return rc;
	if (!address && !length)
		return GC_NOT_FOUND;
	if (!address || address % 4 || !length || length % 4 ||
	    length > GC_GIGE_GENDC_MAX_SIZE || offset > length)
		return GC_PROTOCOL;
	if (!data) {
		*size = length - offset;
		return GC_OK;
	}
	if (*size > length - offset)
		return GC_PROTOCOL;
	return gc_device_read(device, (uint64_t)address + offset, data, *size);
}

static int chunk_next(const void *data, size_t *cursor, struct gc_transport_chunk *chunk)
{
	struct gc_gige_chunk item;
	int rc;

	rc = gc_gige_chunk_next(data, cursor, &item);
	if (!rc)
		*chunk = (struct gc_transport_chunk){ item.id, item.offset, item.size };
	return rc;
}

static int event_open(struct gc_device *device, void **result)
{
	struct gc_gige_event_channel *channel;
	int rc = gc_gige_event_open(device, &channel);

	*result = channel;
	return rc;
}

static int event_receive(void *channel, void *data, size_t *size, unsigned int timeout)
{
	struct gc_gige_event event;
	int rc = gc_gige_event_receive(channel, &event, timeout);

	if (rc)
		return rc;
	if (*size < event.size)
		return GC_BUFFER_SMALL;
	*size = event.size;
	memcpy(data, event.record, event.size);
	return GC_OK;
}

static int event_id(const void *data, size_t size, uint64_t *id)
{
	if (size < GEV_EVENT_HEADER || size > GC_GIGE_EVENT_RECORD_MAX)
		return GC_INVALID;
	*id = gc_be16((const uint8_t *)data + 2);
	return GC_OK;
}

static void event_close(void *channel)
{
	gc_gige_event_close(channel);
}

const struct gc_host_transport gc_gige_transport = {
	.type = GC_TRANSPORT_GEV,
	.version_major = 1,
	.version_minor = 2,
	.name = "GEV",
	.big_endian_port = 1,
	.event_size = GC_GIGE_EVENT_RECORD_MAX,
	.interfaces = interfaces,
	.discover = discover,
	.open = open_device,
	.stream_count = stream_count,
	.timestamp_frequency = timestamp_frequency,
	.read_identity = read_identity,
	.read_url = read_url,
	.legacy_port_big_endian = legacy_port_big_endian,
	.stream_blob = stream_blob,
	.chunk_next = chunk_next,
	.event_open = event_open,
	.event_receive = event_receive,
	.event_id = event_id,
	.event_close = event_close,
};
