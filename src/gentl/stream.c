/* GenICam GenTL 1.6 data stream lifecycle and acquisition. */
#include "stream.h"

#include <genicam/sfnc.h>

#include <stdlib.h>
#include <string.h>

static void set_running(struct tl_stream *stream, int running)
{
	if (stream->running != running) {
		stream->running = running;
		tl_invalidate(&stream->local, "StreamIsGrabbing");
	}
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
		buffer = tl_first_buffer(stream, BUFFER_INPUT);
		if (buffer) {
			tl_buffer_state(stream, buffer, BUFFER_FILLING);
			rc = tl_buffer_target(stream, buffer, &frame);
		} else {
			frame = (struct gc_frame) { .data = &sink, .capacity = 1 };
			rc = GC_OK;
		}
		osal_mutex_unlock(stream->lock);
		if (!rc)
			rc = gc_stream_receive(stream->stream, &frame, buffer ? 250 : 20);
		osal_mutex_lock(stream->lock);
		if (!buffer) {
			if (rc == GC_OK || rc == GC_BUFFER_SMALL) {
				stream->underruns++;
				if (stream->local.notifications[TL_EVENT_BUFFERS_DISCARDED]) {
					tl_emit_module(&stream->local, TL_EVENT_BUFFERS_DISCARDED,
						       stream->underruns - stream->reported_underruns);
					stream->reported_underruns = stream->underruns;
				}
			}
		} else if (rc == GC_TIMEOUT || rc == GC_STOPPED || !stream->running) {
			tl_buffer_state(stream, buffer, BUFFER_INPUT);
		} else {
			if (!rc) {
				tl_emit_module(&stream->local, TL_EVENT_TRANSFER_END, frame.block_id);
				rc = tl_buffer_complete(stream, buffer, &frame);
			}
			buffer->incomplete = rc != GC_OK;
			buffer->oversized = rc == GC_BUFFER_SMALL;
			buffer->fresh = 1;
			tl_buffer_state(stream, buffer, BUFFER_OUTPUT);
			tl_emit_module(&stream->local, TL_EVENT_NEW_BUFFER, frame.block_id);
			if (buffer->oversized)
				tl_emit_module(&stream->local, TL_EVENT_BUFFER_TOO_SMALL, 1);
			stream->started++;
			if (++stream->completed == stream->limit) {
				set_running(stream, 0);
				gc_stream_stop(stream->stream);
			}
		}
		if (rc != GC_OK && rc != GC_TIMEOUT && rc != GC_BUFFER_SMALL) {
			if (stream->running) {
				set_running(stream, 0);
				gc_stream_stop(stream->stream);
			}
		}
		if (rc && rc != GC_TIMEOUT && rc != GC_STOPPED)
			tl_event_report(stream, rc);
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
	if (!stream->lock || tl_stream_events_init(stream)) {
		rc = GC_NOMEM;
		goto free_stream;
	}
	rc = tl_local_events_init(&stream->local, stream->lock);
	if (rc)
		goto free_stream;
	lock = dev->parent->parent->lock;
	osal_mutex_lock(lock);
	rc = dev->stream ? GC_BUSY : gc_stream_open(dev->device, &stream->stream);
	if (!rc)
		dev->stream = stream;
	osal_mutex_unlock(lock);
	if (rc)
		goto free_stream;
	stream->kind = TL_STREAM;
	stream->parent = dev;
	*result = stream;
	return GC_ERR_SUCCESS;

free_stream:
	tl_local_events_destroy(&stream->local);
	if (stream->event)
		tl_stream_events_destroy(stream);
	if (stream->lock)
		osal_mutex_destroy(stream->lock);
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
	stream->error_event->registered = 0;
	stream->event->closing = 1;
	stream->error_event->closing = 1;
	osal_cond_broadcast(stream->event->ready);
	osal_cond_broadcast(stream->error_event->ready);
	while (stream->stopping)
		osal_cond_wait(stream->event->ready, stream->lock, UINT64_MAX);
	osal_mutex_unlock(stream->lock);
	DSStopAcquisition(stream, ACQ_STOP_FLAGS_KILL);
	tl_stream_events_destroy(stream);
	tl_local_events_destroy(&stream->local);
	while ((buffer = stream->buffers)) {
		stream->buffers = buffer->next;
		tl_buffer_destroy(buffer);
	}
	dev = stream->parent;
	lock = dev->parent->parent->lock;
	osal_mutex_lock(lock);
	gc_stream_close(stream->stream);
	dev->stream = NULL;
	osal_mutex_unlock(lock);
	osal_mutex_destroy(stream->lock);
	free(stream->buffer_index);
	free(stream->staging);
	free(stream->flow_sizes);
	free(stream);
	return GC_ERR_SUCCESS;
}

GC_API DSStartAcquisition(DS_HANDLE handle, ACQ_START_FLAGS flags, uint64_t limit)
{
	struct tl_stream *stream = handle;
	GC_ERROR prepared;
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
		prepared = tl_prepare_buffers(stream);
		if (prepared) {
			osal_mutex_unlock(stream->lock);
			return prepared;
		}
		rc = gc_stream_start(stream->stream);
		if (!rc) {
			stream->limit = limit;
			stream->completed = 0;
			stream->delivered = 0;
			stream->worker = osal_thread_create(acquire, stream);
			if (!stream->worker) {
				gc_stream_stop(stream->stream);
				rc = GC_NOMEM;
			} else {
				set_running(stream, 1);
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
	set_running(stream, 0);
	stream->stopping = 1;
	worker = stream->worker;
	rc = gc_stream_stop(stream->stream);
	osal_mutex_unlock(stream->lock);
	if (worker)
		osal_thread_join(worker);
	osal_mutex_lock(stream->lock);
	stream->worker = NULL;
	stream->stopping = 0;
	osal_cond_broadcast(stream->event->ready);
	osal_mutex_unlock(stream->lock);
	return tl_status(rc);
}

GC_ERROR tl_stream_info(struct tl_stream *stream, STREAM_INFO_CMD cmd,
			INFO_DATATYPE *type, void *data, size_t *size)
{
	struct gc_nodemap *map;
	int64_t payload;
	int rc;

	switch (cmd) {
	case STREAM_INFO_ID:
		return TL_STR(TL_STREAM_ID);
	case STREAM_INFO_TLTYPE:
		return TL_STR(tl_transport_name(stream));
	case STREAM_INFO_NUM_DELIVERED:
		return TL_NUM(UINT64, uint64_t, stream->delivered);
	case STREAM_INFO_NUM_STARTED:
		return TL_NUM(UINT64, uint64_t, stream->started);
	case STREAM_INFO_NUM_UNDERRUN:
		return TL_NUM(UINT64, uint64_t, stream->underruns);
	case STREAM_INFO_NUM_ANNOUNCED:
		return TL_NUM(SIZET, size_t, stream->announced);
	case STREAM_INFO_NUM_QUEUED:
		return TL_NUM(SIZET, size_t, stream->num_in + stream->num_filling);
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
		return tl_result(GC_ERR_NOT_AVAILABLE);
	case STREAM_INFO_FLOW_TABLE:
		return tl_stream_blob_info(stream, GC_STREAM_FLOW_TABLE, type, data, size);
	case STREAM_INFO_GENDC_PREFETCH_DESCRIPTOR:
		return tl_stream_blob_info(stream, GC_STREAM_PREFETCH_DESCRIPTOR, type, data, size);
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
	rc = tl_stream_info(stream, cmd, type, data, size);
	osal_mutex_unlock(stream->lock);
	return rc;
}
