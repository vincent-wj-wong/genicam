/* Private state shared by the GigE Vision Camera control and stream paths. */
#ifndef GC_GIGE_CAMERA_SERVER_H
#define GC_GIGE_CAMERA_SERVER_H

#include <genicam/gendc.h>
#include <genicam/gige/camera.h>

#include "osal/osal.h"
#include "transport/gige/wire/gvcp.h"
#include "transport/gige/wire/gvsp_gendc.h"

#define SERVER_BOOTSTRAP	0x1000
#define SERVER_XML_ADDRESS	0x10000000U
#define SERVER_STREAM_EXTENDED	0x20000000U
#define SERVER_FLOW_TABLE	(SERVER_STREAM_EXTENDED + 0x80U)
#define FLOW_TABLE_SIZE		GC_GENDC_FLOW_TABLE_SIZE(1)
#define STREAM_HEADER_SIZE	(GVSP_EXT_HEADER + GVSP_GENDC_LEADER_SIZE)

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
	struct osal_wake *wake;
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
	uint8_t headers[OSAL_UDP_BATCH_MAX][STREAM_HEADER_SIZE];
	struct gc_frame last_frame;
	struct packet_layout last_layout;
	uint64_t block;
	uint16_t message_id;
	size_t gendc_max_size;
	uint8_t stream_registers[16];
	uint8_t flow_table[FLOW_TABLE_SIZE];
};

void gige_camera_expire_owner(struct gc_gige_server *server);
int gige_camera_gvsp_resend(struct gc_gige_server *server, uint64_t block,
			    uint32_t first, uint32_t last, int extended);
void gige_camera_set_gendc_max_packets(struct gc_gige_server *server, uint32_t packet_size);
int gige_camera_gendc_layout(const struct gc_gige_server *server,
			    const struct gc_frame *frame, struct packet_layout *layout);
void gige_camera_write_gendc_packet(uint64_t block, const struct gc_frame *frame,
				    const struct packet_layout *layout, uint32_t id, int resent,
				    uint8_t *header, struct osal_udp_packet *packet);

static inline void gige_camera_set_reg(struct gc_gige_server *server, unsigned int address,
		    uint32_t value)
{
	gc_put_be32(server->registers + address, value);
}

static inline uint32_t gige_camera_get_reg(const struct gc_gige_server *server, unsigned int address)
{
	return gc_be32(server->registers + address);
}

#endif /* GC_GIGE_CAMERA_SERVER_H */
