/* GigE Vision 1.2 GVCP and 3.0.00 section 25.4 GenDC GVSP. */
#include <genicam/gendc.h>
#include <genicam/gige/camera.h>
#include <genicam/gige/event.h>

#include "osal/osal.h"
#include "transport/gige/wire/event.h"
#include "transport/gige/wire/gendc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SERVER_BOOTSTRAP	0x1000
#define SERVER_XML_ADDRESS	0x10000000U
#define SERVER_STREAM_EXTENDED	0x20000000U
#define SERVER_FLOW_TABLE	(SERVER_STREAM_EXTENDED + 0x80U)
#define FLOW_TABLE_SIZE		24

struct packet_layout {
	size_t descriptor_size;
	size_t data_size;
	uint32_t descriptor_packets;
	uint32_t trailer;
};

struct gc_gige_server {
	osal_socket control;
	osal_socket stream;
	osal_socket message;
	struct osal_endpoint owner;
	struct osal_endpoint destination;
	struct osal_endpoint message_destination;
	uint64_t owner_deadline;
	const uint8_t *xml;
	size_t xml_size;
	void *context;
	int (*read)(void *context, uint64_t address, void *data, size_t size);
	int (*write)(void *context, uint64_t address, const void *data, size_t size);
	int broadcast_discovery;
	uint8_t registers[SERVER_BOOTSTRAP];
	uint8_t packet[GEV_MAX_PACKET];
	struct gc_frame last_frame;
	struct packet_layout last_layout;
	uint64_t block;
	uint16_t message_id;
	size_t gendc_max_size;
	uint8_t stream_registers[16];
	uint8_t flow_table[FLOW_TABLE_SIZE];
};

static int resend_packets(struct gc_gige_server *server, const uint8_t *data,
			  size_t size, int extended);

static void set_reg(struct gc_gige_server *server, unsigned int address,
		    uint32_t value)
{
	gc_put_be32(server->registers + address, value);
}

static uint32_t get_reg(const struct gc_gige_server *server, unsigned int address)
{
	return gc_be32(server->registers + address);
}

static void release_owner(struct gc_gige_server *server)
{
	server->owner.port = 0;
	server->destination = (struct osal_endpoint){ 0 };
	server->message_destination = (struct osal_endpoint){ 0 };
	server->last_frame.size = 0;
	set_reg(server, GEV_CONTROL, 0);
	set_reg(server, GEV_STREAM_PORT, 0);
	set_reg(server, GEV_STREAM_IP, 0);
	set_reg(server, GEV_STREAM_CONFIG, 0);
	set_reg(server, GEV_MESSAGE_PORT, 0);
	set_reg(server, GEV_MESSAGE_IP, 0);
}

static void expire_owner(struct gc_gige_server *server)
{
	if (server->owner.port && !osal_remaining_ms(server->owner_deadline))
		release_owner(server);
}

static int is_owner(const struct gc_gige_server *server,
		    struct osal_endpoint peer)
{
	return server->owner.port && server->owner.port == peer.port &&
	       server->owner.address == peer.address;
}

static int read_memory(struct gc_gige_server *server, uint32_t address,
		       uint8_t *data, size_t size)
{
	size_t offset;
	size_t count;

	if (address < sizeof(server->registers)) {
		if (size > sizeof(server->registers) - address)
			return GC_NOT_FOUND;
		memcpy(data, server->registers + address, size);
		return GC_OK;
	}
	if (server->gendc_max_size && address >= SERVER_STREAM_EXTENDED &&
	    address < SERVER_FLOW_TABLE + FLOW_TABLE_SIZE) {
		if (address >= SERVER_FLOW_TABLE) {
			offset = address - SERVER_FLOW_TABLE;
			if (size > sizeof(server->flow_table) - offset)
				return GC_NOT_FOUND;
			memcpy(data, server->flow_table + offset, size);
		} else {
			offset = address - SERVER_STREAM_EXTENDED;
			if (offset >= sizeof(server->stream_registers) ||
			    size > sizeof(server->stream_registers) - offset)
				return GC_NOT_FOUND;
			memcpy(data, server->stream_registers + offset, size);
		}
		return GC_OK;
	}
	if (address >= SERVER_XML_ADDRESS) {
		offset = address - SERVER_XML_ADDRESS;
		if (offset >= server->xml_size ||
		    size > ((server->xml_size + 3) & ~(size_t)3) - offset)
			return GC_NOT_FOUND;
		count = server->xml_size - offset;
		if (count > size)
			count = size;
		memcpy(data, server->xml + offset, count);
		memset(data + count, 0, size - count);
		return GC_OK;
	}
	if (!server->read)
		return GC_NOT_FOUND;
	return server->read(server->context, address, data, size);
}

static int write_control(struct gc_gige_server *server,
			 struct osal_endpoint peer, uint32_t value)
{
	if (value != 0 && value != GEV_CONTROL_CONTROL &&
	    value != GEV_CONTROL_EXCLUSIVE)
		return GC_UNSUPPORTED;
	if (server->owner.port && !is_owner(server, peer))
		return GC_ACCESS;
	if (!value) {
		release_owner(server);
		return GC_OK;
	}
	server->owner = peer;
	server->owner_deadline = osal_deadline(get_reg(server, GEV_HEARTBEAT));
	set_reg(server, GEV_CONTROL, value);
	return GC_OK;
}

static void set_max_packets(struct gc_gige_server *server, uint32_t packet_size)
{
	size_t data = packet_size - GEV_UDP_OVERHEAD - GVSP_EXT_HEADER -
		      GVSP_GENDC_DATA_SIZE;

	/* The descriptor can use one additional packet at the data boundary. */
	set_reg(server, GEV_STREAM_MAX_PACKETS,
		(uint32_t)((server->gendc_max_size - 1) / data + 4));
}

static int write_register(struct gc_gige_server *server,
			  struct osal_endpoint peer, uint32_t address,
			  uint32_t value)
{
	uint8_t data[4];

	if (address == GEV_CONTROL)
		return write_control(server, peer, value);
	if (!is_owner(server, peer))
		return GC_ACCESS;
	switch (address) {
	case GEV_MESSAGE_PORT:
	case GEV_MESSAGE_IP:
	case GEV_MESSAGE_TIMEOUT:
	case GEV_MESSAGE_RETRY:
		if (server->message == OSAL_INVALID_SOCKET)
			return GC_UNSUPPORTED;
		if (address == GEV_MESSAGE_PORT) {
			if (value > UINT16_MAX)
				return GC_INVALID;
			server->message_destination.port = (uint16_t)value;
		} else if (address == GEV_MESSAGE_IP) {
			if (value && value != peer.address)
				return GC_UNSUPPORTED;
			server->message_destination.address = value;
		} else if ((address == GEV_MESSAGE_TIMEOUT && value > 60000) ||
			   (address == GEV_MESSAGE_RETRY && value > 64)) {
			return GC_INVALID;
		}
		break;
	case GEV_HEARTBEAT:
		if (value < 100 || value > 60000)
			return GC_INVALID;
		server->owner_deadline = osal_deadline(value);
		break;
	case GEV_STREAM_PORT:
		if (value > UINT16_MAX)
			return GC_INVALID;
		if (value != server->destination.port)
			server->last_frame.size = 0;
		server->destination.port = (uint16_t)value;
		break;
	case GEV_STREAM_IP:
		if (value && value != peer.address)
			return GC_UNSUPPORTED;
		server->destination.address = value;
		break;
	case GEV_PACKET_SIZE:
		if ((value & 0xffff) < GEV_MIN_PACKET ||
		    (value & 0xffff) > GEV_MAX_PACKET)
			return GC_INVALID;
		if (value & 0x80000000)
			return GC_UNSUPPORTED;
		if (server->gendc_max_size && value != get_reg(server, GEV_PACKET_SIZE)) {
			if (server->destination.port)
				return GC_BUSY;
			set_max_packets(server, value & 0xffff);
		}
		server->last_frame.size = 0;
		break;
	case GEV_STREAM_CONFIG:
		if (!server->gendc_max_size || (value & ~GEV_GENDC_MODE))
			return GC_UNSUPPORTED;
		if (server->destination.port && value != get_reg(server, address))
			return GC_BUSY;
		break;
	default:
		if (address < SERVER_BOOTSTRAP || address >= SERVER_XML_ADDRESS)
			return GC_ACCESS;
		if (!server->write)
			return GC_ACCESS;
		gc_put_be32(data, value);
		return server->write(server->context, address, data, sizeof(data));
	}
	set_reg(server, address, value);
	return GC_OK;
}

static int write_memory(struct gc_gige_server *server, struct osal_endpoint peer,
			uint32_t address, const uint8_t *data, size_t size)
{
	if (size == 4)
		return write_register(server, peer, address, gc_be32(data));
	if (!is_owner(server, peer) || address < SERVER_BOOTSTRAP ||
	    address >= SERVER_XML_ADDRESS || !server->write)
		return GC_ACCESS;
	if (size > SERVER_XML_ADDRESS - address)
		return GC_INVALID;
	return server->write(server->context, address, data, size);
}

static int process_request(struct gc_gige_server *server,
			   struct osal_endpoint peer, uint16_t command, uint16_t flags,
			   const uint8_t *data, size_t size, uint8_t *output,
			   uint16_t *length)
{
	uint32_t address;
	uint16_t bytes;
	int rc;

	if (command == GVCP_DISCOVERY) {
		if (size)
			return GC_INVALID;
		memcpy(output, server->registers, GEV_DISCOVERY_SIZE);
		*length = GEV_DISCOVERY_SIZE;
		return GC_OK;
	}
	if (command == GVCP_RESEND)
		return is_owner(server, peer) ?
			resend_packets(server, data, size, !!(flags & GVCP_EXTENDED_IDS)) :
			GC_ACCESS;
	if (size < 4)
		return GC_INVALID;
	address = gc_be32(data);
	if (address % 4)
		return GC_INVALID;

	if (is_owner(server, peer))
		server->owner_deadline = osal_deadline(get_reg(server, GEV_HEARTBEAT));
	else if ((get_reg(server, GEV_CONTROL) & GEV_CONTROL_EXCLUSIVE) &&
		 address != GEV_CONTROL)
		return GC_ACCESS;

	switch (command) {
	case GVCP_READ_REG:
		if (size != 4)
			return GC_INVALID;
		*length = 4;
		return read_memory(server, address, output, 4);
	case GVCP_WRITE_REG:
		if (size != 8)
			return GC_INVALID;
		*length = 4;
		gc_put_be32(output, 1);
		return write_register(server, peer, address, gc_be32(data + 4));
	case GVCP_READ_MEM:
		if (size != 8)
			return GC_INVALID;
		bytes = gc_be16(data + 6);
		if (!bytes || bytes > GVCP_MEMORY_MAX || bytes % 4 ||
		    (uint64_t)address + bytes > UINT64_C(0x100000000))
			return GC_INVALID;
		*length = 4 + bytes;
		gc_put_be32(output, address);
		return read_memory(server, address, output + 4, bytes);
	case GVCP_WRITE_MEM:
		if (size <= 4 || size > 4 + GVCP_MEMORY_MAX || size % 4)
			return GC_INVALID;
		rc = write_memory(server, peer, address, data + 4, size - 4);
		*length = 4;
		gc_put_be32(output, address);
		return rc;
	default:
		return GC_UNSUPPORTED;
	}
}

static uint16_t wire_status(int rc)
{
	switch (rc) {
	case GC_OK:
		return 0;
	case GC_UNSUPPORTED:
		return 0x8001;
	case GC_INVALID:
		return 0x8002;
	case GC_NOT_FOUND:
		return 0x8003;
	case GC_ACCESS:
		return 0x8006;
	case GC_BUSY:
		return 0x8007;
	default:
		return 0x8008;
	}
}

int gc_gige_server_poll(struct gc_gige_server *server, unsigned int timeout_ms)
{
	uint8_t request[GVCP_BUFFER];
	uint8_t response[GVCP_BUFFER];
	struct osal_endpoint peer;
	struct gvcp_packet packet;
	uint16_t length = 0;
	size_t size;
	int rc;

	if (!server)
		return GC_INVALID;
	rc = osal_udp_receive(server->control, &peer, request, sizeof(request),
			      &size, timeout_ms);
	expire_owner(server);
	if (rc == GC_BUFFER_SMALL)
		return GC_OK;
	if (rc)
		return rc;
	if (gvcp_decode(request, size, &packet) ||
	    packet.status >> 8 != GVCP_REQUEST || !packet.id)
		return GC_OK;

	if (server->broadcast_discovery &&
	    (packet.command == GVCP_DISCOVERY || get_reg(server, GEV_IP) >> 24 == 127) &&
	    ((peer.address ^ get_reg(server, GEV_IP)) & get_reg(server, GEV_NETMASK)))
		return GC_OK;

	rc = process_request(server, peer, packet.command, packet.status,
			     packet.body, packet.size, response + GVCP_HEADER, &length);
	if (packet.command == GVCP_RESEND ||
	    (!(packet.status & GVCP_ACK_REQUIRED) && packet.command != GVCP_DISCOVERY))
		return GC_OK;
	if (rc)
		length = 0;
	gvcp_header(response, wire_status(rc), packet.command + 1, length, packet.id);
	return osal_udp_send(server->control, peer, response, GVCP_HEADER + length);
}

static int send_packet(struct gc_gige_server *server, unsigned int kind,
		       uint32_t id, size_t length, int resent)
{
	gvsp_write_header(server->packet, resent ? 0x0100 : 0, server->block, id, kind);
	return osal_udp_send(server->stream, server->destination, server->packet,
			     GVSP_HEADER + length);
}

static size_t packet_data_size(struct gc_gige_server *server)
{
	return (get_reg(server, GEV_PACKET_SIZE) & 0xffff) -
	       GEV_UDP_OVERHEAD - GVSP_HEADER;
}

static int send_image_packet(struct gc_gige_server *server,
			     const struct gc_frame *image,
			     const struct packet_layout *layout, uint32_t id, int resent)
{
	uint8_t *payload = server->packet + GVSP_HEADER;
	size_t block_size = layout->data_size;
	size_t offset;
	size_t size;

	if (id == 0) {
		gvsp_write_image_leader(payload, image);
		return send_packet(server, GVSP_LEADER, id, GVSP_IMAGE_LEADER, resent);
	}
	if (id == layout->trailer) {
		gvsp_write_image_trailer(payload, image->height);
		return send_packet(server, GVSP_TRAILER, id, GVSP_IMAGE_TRAILER, resent);
	}
	offset = (id - 1) * block_size;
	size = image->size - offset;
	if (size > block_size)
		size = block_size;
	memcpy(payload, (const uint8_t *)image->data + offset, size);
	return send_packet(server, GVSP_DATA, id, size, resent);
}

static int send_gendc_packet(struct gc_gige_server *server,
			     const struct gc_frame *frame,
			     const struct packet_layout *layout, uint32_t id, int resent)
{
	uint8_t *payload = server->packet + GVSP_EXT_HEADER;
	unsigned int kind;
	size_t offset;
	size_t size;
	uint8_t flags = 0;

	if (!id) {
		kind = GVSP_LEADER;
		size = GVSP_GENDC_LEADER_SIZE;
		memset(payload, 0, size);
		gc_put_be16(payload + 2, GC_PAYLOAD_GENDC);
		gc_put_be64(payload + 4, frame->timestamp);
		gc_put_be64(payload + 12, frame->size);
		gc_put_be32(payload + 24, (uint32_t)layout->descriptor_size);
	} else if (id == layout->trailer) {
		kind = GVSP_TRAILER;
		size = GVSP_GENDC_TRAILER_SIZE;
		gc_put_be32(payload, GC_PAYLOAD_GENDC);
	} else {
		kind = GVSP_GENDC_DATA;
		if (id <= layout->descriptor_packets) {
			offset = (id - 1) * layout->data_size;
			size = layout->descriptor_size - offset;
			flags = GVSP_GENDC_FINAL;
			if (id == 1)
				flags |= GVSP_GENDC_DESC_FIRST;
			if (id == layout->descriptor_packets)
				flags |= GVSP_GENDC_DESC_LAST;
		} else {
			offset = layout->descriptor_size +
				 (id - layout->descriptor_packets - 1) * layout->data_size;
			size = frame->size - offset;
		}
		if (size > layout->data_size)
			size = layout->data_size;
		gc_put_be32(payload, (uint32_t)size);
		gc_put_be64(payload + 4, offset);
		payload[12] = flags;
		payload[13] = (id == 1 ? GVSP_GENDC_FLOW_FIRST : 0) |
			      (id == layout->trailer - 1 ? GVSP_GENDC_FLOW_LAST : 0);
		gc_put_be16(payload + 14, 0);
		memcpy(payload + GVSP_GENDC_DATA_SIZE,
		       (const uint8_t *)frame->data + offset, size);
		size += GVSP_GENDC_DATA_SIZE;
	}
	gvsp_write_extended(server->packet, server->block, id, kind, resent);
	return osal_udp_send(server->stream, server->destination, server->packet,
			     GVSP_EXT_HEADER + size);
}

static int resend_packets(struct gc_gige_server *server, const uint8_t *data,
			  size_t size, int extended)
{
	const struct gc_frame *frame = &server->last_frame;
	uint32_t first;
	uint32_t last;
	uint32_t id;
	int rc;

	if (!frame->size || !server->destination.port)
		return GC_NOT_FOUND;
	if (extended != (frame->payload_type == GC_PAYLOAD_GENDC) ||
	    size != (extended ? 20U : 12U) || gc_be16(data))
		return GC_INVALID;
	if (extended ? gc_be64(data + 12) != server->block :
		       gc_be16(data + 2) != (uint16_t)server->block)
		return GC_INVALID;
	first = gc_be32(data + 4);
	last = gc_be32(data + 8);
	if (first > last || last > server->last_layout.trailer)
		return GC_INVALID;
	for (id = first; id <= last; id++) {
		rc = extended ? send_gendc_packet(server, frame, &server->last_layout, id, 1) :
				send_image_packet(server, frame, &server->last_layout, id, 1);
		if (rc)
			return rc;
	}
	return GC_OK;
}

static int gendc_layout(struct gc_gige_server *server, const struct gc_frame *frame,
			struct packet_layout *layout)
{
	struct gc_gendc_view view;
	struct gc_gendc_component component;
	struct gc_gendc_part part;
	uint32_t i;
	uint16_t j;
	size_t data;
	int rc;

	if (!server->gendc_max_size)
		return GC_UNSUPPORTED;
	if (!(get_reg(server, GEV_STREAM_CONFIG) & GEV_GENDC_MODE))
		return GC_STOPPED;
	if (frame->size > server->gendc_max_size)
		return GC_INVALID;
	rc = gc_gendc_open(frame->data, frame->size, &view);
	if (rc)
		return rc;
	if (frame->size != view.data_offset + view.data_size)
		return GC_INVALID;
	for (i = 0; i < view.component_count; i++) {
		rc = gc_gendc_get_component(&view, i, &component);
		if (rc)
			return rc;
		if (component.invalid)
			continue;
		for (j = 0; j < component.part_count; j++) {
			rc = gc_gendc_get_part(&view, i, j, &part);
			if (rc)
				return rc;
			if (part.flow_id)
				return GC_UNSUPPORTED;
		}
	}
	layout->descriptor_size = view.descriptor_size;
	layout->data_size = packet_data_size(server) + GVSP_HEADER -
			    GVSP_EXT_HEADER - GVSP_GENDC_DATA_SIZE;
	layout->descriptor_packets = (uint32_t)((view.descriptor_size - 1) /
						 layout->data_size + 1);
	data = frame->size - view.descriptor_size;
	layout->trailer = layout->descriptor_packets + 1;
	if (data)
		layout->trailer += (uint32_t)((data - 1) / layout->data_size + 1);
	return GC_OK;
}

int gc_gige_server_send(struct gc_gige_server *server, const struct gc_frame *frame)
{
	struct gc_frame image;
	struct gc_frame *last;
	struct packet_layout layout = { 0 };
	uint32_t id;
	size_t total;
	int gendc;
	int rc;

	if (!server || !frame || !frame->data || !frame->size ||
	    frame->size > frame->capacity)
		return GC_INVALID;
	expire_owner(server);
	if (!server->owner.port || !server->destination.address ||
	    !server->destination.port)
		return GC_STOPPED;

	image = *frame;
	total = image.size;
	gendc = image.payload_type == GC_PAYLOAD_GENDC;
	if (gendc) {
		rc = gendc_layout(server, frame, &layout);
		if (rc)
			return rc;
	} else if (image.payload_type == GC_PAYLOAD_IMAGE) {
		rc = gc_image_layout(&image, &total);
		if (rc)
			return rc;
		if (total != image.size)
			return GC_INVALID;
		if (server->gendc_max_size && total > server->gendc_max_size)
			return GC_INVALID;
		layout.data_size = packet_data_size(server);
		layout.trailer = (uint32_t)((total - 1) / layout.data_size + 2);
	} else {
		return GC_UNSUPPORTED;
	}

	if (++server->block == 0 || (!gendc && !(uint16_t)server->block))
		server->block++;
	last = &server->last_frame;
	last->size = 0;
	if (last->capacity >= total) {
		void *buffer = last->data;
		size_t capacity = last->capacity;

		memmove(buffer, frame->data, total);
		*last = image;
		last->data = buffer;
		last->capacity = capacity;
		server->last_layout = layout;
	}
	for (id = 0; id <= layout.trailer; id++) {
		rc = gendc ? send_gendc_packet(server, frame, &layout, id, 0) :
			     send_image_packet(server, &image, &layout, id, 0);
		if (rc)
			return rc;
	}
	return GC_OK;
}

static int valid_prefetch(const struct gc_gige_server_config *config)
{
	uint32_t address = config->gendc_descriptor_address;
	uint32_t size = config->gendc_descriptor_size;

	if (!address && !size)
		return 1;
	return config->read && address >= SERVER_BOOTSTRAP && !(address % 4) &&
	       size && !(size % 4) && size <= config->gendc_max_size &&
	       (uint64_t)address + size <= SERVER_XML_ADDRESS;
}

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
	expire_owner(server);
	if (!server->owner.port || !server->message_destination.address ||
	    !server->message_destination.port)
		return GC_STOPPED;
	extended = get_reg(server, GEV_VERSION) >= (2U << 16);
	header = extended ? GEV_EVENT_EXT_HEADER : GEV_EVENT_HEADER;
	if (size > GC_GIGE_EVENT_RECORD_MAX - header || (!extended && block_id > UINT16_MAX))
		return GC_INVALID;
	timeout = get_reg(server, GEV_MESSAGE_TIMEOUT);
	retries = get_reg(server, GEV_MESSAGE_RETRY);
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

int gc_gige_server_open(const struct gc_gige_server_config *config,
			struct gc_gige_server **result)
{
	struct osal_endpoint listen;
	struct osal_endpoint source = { 0 };
	struct osal_endpoint message;
	struct gc_gige_server *server;
	uint32_t netmask;
	int rc;

	if (!config || !result || !config->address || !config->xml ||
	    !config->xml_size || config->xml_size > GC_MAX_XML_SIZE ||
	    config->gendc_max_size > GC_GIGE_GENDC_MAX_SIZE ||
	    !valid_prefetch(config) ||
	    (!config->resend_buffer && config->resend_capacity))
		return GC_INVALID;
	*result = NULL;
	rc = osal_ipv4_parse(config->address, &source.address);
	if (rc || !source.address)
		return GC_INVALID;
	rc = osal_ipv4_parse(config->netmask ? config->netmask : "255.255.255.0",
			     &netmask);
	if (rc)
		return rc;

	server = calloc(1, sizeof(*server));
	if (!server)
		return GC_NOMEM;
	server->control = OSAL_INVALID_SOCKET;
	server->stream = OSAL_INVALID_SOCKET;
	server->message = OSAL_INVALID_SOCKET;
	server->xml = config->xml;
	server->xml_size = config->xml_size;
	server->read = config->read;
	server->write = config->write;
	server->context = config->context;
	server->broadcast_discovery = config->broadcast_discovery;
	server->last_frame.data = config->resend_buffer;
	server->last_frame.capacity = config->resend_capacity;
	server->gendc_max_size = config->gendc_max_size;

	listen.address = config->broadcast_discovery ? 0 : source.address;
	listen.port = config->port ? config->port : GC_GIGE_CONTROL_PORT;
	rc = osal_udp_open(source, 0, 0, &server->stream);
	if (!rc)
		rc = osal_udp_open(listen, 0, 0, &server->control);
	if (!rc && config->enable_events) {
		message = source;
		rc = osal_udp_open(message, 0, 0, &server->message);
		if (!rc)
			rc = osal_udp_local(server->message, &message);
	}
	if (!rc)
		rc = osal_udp_local(server->stream, &source);
	if (rc) {
		gc_gige_server_close(server);
		return rc;
	}

	set_reg(server, GEV_VERSION, (uint32_t)GC_GIGE_CAMERA_VERSION_MAJOR << 16 |
		GC_GIGE_CAMERA_VERSION_MINOR);
	set_reg(server, GEV_DEVICE_MODE, 1U << 31);
	set_reg(server, GEV_MAC_HIGH, 0x0200);
	set_reg(server, GEV_MAC_LOW, source.address);
	set_reg(server, GEV_IP_OPTIONS, 1);
	set_reg(server, GEV_IP_CONFIG, 1);
	set_reg(server, GEV_IP, source.address);
	set_reg(server, GEV_NETMASK, netmask);
	set_reg(server, GEV_NET_INTERFACES, 1);
	set_reg(server, GEV_STREAM_CHANNELS, 1);
	set_reg(server, GEV_CAPABILITY, GEV_CAP_WRITE_MEM |
		(config->resend_capacity ? GEV_CAP_RESEND : 0) |
		(config->enable_events ? GEV_CAP_EVENT | GEV_CAP_EVENT_DATA : 0));
	if (config->enable_events) {
		set_reg(server, GEV_MESSAGE_CHANNELS, 1);
		set_reg(server, GEV_MESSAGE_SOURCE, message.port);
		set_reg(server, GEV_MESSAGE_TIMEOUT, 50);
		set_reg(server, GEV_MESSAGE_RETRY, 2);
	}
	set_reg(server, GEV_HEARTBEAT, GEV_DEFAULT_HEARTBEAT);
	set_reg(server, GEV_TICK_HI, (uint32_t)(config->timestamp_hz >> 32));
	set_reg(server, GEV_TICK_LO, (uint32_t)config->timestamp_hz);
	set_reg(server, GEV_PACKET_SIZE, GEV_DEFAULT_PACKET);
	set_reg(server, GEV_STREAM_SOURCE, source.port);
	if (server->gendc_max_size) {
		set_reg(server, GEV_VERSION, GC_GIGE_GENDC_VERSION_MAJOR << 16 |
			GC_GIGE_GENDC_VERSION_MINOR);
		set_reg(server, GEV_STREAM_CAPABILITY, GEV_GENDC_MODE | GEV_MAX_PACKETS_SUPPORT);
		set_reg(server, GEV_STREAM_MAX_BLOCK_LO, (uint32_t)server->gendc_max_size);
		set_reg(server, GEV_STREAM_EXTENDED, SERVER_STREAM_EXTENDED);
		gc_put_be32(server->stream_registers + GEV_GENDC_DESC_ADDRESS,
			    config->gendc_descriptor_address);
		gc_put_be32(server->stream_registers + GEV_GENDC_DESC_SIZE,
			    config->gendc_descriptor_size);
		gc_put_be32(server->stream_registers + GEV_GENDC_FLOW_ADDRESS, SERVER_FLOW_TABLE);
		gc_put_be32(server->stream_registers + GEV_GENDC_FLOW_SIZE, FLOW_TABLE_SIZE);
		set_max_packets(server, GEV_DEFAULT_PACKET);
		/* GenDC 1.2 section 3.2.1, one linear flow. */
		gc_put_le16(server->flow_table, 0x7000);
		gc_put_le32(server->flow_table + 4, FLOW_TABLE_SIZE);
		server->flow_table[8] = 1;
		gc_put_le32(server->flow_table + 12, 1);
		gc_put_le64(server->flow_table + 16, server->gendc_max_size);
	}
	snprintf((char *)server->registers + GEV_MANUFACTURER, 32, "%s",
		 config->manufacturer ? config->manufacturer : "");
	snprintf((char *)server->registers + GEV_MODEL, 32, "%s",
		 config->model ? config->model : "");
	snprintf((char *)server->registers + GEV_DEVICE_VERSION, 32, "1.0");
	snprintf((char *)server->registers + GEV_SERIAL, 16, "%s",
		 config->serial ? config->serial : "");
	snprintf((char *)server->registers + GEV_XML_URL0, GEV_XML_URL_SIZE,
		 "Local:camera.%s;%08x;%08x",
		 server->xml_size >= 4 && !memcmp(server->xml, "PK\003\004", 4) ?
		 "zip" : "xml", SERVER_XML_ADDRESS, (unsigned int)server->xml_size);
	*result = server;
	return GC_OK;
}

void gc_gige_server_close(struct gc_gige_server *server)
{
	if (!server)
		return;
	osal_udp_close(server->control);
	osal_udp_close(server->stream);
	osal_udp_close(server->message);
	free(server);
}
