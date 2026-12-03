/* GigE Vision 1.2 GVCP framing and bootstrap registers. */
#ifndef GC_GIGE_WIRE_GVCP_H
#define GC_GIGE_WIRE_GVCP_H

#include "common/internal.h"

#define GVCP_HEADER		8
#define GVCP_MEMORY_MAX		512
#define GVCP_BUFFER		(GVCP_HEADER + 4 + GVCP_MEMORY_MAX)
#define GVCP_REQUEST		0x42
#define GVCP_ACK_REQUIRED	0x01
#define GVCP_EXTENDED_IDS	0x10
#define GVCP_DISCOVERY		0x0002
#define GVCP_RESEND		0x0040
#define GVCP_READ_REG		0x0080
#define GVCP_WRITE_REG		0x0082
#define GVCP_READ_MEM		0x0084
#define GVCP_WRITE_MEM		0x0086
#define GVCP_PENDING_ACK	0x0089

#define GEV_VERSION		0x0000
#define GEV_DEVICE_MODE		0x0004
#define GEV_MAC_HIGH		0x0008
#define GEV_MAC_LOW		0x000c
#define GEV_IP_OPTIONS		0x0010
#define GEV_IP_CONFIG		0x0014
#define GEV_IP			0x0024
#define GEV_NETMASK		0x0034
#define GEV_GATEWAY		0x0044
#define GEV_MANUFACTURER	0x0048
#define GEV_MODEL		0x0068
#define GEV_DEVICE_VERSION	0x0088
#define GEV_SERIAL		0x00d8
#define GEV_USER_NAME		0x00e8
#define GEV_DISCOVERY_SIZE	0x00f8
#define GEV_XML_URL0		0x0200
#define GEV_XML_URL1		0x0400
#define GEV_XML_URL_SIZE	512
#define GEV_NET_INTERFACES	0x0600
#define GEV_STREAM_CHANNELS	0x0904
#define GEV_CAPABILITY		0x0934
#define GEV_HEARTBEAT		0x0938
#define GEV_TICK_HI		0x093c
#define GEV_TICK_LO		0x0940
#define GEV_CONTROL		0x0a00
#define GEV_STREAM_PORT		0x0d00
#define GEV_PACKET_SIZE		0x0d04
#define GEV_PACKET_DELAY	0x0d08
#define GEV_STREAM_IP		0x0d18
#define GEV_STREAM_SOURCE	0x0d1c

#define GEV_CONTROL_CONTROL	2
#define GEV_CONTROL_EXCLUSIVE	1
#define GEV_CAP_WRITE_MEM	(1U << 1)
#define GEV_CAP_RESEND		(1U << 2)
#define GEV_DEFAULT_HEARTBEAT	3000
#define GEV_DEFAULT_PACKET	1500
#define GEV_MAX_PACKET		9000
#define GEV_MIN_PACKET		576
#define GEV_UDP_OVERHEAD	28

/* GigE Vision 3.0.00 sections 36.62-36.70, stream registers. */
#define GEV_STREAM_CAPABILITY	0x0d20
#define GEV_STREAM_CONFIG	0x0d24
#define GEV_STREAM_MAX_PACKETS	0x0d30
#define GEV_STREAM_MAX_BLOCK_HI	0x0d34
#define GEV_STREAM_MAX_BLOCK_LO	0x0d38
#define GEV_STREAM_EXTENDED	0x0d3c
#define GEV_GENDC_DESC_ADDRESS	0
#define GEV_GENDC_DESC_SIZE	4
#define GEV_GENDC_FLOW_ADDRESS	8
#define GEV_GENDC_FLOW_SIZE	12
#define GEV_GENDC_MODE		(1U << 7)
#define GEV_MULTIPART_MODE	(1U << 6)
#define GEV_LARGE_HEADERS	(1U << 5)
#define GEV_LEGACY_CHUNK		(1U << 0)
#define GEV_MAX_PACKETS_SUPPORT	(1U << 8)

struct gvcp_packet {
	const uint8_t *body;
	size_t size;
	uint16_t status;
	uint16_t command;
	uint16_t id;
};

int gvcp_decode(const uint8_t *buffer, size_t size, struct gvcp_packet *packet);

static inline void gvcp_header(uint8_t *buffer, uint16_t status,
			       uint16_t command, uint16_t size, uint16_t id)
{
	gc_put_be16(buffer, status);
	gc_put_be16(buffer + 2, command);
	gc_put_be16(buffer + 4, size);
	gc_put_be16(buffer + 6, id);
}

#endif /* GC_GIGE_WIRE_GVCP_H */
