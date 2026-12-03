#ifndef GC_GIGE_HOST_GVSP_MULTIPART_H
#define GC_GIGE_HOST_GVSP_MULTIPART_H

#include "transport/gige/wire/gvsp.h"

#define GVSP_MAX_PARTS		255
#define GVSP_PART_CHUNK		0x000a

struct multipart_range {
	uint32_t begin;
	uint32_t end;
};

struct multipart_rx {
	struct gc_frame_part parts[GVSP_MAX_PARTS];
	uint16_t wire_types[GVSP_MAX_PARTS];
	size_t lengths[GVSP_MAX_PARTS];
	uint32_t heights[GVSP_MAX_PARTS];
	struct multipart_range *ranges;
	size_t allocated;
};

int gige_multipart_leader(struct multipart_rx *rx, const struct gvsp_packet *packet,
			   struct gc_frame *frame, uint16_t type);
int gige_multipart_data(struct multipart_rx *rx, const struct gvsp_packet *packet,
			 struct gc_frame *frame, uint32_t packet_limit);
int gige_multipart_trailer(struct multipart_rx *rx, const struct gvsp_packet *packet,
			    struct gc_frame *frame, uint16_t type);
int gige_multipart_finish(struct multipart_rx *rx, struct gc_frame *frame,
			   size_t packets);

#endif /* GC_GIGE_HOST_GVSP_MULTIPART_H */
