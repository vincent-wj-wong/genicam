#ifndef GENICAM_FRAME_H
#define GENICAM_FRAME_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum gc_payload_type {
	GC_PAYLOAD_IMAGE = 1,
	GC_PAYLOAD_CHUNK = 4,
	GC_PAYLOAD_MULTIPART = 0x000a,
	GC_PAYLOAD_GENDC = 0x000b,
};

enum gc_part_type {
	GC_PART_UNKNOWN = 0,
	GC_PART_IMAGE_2D = 1,
	GC_PART_PLANE_2D_BIPLANAR,
	GC_PART_PLANE_2D_TRIPLANAR,
	GC_PART_PLANE_2D_QUADPLANAR,
	GC_PART_IMAGE_3D,
	GC_PART_PLANE_3D_BIPLANAR,
	GC_PART_PLANE_3D_TRIPLANAR,
	GC_PART_PLANE_3D_QUADPLANAR,
	GC_PART_CONFIDENCE_MAP,
	GC_PART_JPEG,
	GC_PART_JPEG2000,
	GC_PART_CHUNK,
};

struct gc_frame_part {
	size_t offset;
	size_t size;
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t delivered_height;
	uint32_t x_offset;
	uint32_t y_offset;
	uint16_t x_padding;
	uint16_t y_padding;
	uint16_t type;
	uint16_t source_id;
	uint16_t region_id;
	uint16_t purpose_id;
};

struct gc_frame {
	void *data;
	size_t capacity;
	size_t size;
	uint64_t block_id;
	uint64_t timestamp;
	uint64_t timestamp_hz;	/* Zero if the device clock rate is unknown. */
	size_t stride;		/* First plane, or zero for continuous packing. */
	uint32_t pixel_format;
	uint32_t width;
	uint32_t height;
	uint32_t x_offset;
	uint32_t y_offset;
	uint16_t x_padding;
	uint16_t y_padding;
	enum gc_payload_type payload_type;
	size_t chunk_offset;
	size_t chunk_size;
	uint32_t chunk_layout_id;
	const struct gc_frame_part *parts;	/* Read-only until the next receive. */
	size_t part_count;
};

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_FRAME_H */
