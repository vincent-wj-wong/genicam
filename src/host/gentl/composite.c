/* GenICam GenTL 1.6 section 5.7 composite buffers and GenDC 1.2 flows. */
#include "stream.h"

#include <genicam/gendc.h>

#include "common/internal.h"

#include <stdlib.h>
#include <string.h>

GC_ERROR tl_prepare_buffers(struct tl_stream *stream)
{
	struct tl_buffer *buffer;
	size_t *sizes;
	size_t count;
	size_t i;
	GC_ERROR rc;

	for (buffer = stream->buffers; buffer && !buffer->composite; buffer = buffer->next)
		;
	rc = tl_flow_limits(stream, &sizes, &count);
	if (rc && buffer)
		return rc;
	if (rc) {
		sizes = NULL;
		count = 0;
	}
	for (; buffer; buffer = buffer->next) {
		if (!buffer->composite)
			continue;
		if (count > buffer->segment_count)
			break;
		for (i = 0; i < count; i++) {
			if (sizes[i] > buffer->segments[i].capacity)
				break;
		}
		if (i < count)
			break;
	}
	if (buffer) {
		free(sizes);
		return tl_result(GC_ERR_BUFFER_TOO_SMALL);
	}
	free(stream->flow_sizes);
	stream->flow_sizes = sizes;
	stream->flow_count = count;
	return GC_ERR_SUCCESS;
}

int tl_buffer_target(struct tl_stream *stream, const struct tl_buffer *buffer,
		      struct gc_frame *frame)
{
	void *staging;
	size_t capacity;

	*frame = (struct gc_frame){ .data = buffer->memory, .capacity = buffer->capacity };
	if (!buffer->composite)
		return GC_OK;
	capacity = stream->flow_count ? buffer->capacity : buffer->segments[0].capacity;
	if (capacity > GC_IMAGE_LIMIT)
		capacity = GC_IMAGE_LIMIT;
	if (capacity > stream->staging_capacity) {
		staging = realloc(stream->staging, capacity);
		if (!staging)
			return GC_NOMEM;
		stream->staging = staging;
		stream->staging_capacity = capacity;
	}
	frame->data = stream->staging;
	frame->capacity = capacity;
	return GC_OK;
}

enum flow_layout {
	FLOW_MEASURE,
	FLOW_SCATTER,
	FLOW_CONTIGUOUS,
};

static int map_parts(const struct tl_stream *stream, struct tl_segment *segments,
		      const struct gc_gendc_view *view, enum flow_layout layout)
{
	struct gc_gendc_component component;
	struct gc_gendc_part part;
	struct tl_segment *segment;
	uint32_t i;
	uint16_t j;
	size_t limit;
	size_t offset;
	size_t linear;
	void *base;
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
			if (part.flow_id >= stream->flow_count)
				return GC_PROTOCOL;
			segment = &segments[part.flow_id];
			limit = stream->flow_sizes[part.flow_id];
			if (part.flow_offset > limit || part.size > limit - (size_t)part.flow_offset)
				return GC_PROTOCOL;
			offset = (size_t)part.flow_offset;
			if (part.size && !part.flow_id && offset < view->descriptor_size)
				return GC_PROTOCOL;
			if (layout == FLOW_SCATTER) {
				memcpy((uint8_t *)segment->base + offset, part.data, part.size);
				continue;
			}
			if (!part.size)
				continue;
			if (layout == FLOW_CONTIGUOUS) {
				linear = (const uint8_t *)part.data - view->bytes;
				if (offset > linear)
					return GC_UNSUPPORTED;
				base = (void *)(view->bytes + linear - offset);
				if (segment->base && segment->base != base)
					return GC_UNSUPPORTED;
				segment->base = base;
			}
			if (segment->filled < offset + part.size)
				segment->filled = offset + part.size;
		}
	}
	return GC_OK;
}

static int scatter(const struct tl_stream *stream, struct tl_buffer *buffer,
		    const struct gc_frame *frame)
{
	struct gc_gendc_view view;
	size_t i;
	int rc;

	if (frame->payload_type != GC_PAYLOAD_GENDC || stream->flow_count <= 1) {
		if (frame->size > buffer->segments[0].capacity)
			return GC_BUFFER_SMALL;
		memcpy(buffer->segments[0].base, frame->data, frame->size);
		buffer->segments[0].filled = frame->size;
		return GC_OK;
	}
	rc = gc_gendc_open(frame->data, frame->size, &view);
	if (rc)
		return rc;
	if (view.descriptor_size > stream->flow_sizes[0])
		return GC_PROTOCOL;
	buffer->segments[0].filled = view.descriptor_size;
	rc = map_parts(stream, buffer->segments, &view, FLOW_MEASURE);
	if (rc) {
		for (i = 0; i < stream->flow_count; i++)
			buffer->segments[i].filled = 0;
		return rc;
	}
	for (i = 0; i < stream->flow_count; i++)
		memset(buffer->segments[i].base, 0, buffer->segments[i].filled);
	memcpy(buffer->segments[0].base, frame->data, view.descriptor_size);
	return map_parts(stream, buffer->segments, &view, FLOW_SCATTER);
}

static void virtual_segments(const struct tl_stream *stream, struct tl_buffer *buffer,
			      const struct gc_frame *frame)
{
	struct gc_gendc_view view;
	struct tl_segment *segments = buffer->virtual_segments;
	size_t count = stream->flow_count;
	size_t i;
	size_t j;

	if (gc_gendc_open(frame->data, frame->size, &view))
		return;
	if (count > buffer->virtual_capacity) {
		segments = realloc(segments, count * sizeof(*segments));
		if (!segments)
			return;
		buffer->virtual_segments = segments;
		buffer->virtual_capacity = count;
	}
	memset(segments, 0, count * sizeof(*segments));
	segments[0].base = frame->data;
	segments[0].filled = view.descriptor_size;
	/* Each virtual segment must correspond to a span in the linear buffer. */
	if (map_parts(stream, segments, &view, FLOW_CONTIGUOUS))
		return;
	for (i = 0; i < count; i++) {
		if (!segments[i].base)
			continue;
		for (j = 0; j < i; j++) {
			if (segments[j].base &&
			    (const uint8_t *)segments[i].base <
			    (const uint8_t *)segments[j].base + segments[j].filled &&
			    (const uint8_t *)segments[j].base <
			    (const uint8_t *)segments[i].base + segments[i].filled)
				return;
		}
		segments[i].capacity = segments[i].filled;
	}
	buffer->virtual_count = count;
}

int tl_buffer_complete(struct tl_stream *stream, struct tl_buffer *buffer,
			const struct gc_frame *frame)
{
	struct gc_frame_part *parts;
	size_t i;
	int rc;

	if (!frame->data || frame->size > frame->capacity ||
	    (frame->part_count && !frame->parts) ||
	    frame->part_count > SIZE_MAX / sizeof(*parts))
		return GC_PROTOCOL;
	if (frame->part_count > buffer->parts_capacity) {
		parts = realloc(buffer->parts, frame->part_count * sizeof(*parts));
		if (!parts)
			return GC_NOMEM;
		buffer->parts = parts;
		buffer->parts_capacity = frame->part_count;
	}
	if (buffer->composite) {
		rc = scatter(stream, buffer, frame);
		if (rc)
			return rc;
	} else {
		buffer->segments[0].filled = frame->size;
		if (frame->payload_type == GC_PAYLOAD_GENDC && stream->flow_count > 1)
			virtual_segments(stream, buffer, frame);
	}
	if (frame->part_count)
		memcpy(buffer->parts, frame->parts, frame->part_count * sizeof(*buffer->parts));
	buffer->frame = *frame;
	buffer->frame.data = buffer->memory;
	buffer->frame.capacity = buffer->capacity;
	buffer->frame.parts = frame->part_count ? buffer->parts : NULL;
	buffer->filled = 0;
	for (i = 0; i < buffer->segment_count; i++)
		buffer->filled += buffer->segments[i].filled;
	return GC_OK;
}

GC_API DSGetNumBufferSegments(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t *count)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	if (buffer)
		*count = (uint32_t)(buffer->virtual_count ? buffer->virtual_count :
							   buffer->segment_count);
	osal_mutex_unlock(stream->lock);
	return buffer ? GC_ERR_SUCCESS : tl_result(GC_ERR_INVALID_BUFFER);
}

static GC_ERROR segment_info(const struct tl_buffer *buffer, uint32_t index, SEGMENT_INFO_CMD cmd,
			       INFO_DATATYPE *type, void *data, size_t *size)
{
	const struct tl_segment *segment;

	if (buffer->virtual_count) {
		if (index >= buffer->virtual_count)
			return tl_result(GC_ERR_INVALID_INDEX);
		segment = &buffer->virtual_segments[index];
	} else {
		if (index >= buffer->segment_count)
			return tl_result(GC_ERR_INVALID_INDEX);
		segment = &buffer->segments[index];
	}
	switch (cmd) {
	case SEGMENT_INFO_BASE:
		return TL_NUM(PTR, void *, segment->base);
	case SEGMENT_INFO_SIZE:
		return TL_NUM(SIZET, size_t, segment->capacity);
	case SEGMENT_INFO_IS_INCOMPLETE:
		return TL_NUM(BOOL8, bool8_t, buffer->incomplete);
	case SEGMENT_INFO_SIZE_FILLED:
	case SEGMENT_INFO_DATA_SIZE:
		return TL_NUM(SIZET, size_t, segment->filled);
	default:
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	}
}

GC_API DSGetBufferSegmentInfo(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t index,
				SEGMENT_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	rc = buffer ? segment_info(buffer, index, cmd, type, data, size) :
		      tl_result(GC_ERR_INVALID_BUFFER);
	osal_mutex_unlock(stream->lock);
	return rc;
}
