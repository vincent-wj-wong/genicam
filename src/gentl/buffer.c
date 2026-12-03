/* GenICam GenTL 1.6 buffer queues, ownership and buffer metadata. */
#include "stream.h"

#include <stdlib.h>
#include <string.h>

static void unlink_buffer(struct tl_buffer_queue *queue, struct tl_buffer *buffer)
{
	if (buffer->queue_prev)
		buffer->queue_prev->queue_next = buffer->queue_next;
	else
		queue->head = buffer->queue_next;
	if (buffer->queue_next)
		buffer->queue_next->queue_prev = buffer->queue_prev;
	else
		queue->tail = buffer->queue_prev;
	buffer->queue_next = NULL;
	buffer->queue_prev = NULL;
}

static void append_buffer(struct tl_buffer_queue *queue, struct tl_buffer *buffer)
{
	buffer->queue_prev = queue->tail;
	if (queue->tail)
		queue->tail->queue_next = buffer;
	else
		queue->head = buffer;
	queue->tail = buffer;
}

void tl_buffer_state(struct tl_stream *stream, struct tl_buffer *buffer,
		       enum buffer_state state)
{
	size_t i;

	if (buffer->state == BUFFER_INPUT) {
		unlink_buffer(&stream->input, buffer);
		stream->num_in--;
	}
	if (buffer->state == BUFFER_FILLING)
		stream->num_filling--;
	if (buffer->state == BUFFER_OUTPUT) {
		unlink_buffer(&stream->output, buffer);
		stream->num_out--;
	}
	buffer->state = state;
	if (state == BUFFER_FILLING)
		stream->num_filling++;
	if (state == BUFFER_INPUT) {
		append_buffer(&stream->input, buffer);
		stream->num_in++;
		buffer->frame = (struct gc_frame){ 0 };
		buffer->fresh = 0;
		buffer->incomplete = 0;
		buffer->oversized = 0;
		buffer->filled = 0;
		buffer->virtual_count = 0;
		for (i = 0; i < buffer->segment_count; i++)
			buffer->segments[i].filled = 0;
	}
	if (state == BUFFER_OUTPUT) {
		append_buffer(&stream->output, buffer);
		stream->num_out++;
		if (stream->event->registered) {
			stream->event->fired++;
			if (stream->event->waiters)
				osal_cond_broadcast(stream->event->ready);
		}
	}
}

struct tl_buffer *tl_first_buffer(struct tl_stream *stream, enum buffer_state state)
{
	if (state == BUFFER_INPUT)
		return stream->input.head;
	if (state == BUFFER_OUTPUT)
		return stream->output.head;
	return NULL;
}

static int overlaps(const struct tl_segment *left, const struct tl_segment *right)
{
	uintptr_t a = (uintptr_t)left->base;
	uintptr_t b = (uintptr_t)right->base;

	return a < b + right->capacity && b < a + left->capacity;
}

void tl_buffer_destroy(struct tl_buffer *buffer)
{
	if (buffer->allocated)
		free(buffer->memory);
	free(buffer->parts);
	free(buffer->virtual_segments);
	free(buffer);
}

static size_t buffer_index(const struct tl_stream *stream, BUFFER_HANDLE handle)
{
	size_t first = 0;
	size_t end = stream->announced;

	while (first < end) {
		size_t mid = first + (end - first) / 2;

		if ((uintptr_t)stream->buffer_index[mid] < (uintptr_t)handle)
			first = mid + 1;
		else
			end = mid;
	}
	return first;
}

static int index_buffer(struct tl_stream *stream, struct tl_buffer *buffer)
{
	size_t index = buffer_index(stream, buffer);
	struct tl_buffer **array;
	size_t capacity;

	if (stream->announced == stream->buffer_capacity) {
		capacity = stream->buffer_capacity ? stream->buffer_capacity * 2 : 16;
		array = realloc(stream->buffer_index, capacity * sizeof(*array));
		if (!array)
			return GC_NOMEM;
		stream->buffer_index = array;
		stream->buffer_capacity = capacity;
	}
	memmove(&stream->buffer_index[index + 1], &stream->buffer_index[index],
		(stream->announced - index) * sizeof(*stream->buffer_index));
	stream->buffer_index[index] = buffer;
	return GC_OK;
}

static GC_ERROR announce(struct tl_stream *stream, size_t count, void *const *segments,
			  const size_t *sizes, void *user, BUFFER_HANDLE *result,
			  int allocated, int composite)
{
	struct tl_buffer *buffer;
	struct tl_buffer *other;
	GC_ERROR rc = GC_ERR_SUCCESS;
	size_t i;
	size_t j;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	if (!count || count > TL_MAX_SEGMENTS || !segments || !sizes)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	buffer = calloc(1, sizeof(*buffer) + count * sizeof(*buffer->segments));
	if (!buffer)
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	buffer->segment_count = count;
	for (i = 0; i < count; i++) {
		if ((!allocated && (!segments[i] || sizes[i] > UINTPTR_MAX - (uintptr_t)segments[i])) ||
		    !sizes[i] || sizes[i] > SIZE_MAX - buffer->capacity) {
			rc = GC_ERR_INVALID_PARAMETER;
			goto reject;
		}
		buffer->segments[i] = (struct tl_segment){
			.base = segments[i],
			.capacity = sizes[i],
		};
		for (j = 0; j < i; j++) {
			if (overlaps(&buffer->segments[j], &buffer->segments[i])) {
				rc = GC_ERR_RESOURCE_IN_USE;
				goto reject;
			}
		}
		buffer->capacity += sizes[i];
	}
	if (allocated) {
		buffer->segments[0].base = malloc(sizes[0]);
		if (!buffer->segments[0].base) {
			rc = GC_ERR_OUT_OF_MEMORY;
			goto reject;
		}
	}
	buffer->kind = TL_BUFFER;
	buffer->allocated = allocated;
	buffer->composite = composite;
	buffer->memory = composite ? NULL : buffer->segments[0].base;
	buffer->user = user;

	osal_mutex_lock(stream->lock);
	if (stream->closing || (composite && stream->worker)) {
		rc = GC_ERR_BUSY;
		goto unlock;
	}
	if (stream->announced >= TL_MAX_BUFFERS) {
		rc = GC_ERR_RESOURCE_EXHAUSTED;
		goto unlock;
	}
	for (other = stream->buffers; other; other = other->next) {
		for (i = 0; i < count; i++) {
			for (j = 0; j < other->segment_count; j++) {
				if (overlaps(&other->segments[j], &buffer->segments[i])) {
					rc = GC_ERR_RESOURCE_IN_USE;
					goto unlock;
				}
			}
		}
	}
	if (index_buffer(stream, buffer)) {
		rc = GC_ERR_OUT_OF_MEMORY;
		goto unlock;
	}
	buffer->prev = stream->last;
	if (stream->last)
		stream->last->next = buffer;
	else
		stream->buffers = buffer;
	stream->last = buffer;
	stream->announced++;
	*result = buffer;

unlock:
	osal_mutex_unlock(stream->lock);
reject:
	if (rc)
		tl_buffer_destroy(buffer);
	return tl_result(rc);
}

GC_API DSAnnounceBuffer(DS_HANDLE handle, void *data, size_t size,
			 void *user, BUFFER_HANDLE *result)
{
	return announce(handle, 1, &data, &size, user, result, 0, 0);
}

GC_API DSAllocAndAnnounceBuffer(DS_HANDLE handle, size_t size, void *user, BUFFER_HANDLE *result)
{
	void *data = NULL;

	return announce(handle, 1, &data, &size, user, result, 1, 0);
}

GC_API DSAnnounceCompositeBuffer(DS_HANDLE handle, size_t count, void **segments,
				    size_t *sizes, void *user, BUFFER_HANDLE *result)
{
	return announce(handle, count, segments, sizes, user, result, 0, 1);
}

struct tl_buffer *tl_find_buffer(struct tl_stream *stream, BUFFER_HANDLE handle)
{
	size_t index = buffer_index(stream, handle);

	if (index == stream->announced || stream->buffer_index[index] != handle)
		return NULL;
	return stream->buffer_index[index];
}

GC_API DSRevokeBuffer(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, void **data, void **user)
{
	struct tl_stream *stream = handle;
	struct tl_buffer *buffer;
	size_t index;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	index = buffer_index(stream, buffer_handle);
	if (index == stream->announced || stream->buffer_index[index] != buffer_handle) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_INVALID_BUFFER);
	}
	buffer = stream->buffer_index[index];
	if (buffer->state != BUFFER_IDLE) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	}
	if (buffer->prev)
		buffer->prev->next = buffer->next;
	else
		stream->buffers = buffer->next;
	if (buffer->next)
		buffer->next->prev = buffer->prev;
	else
		stream->last = buffer->prev;
	stream->announced--;
	memmove(&stream->buffer_index[index], &stream->buffer_index[index + 1],
		(stream->announced - index) * sizeof(*stream->buffer_index));
	osal_mutex_unlock(stream->lock);
	if (data)
		*data = buffer->allocated ? NULL : buffer->memory;
	if (user)
		*user = buffer->user;
	tl_buffer_destroy(buffer);
	return GC_ERR_SUCCESS;
}

GC_API DSGetBufferID(DS_HANDLE handle, uint32_t index, BUFFER_HANDLE *result)
{
	struct tl_stream *stream = handle;
	struct tl_buffer *buffer;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	for (buffer = stream->buffers; buffer && index; buffer = buffer->next)
		index--;
	*result = buffer;
	osal_mutex_unlock(stream->lock);
	return buffer ? GC_ERR_SUCCESS : tl_result(GC_ERR_INVALID_INDEX);
}

GC_API DSQueueBuffer(DS_HANDLE handle, BUFFER_HANDLE buffer_handle)
{
	struct tl_stream *stream = handle;
	struct tl_buffer *buffer;
	GC_ERROR rc = GC_ERR_SUCCESS;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	if (!buffer)
		rc = tl_result(GC_ERR_INVALID_BUFFER);
	else if (buffer->state != BUFFER_IDLE)
		rc = tl_result(GC_ERR_RESOURCE_IN_USE);
	else
		tl_buffer_state(stream, buffer, BUFFER_INPUT);
	osal_mutex_unlock(stream->lock);
	return rc;
}

GC_API DSFlushQueue(DS_HANDLE handle, ACQ_QUEUE_TYPE operation)
{
	struct tl_stream *stream = handle;
	struct tl_buffer *buffer;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (operation < ACQ_QUEUE_INPUT_TO_OUTPUT || operation > ACQ_QUEUE_ALL_DISCARD)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	if (operation == ACQ_QUEUE_INPUT_TO_OUTPUT) {
		while ((buffer = tl_first_buffer(stream, BUFFER_INPUT))) {
			buffer->incomplete = 1;
			tl_buffer_state(stream, buffer, BUFFER_OUTPUT);
		}
	}
	for (buffer = stream->buffers; buffer; buffer = buffer->next) {
		if (buffer->state == BUFFER_FILLING)
			continue;
		if ((operation == ACQ_QUEUE_OUTPUT_DISCARD && buffer->state == BUFFER_OUTPUT) ||
		    (operation == ACQ_QUEUE_ALL_DISCARD && buffer->state != BUFFER_IDLE))
			tl_buffer_state(stream, buffer, BUFFER_IDLE);
		if ((operation == ACQ_QUEUE_ALL_TO_INPUT && buffer->state != BUFFER_INPUT) ||
		    (operation == ACQ_QUEUE_UNQUEUED_TO_INPUT && buffer->state == BUFFER_IDLE))
			tl_buffer_state(stream, buffer, BUFFER_INPUT);
	}
	osal_mutex_unlock(stream->lock);
	return GC_ERR_SUCCESS;
}

static GC_ERROR buffer_info(const struct tl_stream *stream, const struct tl_buffer *buffer,
			     BUFFER_INFO_CMD cmd,
			     INFO_DATATYPE *type, void *data, size_t *size)
{
	const struct gc_frame *frame = &buffer->frame;
	uint64_t ns;

	switch (cmd) {
	case BUFFER_INFO_BASE:
		if (buffer->composite)
			return tl_result(GC_ERR_NO_DATA);
		return TL_NUM(PTR, void *, buffer->memory);
	case BUFFER_INFO_USER_PTR:
		return TL_NUM(PTR, void *, buffer->user);
	case BUFFER_INFO_SIZE:
		return TL_NUM(SIZET, size_t, buffer->capacity);
	case BUFFER_INFO_TLTYPE:
		return TL_STR(tl_transport_name(stream));
	case BUFFER_INFO_IS_QUEUED:
		return TL_NUM(BOOL8, bool8_t, buffer->state == BUFFER_INPUT ||
			      buffer->state == BUFFER_OUTPUT);
	case BUFFER_INFO_IS_ACQUIRING:
		return TL_NUM(BOOL8, bool8_t, buffer->state == BUFFER_FILLING);
	case BUFFER_INFO_IS_INCOMPLETE:
		return TL_NUM(BOOL8, bool8_t, buffer->incomplete);
	case BUFFER_INFO_NEW_DATA:
		return TL_NUM(BOOL8, bool8_t, buffer->fresh);
	case BUFFER_INFO_DATA_LARGER_THAN_BUFFER:
		return TL_NUM(BOOL8, bool8_t, buffer->oversized);
	case BUFFER_INFO_SIZE_FILLED:
		return TL_NUM(SIZET, size_t, buffer->filled);
	case BUFFER_INFO_DATA_SIZE:
		return TL_NUM(SIZET, size_t, frame->size);
	case BUFFER_INFO_TIMESTAMP:
		return TL_NUM(UINT64, uint64_t, frame->timestamp);
	case BUFFER_INFO_TIMESTAMP_NS:
		if (!frame->timestamp_hz)
			return tl_result(GC_ERR_NOT_AVAILABLE);
		if (frame->timestamp <= UINT64_MAX / UINT64_C(1000000000)) {
			ns = frame->timestamp * UINT64_C(1000000000) / frame->timestamp_hz;
		} else {
			long double ticks = (long double)frame->timestamp * 1000000000.0L /
					    frame->timestamp_hz;

			if (ticks >= (long double)UINT64_MAX)
				return tl_result(GC_ERR_NOT_AVAILABLE);
			ns = (uint64_t)ticks;
		}
		return TL_NUM(UINT64, uint64_t, ns);
	case BUFFER_INFO_FRAMEID:
		return TL_NUM(UINT64, uint64_t, frame->block_id);
	case BUFFER_INFO_PAYLOADTYPE:
		if (frame->payload_type == GC_PAYLOAD_GENDC)
			return TL_NUM(SIZET, size_t, PAYLOAD_TYPE_GENDC);
		if (frame->payload_type == GC_PAYLOAD_MULTIPART)
			return TL_NUM(SIZET, size_t, PAYLOAD_TYPE_MULTI_PART);
		if (frame->payload_type == GC_PAYLOAD_CHUNK)
			return TL_NUM(SIZET, size_t, PAYLOAD_TYPE_CHUNK_ONLY);
		return TL_NUM(SIZET, size_t, frame->size ? PAYLOAD_TYPE_IMAGE : PAYLOAD_TYPE_UNKNOWN);
	case BUFFER_INFO_IMAGEPRESENT:
		return TL_NUM(BOOL8, bool8_t, frame->size && frame->payload_type == GC_PAYLOAD_IMAGE);
	case BUFFER_INFO_IMAGEOFFSET:
		if (buffer->composite || frame->payload_type != GC_PAYLOAD_IMAGE)
			return tl_result(GC_ERR_NO_DATA);
		return TL_NUM(SIZET, size_t, 0);
	case BUFFER_INFO_DELIVERED_CHUNKPAYLOADSIZE:
		return TL_NUM(SIZET, size_t, frame->chunk_size);
	case BUFFER_INFO_CHUNKLAYOUTID:
		return TL_NUM(UINT64, uint64_t, frame->chunk_layout_id);
	case BUFFER_INFO_WIDTH:
		return TL_NUM(SIZET, size_t, frame->width);
	case BUFFER_INFO_HEIGHT:
	case BUFFER_INFO_DELIVERED_IMAGEHEIGHT:
		return TL_NUM(SIZET, size_t, frame->height);
	case BUFFER_INFO_XOFFSET:
		return TL_NUM(SIZET, size_t, frame->x_offset);
	case BUFFER_INFO_YOFFSET:
		return TL_NUM(SIZET, size_t, frame->y_offset);
	case BUFFER_INFO_XPADDING:
		return TL_NUM(SIZET, size_t, frame->x_padding);
	case BUFFER_INFO_YPADDING:
		return TL_NUM(SIZET, size_t, frame->y_padding);
	case BUFFER_INFO_PIXELFORMAT:
		return TL_NUM(UINT64, uint64_t, frame->pixel_format);
	case BUFFER_INFO_PIXELFORMAT_NAMESPACE:
		return TL_NUM(UINT64, uint64_t, tl_pixel_namespace(frame->pixel_format));
	case BUFFER_INFO_PIXEL_ENDIANNESS:
		return TL_NUM(INT32, int32_t, PIXELENDIANNESS_UNKNOWN);
	case BUFFER_INFO_IS_COMPOSITE:
		return TL_NUM(BOOL8, bool8_t, buffer->composite);
	case BUFFER_INFO_CONTAINS_CHUNKDATA:
		return TL_NUM(BOOL8, bool8_t, frame->chunk_size != 0);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

GC_API DSGetBufferInfo(DS_HANDLE handle, BUFFER_HANDLE buffer_handle,
			 BUFFER_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	rc = buffer ? buffer_info(stream, buffer, cmd, type, data, size) : tl_result(GC_ERR_INVALID_BUFFER);
	osal_mutex_unlock(stream->lock);
	return rc;
}

GC_API DSGetBufferInfoStacked(DS_HANDLE handle, BUFFER_HANDLE buffer_handle,
				DS_BUFFER_INFO_STACKED *entries, size_t count)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	INFO_DATATYPE type;
	size_t size;
	size_t i;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!entries && count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	if (!buffer) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_INVALID_BUFFER);
	}
	for (i = 0; i < count; i++) {
		size = entries[i].iSize;
		type = INFO_DATATYPE_UNKNOWN;
		entries[i].iResult = buffer_info(stream, buffer, entries[i].iInfoCmd, &type,
						entries[i].pBuffer, &size);
		entries[i].iSize = size;
		entries[i].iType = type;
	}
	osal_mutex_unlock(stream->lock);
	return GC_ERR_SUCCESS;
}
