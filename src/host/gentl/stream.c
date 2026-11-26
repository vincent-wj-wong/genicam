/* GenICam GenTL 1.6 sections 4.2 and 6, image acquisition and events. */
#include "internal.h"

#include <genicam/sfnc.h>

#include "transport/gige/wire/gendc.h"

#include <stdlib.h>
#include <string.h>

enum buffer_state {
	BUFFER_IDLE,
	BUFFER_INPUT,
	BUFFER_FILLING,
	BUFFER_OUTPUT,
};

struct tl_buffer {
	enum tl_kind kind;
	struct tl_buffer *next;
	void *memory;
	void *user;
	size_t capacity;
	struct gc_frame frame;
	uint64_t sequence;
	enum buffer_state state;
	int allocated;
	int incomplete;
	int oversized;
	int fresh;
};

struct tl_event {
	enum tl_kind kind;
	struct tl_stream *stream;
	uint64_t generation;
	unsigned int waiters;
	int registered;
	int killed;
};

static void set_state(struct tl_stream *stream, struct tl_buffer *buffer,
		       enum buffer_state state)
{
	if (buffer->state == BUFFER_INPUT)
		stream->num_in--;
	if (buffer->state == BUFFER_OUTPUT)
		stream->num_out--;
	buffer->state = state;
	buffer->sequence = ++stream->sequence;
	if (state == BUFFER_INPUT) {
		stream->num_in++;
		buffer->frame = (struct gc_frame){ 0 };
		buffer->fresh = 0;
		buffer->incomplete = 0;
		buffer->oversized = 0;
	}
	if (state == BUFFER_OUTPUT) {
		stream->num_out++;
		if (stream->event->registered)
			stream->fired++;
	}
}

static struct tl_buffer *first_buffer(struct tl_stream *stream, enum buffer_state state)
{
	struct tl_buffer *first = NULL;
	struct tl_buffer *buffer;

	for (buffer = stream->buffers; buffer; buffer = buffer->next) {
		if (buffer->state == state && (!first || buffer->sequence < first->sequence))
			first = buffer;
	}
	return first;
}

static void acquire(void *context)
{
	struct tl_stream *stream = context;
	struct tl_buffer *buffer;
	struct gc_frame frame;
	uint8_t sink;
	int rc;

	osal_mutex_lock(stream->lock);
	while (stream->running) {
		buffer = first_buffer(stream, BUFFER_INPUT);
		if (buffer) {
			set_state(stream, buffer, BUFFER_FILLING);
			frame = (struct gc_frame) {
				.data = buffer->memory,
				.capacity = buffer->capacity,
			};
		} else {
			frame = (struct gc_frame) { .data = &sink, .capacity = 1 };
		}
		osal_mutex_unlock(stream->lock);
		rc = gc_stream_receive(stream->stream, &frame, buffer ? 250 : 20);
		osal_mutex_lock(stream->lock);
		if (!buffer) {
			if (rc == GC_OK || rc == GC_BUFFER_SMALL)
				stream->underruns++;
		} else if (rc == GC_TIMEOUT || rc == GC_STOPPED || !stream->running) {
			set_state(stream, buffer, BUFFER_INPUT);
		} else {
			buffer->frame = frame;
			buffer->incomplete = rc != GC_OK;
			buffer->oversized = rc == GC_BUFFER_SMALL;
			buffer->fresh = 1;
			set_state(stream, buffer, BUFFER_OUTPUT);
			stream->started++;
			if (++stream->completed == stream->limit) {
				stream->running = 0;
				gc_stream_stop(stream->stream);
			}
		}
		if (rc != GC_OK && rc != GC_TIMEOUT && rc != GC_BUFFER_SMALL) {
			if (stream->running) {
				stream->running = 0;
				gc_stream_stop(stream->stream);
			}
		}
	}
	osal_mutex_unlock(stream->lock);
}

GC_API DevOpenDataStream(DEV_HANDLE handle, const char *id, DS_HANDLE *result)
{
	struct tl_device *dev = handle;
	struct tl_stream *stream;
	struct osal_mutex *lock;
	int rc;

	if (!tl_is(dev, TL_DEVICE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!id || !result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	if (strcmp(id, TL_STREAM_ID))
		return tl_result(GC_ERR_INVALID_ID);
	if (dev->mode == DEVICE_ACCESS_READONLY)
		return tl_result(GC_ERR_ACCESS_DENIED);
	stream = calloc(1, sizeof(*stream));
	if (!stream)
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	stream->lock = osal_mutex_create();
	stream->event = calloc(1, sizeof(*stream->event));
	if (!stream->lock || !stream->event) {
		rc = GC_NOMEM;
		goto free_stream;
	}
	lock = dev->parent->parent->lock;
	osal_mutex_lock(lock);
	rc = dev->stream ? GC_BUSY : gc_stream_open(dev->device, &stream->stream);
	if (!rc)
		dev->stream = stream;
	osal_mutex_unlock(lock);
	if (rc)
		goto free_stream;
	stream->kind = TL_STREAM;
	stream->event->kind = TL_EVENT;
	stream->event->stream = stream;
	stream->parent = dev;
	*result = stream;
	return GC_ERR_SUCCESS;

free_stream:
	if (stream->lock)
		osal_mutex_destroy(stream->lock);
	free(stream->event);
	free(stream);
	return tl_status(rc);
}

GC_API DSGetParentDev(DS_HANDLE handle, DEV_HANDLE *result)
{
	struct tl_stream *stream = handle;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = stream->parent;
	return GC_ERR_SUCCESS;
}

GC_API DSClose(DS_HANDLE handle)
{
	struct tl_stream *stream = handle;
	struct tl_device *dev;
	struct osal_mutex *lock;
	struct tl_buffer *buffer;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	stream->closing = 1;
	stream->event->registered = 0;
	while (stream->stopping || stream->event->waiters) {
		osal_mutex_unlock(stream->lock);
		osal_msleep(1);
		osal_mutex_lock(stream->lock);
	}
	osal_mutex_unlock(stream->lock);
	DSStopAcquisition(stream, ACQ_STOP_FLAGS_KILL);
	while ((buffer = stream->buffers)) {
		stream->buffers = buffer->next;
		if (buffer->allocated)
			free(buffer->memory);
		free(buffer);
	}
	dev = stream->parent;
	lock = dev->parent->parent->lock;
	osal_mutex_lock(lock);
	gc_stream_close(stream->stream);
	dev->stream = NULL;
	osal_mutex_unlock(lock);
	osal_mutex_destroy(stream->lock);
	free(stream->event);
	free(stream);
	return GC_ERR_SUCCESS;
}

static GC_ERROR announce(struct tl_stream *stream, void *data, size_t size,
			  void *user, BUFFER_HANDLE *result, int allocate)
{
	struct tl_buffer *buffer;
	struct tl_buffer *next;
	uintptr_t start = (uintptr_t)data;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result || !size || (!allocate && (!data || size > UINTPTR_MAX - start)))
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	osal_mutex_lock(stream->lock);
	if (stream->announced >= TL_MAX_BUFFERS) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_RESOURCE_EXHAUSTED);
	}
	for (next = stream->buffers; next; next = next->next) {
		uintptr_t existing = (uintptr_t)next->memory;

		if (data && start < existing + next->capacity && existing < start + size) {
			osal_mutex_unlock(stream->lock);
			return tl_result(GC_ERR_RESOURCE_IN_USE);
		}
	}
	buffer = calloc(1, sizeof(*buffer));
	if (buffer && allocate)
		data = malloc(size);
	if (!buffer || !data) {
		free(buffer);
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	buffer->kind = TL_BUFFER;
	buffer->allocated = allocate;
	buffer->memory = data;
	buffer->capacity = size;
	buffer->user = user;
	if (stream->last)
		stream->last->next = buffer;
	else
		stream->buffers = buffer;
	stream->last = buffer;
	stream->announced++;
	osal_mutex_unlock(stream->lock);
	*result = buffer;
	return GC_ERR_SUCCESS;
}

GC_API DSAnnounceBuffer(DS_HANDLE handle, void *data, size_t size,
			 void *user, BUFFER_HANDLE *result)
{
	return announce(handle, data, size, user, result, 0);
}

GC_API DSAllocAndAnnounceBuffer(DS_HANDLE handle, size_t size, void *user, BUFFER_HANDLE *result)
{
	return announce(handle, NULL, size, user, result, 1);
}

static struct tl_buffer *find_buffer(struct tl_stream *stream, BUFFER_HANDLE handle)
{
	struct tl_buffer *buffer;

	for (buffer = stream->buffers; buffer; buffer = buffer->next) {
		if (buffer == handle)
			return buffer;
	}
	return NULL;
}

GC_API DSRevokeBuffer(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, void **data, void **user)
{
	struct tl_stream *stream = handle;
	struct tl_buffer *buffer;
	struct tl_buffer *previous = NULL;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	for (buffer = stream->buffers; buffer && buffer != buffer_handle; buffer = buffer->next)
		previous = buffer;
	if (!buffer || buffer->state != BUFFER_IDLE) {
		osal_mutex_unlock(stream->lock);
		return tl_result(buffer ? GC_ERR_RESOURCE_IN_USE : GC_ERR_INVALID_BUFFER);
	}
	if (previous)
		previous->next = buffer->next;
	else
		stream->buffers = buffer->next;
	if (stream->last == buffer)
		stream->last = previous;
	stream->announced--;
	osal_mutex_unlock(stream->lock);
	if (data)
		*data = buffer->allocated ? NULL : buffer->memory;
	if (user)
		*user = buffer->user;
	if (buffer->allocated)
		free(buffer->memory);
	free(buffer);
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
	buffer = find_buffer(stream, buffer_handle);
	if (!buffer)
		rc = tl_result(GC_ERR_INVALID_BUFFER);
	else if (buffer->state != BUFFER_IDLE)
		rc = tl_result(GC_ERR_RESOURCE_IN_USE);
	else
		set_state(stream, buffer, BUFFER_INPUT);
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
		while ((buffer = first_buffer(stream, BUFFER_INPUT))) {
			buffer->incomplete = 1;
			set_state(stream, buffer, BUFFER_OUTPUT);
		}
	}
	for (buffer = stream->buffers; buffer; buffer = buffer->next) {
		if (buffer->state == BUFFER_FILLING)
			continue;
		if ((operation == ACQ_QUEUE_OUTPUT_DISCARD && buffer->state == BUFFER_OUTPUT) ||
		    (operation == ACQ_QUEUE_ALL_DISCARD && buffer->state != BUFFER_IDLE))
			set_state(stream, buffer, BUFFER_IDLE);
		if ((operation == ACQ_QUEUE_ALL_TO_INPUT && buffer->state != BUFFER_INPUT) ||
		    (operation == ACQ_QUEUE_UNQUEUED_TO_INPUT && buffer->state == BUFFER_IDLE))
			set_state(stream, buffer, BUFFER_INPUT);
	}
	osal_mutex_unlock(stream->lock);
	return GC_ERR_SUCCESS;
}

GC_API DSStartAcquisition(DS_HANDLE handle, ACQ_START_FLAGS flags, uint64_t limit)
{
	struct tl_stream *stream = handle;
	int rc = GC_OK;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (flags != ACQ_START_FLAGS_DEFAULT || !limit)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	if (stream->worker || stream->stopping || stream->closing) {
		rc = GC_BUSY;
	} else if (!stream->num_in) {
		rc = GC_NOT_FOUND;
	} else {
		rc = gc_stream_start(stream->stream);
		if (!rc) {
			stream->running = 1;
			stream->limit = limit;
			stream->started = 0;
			stream->completed = 0;
			stream->delivered = 0;
			stream->underruns = 0;
			stream->worker = osal_thread_create(acquire, stream);
			if (!stream->worker) {
				stream->running = 0;
				gc_stream_stop(stream->stream);
				rc = GC_NOMEM;
			}
		}
	}
	osal_mutex_unlock(stream->lock);
	return tl_status(rc);
}

GC_API DSStopAcquisition(DS_HANDLE handle, ACQ_STOP_FLAGS flags)
{
	struct tl_stream *stream = handle;
	struct osal_thread *worker;
	int rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (flags != ACQ_STOP_FLAGS_DEFAULT && flags != ACQ_STOP_FLAGS_KILL)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	if (stream->stopping) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	}
	stream->running = 0;
	stream->stopping = 1;
	worker = stream->worker;
	rc = gc_stream_stop(stream->stream);
	osal_mutex_unlock(stream->lock);
	if (worker)
		osal_thread_join(worker);
	osal_mutex_lock(stream->lock);
	stream->worker = NULL;
	stream->stopping = 0;
	osal_mutex_unlock(stream->lock);
	return tl_status(rc);
}

static int gendc_registers(const struct tl_stream *stream, unsigned int offset,
			    uint32_t *address, uint32_t *length)
{
	struct gc_device *device = stream->parent->device;
	uint32_t extended;
	uint32_t capability;
	int rc;

	rc = gc_device_read_register(device, GEV_STREAM_CAPABILITY, &capability);
	if (rc)
		return rc;
	if (!(capability & GEV_GENDC_MODE))
		return GC_NOT_FOUND;
	rc = gc_device_read_register(device, GEV_STREAM_EXTENDED, &extended);
	if (rc)
		return rc;
	if (!extended || extended % 4)
		return GC_PROTOCOL;
	rc = gc_device_read_register(device, (uint64_t)extended + offset, address);
	if (!rc)
		rc = gc_device_read_register(device, (uint64_t)extended + offset + 4, length);
	if (rc)
		return rc;
	if (!*address && !*length)
		return GC_NOT_FOUND;
	if (!*address || *address % 4 || !*length || *length % 4 ||
	    *length > GC_GIGE_GENDC_MAX_SIZE)
		return GC_PROTOCOL;
	return GC_OK;
}

static GC_ERROR gendc_info(const struct tl_stream *stream, unsigned int offset,
			    INFO_DATATYPE *type, void *data, size_t *size)
{
	uint32_t address;
	uint32_t length;
	size_t capacity;
	int rc;

	if (!size)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	rc = gendc_registers(stream, offset, &address, &length);
	if (rc)
		return tl_status(rc);
	capacity = data ? *size : 0;
	*size = length;
	if (type)
		*type = INFO_DATATYPE_BUFFER;
	if (!data)
		return GC_ERR_SUCCESS;
	if (capacity < length)
		return tl_result(GC_ERR_BUFFER_TOO_SMALL);
	return tl_status(gc_device_read(stream->parent->device, address, data, length));
}

static GC_ERROR stream_info(struct tl_stream *stream, STREAM_INFO_CMD cmd,
			     INFO_DATATYPE *type, void *data, size_t *size)
{
	struct gc_nodemap *map;
	int64_t payload;
	int rc;

	switch (cmd) {
	case STREAM_INFO_ID:
		return TL_STR(TL_STREAM_ID);
	case STREAM_INFO_TLTYPE:
		return TL_STR(TLTypeGEVName);
	case STREAM_INFO_NUM_DELIVERED:
		return TL_NUM(UINT64, uint64_t, stream->delivered);
	case STREAM_INFO_NUM_STARTED:
		return TL_NUM(UINT64, uint64_t, stream->started);
	case STREAM_INFO_NUM_UNDERRUN:
		return TL_NUM(UINT64, uint64_t, stream->underruns);
	case STREAM_INFO_NUM_ANNOUNCED:
		return TL_NUM(SIZET, size_t, stream->announced);
	case STREAM_INFO_NUM_QUEUED:
		return TL_NUM(SIZET, size_t, stream->num_in);
	case STREAM_INFO_NUM_AWAIT_DELIVERY:
		return TL_NUM(SIZET, size_t, stream->num_out);
	case STREAM_INFO_IS_GRABBING:
		return TL_NUM(BOOL8, bool8_t, stream->running);
	case STREAM_INFO_DEFINES_PAYLOADSIZE:
		return TL_NUM(BOOL8, bool8_t, 0);
	case STREAM_INFO_PAYLOAD_SIZE:
		rc = gc_nodemap_open(stream->parent->device, &map);
		if (rc)
			return tl_status(rc);
		rc = gc_feature_get_integer(map, GC_SFNC_PAYLOAD_SIZE, &payload);
		gc_nodemap_close(map);
		if (rc)
			return tl_status(rc);
		if (payload <= 0 || (uint64_t)payload > SIZE_MAX)
			return tl_result(GC_ERR_INVALID_VALUE);
		return TL_NUM(SIZET, size_t, (size_t)payload);
	case STREAM_INFO_BUF_ANNOUNCE_MIN:
	case STREAM_INFO_BUF_ALIGNMENT:
		return TL_NUM(SIZET, size_t, 1);
	case STREAM_INFO_NUM_CHUNKS_MAX:
		return TL_NUM(SIZET, size_t, 0);
	case STREAM_INFO_FLOW_TABLE:
		return gendc_info(stream, GEV_GENDC_FLOW_ADDRESS, type, data, size);
	case STREAM_INFO_GENDC_PREFETCH_DESCRIPTOR:
		return gendc_info(stream, GEV_GENDC_DESC_ADDRESS, type, data, size);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

GC_API DSGetInfo(DS_HANDLE handle, STREAM_INFO_CMD cmd, INFO_DATATYPE *type,
		   void *data, size_t *size)
{
	struct tl_stream *stream = handle;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	rc = stream_info(stream, cmd, type, data, size);
	osal_mutex_unlock(stream->lock);
	return rc;
}

static GC_ERROR buffer_info(const struct tl_buffer *buffer, BUFFER_INFO_CMD cmd,
			     INFO_DATATYPE *type, void *data, size_t *size)
{
	const struct gc_frame *frame = &buffer->frame;
	uint64_t ns;

	switch (cmd) {
	case BUFFER_INFO_BASE:
		return TL_NUM(PTR, void *, buffer->memory);
	case BUFFER_INFO_USER_PTR:
		return TL_NUM(PTR, void *, buffer->user);
	case BUFFER_INFO_SIZE:
		return TL_NUM(SIZET, size_t, buffer->capacity);
	case BUFFER_INFO_TLTYPE:
		return TL_STR(TLTypeGEVName);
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
		return TL_NUM(SIZET, size_t, frame->size ? PAYLOAD_TYPE_IMAGE : PAYLOAD_TYPE_UNKNOWN);
	case BUFFER_INFO_IMAGEPRESENT:
		return TL_NUM(BOOL8, bool8_t, frame->size && frame->payload_type == GC_PAYLOAD_IMAGE);
	case BUFFER_INFO_IMAGEOFFSET:
	case BUFFER_INFO_DELIVERED_CHUNKPAYLOADSIZE:
		return TL_NUM(SIZET, size_t, 0);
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
		return TL_NUM(UINT64, uint64_t, PIXELFORMAT_NAMESPACE_PFNC_32BIT);
	case BUFFER_INFO_PIXEL_ENDIANNESS:
		return TL_NUM(INT32, int32_t, PIXELENDIANNESS_UNKNOWN);
	case BUFFER_INFO_IS_COMPOSITE:
	case BUFFER_INFO_CONTAINS_CHUNKDATA:
		return TL_NUM(BOOL8, bool8_t, 0);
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
	buffer = find_buffer(stream, buffer_handle);
	rc = buffer ? buffer_info(buffer, cmd, type, data, size) : tl_result(GC_ERR_INVALID_BUFFER);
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
	buffer = find_buffer(stream, buffer_handle);
	if (!buffer) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_INVALID_BUFFER);
	}
	for (i = 0; i < count; i++) {
		size = entries[i].iSize;
		type = INFO_DATATYPE_UNKNOWN;
		entries[i].iResult = buffer_info(buffer, entries[i].iInfoCmd, &type,
						entries[i].pBuffer, &size);
		entries[i].iSize = size;
		entries[i].iType = type;
	}
	osal_mutex_unlock(stream->lock);
	return GC_ERR_SUCCESS;
}

GC_API DSGetBufferChunkData(DS_HANDLE handle, BUFFER_HANDLE buffer_handle,
			     SINGLE_CHUNK_DATA *entries, size_t *count)
{
	struct tl_stream *stream = handle;
	GC_ERROR rc = GC_ERR_SUCCESS;

	(void)entries;
	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	if (!find_buffer(stream, buffer_handle))
		rc = tl_result(GC_ERR_INVALID_BUFFER);
	else
		*count = 0;
	osal_mutex_unlock(stream->lock);
	return rc;
}

GC_API GCRegisterEvent(EVENTSRC_HANDLE handle, EVENT_TYPE type, EVENT_HANDLE *result)
{
	struct tl_stream *stream = handle;
	struct tl_event *event;

	if (!result || !handle)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	if (!tl_is(stream, TL_STREAM) || type != EVENT_NEW_BUFFER)
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	event = stream->event;
	osal_mutex_lock(stream->lock);
	if (event->registered || stream->closing) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	}
	event->registered = 1;
	event->killed = 0;
	event->generation++;
	osal_mutex_unlock(stream->lock);
	*result = event;
	return GC_ERR_SUCCESS;
}

GC_API GCUnregisterEvent(EVENTSRC_HANDLE handle, EVENT_TYPE type)
{
	struct tl_stream *stream = handle;
	struct tl_event *event;
	GC_ERROR rc = GC_ERR_SUCCESS;

	if (!tl_is(stream, TL_STREAM) || type != EVENT_NEW_BUFFER)
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	event = stream->event;
	osal_mutex_lock(stream->lock);
	if (!event->registered)
		rc = tl_result(GC_ERR_INVALID_HANDLE);
	else
		event->registered = 0;
	osal_mutex_unlock(stream->lock);
	return rc;
}

GC_API EventGetData(EVENT_HANDLE handle, void *data, size_t *size, uint64_t timeout)
{
	struct tl_event *event = handle;
	struct tl_stream *stream;
	struct tl_buffer *buffer;
	EVENT_NEW_BUFFER_DATA value;
	uint64_t generation;
	uint64_t deadline = osal_deadline(tl_timeout(timeout));
	GC_ERROR rc = GC_ERR_SUCCESS;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!data || !size)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	if (*size < sizeof(value)) {
		*size = sizeof(value);
		return tl_result(GC_ERR_BUFFER_TOO_SMALL);
	}
	stream = event->stream;
	osal_mutex_lock(stream->lock);
	if (!event->registered) {
		osal_mutex_unlock(stream->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	event->waiters++;
	generation = event->generation;
	for (;;) {
		if (!event->registered || event->generation != generation) {
			rc = tl_result(GC_ERR_ABORT);
			break;
		}
		if (event->killed) {
			event->killed = 0;
			rc = tl_result(GC_ERR_ABORT);
			break;
		}
		buffer = first_buffer(stream, BUFFER_OUTPUT);
		if (buffer) {
			value = (EVENT_NEW_BUFFER_DATA){ buffer, buffer->user };
			rc = tl_info(NULL, data, size, INFO_DATATYPE_BUFFER, &value, sizeof(value));
			if (!rc) {
				set_state(stream, buffer, BUFFER_IDLE);
				stream->delivered++;
			}
			break;
		}
		if (timeout != GENTL_INFINITE && !osal_remaining_ms(deadline)) {
			rc = tl_result(GC_ERR_TIMEOUT);
			break;
		}
		osal_mutex_unlock(stream->lock);
		osal_msleep(1);
		osal_mutex_lock(stream->lock);
	}
	event->waiters--;
	osal_mutex_unlock(stream->lock);
	return rc;
}

static GC_ERROR event_info(const struct tl_event *event, EVENT_INFO_CMD cmd,
			    INFO_DATATYPE *type, void *data, size_t *size)
{
	switch (cmd) {
	case EVENT_EVENT_TYPE:
		return TL_NUM(INT32, int32_t, EVENT_NEW_BUFFER);
	case EVENT_NUM_IN_QUEUE:
		return TL_NUM(SIZET, size_t, event->stream->num_out);
	case EVENT_NUM_FIRED:
		return TL_NUM(UINT64, uint64_t, event->stream->fired);
	case EVENT_SIZE_MAX:
		return TL_NUM(SIZET, size_t, sizeof(EVENT_NEW_BUFFER_DATA));
	case EVENT_INFO_DATA_SIZE_MAX:
		return TL_NUM(SIZET, size_t, 0);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

GC_API EventGetInfo(EVENT_HANDLE handle, EVENT_INFO_CMD cmd, INFO_DATATYPE *type,
		      void *data, size_t *size)
{
	struct tl_event *event = handle;
	GC_ERROR rc;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(event->stream->lock);
	rc = event->registered ? event_info(event, cmd, type, data, size) :
				 tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_unlock(event->stream->lock);
	return rc;
}

GC_API EventGetDataInfo(EVENT_HANDLE handle, const void *input, size_t input_size,
			  EVENT_DATA_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	(void)input;
	(void)input_size;
	(void)cmd;
	(void)type;
	(void)data;
	(void)size;
	return tl_result(tl_is(handle, TL_EVENT) ? GC_ERR_NOT_IMPLEMENTED : GC_ERR_INVALID_HANDLE);
}

GC_API EventFlush(EVENT_HANDLE handle)
{
	struct tl_event *event = handle;
	struct tl_buffer *buffer;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(event->stream->lock);
	if (!event->registered) {
		osal_mutex_unlock(event->stream->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	for (buffer = event->stream->buffers; buffer; buffer = buffer->next) {
		if (buffer->state == BUFFER_OUTPUT)
			set_state(event->stream, buffer, BUFFER_IDLE);
	}
	osal_mutex_unlock(event->stream->lock);
	return GC_ERR_SUCCESS;
}

GC_API EventKill(EVENT_HANDLE handle)
{
	struct tl_event *event = handle;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(event->stream->lock);
	if (!event->registered) {
		osal_mutex_unlock(event->stream->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	event->killed = 1;
	osal_mutex_unlock(event->stream->lock);
	return GC_ERR_SUCCESS;
}

GC_API DSGetNumBufferParts(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t *count)
{
	struct tl_stream *stream = handle;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	rc = find_buffer(stream, buffer_handle) ? GC_ERR_NO_DATA : GC_ERR_INVALID_BUFFER;
	osal_mutex_unlock(stream->lock);
	*count = 0;
	return tl_result(rc);
}

GC_API DSGetBufferPartInfo(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t index,
			     BUFFER_PART_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	uint32_t count;

	(void)index;
	(void)cmd;
	(void)type;
	(void)data;
	(void)size;
	return DSGetNumBufferParts(handle, buffer_handle, &count);
}

GC_API DSGetBufferPartInfoStacked(DS_HANDLE handle, BUFFER_HANDLE buffer_handle,
				    DS_BUFFER_PART_INFO_STACKED *entries, size_t count)
{
	uint32_t parts;
	GC_ERROR rc = DSGetNumBufferParts(handle, buffer_handle, &parts);
	size_t i;

	if (rc != GC_ERR_NO_DATA)
		return rc;
	if (!entries && count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	for (i = 0; i < count; i++)
		entries[i].iResult = GC_ERR_NO_DATA;
	return GC_ERR_SUCCESS;
}

static GC_ERROR flow_table(struct tl_stream *stream, uint32_t *address, uint32_t *count)
{
	uint8_t header[16];
	uint32_t length;
	int rc;

	rc = gendc_registers(stream, GEV_GENDC_FLOW_ADDRESS, address, &length);
	if (rc == GC_NOT_FOUND || rc == GC_UNSUPPORTED)
		return tl_result(GC_ERR_NO_DATA);
	if (rc)
		return tl_status(rc);
	if (length < sizeof(header))
		return tl_result(GC_ERR_IO);
	rc = gc_device_read(stream->parent->device, *address, header, sizeof(header));
	if (rc)
		return tl_status(rc);
	*count = gc_le32(header + 12);
	if (gc_le16(header) != 0x7000 || header[8] != 1 || gc_le32(header + 4) != length ||
	    !*count || *count > UINT16_MAX + 1U ||
	    length != sizeof(header) + *count * 8U)
		return tl_result(GC_ERR_IO);
	return GC_ERR_SUCCESS;
}

GC_API DSGetNumFlows(DS_HANDLE handle, uint32_t *count)
{
	uint32_t address;

	if (!tl_is(handle, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*count = 0;
	return flow_table(handle, &address, count);
}

GC_API DSGetFlowInfo(DS_HANDLE handle, uint32_t index, FLOW_INFO_CMD cmd,
		      INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_stream *stream = handle;
	uint8_t bytes[8];
	uint32_t address;
	uint32_t count;
	uint64_t flow_size;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (cmd != FLOW_INFO_SIZE)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	rc = flow_table(stream, &address, &count);
	if (rc)
		return rc;
	if (index >= count)
		return tl_result(GC_ERR_INVALID_INDEX);
	rc = tl_status(gc_device_read(stream->parent->device, (uint64_t)address + 16 + index * 8,
				       bytes, sizeof(bytes)));
	if (rc)
		return rc;
	flow_size = gc_le64(bytes);
	if (flow_size > SIZE_MAX)
		return tl_result(GC_ERR_INVALID_VALUE);
	return TL_NUM(SIZET, size_t, (size_t)flow_size);
}

GC_API DSAnnounceCompositeBuffer(DS_HANDLE handle, size_t count, void **segments,
				    size_t *sizes, void *user, BUFFER_HANDLE *result)
{
	(void)count;
	(void)segments;
	(void)sizes;
	(void)user;
	if (!tl_is(handle, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	return tl_result(GC_ERR_NOT_IMPLEMENTED);
}

GC_API DSGetNumBufferSegments(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t *count)
{
	struct tl_stream *stream = handle;
	GC_ERROR rc = GC_ERR_SUCCESS;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	if (!find_buffer(stream, buffer_handle))
		rc = tl_result(GC_ERR_INVALID_BUFFER);
	else
		*count = 1;
	osal_mutex_unlock(stream->lock);
	return rc;
}

GC_API DSGetBufferSegmentInfo(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t index,
				SEGMENT_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	BUFFER_INFO_CMD info;

	if (index)
		return tl_result(GC_ERR_INVALID_INDEX);
	switch (cmd) {
	case SEGMENT_INFO_BASE:
		info = BUFFER_INFO_BASE;
		break;
	case SEGMENT_INFO_SIZE:
		info = BUFFER_INFO_SIZE;
		break;
	case SEGMENT_INFO_IS_INCOMPLETE:
		info = BUFFER_INFO_IS_INCOMPLETE;
		break;
	case SEGMENT_INFO_SIZE_FILLED:
		info = BUFFER_INFO_SIZE_FILLED;
		break;
	case SEGMENT_INFO_DATA_SIZE:
		info = BUFFER_INFO_DATA_SIZE;
		break;
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
	return DSGetBufferInfo(handle, buffer_handle, info, type, data, size);
}
