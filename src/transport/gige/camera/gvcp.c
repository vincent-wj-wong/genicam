/* GigE Vision 1.2 GVCP control and 2.x stream configuration. */
#include "server.h"
#include "transport/gige/wire/gvcp_event.h"

#include <string.h>

static void release_owner(struct gc_gige_server *server)
{
	server->owner.port = 0;
	server->destination = (struct osal_endpoint){ 0 };
	server->message_destination = (struct osal_endpoint){ 0 };
	server->last_frame.size = 0;
	gige_camera_set_reg(server, GEV_CONTROL, 0);
	gige_camera_set_reg(server, GEV_STREAM_PORT, 0);
	gige_camera_set_reg(server, GEV_STREAM_IP, 0);
	gige_camera_set_reg(server, GEV_STREAM_CONFIG, 0);
	gige_camera_set_reg(server, GEV_MESSAGE_PORT, 0);
	gige_camera_set_reg(server, GEV_MESSAGE_IP, 0);
}

void gige_camera_expire_owner(struct gc_gige_server *server)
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
	server->owner_deadline = osal_deadline(gige_camera_get_reg(server, GEV_HEARTBEAT));
	gige_camera_set_reg(server, GEV_CONTROL, value);
	return GC_OK;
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
		if (server->gendc_max_size && value != gige_camera_get_reg(server, GEV_PACKET_SIZE)) {
			if (server->destination.port)
				return GC_BUSY;
			gige_camera_set_gendc_max_packets(server, value & 0xffff);
		}
		server->last_frame.size = 0;
		break;
	case GEV_STREAM_CONFIG:
		if (!server->gendc_max_size || (value & ~GEV_GENDC_MODE))
			return GC_UNSUPPORTED;
		if (server->destination.port && value != gige_camera_get_reg(server, address))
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
	gige_camera_set_reg(server, address, value);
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

static int process_resend(struct gc_gige_server *server, const uint8_t *data,
			  size_t size, int extended)
{
	uint64_t block;

	if (size != (extended ? 20U : 12U) || gc_be16(data))
		return GC_INVALID;
	block = extended ? gc_be64(data + 12) : gc_be16(data + 2);
	return gige_camera_gvsp_resend(server, block, gc_be32(data + 4),
				       gc_be32(data + 8), extended);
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
			process_resend(server, data, size, !!(flags & GVCP_EXTENDED_IDS)) :
			GC_ACCESS;
	if (size < 4)
		return GC_INVALID;
	address = gc_be32(data);
	if (address % 4)
		return GC_INVALID;

	if (is_owner(server, peer))
		server->owner_deadline = osal_deadline(gige_camera_get_reg(server, GEV_HEARTBEAT));
	else if ((gige_camera_get_reg(server, GEV_CONTROL) & GEV_CONTROL_EXCLUSIVE) &&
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
	rc = osal_udp_receive_wake(server->control, server->wake, &peer,
				   request, sizeof(request), &size, timeout_ms);
	if (rc == GC_STOPPED)
		rc = osal_udp_receive(server->control, &peer, request, sizeof(request),
				      &size, 0);
	gige_camera_expire_owner(server);
	if (rc == GC_BUFFER_SMALL)
		return GC_OK;
	if (rc)
		return rc;
	if (gvcp_decode(request, size, &packet) ||
	    packet.status >> 8 != GVCP_REQUEST || !packet.id)
		return GC_OK;

	if (server->broadcast_discovery &&
	    (packet.command == GVCP_DISCOVERY || gige_camera_get_reg(server, GEV_IP) >> 24 == 127) &&
	    ((peer.address ^ gige_camera_get_reg(server, GEV_IP)) & gige_camera_get_reg(server, GEV_NETMASK)))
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
