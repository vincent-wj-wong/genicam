#ifndef GC_GIGE_HOST_GVSP_CHUNK_H
#define GC_GIGE_HOST_GVSP_CHUNK_H

#include "transport/gige/wire/gvsp.h"

int gige_chunk_trailer(struct gc_frame *frame, const uint8_t *data, size_t size);
int gige_validate_chunks(const struct gc_frame *frame, size_t image_size);

#endif /* GC_GIGE_HOST_GVSP_CHUNK_H */
