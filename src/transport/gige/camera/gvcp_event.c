/* GigE Vision 3.0.00 chapters 12 and 17, GVCP message transmission. */
#include <genicam/gige/event.h>

#include "server.h"
#include "transport/gige/wire/gvcp_event.h"

#include <string.h>

static int event_ack(struct gc_gige_server *server, uint16_t command, uint64_t deadline)
{
	uint8_t ack[GVCP_HEADER];
	struct gvcp_packet packet;
	struct osal_endpoint source;
	size_t size;
	int rc;

	while (osal_remaining_ms(deadline)) {
		rc = osal_udp_receive(server->message, &source, ack, sizeof(ack), &size,
				      osal_remaining_ms(deadline));
		if (rc && rc != GC_BUFFER_SMALL)
			return rc;
		if (!rc && source.address == server->message_destination.address &&
		    source.port == server->message_destination.port &&
		    !gvcp_decode(ack, size, &packet) && !packet.size &&
		    packet.command == command + 1 && packet.id == server->message_id)
			return packet.status ? GC_PROTOCOL : GC_OK;
	}
	return GC_TIMEOUT;
}

int gc_gige_server_send_event(struct gc_gige_server *server, uint16_t id,
			      uint16_t stream_index, uint64_t block_id, uint64_t timestamp,
			      const void *data, size_t size)
{
	uint8_t packet[GVCP_HEADER + GC_GIGE_EVENT_RECORD_MAX] = { 0 };
	uint8_t *record = packet + GVCP_HEADER;
	uint16_t flags = GVCP_REQUEST << 8;
	uint16_t command = size ? GVCP_EVENT_DATA : GVCP_EVENT;
	int extended;
	size_t header;
	unsigned int timeout;
	unsigned int retries;
	unsigned int i;
	int rc;

	if (!server || (!data && size))
		return GC_INVALID;
	if (server->message == OSAL_INVALID_SOCKET)
		return GC_UNSUPPORTED;
	gige_camera_expire_owner(server);
	if (!server->owner.port || !server->message_destination.address ||
	    !server->message_destination.port)
		return GC_STOPPED;
	extended = gige_camera_get_reg(server, GEV_VERSION) >= (2U << 16);
	header = extended ? GEV_EVENT_EXT_HEADER : GEV_EVENT_HEADER;
	if (size > GC_GIGE_EVENT_RECORD_MAX - header || (!extended && block_id > UINT16_MAX))
		return GC_INVALID;
	timeout = gige_camera_get_reg(server, GEV_MESSAGE_TIMEOUT);
	retries = gige_camera_get_reg(server, GEV_MESSAGE_RETRY);
	if (timeout)
		flags |= GVCP_ACK_REQUIRED;
	if (++server->message_id == 0)
		server->message_id++;
	if (extended) {
		flags |= GVCP_EXTENDED_IDS;
		gc_put_be16(record, (uint16_t)(header + size));
		gc_put_be64(record + 8, block_id);
	} else {
		gc_put_be16(record + 6, (uint16_t)block_id);
	}
	gvcp_header(packet, flags, command, (uint16_t)(header + size), server->message_id);
	gc_put_be16(record + 2, id);
	gc_put_be16(record + 4, stream_index);
	gc_put_be64(record + header - 8, timestamp);
	if (size)
		memcpy(record + header, data, size);
	for (i = 0; i <= retries; i++) {
		rc = osal_udp_send(server->message, server->message_destination,
				   packet, GVCP_HEADER + header + size);
		if (rc || !timeout)
			return rc;
		rc = event_ack(server, command, osal_deadline(timeout));
		if (rc != GC_TIMEOUT)
			return rc;
	}
	return GC_TIMEOUT;
}
