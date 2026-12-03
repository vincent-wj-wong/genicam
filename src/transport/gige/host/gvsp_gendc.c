/* GigE Vision 3.0.00 section 25.4 and GenDC 1.2 linear reception. */
#include "gvsp_gendc.h"

#include "gendc/internal.h"
#include <genicam/gige/common.h>

#include <stdlib.h>
#include <string.h>

int gendc_read_leader(const struct gvsp_packet *packet, struct gc_frame *frame,
		      struct gendc_block *block)
{
	const uint8_t *data = packet->body;
	uint64_t max_size;
	uint32_t max_descriptor;

	if (!packet->extended || packet->size != GVSP_GENDC_LEADER_SIZE)
		return GC_PROTOCOL;
	max_size = gc_be64(data + 12);
	max_descriptor = gc_be32(data + 24);
	if (!max_descriptor || max_descriptor > max_size)
		return GC_PROTOCOL;
	if (max_size > GC_GIGE_GENDC_MAX_SIZE)
		return GC_UNSUPPORTED;
	if (max_size > frame->capacity)
		return GC_BUFFER_SMALL;

	block->max_size = (size_t)max_size;
	block->max_descriptor = max_descriptor;
	block->preliminary = !!(data[20] & GVSP_GENDC_HAS_PRELIM);
	frame->block_id = packet->block;
	frame->timestamp = gc_be64(data + 4);
	frame->payload_type = GC_PAYLOAD_GENDC;
	return GC_OK;
}

int gendc_read_data(const struct gvsp_packet *packet, const struct gc_frame *frame,
		    const struct gendc_block *block, struct gendc_range *range)
{
	const uint8_t *data = packet->body;
	unsigned int kind;
	uint64_t offset;
	uint32_t length;

	if (packet->size < GVSP_GENDC_DATA_SIZE)
		return GC_PROTOCOL;
	length = gc_be32(data);
	offset = gc_be64(data + 4);
	kind = data[12] & GVSP_GENDC_KIND_MASK;
	if (length != packet->size - GVSP_GENDC_DATA_SIZE ||
	    offset > block->max_size || length > block->max_size - offset)
		return GC_PROTOCOL;
	if (kind && (gc_be16(data + 14) || !length ||
		     offset >= block->max_descriptor ||
		     (kind != GVSP_GENDC_MIXED && length > block->max_descriptor - offset)))
		return GC_PROTOCOL;
	if (!length && !(data[13] & GVSP_GENDC_FLOW_LAST))
		return GC_PROTOCOL;

	*range = (struct gendc_range){ 0 };
	if (kind == GVSP_GENDC_PRELIM)
		return block->preliminary ? GC_OK : GC_PROTOCOL;
	if (!length)
		return GC_OK;
	range->begin = (uint32_t)offset;
	range->end = (uint32_t)(offset + length);
	memcpy((uint8_t *)frame->data + range->begin, data + GVSP_GENDC_DATA_SIZE, length);
	return GC_OK;
}

static int compare_ranges(const void *a, const void *b)
{
	const struct gendc_range *left = a;
	const struct gendc_range *right = b;

	return (left->begin > right->begin) - (left->begin < right->begin);
}

static int merge_ranges(struct gendc_range *ranges, size_t count, size_t *merged)
{
	size_t i;

	*merged = 0;
	for (i = 1; i < count; i++) {
		if (ranges[i - 1].begin > ranges[i].begin) {
			qsort(ranges, count, sizeof(*ranges), compare_ranges);
			break;
		}
	}
	for (i = 0; i < count; i++) {
		struct gendc_range *last = *merged ? &ranges[*merged - 1] : NULL;

		if (ranges[i].begin == ranges[i].end)
			continue;
		if (!last || last->end < ranges[i].begin) {
			ranges[(*merged)++] = ranges[i];
		} else if (last->end == ranges[i].begin) {
			last->end = ranges[i].end;
		} else {
			return GC_PROTOCOL;
		}
	}
	return *merged && !ranges[0].begin ? GC_OK : GC_PROTOCOL;
}

static int covers(const struct gendc_range *ranges, size_t count,
		   size_t offset, size_t length)
{
	size_t lo = 0;
	size_t hi = count;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;

		if (offset < ranges[mid].begin)
			hi = mid;
		else if (offset >= ranges[mid].end)
			lo = mid + 1;
		else
			return length <= ranges[mid].end - offset;
	}
	return !length;
}

static int check_parts(const struct gc_gendc_view *view, const struct gendc_range *ranges,
		       size_t count)
{
	struct gc_gendc_component component;
	struct gc_gendc_part part;
	uint32_t i;
	uint16_t j;
	int rc;

	for (i = 0; i < view->component_count; i++) {
		rc = gc_gendc_get_component(view, i, &component);
		if (rc)
			return rc;
		if (component.invalid)
			continue;
		for (j = 0; j < component.part_count; j++) {
			rc = gc_gendc_get_part(view, i, j, &part);
			if (rc)
				return rc;
			if (!covers(ranges, count, (const uint8_t *)part.data - view->bytes,
				    part.size))
				return GC_PROTOCOL;
		}
	}
	return GC_OK;
}

int gendc_finish(struct gc_frame *frame, const struct gendc_block *block,
		  struct gendc_range *ranges, size_t count)
{
	struct gc_gendc_view view;
	uint8_t *data = frame->data;
	size_t descriptor_limit;
	size_t merged;
	size_t size;
	size_t i;
	size_t end;
	int rc;

	rc = merge_ranges(ranges, count, &merged);
	if (rc)
		return rc;
	descriptor_limit = ranges[0].end < block->max_descriptor ?
			   ranges[0].end : block->max_descriptor;
	rc = gc_gendc_open_bounded(data, block->max_size, descriptor_limit, &view);
	if (rc)
		return rc;
	size = view.data_offset + view.data_size;
	end = ranges[merged - 1].end;
	if (end > size)
		return GC_PROTOCOL;
	if (merged > 1 || end < size) {
		rc = check_parts(&view, ranges, merged);
		if (rc)
			return rc;
		for (i = 1; i < merged; i++)
			memset(data + ranges[i - 1].end, 0, ranges[i].begin - ranges[i - 1].end);
		if (end < size)
			memset(data + end, 0, size - end);
	}
	frame->size = size;
	return GC_OK;
}
