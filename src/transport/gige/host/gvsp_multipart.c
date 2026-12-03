/* GigE Vision 2.1 Multipart and 3.0.00 section 25.1 Extended Chunk. */
#include "gvsp_multipart.h"

#include "gvsp_chunk.h"

#include <stdlib.h>
#include <string.h>

#define LEADER_SIZE	12
#define LEADER_PART	48
#define TRAILER_SIZE	4
#define TRAILER_PART	16
#define DATA_HEADER	8

static uint64_t read_be48(const uint8_t *data)
{
	return (uint64_t)gc_be16(data) << 32 | gc_be32(data + 2);
}

static uint16_t part_type(uint16_t wire)
{
	if (wire >= 1 && wire <= 9)
		return wire;
	switch (wire) {
	case GVSP_PART_CHUNK:
		return GC_PART_CHUNK;
	case 0x000b:
		return GC_PART_JPEG;
	case 0x000c:
		return GC_PART_JPEG2000;
	default:
		return GC_PART_UNKNOWN;
	}
}

int gige_multipart_leader(struct multipart_rx *rx, const struct gvsp_packet *packet,
			   struct gc_frame *frame, uint16_t type)
{
	const uint8_t *data = packet->body;
	unsigned int count = packet->info & 0xff;
	size_t offset = 0;
	unsigned int i;
	uint64_t length;

	if (!count || packet->size != LEADER_SIZE + count * LEADER_PART ||
	    (type & GVSP_CHUNK_BIT && count < 2))
		return GC_PROTOCOL;
	frame->timestamp = gc_be64(data + 4);
	frame->block_id = packet->block;
	frame->payload_type = GC_PAYLOAD_MULTIPART;
	frame->parts = rx->parts;
	frame->part_count = count;
	data += LEADER_SIZE;
	for (i = 0; i < count; i++, data += LEADER_PART) {
		length = read_be48(data + 2);
		if (length > GC_IMAGE_LIMIT - offset)
			return GC_PROTOCOL;
		rx->wire_types[i] = gc_be16(data);
		rx->parts[i] = (struct gc_frame_part) {
			.offset = offset,
			.size = (size_t)length,
			.type = part_type(rx->wire_types[i]),
			.format = gc_be32(data + 8),
			.source_id = data[14],
			.purpose_id = gc_be16(data + 20),
			.region_id = gc_be16(data + 22),
		};
		if (rx->parts[i].type >= 1 && rx->parts[i].type <= 9) {
			rx->parts[i].width = gc_be32(data + 24);
			rx->parts[i].height = gc_be32(data + 28);
			rx->parts[i].x_offset = gc_be32(data + 32);
			rx->parts[i].y_offset = gc_be32(data + 36);
			rx->parts[i].x_padding = gc_be16(data + 40);
		}
		offset += (size_t)length;
	}
	if ((type & GVSP_CHUNK_BIT) && rx->parts[count - 1].type != GC_PART_CHUNK)
		return GC_PROTOCOL;
	if (!offset)
		return GC_PROTOCOL;
	return offset <= frame->capacity ? GC_OK : GC_BUFFER_SMALL;
}

int gige_multipart_data(struct multipart_rx *rx, const struct gvsp_packet *packet,
			 struct gc_frame *frame, uint32_t packet_limit)
{
	const uint8_t *data = packet->body;
	const struct gc_frame_part *part;
	struct multipart_range *ranges;
	size_t capacity;
	size_t begin;
	size_t length;
	uint64_t offset;

	if (packet->size <= DATA_HEADER || data[0] >= frame->part_count)
		return GC_PROTOCOL;
	part = &rx->parts[data[0]];
	offset = read_be48(data + 2);
	length = packet->size - DATA_HEADER;
	if (offset > part->size || length > part->size - (size_t)offset)
		return GC_PROTOCOL;
	if (packet->id > rx->allocated) {
		capacity = rx->allocated ? rx->allocated * 2 : 64;
		if (capacity < packet->id)
			capacity = packet->id;
		if (capacity > packet_limit)
			capacity = packet_limit;
		ranges = realloc(rx->ranges, capacity * sizeof(*ranges));
		if (!ranges)
			return GC_NOMEM;
		rx->ranges = ranges;
		rx->allocated = capacity;
	}
	begin = part->offset + (size_t)offset;
	rx->ranges[packet->id - 1] = (struct multipart_range){ (uint32_t)begin,
							       (uint32_t)(begin + length) };
	memcpy((uint8_t *)frame->data + begin, data + DATA_HEADER, length);
	return GC_OK;
}

int gige_multipart_trailer(struct multipart_rx *rx, const struct gvsp_packet *packet,
			    struct gc_frame *frame, uint16_t type)
{
	const uint8_t *data = packet->body;
	const size_t fields = TRAILER_SIZE + frame->part_count * TRAILER_PART;
	size_t i;
	uint64_t length;

	if (packet->size != fields + (type & GVSP_CHUNK_BIT ? GVSP_EXT_CHUNK_FIELDS : 0) ||
	    gc_be16(data + 2) != type)
		return GC_PROTOCOL;
	data += TRAILER_SIZE;
	for (i = 0; i < frame->part_count; i++, data += TRAILER_PART) {
		length = read_be48(data + 2);
		if (gc_be16(data) != rx->wire_types[i] || length > rx->parts[i].size)
			return GC_PROTOCOL;
		rx->lengths[i] = (size_t)length;
		rx->heights[i] = rx->parts[i].width ? gc_be32(data + 8) : 0;
		if (rx->heights[i] > rx->parts[i].height)
			return GC_PROTOCOL;
	}
	if (type & GVSP_CHUNK_BIT) {
		frame->chunk_size = gc_be32(data);
		frame->chunk_layout_id = gc_be32(data + 4);
		if (!frame->chunk_size)
			return GC_PROTOCOL;
	}
	return GC_OK;
}

static int compare_ranges(const void *left, const void *right)
{
	const struct multipart_range *a = left;
	const struct multipart_range *b = right;

	return (a->begin > b->begin) - (a->begin < b->begin);
}

int gige_multipart_finish(struct multipart_rx *rx, struct gc_frame *frame,
			   size_t packets)
{
	uint8_t *data = frame->data;
	size_t offset = 0;
	size_t index = 0;
	size_t i;
	size_t cursor;

	qsort(rx->ranges, packets, sizeof(*rx->ranges), compare_ranges);
	for (i = 0; i < frame->part_count; i++) {
		struct gc_frame_part *part = &rx->parts[i];
		size_t end = part->offset + rx->lengths[i];

		cursor = part->offset;
		while (index < packets && rx->ranges[index].begin < part->offset + part->size) {
			if (rx->ranges[index].begin != cursor || rx->ranges[index].end > end)
				return GC_PROTOCOL;
			cursor = rx->ranges[index++].end;
		}
		if (cursor != end)
			return GC_PROTOCOL;
		memmove(data + offset, data + part->offset, rx->lengths[i]);
		part->offset = offset;
		part->size = rx->lengths[i];
		part->delivered_height = rx->heights[i];
		offset += part->size;
	}
	if (index != packets || !offset || frame->chunk_size > offset)
		return GC_PROTOCOL;
	if (frame->chunk_size) {
		frame->chunk_offset = offset - frame->chunk_size;
		if (gige_validate_chunks(frame, 0))
			return GC_PROTOCOL;
		frame->part_count--;
	}
	frame->size = offset;
	return GC_OK;
}
