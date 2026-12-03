/* GigE Vision 1.2 GVSP framing and 2.x extended IDs. */
#ifndef GC_GIGE_WIRE_GVSP_H
#define GC_GIGE_WIRE_GVSP_H

#include "common/internal.h"

#define GVSP_HEADER		8
#define GVSP_EXT_HEADER		20
#define GVSP_IMAGE_LEADER	36
#define GVSP_IMAGE_TRAILER	8
#define GVSP_CHUNK_LEADER	12
#define GVSP_CHUNK_TRAILER	8
#define GVSP_EXT_CHUNK_FIELDS	8
#define GVSP_LEGACY_CHUNK	5
#define GVSP_CHUNK_BIT		0x4000
#define GVSP_LEADER		1
#define GVSP_TRAILER		2
#define GVSP_DATA		3
#define GVSP_ALL_IN		4
#define GVSP_MULTIPART_DATA	7
#define GVSP_EXTENDED		0x80

struct gvsp_packet {
	const uint8_t *body;
	size_t size;
	uint64_t block;
	uint32_t id;
	uint32_t info;
	unsigned int kind;
	int extended;
};

int gvsp_decode(const uint8_t *buffer, size_t size, struct gvsp_packet *packet);
void gvsp_write_header(uint8_t *buffer, uint16_t status, uint16_t block,
		       uint32_t id, unsigned int kind);
void gvsp_write_extended(uint8_t *buffer, uint64_t block, uint32_t id,
			 unsigned int kind, int resent);
int gvsp_read_image_leader(const struct gvsp_packet *packet, struct gc_frame *frame);
void gvsp_write_image_leader(uint8_t *buffer, const struct gc_frame *frame);
int gvsp_read_image_trailer(const uint8_t *data, size_t size, uint32_t height);
void gvsp_write_image_trailer(uint8_t *buffer, uint32_t height);

#endif /* GC_GIGE_WIRE_GVSP_H */
