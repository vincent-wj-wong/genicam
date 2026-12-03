#ifndef GC_GIGE_HOST_GVSP_GENDC_H
#define GC_GIGE_HOST_GVSP_GENDC_H

#include "transport/gige/wire/gvsp_gendc.h"

struct gendc_range {
	uint32_t begin;
	uint32_t end;
};

struct gendc_block {
	size_t max_size;
	uint32_t max_descriptor;
	int preliminary;
};

int gendc_read_leader(const struct gvsp_packet *packet, struct gc_frame *frame,
		      struct gendc_block *block);
int gendc_read_data(const struct gvsp_packet *packet, const struct gc_frame *frame,
		    const struct gendc_block *block, struct gendc_range *range);
int gendc_finish(struct gc_frame *frame, const struct gendc_block *block,
		  struct gendc_range *ranges, size_t count);

#endif /* GC_GIGE_HOST_GVSP_GENDC_H */
