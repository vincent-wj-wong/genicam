/* A memory transport exercises the GenTL 1.6 binding without GigE. */
#include <genicam/gendc.h>

#include "gentl/local.h"
#include "gentl/stream.h"
#include "host/internal.h"
#include "host/transport.h"
#include "osal/osal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {						\
	if (!(condition)) {						\
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,	\
			#condition);						\
		exit(EXIT_FAILURE);					\
	}								\
} while (0)

static const struct gc_host_transport mock;
static int interface_present = 1;
static int device_present = 1;

/* GenDC 1.2 with two components in distinct flows. */
static const uint8_t container[286] = {
	[0] = 'G', [1] = 'N', [2] = 'D', [3] = 'C',
	[4] = 1, [5] = 2, [9] = 0x10, [12] = 72, [16] = 23,
	[32] = 6, [40] = 0x18, [41] = 1, [48] = 0x18, [49] = 1, [52] = 2,
	[56] = 72, [64] = 128,
	[73] = 0x20, [76] = 56, [82] = 4, [84] = 3,
	[96] = 12, [104] = 1, [112] = 1, [114] = 8, [115] = 1,
	[118] = 1, [120] = 184,
	[129] = 0x20, [132] = 56, [138] = 4, [160] = 9,
	[174] = 1, [176] = 240,
	[185] = 0x42, [188] = 56, [192] = 1, [194] = 8, [195] = 1,
	[200] = 0x18, [201] = 1, [208] = 4, [216] = 0x18, [217] = 1,
	[224] = 2, [228] = 2,
	[240] = 0xf1, [241] = 0x40, [244] = 40, [254] = 1,
	[264] = 2, [272] = 0x1c, [273] = 1,
	[280] = 1, [281] = 2, [282] = 3, [283] = 4, [284] = 'X', [285] = 'Y',
};

struct mock_stream {
	struct gc_stream stream;
	atomic_int running;
	atomic_int sent;
};

static int start(void *context)
{
	struct mock_stream *stream = context;

	atomic_store(&stream->sent, 0);
	atomic_store(&stream->running, 1);
	return GC_OK;
}

static int stop(void *context)
{
	struct mock_stream *stream = context;

	atomic_store(&stream->running, 0);
	return GC_OK;
}

static int receive(void *context, struct gc_frame *frame, unsigned int timeout)
{
	struct mock_stream *stream = context;

	if (!atomic_load(&stream->running))
		return GC_STOPPED;
	if (atomic_exchange(&stream->sent, 1)) {
		osal_msleep(timeout > 5 ? 5 : timeout);
		return GC_TIMEOUT;
	}
	if (frame->capacity < sizeof(container))
		return GC_BUFFER_SMALL;
	memcpy(frame->data, container, sizeof(container));
	frame->block_id = 1;
	frame->size = sizeof(container);
	frame->payload_type = GC_PAYLOAD_GENDC;
	return GC_OK;
}

static const struct gc_stream_ops stream_ops = {
	.close = free,
	.start = start,
	.stop = stop,
	.receive = receive,
};

static int stream_open(void *context, struct gc_stream **result)
{
	struct mock_stream *stream;

	(void)context;
	stream = calloc(1, sizeof(*stream));
	if (!stream)
		return GC_NOMEM;
	stream->stream.ops = &stream_ops;
	stream->stream.context = stream;
	*result = &stream->stream;
	return GC_OK;
}

static const struct gc_device_ops device_ops = {
	.close = free,
	.stream_open = stream_open,
};

static int interfaces(struct gc_transport_interface *found, size_t capacity,
		       size_t *count, unsigned int timeout)
{
	(void)timeout;
	CHECK(capacity);
	if (!interface_present) {
		*count = 0;
		return GC_OK;
	}
	found[0].transport = &mock;
	strcpy(found[0].id, "memory-interface");
	*count = 1;
	return GC_OK;
}

static int discover(const char *interface, struct gc_transport_device *found,
		     size_t capacity, size_t *count, unsigned int timeout)
{
	CHECK(capacity && !strcmp(interface, "memory-interface"));
	CHECK(timeout == 70 || timeout == 100);
	if (!device_present) {
		*count = 0;
		return GC_OK;
	}
	strcpy(found[0].id, "memory-camera");
	strcpy(found[0].manufacturer, "Test");
	strcpy(found[0].model, "Camera");
	*count = 1;
	return GC_OK;
}

static int open_device(const char *interface, const char *id, enum gc_transport_access access,
			struct gc_device **result)
{
	struct gc_device *device;

	CHECK(!strcmp(interface, "memory-interface"));
	CHECK(!strcmp(id, "memory-camera") && access == GC_TRANSPORT_CONTROL);
	device = calloc(1, sizeof(*device));
	if (!device)
		return GC_NOMEM;
	device->ops = &device_ops;
	device->context = device;
	*result = device;
	return GC_OK;
}

static int stream_count(struct gc_device *device, uint32_t *count)
{
	(void)device;
	*count = 1;
	return GC_OK;
}

static int stream_blob(struct gc_device *device, enum gc_stream_blob blob,
			size_t offset, void *data, size_t *size)
{
	const uint64_t sizes[] = { 284, 2 };
	uint8_t table[GC_GENDC_FLOW_TABLE_SIZE(2)];

	(void)device;
	if (blob != GC_STREAM_FLOW_TABLE)
		return GC_NOT_FOUND;
	CHECK(gc_gendc_encode_flow_table(table, sizeof(table), sizes, 2) == GC_OK);
	if (offset > sizeof(table))
		return GC_INVALID;
	if (!data) {
		*size = sizeof(table) - offset;
		return GC_OK;
	}
	if (*size > sizeof(table) - offset)
		return GC_BUFFER_SMALL;
	memcpy(data, table + offset, *size);
	return GC_OK;
}

static const struct gc_host_transport mock = {
	.type = GC_TRANSPORT_CUSTOM,
	.name = "Custom",
	.interfaces = interfaces,
	.discover = discover,
	.open = open_device,
	.stream_count = stream_count,
	.stream_blob = stream_blob,
};

const struct gc_host_transport *const gc_host_transports[] = {
	&mock,
	NULL,
};

static void acquire(DS_HANDLE stream, EVENT_HANDLE event, BUFFER_HANDLE buffer)
{
	EVENT_NEW_BUFFER_DATA output;
	size_t size = sizeof(output);

	CHECK(DSQueueBuffer(stream, buffer) == GC_ERR_SUCCESS);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_SUCCESS);
	CHECK(EventGetData(event, &output, &size, 500) == GC_ERR_SUCCESS);
	CHECK(output.BufferHandle == buffer);
	CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);
}

struct event_wait {
	EVENT_HANDLE event;
	GC_ERROR result;
};

static void wait_event(void *arg)
{
	struct event_wait *wait = arg;
	EVENT_NEW_BUFFER_DATA result;
	size_t size = sizeof(result);

	wait->result = EventGetData(wait->event, &result, &size, GENTL_INFINITE);
}

static void check_waiter(struct tl_event *event)
{
	uint64_t deadline = osal_deadline(500);
	unsigned int waiters;

	do {
		osal_mutex_lock(event->lock);
		waiters = event->waiters;
		osal_mutex_unlock(event->lock);
		if (waiters)
			return;
		osal_msleep(1);
	} while (osal_remaining_ms(deadline));
	CHECK(waiters);
}

static void check_buffer_queue(DS_HANDLE stream, EVENT_HANDLE *registered)
{
	EVENT_HANDLE event = *registered;
	struct event_wait wait = { .event = event };
	struct osal_thread *thread;
	EVENT_NEW_BUFFER_DATA result;
	BUFFER_HANDLE buffers[3];
	BUFFER_HANDLE reported;
	size_t size;
	uint32_t i;

	size = sizeof(result);
	CHECK(EventGetData(event, &result, &size, 5) == GC_ERR_TIMEOUT);
	thread = osal_thread_create(wait_event, &wait);
	CHECK(thread);
	check_waiter(event);
	CHECK(EventKill(event) == GC_ERR_SUCCESS);
	osal_thread_join(thread);
	CHECK(wait.result == GC_ERR_ABORT);

	for (i = 0; i < ARRAY_SIZE(buffers); i++) {
		CHECK(DSAllocAndAnnounceBuffer(stream, 16, NULL, &buffers[i]) == GC_ERR_SUCCESS);
		CHECK(DSGetBufferID(stream, i, &reported) == GC_ERR_SUCCESS &&
		      reported == buffers[i]);
	}
	CHECK(DSQueueBuffer(stream, buffers[2]) == GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffers[0]) == GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffers[1]) == GC_ERR_SUCCESS);
	CHECK(DSFlushQueue(stream, ACQ_QUEUE_INPUT_TO_OUTPUT) == GC_ERR_SUCCESS);
	for (i = 0; i < ARRAY_SIZE(buffers); i++) {
		size = sizeof(result);
		CHECK(EventGetData(event, &result, &size, 0) == GC_ERR_SUCCESS);
		CHECK(result.BufferHandle == buffers[(i + 2) % ARRAY_SIZE(buffers)]);
	}
	CHECK(DSRevokeBuffer(stream, buffers[1], NULL, NULL) == GC_ERR_SUCCESS);
	CHECK(DSGetBufferID(stream, 1, &reported) == GC_ERR_SUCCESS && reported == buffers[2]);
	CHECK(DSRevokeBuffer(stream, buffers[0], NULL, NULL) == GC_ERR_SUCCESS);
	CHECK(DSRevokeBuffer(stream, buffers[2], NULL, NULL) == GC_ERR_SUCCESS);

	thread = osal_thread_create(wait_event, &wait);
	CHECK(thread);
	check_waiter(event);
	CHECK(GCUnregisterEvent(stream, EVENT_NEW_BUFFER) == GC_ERR_SUCCESS);
	osal_thread_join(thread);
	CHECK(wait.result == GC_ERR_ABORT);
	CHECK(GCRegisterEvent(stream, EVENT_NEW_BUFFER, registered) == GC_ERR_SUCCESS);
}

static void put_word(PORT_HANDLE port, enum tl_local_register reg, uint32_t value)
{
	uint8_t bytes[4];
	size_t size = sizeof(bytes);

	gc_put_be32(bytes, value);
	CHECK(GCWritePort(port, reg * TL_LOCAL_STRIDE, bytes, &size) == GC_ERR_SUCCESS);
}

static void get_string(PORT_HANDLE port, enum tl_local_register reg, const char *expected)
{
	char value[GC_TRANSPORT_ID_SIZE];
	size_t size = sizeof(value);

	CHECK(GCReadPort(port, reg * TL_LOCAL_STRIDE, value, &size) == GC_ERR_SUCCESS);
	CHECK(!strcmp(value, expected));
}

static void check_module_xml(PORT_HANDLE handle, const char *port, const char *feature)
{
	char name[64];
	char *xml;
	uint64_t length;
	uint64_t address;
	size_t size = sizeof(name);

	CHECK(GCGetPortInfo(handle, PORT_INFO_PORTNAME, NULL, name, &size) == GC_ERR_SUCCESS);
	CHECK(!strcmp(name, port));
	size = sizeof(length);
	CHECK(GCGetPortURLInfo(handle, 0, URL_INFO_FILE_SIZE, NULL, &length, &size) ==
	      GC_ERR_SUCCESS && length && length < 65536);
	size = sizeof(address);
	CHECK(GCGetPortURLInfo(handle, 0, URL_INFO_FILE_REGISTER_ADDRESS, NULL, &address, &size) ==
	      GC_ERR_SUCCESS);
	xml = calloc(1, (size_t)length + 1);
	CHECK(xml);
	size = (size_t)length;
	CHECK(GCReadPort(handle, address, xml, &size) == GC_ERR_SUCCESS);
	CHECK(strstr(xml, feature) && strstr(xml, port));
	free(xml);
}

static void check_event(EVENT_HANDLE event, uint64_t id, uint64_t value)
{
	uint8_t raw[32];
	uint8_t data[8];
	uint64_t number;
	INFO_DATATYPE type;
	size_t length = sizeof(raw);
	size_t size = sizeof(number);

	CHECK(EventGetData(event, raw, &length, 500) == GC_ERR_SUCCESS);
	CHECK(EventGetDataInfo(event, raw, length, EVENT_DATA_NUMID, &type, &number, &size) ==
	      GC_ERR_SUCCESS && type == INFO_DATATYPE_UINT64 && number == id);
	size = sizeof(data);
	CHECK(EventGetDataInfo(event, raw, length, EVENT_DATA_VALUE, &type, data, &size) ==
	      GC_ERR_SUCCESS && type == INFO_DATATYPE_BUFFER && size == sizeof(data));
	CHECK(gc_be64(data) == value);
}

static void check_feature_event(EVENT_HANDLE event, const char *feature, const char *value)
{
	uint8_t raw[128];
	char text[64];
	size_t size = sizeof(text);
	size_t length = sizeof(raw);

	CHECK(EventGetData(event, raw, &length, 0) == GC_ERR_SUCCESS);
	CHECK(EventGetDataInfo(event, raw, length, EVENT_DATA_ID, NULL, text, &size) ==
	      GC_ERR_SUCCESS && !strcmp(text, feature));
	if (value) {
		size = sizeof(text);
		CHECK(EventGetDataInfo(event, raw, length, EVENT_DATA_VALUE, NULL, text, &size) ==
		      GC_ERR_SUCCESS && !strcmp(text, value));
	}
}

int main(void)
{
	TL_HANDLE system;
	IF_HANDLE iface;
	DEV_HANDLE device;
	DS_HANDLE stream;
	EVENT_HANDLE event;
	EVENT_HANDLE system_event;
	EVENT_HANDLE iface_event;
	EVENT_HANDLE device_event;
	EVENT_HANDLE stream_event;
	EVENT_HANDLE invalidate;
	EVENT_HANDLE change;
	BUFFER_HANDLE buffer;
	INFO_DATATYPE type;
	uint32_t count;
	uint8_t first[284];
	uint8_t second[2];
	uint8_t linear[sizeof(container)];
	void *segments[] = { first, second };
	size_t sizes[] = { sizeof(first), sizeof(second) };
	size_t size;
	size_t filled;
	void *base;
	char name[64];
	uint8_t word[4];
	uint8_t sha1[20];
	uint8_t counter[8];

	CHECK(GCInitLib() == GC_ERR_SUCCESS);
	CHECK(TLOpen(&system) == GC_ERR_SUCCESS);
	check_module_xml(system, "TLPort", "InterfaceUpdateList");
	CHECK(GCRegisterEvent(system, EVENT_MODULE, &system_event) == GC_ERR_SUCCESS);
	CHECK(GCRegisterEvent(system, EVENT_FEATURE_INVALIDATE, &invalidate) == GC_ERR_SUCCESS);
	CHECK(GCRegisterEvent(system, EVENT_FEATURE_CHANGE, &change) == GC_ERR_SUCCESS);
	put_word(system, TL_REG_EVENT_NOTIFICATION, 2);
	put_word(system, TL_REG_UPDATE, 1);
	check_event(system_event, TL_EVENT_INTERFACE_LIST, 1);
	check_feature_event(invalidate, "InterfaceSelector", NULL);
	check_feature_event(change, "EventNotification", "Off");
	get_string(system, TL_REG_IF_ID, "memory-interface");
	size = sizeof(word);
	CHECK(GCReadPort(system, TL_REG_EVENT_NOTIFICATION * TL_LOCAL_STRIDE, word, &size) ==
	      GC_ERR_SUCCESS && !gc_be32(word));
	size = sizeof(name);
	CHECK(TLGetInterfaceID(system, 0, name, &size) == GC_ERR_SUCCESS);
	CHECK(!strcmp(name, "memory-interface"));
	CHECK(TLOpenInterface(system, name, &iface) == GC_ERR_SUCCESS);
	size = sizeof(word);
	CHECK(GCReadPort(iface, 0, word, &size) == GC_ERR_SUCCESS);
	CHECK(gc_be32(word) == GC_TRANSPORT_CUSTOM);
	size = sizeof(sha1);
	CHECK(GCGetPortURLInfo(iface, 0, URL_INFO_FILE_SHA1_HASH, &type, sha1, &size) ==
	      GC_ERR_SUCCESS && size == sizeof(sha1) && type == INFO_DATATYPE_BUFFER);
	size = sizeof(name);
	CHECK(GCGetPortURLInfo(iface, 0, URL_INFO_FILENAME, &type, name, &size) == GC_ERR_SUCCESS);
	CHECK(!strcmp(name, "interface.xml"));
	size = sizeof(name);
	CHECK(IFGetInfo(iface, INTERFACE_INFO_TLTYPE, &type, name, &size) == GC_ERR_SUCCESS);
	CHECK(type == INFO_DATATYPE_STRING && !strcmp(name, "Custom"));

	check_module_xml(iface, "InterfacePort", "DeviceAccessStatus");
	CHECK(GCRegisterEvent(iface, EVENT_MODULE, &iface_event) == GC_ERR_SUCCESS);
	put_word(iface, TL_REG_EVENT_SELECTOR, TL_EVENT_DEVICE_LIST);
	put_word(iface, TL_REG_EVENT_NOTIFICATION, 1);
	put_word(iface, TL_REG_TIMEOUT, 70);
	put_word(iface, TL_REG_UPDATE, 1);
	check_event(iface_event, TL_EVENT_DEVICE_LIST, 1);
	get_string(iface, TL_REG_DEV_VENDOR, "Test");
	CHECK(IFOpenDevice(iface, "memory-camera", DEVICE_ACCESS_CONTROL, &device) == GC_ERR_SUCCESS);
	check_module_xml(device, "DevicePort", "StreamSelector");
	check_module_xml(device, "DevicePort", "DeviceDisplayName");
	get_string(device, TL_REG_DEV_DISPLAY, "Test Camera (memory-camera)");
	get_string(device, TL_REG_STREAM_ID, "0");
	CHECK(GCRegisterEvent(device, EVENT_MODULE, &device_event) == GC_ERR_SUCCESS);
	put_word(device, TL_REG_EVENT_NOTIFICATION, 1);
	CHECK(DevOpenDataStream(device, "0", &stream) == GC_ERR_SUCCESS);
	check_module_xml(stream, "StreamPort", "StreamAnnouncedBufferCount");
	check_module_xml(stream, "StreamPort", "Name=\"EventBuffersDiscarded\"");
	CHECK(DSGetNumFlows(stream, &count) == GC_ERR_SUCCESS && count == 2);
	CHECK(GCRegisterEvent(stream, EVENT_NEW_BUFFER, &event) == GC_ERR_SUCCESS);
	check_buffer_queue(stream, &event);
	CHECK(GCRegisterEvent(stream, EVENT_MODULE, &stream_event) == GC_ERR_SUCCESS);
	put_word(stream, TL_REG_EVENT_SELECTOR, TL_EVENT_TRANSFER_END);
	put_word(stream, TL_REG_EVENT_NOTIFICATION, 2);

	CHECK(DSAnnounceCompositeBuffer(stream, 2, segments, sizes, NULL, &buffer) ==
	      GC_ERR_SUCCESS);
	size = sizeof(counter);
	CHECK(GCReadPort(stream, TL_REG_STREAM_ANNOUNCED * TL_LOCAL_STRIDE, counter, &size) ==
	      GC_ERR_SUCCESS && gc_be64(counter) == 1);
	acquire(stream, event, buffer);
	check_event(stream_event, TL_EVENT_TRANSFER_END, 1);
	CHECK(!memcmp(first, container, sizeof(first)));
	CHECK(!memcmp(second, container + sizeof(first), sizeof(second)));
	CHECK(DSGetNumBufferSegments(stream, buffer, &count) == GC_ERR_SUCCESS && count == 2);
	size = sizeof(filled);
	CHECK(DSGetBufferSegmentInfo(stream, buffer, 1, SEGMENT_INFO_SIZE_FILLED, &type,
				      &filled, &size) == GC_ERR_SUCCESS && filled == sizeof(second));
	CHECK(DSRevokeBuffer(stream, buffer, NULL, NULL) == GC_ERR_SUCCESS);

	CHECK(DSAnnounceBuffer(stream, linear, sizeof(linear), NULL, &buffer) == GC_ERR_SUCCESS);
	acquire(stream, event, buffer);
	CHECK(!memcmp(linear, container, sizeof(container)));
	CHECK(DSGetNumBufferSegments(stream, buffer, &count) == GC_ERR_SUCCESS && count == 2);
	size = sizeof(base);
	CHECK(DSGetBufferSegmentInfo(stream, buffer, 1, SEGMENT_INFO_BASE, &type,
				      &base, &size) == GC_ERR_SUCCESS && base == linear + 284);
	size = sizeof(word);
	CHECK(EventGetData(stream_event, word, &size, 0) == GC_ERR_TIMEOUT);
	device_present = 0;
	CHECK(IFUpdateDeviceList(iface, NULL, 100) == GC_ERR_SUCCESS);
	check_event(device_event, TL_EVENT_DEVICE_LOST, 1);
	check_event(iface_event, TL_EVENT_DEVICE_LIST, 0);
	put_word(iface, TL_REG_EVENT_SELECTOR, TL_EVENT_INTERFACE_LOST);
	put_word(iface, TL_REG_EVENT_NOTIFICATION, 1);
	interface_present = 0;
	CHECK(TLUpdateInterfaceList(system, NULL, 100) == GC_ERR_SUCCESS);
	check_event(iface_event, TL_EVENT_INTERFACE_LOST, 1);
	size = 0;
	CHECK(EventGetData(invalidate, NULL, &size, 0) == GC_ERR_SUCCESS && !size);
	CHECK(EventGetData(invalidate, NULL, &size, 0) == GC_ERR_TIMEOUT);
	size = sizeof(counter);
	CHECK(GCReadPort(stream, TL_REG_STREAM_STARTED * TL_LOCAL_STRIDE, counter, &size) ==
	      GC_ERR_SUCCESS && gc_be64(counter) == 2);
	CHECK(TLClose(system) == GC_ERR_SUCCESS);
	CHECK(GCCloseLib() == GC_ERR_SUCCESS);
	return EXIT_SUCCESS;
}
