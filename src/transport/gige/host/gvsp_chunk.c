/* GigE Vision 3.0.00 sections 24.4, 25.1 and 25.3. */
#include "gvsp_chunk.h"

#include <genicam/gige/chunk.h>

int gige_chunk_trailer(struct gc_frame *frame, const uint8_t *data, size_t size)
{
	uint32_t length;
	uint32_t height;

	if (frame->payload_type == GC_PAYLOAD_IMAGE) {
		if (size != GVSP_IMAGE_TRAILER + GVSP_EXT_CHUNK_FIELDS)
			return GC_PROTOCOL;
		if (gc_be16(data + 2) == GVSP_LEGACY_CHUNK) {
			length = gc_be32(data + 4);
			height = gc_be32(data + 8);
			if (height && height != frame->height)
				return GC_PROTOCOL;
		} else {
			if (gvsp_read_image_trailer(data, size, frame->height))
				return GC_PROTOCOL;
			length = gc_be32(data + GVSP_IMAGE_TRAILER);
		}
		frame->chunk_layout_id = gc_be32(data + GVSP_IMAGE_TRAILER + 4);
	} else {
		if (size != GVSP_CHUNK_TRAILER || gc_be16(data + 2) != GC_PAYLOAD_CHUNK)
			return GC_PROTOCOL;
		length = gc_be32(data + 4);
	}
	if (length < 8 || length % 4 || length > GC_IMAGE_LIMIT)
		return GC_PROTOCOL;
	if (length > frame->capacity)
		return GC_BUFFER_SMALL;
	frame->chunk_size = length;
	return GC_OK;
}

int gige_validate_chunks(const struct gc_frame *frame, size_t image_size)
{
	const uint8_t *data = (const uint8_t *)frame->data + frame->chunk_offset;
	struct gc_gige_chunk chunk = { 0 };
	size_t cursor = frame->chunk_size;
	int rc;

	while (cursor) {
		rc = gc_gige_chunk_next(data, &cursor, &chunk);
		if (rc)
			return rc;
	}
	if (image_size && (chunk.size < image_size || chunk.size - image_size > 3))
		return GC_PROTOCOL;
	return GC_OK;
}
