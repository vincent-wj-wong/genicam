/* GenICam GenTL 1.6 section 4.2 event delivery. */
#include "stream.h"
#include "common/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EVENT_QUEUE_SIZE	32
#define ERROR_TEXT_SIZE		96

struct tl_event_item {
	size_t size;
	uint8_t data[GC_TRANSPORT_EVENT_MAX];
};

struct tl_error_data {
	GC_ERROR code;
	char text[ERROR_TEXT_SIZE];
};

struct tl_module_data {
	uint32_t id;
	uint8_t value[8];
};

struct tl_feature_data {
	char name[64];
	char value[64];
};

static int init_event(struct tl_event *event, EVENT_TYPE type, struct osal_mutex *lock)
{
	event->ready = osal_cond_create();
	if (!event->ready)
		return GC_NOMEM;
	event->kind = TL_EVENT;
	event->type = type;
	event->lock = lock;
	return GC_OK;
}

int tl_stream_events_init(struct tl_stream *stream)
{
	struct tl_event *events = calloc(2, sizeof(*events));

	if (!events)
		return GC_NOMEM;
	if (init_event(&events[0], EVENT_NEW_BUFFER, stream->lock) ||
	    init_event(&events[1], EVENT_ERROR, stream->lock)) {
		osal_cond_destroy(events[0].ready);
		free(events);
		return GC_NOMEM;
	}
	stream->event = &events[0];
	stream->error_event = &events[1];
	stream->event->stream = stream;
	stream->error_event->stream = stream;
	return GC_OK;
}

int tl_device_event_init(struct tl_device *device)
{
	struct tl_event *event = calloc(1, sizeof(*event));
	struct osal_mutex *lock;

	if (!event)
		return GC_NOMEM;
	lock = osal_mutex_create();
	if (!lock) {
		free(event);
		return GC_NOMEM;
	}
	if (init_event(event, EVENT_REMOTE_DEVICE, lock)) {
		osal_mutex_destroy(lock);
		free(event);
		return GC_NOMEM;
	}
	event->device = device;
	device->remote_event = event;
	return GC_OK;
}

static void wait_for_calls(struct tl_event *event)
{
	osal_mutex_lock(event->lock);
	while (event->waiters || event->retiring)
		osal_cond_wait(event->ready, event->lock, UINT64_MAX);
	osal_mutex_unlock(event->lock);
}

int tl_local_events_init(struct tl_local *local, struct osal_mutex *lock)
{
	const EVENT_TYPE types[] = { EVENT_MODULE, EVENT_FEATURE_INVALIDATE, EVENT_FEATURE_CHANGE };
	struct tl_event *events;
	size_t i;

	events = calloc(ARRAY_SIZE(types), sizeof(*events));
	if (!events)
		return GC_NOMEM;
	for (i = 0; i < ARRAY_SIZE(types); i++) {
		if (init_event(&events[i], types[i], lock)) {
			while (i)
				osal_cond_destroy(events[--i].ready);
			free(events);
			return GC_NOMEM;
		}
	}
	local->events = events;
	return GC_OK;
}

void tl_local_events_destroy(struct tl_local *local)
{
	struct tl_event *events = local->events;
	size_t i;

	if (!events)
		return;
	osal_mutex_lock(events[0].lock);
	for (i = 0; i < 3; i++) {
		events[i].registered = 0;
		events[i].closing = 1;
		osal_cond_broadcast(events[i].ready);
	}
	osal_mutex_unlock(events[0].lock);
	for (i = 0; i < 3; i++) {
		wait_for_calls(&events[i]);
		osal_cond_destroy(events[i].ready);
		free(events[i].items);
	}
	free(events);
	local->events = NULL;
}

void tl_stream_events_destroy(struct tl_stream *stream)
{
	wait_for_calls(stream->event);
	wait_for_calls(stream->error_event);
	osal_cond_destroy(stream->event->ready);
	osal_cond_destroy(stream->error_event->ready);
	free(stream->error_event->items);
	free(stream->event);
}

static void close_remote(struct tl_event *event)
{
	if (event->worker)
		osal_thread_join(event->worker);
	tl_device_transport(event->device)->event_close(event->channel);
	osal_mutex_lock(event->lock);
	event->channel = NULL;
	event->worker = NULL;
	event->retiring = 0;
	osal_cond_broadcast(event->ready);
	osal_mutex_unlock(event->lock);
}

void tl_device_event_destroy(struct tl_device *device)
{
	struct tl_event *event = device->remote_event;
	int active;

	if (!event)
		return;
	osal_mutex_lock(event->lock);
	active = event->registered;
	event->closing = 1;
	event->registered = 0;
	if (active)
		event->retiring = 1;
	osal_cond_broadcast(event->ready);
	osal_mutex_unlock(event->lock);
	if (active)
		close_remote(event);
	wait_for_calls(event);
	osal_cond_destroy(event->ready);
	osal_mutex_destroy(event->lock);
	free(event->items);
	free(event);
}

static void push(struct tl_event *event, const void *data, size_t size)
{
	struct tl_event_item *item;

	if (event->count == EVENT_QUEUE_SIZE) {
		event->head = (event->head + 1) % EVENT_QUEUE_SIZE;
		event->count--;
	}
	item = &event->items[(event->head + event->count) % EVENT_QUEUE_SIZE];
	memcpy(item->data, data, size);
	item->size = size;
	event->count++;
	event->fired++;
	if (event->waiters)
		osal_cond_broadcast(event->ready);
}

static void feature_event(struct tl_event *event, const char *name, const char *value)
{
	struct tl_feature_data data = { 0 };

	if (!event->registered)
		return;
	snprintf(data.name, sizeof(data.name), "%s", name);
	if (value)
		snprintf(data.value, sizeof(data.value), "%s", value);
	push(event, &data, sizeof(data));
}

void tl_invalidate(struct tl_local *local, const char *name)
{
	feature_event(&local->events[1], name, NULL);
}

void tl_emit_module(struct tl_local *local, uint32_t id, uint64_t value)
{
	struct tl_module_data data = { .id = id };
	struct tl_event *event = &local->events[0];

	if (id >= ARRAY_SIZE(local->notifications) || !local->notifications[id])
		return;
	if (event->registered) {
		gc_put_be64(data.value, value);
		push(event, &data, sizeof(data));
	}
	if (local->notifications[id] == 2) {
		local->notifications[id] = 0;
		if (id == local->event_selector)
			feature_event(&local->events[2], "EventNotification", "Off");
	}
}

void tl_event_report(struct tl_stream *stream, int status)
{
	struct tl_event *event = stream->error_event;
	struct tl_error_data data = { 0 };

	if (event->registered) {
		data.code = tl_status(status);
		snprintf(data.text, sizeof(data.text), "%s", gc_status_string(status));
		push(event, &data, sizeof(data));
	}
}

static void read_remote(void *context)
{
	struct tl_event *event = context;
	const struct gc_host_transport *transport = tl_device_transport(event->device);
	uint8_t bytes[GC_TRANSPORT_EVENT_MAX];
	size_t size;
	int rc;

	osal_mutex_lock(event->lock);
	while (event->registered) {
		osal_mutex_unlock(event->lock);
		size = transport->event_size;
		rc = transport->event_receive(event->channel, bytes, &size, 20);
		osal_mutex_lock(event->lock);
		if (!event->registered)
			break;
		if (!rc && size && size <= transport->event_size) {
			push(event, bytes, size);
		} else if (rc != GC_TIMEOUT) {
			event->read_error = tl_status(rc ? rc : GC_PROTOCOL);
			osal_cond_broadcast(event->ready);
			break;
		}
	}
	osal_mutex_unlock(event->lock);
}

static struct tl_event *get_event(EVENTSRC_HANDLE handle, EVENT_TYPE type)
{
	struct tl_local *local = tl_local_state(handle);
	struct tl_stream *stream = handle;

	if (tl_is(handle, TL_DEVICE) && type == EVENT_REMOTE_DEVICE)
		return ((struct tl_device *)handle)->remote_event;
	if (local && local->events) {
		switch (type) {
		case EVENT_MODULE:
			return &local->events[0];
		case EVENT_FEATURE_INVALIDATE:
			return &local->events[1];
		case EVENT_FEATURE_CHANGE:
			return &local->events[2];
		}
	}
	if (!tl_is(handle, TL_STREAM))
		return NULL;
	if (type == EVENT_NEW_BUFFER)
		return stream->event;
	if (type == EVENT_ERROR)
		return stream->error_event;
	return NULL;
}

static int start_remote(struct tl_event *event)
{
	const struct gc_host_transport *transport = tl_device_transport(event->device);
	int rc;

	if (!transport->event_open || !transport->event_receive || !transport->event_id ||
	    !transport->event_close || !transport->event_size ||
	    transport->event_size > GC_TRANSPORT_EVENT_MAX)
		return GC_UNSUPPORTED;
	rc = transport->event_open(event->device->device, &event->channel);
	if (rc)
		return rc;
	event->worker = osal_thread_create(read_remote, event);
	if (!event->worker) {
		tl_device_transport(event->device)->event_close(event->channel);
		event->channel = NULL;
		return GC_NOMEM;
	}
	return GC_OK;
}

GC_API GCRegisterEvent(EVENTSRC_HANDLE handle, EVENT_TYPE type, EVENT_HANDLE *result)
{
	struct tl_event *event;
	int rc = GC_OK;

	if (!result || !handle)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	event = get_event(handle, type);
	if (!event)
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	osal_mutex_lock(event->lock);
	if (event->registered || event->retiring || event->closing ||
	    (event->stream && event->stream->closing)) {
		rc = GC_BUSY;
		goto out;
	}
	if (type != EVENT_NEW_BUFFER && !event->items) {
		event->items = calloc(EVENT_QUEUE_SIZE, sizeof(*event->items));
		if (!event->items) {
			rc = GC_NOMEM;
			goto out;
		}
	}
	if (type == EVENT_REMOTE_DEVICE) {
		rc = start_remote(event);
		if (rc)
			goto out;
	}
	event->registered = 1;
	event->aborts = 0;
	event->head = 0;
	event->count = 0;
	event->fired = 0;
	event->read_error = GC_ERR_SUCCESS;
	event->generation++;
	*result = event;
out:
	osal_mutex_unlock(event->lock);
	return tl_status(rc);
}

GC_API GCUnregisterEvent(EVENTSRC_HANDLE handle, EVENT_TYPE type)
{
	struct tl_event *event = get_event(handle, type);

	if (!event)
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	osal_mutex_lock(event->lock);
	if (!event->registered) {
		osal_mutex_unlock(event->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	event->registered = 0;
	if (type == EVENT_REMOTE_DEVICE)
		event->retiring = 1;
	osal_cond_broadcast(event->ready);
	osal_mutex_unlock(event->lock);
	if (type == EVENT_REMOTE_DEVICE)
		close_remote(event);
	return GC_ERR_SUCCESS;
}

static GC_ERROR get_new_buffer(struct tl_event *event, void *data, size_t *size)
{
	struct tl_stream *stream = event->stream;
	struct tl_buffer *buffer = tl_first_buffer(stream, BUFFER_OUTPUT);
	EVENT_NEW_BUFFER_DATA value;
	GC_ERROR rc;

	if (!buffer)
		return GC_ERR_NO_DATA;
	value = (EVENT_NEW_BUFFER_DATA){ buffer, buffer->user };
	rc = tl_info(NULL, data, size, INFO_DATATYPE_BUFFER, &value, sizeof(value));
	if (!rc) {
		tl_buffer_state(stream, buffer, BUFFER_IDLE);
		stream->delivered++;
	}
	return rc;
}

static GC_ERROR pop(struct tl_event *event, void *data, size_t *size)
{
	const struct tl_event_item *item;
	GC_ERROR rc;

	if (!event->count)
		return event->read_error ? tl_result(event->read_error) : GC_ERR_NO_DATA;
	item = &event->items[event->head];
	rc = tl_info(NULL, data, size, INFO_DATATYPE_BUFFER, item->data, item->size);
	if (!rc) {
		event->head = (event->head + 1) % EVENT_QUEUE_SIZE;
		event->count--;
	}
	return rc;
}

GC_API EventGetData(EVENT_HANDLE handle, void *data, size_t *size, uint64_t timeout)
{
	struct tl_event *event = handle;
	uint64_t generation;
	uint64_t deadline;
	GC_ERROR rc;
	int wait;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!size)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	deadline = timeout == GENTL_INFINITE ? UINT64_MAX : osal_deadline(tl_timeout(timeout));
	osal_mutex_lock(event->lock);
	if (!event->registered) {
		osal_mutex_unlock(event->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	event->waiters++;
	generation = event->generation;
	for (;;) {
		if (!event->registered || event->generation != generation) {
			rc = tl_result(GC_ERR_ABORT);
			break;
		}
		if (event->aborts) {
			event->aborts--;
			rc = tl_result(GC_ERR_ABORT);
			break;
		}
		rc = event->type == EVENT_NEW_BUFFER ? get_new_buffer(event, data, size) :
						       pop(event, data, size);
		if (rc != GC_ERR_NO_DATA)
			break;
		if (timeout != GENTL_INFINITE && !osal_remaining_ms(deadline)) {
			rc = tl_result(GC_ERR_TIMEOUT);
			break;
		}
		wait = osal_cond_wait(event->ready, event->lock, deadline);
		if (wait && wait != GC_TIMEOUT) {
			rc = tl_status(wait);
			break;
		}
	}
	if (!rc && !data)
		*size = 0;
	event->waiters--;
	if (!event->waiters && event->closing)
		osal_cond_broadcast(event->ready);
	osal_mutex_unlock(event->lock);
	return rc;
}

static size_t event_data_size(const struct tl_event *event, int parsed)
{
	switch (event->type) {
	case EVENT_NEW_BUFFER:
		return parsed ? sizeof(void *) : sizeof(EVENT_NEW_BUFFER_DATA);
	case EVENT_ERROR:
		return parsed ? ERROR_TEXT_SIZE : sizeof(struct tl_error_data);
	case EVENT_MODULE:
		return parsed ? sizeof(((struct tl_module_data *)0)->value) :
				sizeof(struct tl_module_data);
	case EVENT_FEATURE_INVALIDATE:
	case EVENT_FEATURE_CHANGE:
		return parsed ? sizeof(((struct tl_feature_data *)0)->name) :
				sizeof(struct tl_feature_data);
	default:
		return tl_device_transport(event->device)->event_size;
	}
}

static GC_ERROR event_info(const struct tl_event *event, EVENT_INFO_CMD cmd,
			    INFO_DATATYPE *type, void *data, size_t *size)
{
	switch (cmd) {
	case EVENT_EVENT_TYPE:
		return TL_NUM(INT32, int32_t, event->type);
	case EVENT_NUM_IN_QUEUE:
		return TL_NUM(SIZET, size_t, event->type == EVENT_NEW_BUFFER ?
			      event->stream->num_out : event->count);
	case EVENT_NUM_FIRED:
		return TL_NUM(UINT64, uint64_t, event->fired);
	case EVENT_SIZE_MAX:
		return TL_NUM(SIZET, size_t, event_data_size(event, 0));
	case EVENT_INFO_DATA_SIZE_MAX:
		return TL_NUM(SIZET, size_t, event_data_size(event, 1));
	default:
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	}
}

GC_API EventGetInfo(EVENT_HANDLE handle, EVENT_INFO_CMD cmd, INFO_DATATYPE *type,
		      void *data, size_t *size)
{
	struct tl_event *event = handle;
	GC_ERROR rc;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(event->lock);
	rc = event->registered ? event_info(event, cmd, type, data, size) :
				 tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_unlock(event->lock);
	return rc;
}

static GC_ERROR event_data(const struct tl_event *event, const void *input, size_t length,
			    EVENT_DATA_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	EVENT_NEW_BUFFER_DATA buffer;
	struct tl_error_data error;
	struct tl_module_data module;
	struct tl_feature_data feature;
	char name[17];
	uint64_t id;
	int rc;

	switch (event->type) {
	case EVENT_NEW_BUFFER:
		if (length != sizeof(buffer))
			return tl_result(GC_ERR_INVALID_PARAMETER);
		memcpy(&buffer, input, sizeof(buffer));
		if (cmd == EVENT_DATA_ID)
			return TL_NUM(PTR, void *, buffer.BufferHandle);
		if (cmd == EVENT_DATA_VALUE)
			return TL_NUM(PTR, void *, buffer.pUserPointer);
		break;
	case EVENT_ERROR:
		if (length != sizeof(error))
			return tl_result(GC_ERR_INVALID_PARAMETER);
		memcpy(&error, input, sizeof(error));
		if (cmd == EVENT_DATA_ID)
			return TL_NUM(INT32, int32_t, error.code);
		if (cmd == EVENT_DATA_VALUE) {
			error.text[sizeof(error.text) - 1] = '\0';
			return TL_STR(error.text);
		}
		break;
	case EVENT_REMOTE_DEVICE:
		rc = tl_device_transport(event->device)->event_id(input, length, &id);
		if (rc)
			return tl_status(rc);
		if (cmd == EVENT_DATA_ID) {
			snprintf(name, sizeof(name), "%04" PRIX64, id);
			return TL_STR(name);
		}
		if (cmd == EVENT_DATA_NUMID)
			return TL_NUM(UINT64, uint64_t, id);
		if (cmd == EVENT_DATA_VALUE)
			return tl_info(type, data, size, INFO_DATATYPE_BUFFER, input, length);
		break;
	case EVENT_MODULE:
		if (length != sizeof(module))
			return tl_result(GC_ERR_INVALID_PARAMETER);
		memcpy(&module, input, sizeof(module));
		if (cmd == EVENT_DATA_ID) {
			snprintf(name, sizeof(name), "%04" PRIX32, module.id);
			return TL_STR(name);
		}
		if (cmd == EVENT_DATA_NUMID)
			return TL_NUM(UINT64, uint64_t, module.id);
		if (cmd == EVENT_DATA_VALUE)
			return tl_info(type, data, size, INFO_DATATYPE_BUFFER,
				       module.value, sizeof(module.value));
		break;
	case EVENT_FEATURE_INVALIDATE:
	case EVENT_FEATURE_CHANGE:
		if (length != sizeof(feature))
			return tl_result(GC_ERR_INVALID_PARAMETER);
		memcpy(&feature, input, sizeof(feature));
		feature.name[sizeof(feature.name) - 1] = '\0';
		feature.value[sizeof(feature.value) - 1] = '\0';
		if (cmd == EVENT_DATA_ID)
			return TL_STR(feature.name);
		if (cmd == EVENT_DATA_VALUE && event->type == EVENT_FEATURE_CHANGE)
			return TL_STR(feature.value);
		break;
	}
	return tl_result(GC_ERR_NOT_IMPLEMENTED);
}

GC_API EventGetDataInfo(EVENT_HANDLE handle, const void *input, size_t input_size,
			  EVENT_DATA_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_event *event = handle;
	GC_ERROR rc;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!input || !size)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(event->lock);
	rc = event->registered ? event_data(event, input, input_size, cmd, type, data, size) :
				 tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_unlock(event->lock);
	return rc;
}

GC_API EventFlush(EVENT_HANDLE handle)
{
	struct tl_event *event = handle;
	struct tl_buffer *buffer;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(event->lock);
	if (!event->registered) {
		osal_mutex_unlock(event->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	if (event->type == EVENT_NEW_BUFFER) {
		while ((buffer = tl_first_buffer(event->stream, BUFFER_OUTPUT)))
			tl_buffer_state(event->stream, buffer, BUFFER_IDLE);
	}
	event->count = 0;
	osal_mutex_unlock(event->lock);
	return GC_ERR_SUCCESS;
}

GC_API EventKill(EVENT_HANDLE handle)
{
	struct tl_event *event = handle;

	if (!tl_is(event, TL_EVENT))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(event->lock);
	if (!event->registered) {
		osal_mutex_unlock(event->lock);
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
	if (event->aborts <= event->waiters)
		event->aborts++;
	osal_cond_broadcast(event->ready);
	osal_mutex_unlock(event->lock);
	return GC_ERR_SUCCESS;
}
