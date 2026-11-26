/* GigE Vision 3.0.00 section 24.4, GVSP chunk tags. */
#include <genicam/gige/chunk.h>

#include "common/internal.h"

#define CHUNK_TAG_SIZE	8

int gc_gige_chunk_next(const void *data, size_t *cursor, struct gc_gige_chunk *chunk)
{
	const uint8_t *tag;
	size_t length;
	size_t end;

	if (!data || !cursor || !chunk)
		return GC_INVALID;
	if (!*cursor)
		return GC_NOT_FOUND;
	if (*cursor < CHUNK_TAG_SIZE || *cursor % 4)
		return GC_PROTOCOL;
	end = *cursor - CHUNK_TAG_SIZE;
	tag = (const uint8_t *)data + end;
	length = gc_be32(tag + 4);
	if (length > end || length % 4)
		return GC_PROTOCOL;
	chunk->id = gc_be32(tag);
	chunk->offset = end - length;
	chunk->size = length;
	*cursor = chunk->offset;
	return GC_OK;
}
