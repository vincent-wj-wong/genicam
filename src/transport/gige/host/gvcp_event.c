/* GigE Vision 3.0.00 sections 12 and 17 and earlier GVCP event headers. */
#include <genicam/gige/event.h>

#include "gige.h"
#include "transport/gige/wire/gvcp_event.h"

#include <stdlib.h>
#include <string.h>

struct gc_gige_event_channel {
	struct gige_device *device;
	osal_socket socket;
	uint8_t packet[GVCP_HEADER + GC_GIGE_EVENT_RECORD_MAX];
	size_t pending;
	size_t end;
	size_t header;
	uint16_t command;
	uint16_t newest;
	uint64_t seen;
};

static size_t record_length(const struct gc_gige_event_channel *channel,
			     const uint8_t *data, size_t remaining)
{
	size_t length;

	if (remaining < channel->header)
		return 0;
	length = gc_be16(data);
	if (!length || channel->header == GEV_EVENT_HEADER) {
		length = channel->command == GVCP_EVENT ? channel->header : remaining;
	}
	if (length < channel->header || length > remaining ||
	    (channel->command == GVCP_EVENT && length != channel->header))
		return 0;
	return length;
}

static int duplicate(struct gc_gige_event_channel *channel, uint16_t request)
{
	uint16_t delta = (uint16_t)(request - channel->newest);

	if (!channel->seen || (delta && delta < 0x8000)) {
		channel->seen = !channel->seen || delta >= 64 ? 1 : (channel->seen << delta) | 1;
		channel->newest = request;
		return 0;
	}
	delta = (uint16_t)(channel->newest - request);
	if (delta >= 64 || channel->seen & (UINT64_C(1) << delta))
		return 1;
	channel->seen |= UINT64_C(1) << delta;
	return 0;
}

static int read_packet(struct gc_gige_event_channel *channel, unsigned int timeout)
{
	struct osal_endpoint source;
	struct gvcp_packet packet;
	uint8_t ack[GVCP_HEADER];
	size_t length;
	size_t previous;
	size_t offset;
	int rc;

	rc = osal_udp_receive(channel->socket, &source, channel->packet,
			      sizeof(channel->packet), &length, timeout);
	if (rc)
		return rc == GC_BUFFER_SMALL ? GC_PROTOCOL : rc;
	if (source.address != channel->device->peer.address ||
	    gvcp_decode(channel->packet, length, &packet) ||
	    packet.status >> 8 != GVCP_REQUEST || !packet.id ||
	    (packet.command != GVCP_EVENT && packet.command != GVCP_EVENT_DATA))
		return GC_PROTOCOL;
	channel->header = packet.status & GVCP_EXTENDED_IDS ?
			  GEV_EVENT_EXT_HEADER : GEV_EVENT_HEADER;
	channel->command = packet.command;
	for (offset = 0; offset < packet.size; offset += previous) {
		previous = record_length(channel, packet.body + offset, packet.size - offset);
		if (!previous)
			return GC_PROTOCOL;
	}
	if (!offset)
		return GC_PROTOCOL;
	if (packet.status & GVCP_ACK_REQUIRED) {
		gvcp_header(ack, 0, packet.command + 1, 0, packet.id);
		rc = osal_udp_send(channel->socket, source, ack, sizeof(ack));
		if (rc)
			return rc;
	}
	if (duplicate(channel, packet.id))
		return GC_PROTOCOL;
	channel->pending = GVCP_HEADER;
	channel->end = length;
	return GC_OK;
}

int gc_gige_event_open(struct gc_device *device, struct gc_gige_event_channel **result)
{
	struct gige_device *dev = gige_get_device(device);
	struct gc_gige_event_channel *channel;
	struct osal_endpoint local;
	uint32_t count;
	int port_attempted = 0;
	int rc;

	if (!result || !device)
		return GC_INVALID;
	*result = NULL;
	if (!dev)
		return GC_UNSUPPORTED;
	if (dev->monitor)
		return GC_ACCESS;
	if (!(dev->capability & (GEV_CAP_EVENT | GEV_CAP_EVENT_DATA)))
		return GC_UNSUPPORTED;
	rc = gc_device_read_register(device, GEV_MESSAGE_CHANNELS, &count);
	if (rc)
		return rc;
	if (!count)
		return GC_UNSUPPORTED;
	osal_mutex_lock(dev->lock);
	if (dev->message_open) {
		osal_mutex_unlock(dev->lock);
		return GC_BUSY;
	}
	dev->message_open = 1;
	osal_mutex_unlock(dev->lock);

	channel = calloc(1, sizeof(*channel));
	if (!channel) {
		rc = GC_NOMEM;
		goto release;
	}
	channel->device = dev;
	channel->socket = OSAL_INVALID_SOCKET;
	local = (struct osal_endpoint){ .address = dev->local.address };
	rc = osal_udp_open(local, 0, 0, &channel->socket);
	if (!rc)
		rc = osal_udp_local(channel->socket, &local);
	if (!rc)
		rc = gc_device_write_register(device, GEV_MESSAGE_IP, local.address);
	if (!rc) {
		port_attempted = 1;
		rc = gc_device_write_register(device, GEV_MESSAGE_PORT, local.port);
	}
	if (!rc) {
		*result = channel;
		return GC_OK;
	}
	if (port_attempted)
		gc_device_write_register(device, GEV_MESSAGE_PORT, 0);
	osal_udp_close(channel->socket);
	free(channel);
release:
	osal_mutex_lock(dev->lock);
	dev->message_open = 0;
	osal_mutex_unlock(dev->lock);
	return rc;
}

int gc_gige_event_receive(struct gc_gige_event_channel *channel,
			   struct gc_gige_event *event, unsigned int timeout_ms)
{
	const uint8_t *record;
	uint64_t deadline;
	size_t length;
	int rc;

	if (!channel || !event)
		return GC_INVALID;
	deadline = osal_deadline(timeout_ms);
	while (channel->pending == channel->end) {
		rc = read_packet(channel, osal_remaining_ms(deadline));
		if (rc && rc != GC_PROTOCOL)
			return rc;
		if (rc && !osal_remaining_ms(deadline))
			return GC_TIMEOUT;
	}

	record = channel->packet + channel->pending;
	length = record_length(channel, record, channel->end - channel->pending);
	channel->pending += length;
	event->id = gc_be16(record + 2);
	event->stream_index = gc_be16(record + 4);
	event->block_id = channel->header == GEV_EVENT_EXT_HEADER ?
			  gc_be64(record + 8) : gc_be16(record + 6);
	event->timestamp = gc_be64(record + channel->header - 8);
	event->size = length;
	event->data_offset = channel->header;
	memcpy(event->record, record, length);
	return GC_OK;
}

void gc_gige_event_close(struct gc_gige_event_channel *channel)
{
	struct gige_device *dev;

	if (!channel)
		return;
	dev = channel->device;
	gc_device_write_register(&dev->device, GEV_MESSAGE_PORT, 0);
	osal_udp_close(channel->socket);
	osal_mutex_lock(dev->lock);
	dev->message_open = 0;
	osal_mutex_unlock(dev->lock);
	free(channel);
}
