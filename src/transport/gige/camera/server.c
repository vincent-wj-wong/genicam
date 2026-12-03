/* GigE Vision 1.2 and 2.2 Camera server lifecycle. */
#include "server.h"
#include "common/log.h"
#include "transport/gige/wire/gvcp_event.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
		gc_log_emit(GC_LOG_ERROR, "gige.camera", "Could not start %s:%u: %s",
			    config->address, (unsigned int)listen.port, gc_status_string(rc));
		return rc;
	}

	gige_camera_set_reg(server, GEV_VERSION, (uint32_t)GC_GIGE_CAMERA_VERSION_MAJOR << 16 |
		GC_GIGE_CAMERA_VERSION_MINOR);
	gige_camera_set_reg(server, GEV_DEVICE_MODE, 1U << 31);
	gige_camera_set_reg(server, GEV_MAC_HIGH, 0x0200);
	gige_camera_set_reg(server, GEV_MAC_LOW, source.address);
	gige_camera_set_reg(server, GEV_IP_OPTIONS, 1);
	gige_camera_set_reg(server, GEV_IP_CONFIG, 1);
	gige_camera_set_reg(server, GEV_IP, source.address);
	gige_camera_set_reg(server, GEV_NETMASK, netmask);
	gige_camera_set_reg(server, GEV_NET_INTERFACES, 1);
	gige_camera_set_reg(server, GEV_STREAM_CHANNELS, 1);
	gige_camera_set_reg(server, GEV_CAPABILITY, GEV_CAP_WRITE_MEM |
		(config->resend_capacity ? GEV_CAP_RESEND : 0) |
		(config->enable_events ? GEV_CAP_EVENT | GEV_CAP_EVENT_DATA : 0));
	if (config->enable_events) {
		gige_camera_set_reg(server, GEV_MESSAGE_CHANNELS, 1);
		gige_camera_set_reg(server, GEV_MESSAGE_SOURCE, message.port);
		gige_camera_set_reg(server, GEV_MESSAGE_TIMEOUT, 50);
		gige_camera_set_reg(server, GEV_MESSAGE_RETRY, 2);
	}
	gige_camera_set_reg(server, GEV_HEARTBEAT, GEV_DEFAULT_HEARTBEAT);
	gige_camera_set_reg(server, GEV_TICK_HI, (uint32_t)(config->timestamp_hz >> 32));
	gige_camera_set_reg(server, GEV_TICK_LO, (uint32_t)config->timestamp_hz);
	gige_camera_set_reg(server, GEV_PACKET_SIZE, GEV_DEFAULT_PACKET);
	gige_camera_set_reg(server, GEV_STREAM_SOURCE, source.port);
	if (server->gendc_max_size) {
		const uint64_t flow_size = server->gendc_max_size;

		gige_camera_set_reg(server, GEV_VERSION, GC_GIGE_GENDC_VERSION_MAJOR << 16 |
			GC_GIGE_GENDC_VERSION_MINOR);
		gige_camera_set_reg(server, GEV_STREAM_CAPABILITY, GEV_GENDC_MODE | GEV_MAX_PACKETS_SUPPORT);
		gige_camera_set_reg(server, GEV_STREAM_MAX_BLOCK_LO, (uint32_t)server->gendc_max_size);
		gige_camera_set_reg(server, GEV_STREAM_EXTENDED, SERVER_STREAM_EXTENDED);
		gc_put_be32(server->stream_registers + GEV_GENDC_DESC_ADDRESS,
			    config->gendc_descriptor_address);
		gc_put_be32(server->stream_registers + GEV_GENDC_DESC_SIZE,
			    config->gendc_descriptor_size);
		gc_put_be32(server->stream_registers + GEV_GENDC_FLOW_ADDRESS, SERVER_FLOW_TABLE);
		gc_put_be32(server->stream_registers + GEV_GENDC_FLOW_SIZE, FLOW_TABLE_SIZE);
		gige_camera_set_gendc_max_packets(server, GEV_DEFAULT_PACKET);
		gc_gendc_encode_flow_table(server->flow_table, FLOW_TABLE_SIZE, &flow_size, 1);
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
	gc_log_emit(GC_LOG_INFO, "gige.camera", "Listening on %s:%u",
		    config->address, (unsigned int)listen.port);
	return GC_OK;
}

void gc_gige_server_close(struct gc_gige_server *server)
{
	if (!server)
		return;
	osal_udp_close(server->control);
	osal_udp_close(server->stream);
	osal_udp_close(server->message);
	osal_wake_destroy(server->wake);
	free(server);
}
