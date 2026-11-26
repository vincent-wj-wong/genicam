/* GigE Vision 3.0.00 section 24.4, GVSP chunk tags. */
#ifndef GENICAM_GIGE_CHUNK_H
#define GENICAM_GIGE_CHUNK_H

#include <genicam/status.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct gc_gige_chunk {
	uint32_t id;
	size_t offset;
	size_t size;
};

/* Start with the chunk area length in cursor. Chunks are read last to first. */
int gc_gige_chunk_next(const void *data, size_t *cursor, struct gc_gige_chunk *chunk);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_GIGE_CHUNK_H */
