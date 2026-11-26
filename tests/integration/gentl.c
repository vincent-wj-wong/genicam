/* GenICam GenTL 1.6 C application against a simulated GigE camera. */
#include <GenTL.h>
#include <genicam/gendc.h>
#include <genicam/gige/camera.h>
#include <genicam/pfnc.h>

#include "common/internal.h"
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

static const char camera_xml[] =
	"<RegisterDescription><Port Name=\"Device\"/></RegisterDescription>";

struct camera {
	struct gc_gige_server *server;
	atomic_int stop;
	unsigned int pending;
	int gendc;
	int notify;
	uint8_t image[32];
	uint8_t prefetch[176];
	uint8_t container[256];
};

static int read_prefetch(void *context, uint64_t address, void *data, size_t size)
{
	struct camera *camera = context;
	uint64_t offset = address - 0x10010U;

	if (offset >= sizeof(camera->prefetch) || size > sizeof(camera->prefetch) - offset)
		return GC_NOT_FOUND;
	memcpy(data, camera->prefetch + offset, size);
	return GC_OK;
}

static int trigger(void *context, uint64_t address, const void *data, size_t size)
{
	struct camera *camera = context;
	const uint8_t *bytes = data;

	if (address != 0x10000 || size != 4)
		return GC_NOT_FOUND;
	if (bytes[2] == 2) {
		camera->notify = 1;
		return GC_OK;
	}
	camera->pending += bytes[3];
	camera->gendc = bytes[2] != 0;
	return GC_OK;
}

static void serve(void *context)
{
	struct camera *camera = context;
	struct gc_frame frame = {
		.data = camera->image,
		.capacity = sizeof(camera->image),
		.size = sizeof(camera->image),
		.width = 8,
		.height = 4,
		.pixel_format = GC_PFNC_MONO8,
		.payload_type = GC_PAYLOAD_IMAGE,
		.timestamp = 42,
	};
	const struct gc_gendc_image_info info = { .container_id = 43 };
	struct gc_frame payload;
	size_t size;
	int rc;

	CHECK(gc_gendc_encode_image_prefetch(camera->prefetch, sizeof(camera->prefetch),
					     &frame, &info, &size) == GC_OK);
	CHECK(size == sizeof(camera->prefetch));
	while (!atomic_load(&camera->stop)) {
		rc = gc_gige_server_poll(camera->server, 10);
		CHECK(rc == GC_OK || rc == GC_TIMEOUT);
		if (camera->notify) {
			CHECK(gc_gige_server_send_event(camera->server, 0xcf51, UINT16_MAX,
							0x1234, 830, "EVT!", 4) == GC_OK);
			camera->notify = 0;
		}
		if (camera->pending) {
			payload = frame;
			if (camera->gendc) {
				CHECK(gc_gendc_encode_image(camera->container, sizeof(camera->container),
							    &frame, &info, &payload.size) == GC_OK);
				payload.data = camera->container;
				payload.capacity = sizeof(camera->container);
				payload.payload_type = GC_PAYLOAD_GENDC;
			}
			CHECK(gc_gige_server_send(camera->server, &payload) == GC_OK);
			camera->pending--;
		}
	}
}

static struct osal_endpoint receiver(PORT_HANDLE port)
{
	struct osal_endpoint endpoint = { .address = 0x7f000001 };
	uint8_t data[4];
	size_t size = sizeof(data);

	CHECK(GCReadPort(port, 0x0d00, data, &size) == GC_ERR_SUCCESS);
	endpoint.port = gc_be16(data + 2);
	CHECK(endpoint.port);
	return endpoint;
}

static void send_packet(osal_socket socket, struct osal_endpoint endpoint, uint64_t block,
			 uint8_t kind, uint8_t info, uint32_t id,
			 const void *data, size_t size)
{
	uint8_t packet[256] = { 0 };

	CHECK(size + 20 <= sizeof(packet));
	packet[4] = 0x80 | kind;
	packet[7] = info;
	gc_put_be64(packet + 8, block);
	gc_put_be32(packet + 16, id);
	memcpy(packet + 20, data, size);
	CHECK(osal_udp_send(socket, endpoint, packet, size + 20) == GC_OK);
}

static void test_chunks(DS_HANDLE stream, PORT_HANDLE port, EVENT_HANDLE event,
			 osal_socket socket)
{
	struct osal_endpoint endpoint;
	BUFFER_HANDLE buffer;
	EVENT_NEW_BUFFER_DATA value;
	SINGLE_CHUNK_DATA chunks[2];
	uint8_t data[24];
	uint8_t payload[40] = "ABCD";
	uint8_t leader[36] = { 0 };
	uint8_t trailer[16] = { 0 };
	uint8_t all_in[36 + 16 + sizeof(payload)];
	size_t count;
	size_t size;
	uint64_t layout;
	unsigned int i;

	gc_put_be32(payload + 4, 0x10);
	gc_put_be32(payload + 8, 4);
	memcpy(payload + 12, "EFGH", 4);
	gc_put_be32(payload + 16, 0x20);
	gc_put_be32(payload + 20, 4);

	CHECK(DSAnnounceBuffer(stream, data, sizeof(data), NULL, &buffer) == GC_ERR_SUCCESS);
	for (i = 0; i < 3; i++) {
		CHECK(DSQueueBuffer(stream, buffer) == GC_ERR_SUCCESS);
		CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_SUCCESS);
		endpoint = receiver(port);
		if (!i) {
			gc_put_be16(leader + 2, 4);
			gc_put_be16(trailer + 2, 4);
			gc_put_be32(trailer + 4, 24);
			send_packet(socket, endpoint, 10, 1, 0, 0, leader, 12);
			send_packet(socket, endpoint, 10, 3, 0, 1, payload, sizeof(payload));
			send_packet(socket, endpoint, 10, 2, 0, 2, trailer, 8);
		} else {
			gc_put_be16(leader + 2, i == 1 ? 0x4001 : 5);
			gc_put_be32(leader + 12, GC_PFNC_MONO8);
			gc_put_be32(leader + 16, 2);
			gc_put_be32(leader + 20, 2);
			gc_put_be16(trailer + 2, i == 1 ? 0x4001 : 5);
			gc_put_be32(trailer + 4, i == 1 ? 2 : 24);
			gc_put_be32(trailer + 8, i == 1 ? 24 : 2);
			gc_put_be32(trailer + 12, 17);
			if (i == 1) {
				send_packet(socket, endpoint, 11, 1, 0, 0, leader, sizeof(leader));
				send_packet(socket, endpoint, 11, 2, 0, 2, trailer, sizeof(trailer));
				send_packet(socket, endpoint, 11, 3, 0, 1, payload, sizeof(payload));
			} else {
				memcpy(all_in, leader, sizeof(leader));
				memcpy(all_in + sizeof(leader), trailer, sizeof(trailer));
				memcpy(all_in + sizeof(leader) + sizeof(trailer), payload, sizeof(payload));
				send_packet(socket, endpoint, 12, 4, 0, 0, all_in, sizeof(all_in));
			}
		}
		size = sizeof(value);
		CHECK(EventGetData(event, &value, &size, 1000) == GC_ERR_SUCCESS);
		CHECK(value.BufferHandle == buffer && !memcmp(data, payload, sizeof(data)));
		CHECK(DSGetBufferChunkData(stream, buffer, NULL, &count) == GC_ERR_SUCCESS &&
		      count == 2);
		count = 1;
		CHECK(DSGetBufferChunkData(stream, buffer, chunks, &count) == GC_ERR_BUFFER_TOO_SMALL &&
		      count == 1);
		count = 2;
		CHECK(DSGetBufferChunkData(stream, buffer, chunks, &count) == GC_ERR_SUCCESS);
		CHECK(chunks[0].ChunkID == 0x20 && chunks[0].ChunkOffset == 12 &&
		      chunks[0].ChunkLength == 4 && chunks[1].ChunkID == 0x10 &&
		      chunks[1].ChunkOffset == 0 && chunks[1].ChunkLength == 4);
		if (i) {
			size = sizeof(layout);
			CHECK(DSGetBufferInfo(stream, buffer, BUFFER_INFO_CHUNKLAYOUTID, NULL,
					      &layout, &size) == GC_ERR_SUCCESS && layout == 17);
		}
		CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);
	}
	CHECK(DSRevokeBuffer(stream, buffer, NULL, NULL) == GC_ERR_SUCCESS);
}

static void test_multipart(DS_HANDLE stream, PORT_HANDLE port, EVENT_HANDLE event,
			    osal_socket socket)
{
	struct osal_endpoint endpoint;
	BUFFER_HANDLE buffer;
	EVENT_NEW_BUFFER_DATA value;
	uint8_t leader[108] = { 0 };
	uint8_t trailer[36] = { 0 };
	uint8_t packet[12] = { 0 };
	uint8_t data[12];
	size_t size;
	size_t number;
	uint64_t region;
	uint32_t count;
	void *base;
	DS_BUFFER_PART_INFO_STACKED queries[] = {
		{ .iPartIndex = 0, .iInfoCmd = BUFFER_PART_INFO_HEIGHT,
		  .pBuffer = &number, .iSize = sizeof(number) },
		{ .iPartIndex = 0, .iInfoCmd = BUFFER_PART_INFO_REGION_ID,
		  .pBuffer = &region, .iSize = sizeof(region) },
		{ .iPartIndex = 1, .iInfoCmd = BUFFER_PART_INFO_BASE,
		  .pBuffer = &base, .iSize = sizeof(base) },
		{ .iPartIndex = 2, .iInfoCmd = BUFFER_PART_INFO_HEIGHT },
	};

	CHECK(DSAnnounceBuffer(stream, data, sizeof(data), NULL, &buffer) == GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffer) == GC_ERR_SUCCESS);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_SUCCESS);
	endpoint = receiver(port);
	gc_put_be16(leader + 2, 10);
	gc_put_be16(leader + 12, 1);
	gc_put_be32(leader + 16, 8);
	gc_put_be32(leader + 20, GC_PFNC_MONO8);
	gc_put_be16(leader + 34, 0x1122);
	gc_put_be32(leader + 36, 4);
	gc_put_be32(leader + 40, 2);
	gc_put_be16(leader + 60, 11);
	gc_put_be32(leader + 64, 4);

	gc_put_be16(trailer + 2, 10);
	gc_put_be16(trailer + 4, 1);
	gc_put_be32(trailer + 8, 8);
	gc_put_be32(trailer + 12, 2);
	gc_put_be16(trailer + 20, 11);
	gc_put_be32(trailer + 24, 4);

	send_packet(socket, endpoint, 12, 1, 2, 0, leader, sizeof(leader));
	send_packet(socket, endpoint, 12, 2, 0, 4, trailer, sizeof(trailer));
	packet[0] = 1;
	memcpy(packet + 8, "IJKL", 4);
	send_packet(socket, endpoint, 12, 7, 0, 3, packet, sizeof(packet));
	packet[0] = 0;
	gc_put_be32(packet + 4, 4);
	memcpy(packet + 8, "EFGH", 4);
	send_packet(socket, endpoint, 12, 7, 0, 2, packet, sizeof(packet));
	gc_put_be32(packet + 4, 0);
	memcpy(packet + 8, "ABCD", 4);
	send_packet(socket, endpoint, 12, 7, 0, 1, packet, sizeof(packet));

	size = sizeof(value);
	CHECK(EventGetData(event, &value, &size, 1000) == GC_ERR_SUCCESS);
	CHECK(value.BufferHandle == buffer && !memcmp(data, "ABCDEFGHIJKL", sizeof(data)));
	CHECK(DSGetNumBufferParts(stream, buffer, &count) == GC_ERR_SUCCESS && count == 2);
	CHECK(DSGetBufferPartInfoStacked(stream, buffer, queries,
					sizeof(queries) / sizeof(queries[0])) == GC_ERR_SUCCESS);
	CHECK(queries[0].iResult == GC_ERR_SUCCESS && number == 2);
	CHECK(queries[1].iResult == GC_ERR_SUCCESS && region == 0x1122);
	CHECK(queries[2].iResult == GC_ERR_SUCCESS && base == data + 8);
	CHECK(queries[3].iResult == GC_ERR_INVALID_INDEX);
	size = sizeof(number);
	CHECK(DSGetBufferPartInfo(stream, buffer, 1, BUFFER_PART_INFO_DATA_TYPE,
				  NULL, &number, &size) == GC_ERR_SUCCESS &&
	      number == PART_DATATYPE_JPEG);
	CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);
	CHECK(DSRevokeBuffer(stream, buffer, NULL, NULL) == GC_ERR_SUCCESS);
}

static void test_composite(DS_HANDLE stream, PORT_HANDLE port, EVENT_HANDLE event)
{
	const uint8_t start[] = { 0, 0, 1, 1 };
	uint8_t first[256];
	uint8_t second[8] = { 0x77 };
	void *segments[] = { first, second };
	size_t sizes[] = { sizeof(first) - 1, sizeof(second) };
	EVENT_NEW_BUFFER_DATA value;
	struct gc_gendc_view view;
	BUFFER_HANDLE buffer;
	void *pointer;
	uint32_t count;
	size_t size;
	size_t filled;

	CHECK(DSAnnounceCompositeBuffer(stream, 2, segments, sizes, &sizes, &buffer) ==
	      GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffer) == GC_ERR_SUCCESS);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_BUFFER_TOO_SMALL);
	CHECK(DSFlushQueue(stream, ACQ_QUEUE_ALL_DISCARD) == GC_ERR_SUCCESS);
	CHECK(DSRevokeBuffer(stream, buffer, NULL, NULL) == GC_ERR_SUCCESS);

	sizes[0]++;
	CHECK(DSAnnounceCompositeBuffer(stream, 2, segments, sizes, &sizes, &buffer) ==
	      GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffer) == GC_ERR_SUCCESS);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_SUCCESS);
	size = sizeof(start);
	CHECK(GCWritePort(port, 0x10000, start, &size) == GC_ERR_SUCCESS);
	size = sizeof(value);
	CHECK(EventGetData(event, &value, &size, 1000) == GC_ERR_SUCCESS &&
	      value.BufferHandle == buffer);
	CHECK(DSGetNumBufferSegments(stream, buffer, &count) == GC_ERR_SUCCESS && count == 2);
	size = sizeof(pointer);
	CHECK(DSGetBufferSegmentInfo(stream, buffer, 0, SEGMENT_INFO_BASE, NULL,
				      &pointer, &size) == GC_ERR_SUCCESS && pointer == first);
	size = sizeof(pointer);
	CHECK(DSGetBufferInfo(stream, buffer, BUFFER_INFO_BASE, NULL, &pointer, &size) ==
	      GC_ERR_NO_DATA);
	size = sizeof(filled);
	CHECK(DSGetBufferSegmentInfo(stream, buffer, 0, SEGMENT_INFO_SIZE_FILLED, NULL,
				      &filled, &size) == GC_ERR_SUCCESS && filled == 208);
	CHECK(gc_gendc_open(first, filled, &view) == GC_OK && view.id == 43);
	size = sizeof(filled);
	CHECK(DSGetBufferSegmentInfo(stream, buffer, 1, SEGMENT_INFO_SIZE_FILLED, NULL,
				      &filled, &size) == GC_ERR_SUCCESS && !filled && second[0] == 0x77);
	CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);
	CHECK(DSRevokeBuffer(stream, buffer, &pointer, NULL) == GC_ERR_SUCCESS && !pointer);
}

static void test_events(DEV_HANDLE device, DS_HANDLE stream, PORT_HANDLE port, EVENT_HANDLE event)
{
	const uint8_t notify[] = { 0, 0, 2, 0 };
	const uint8_t start[] = { 0, 0, 0, 1 };
	uint8_t record[540];
	char text[96];
	EVENT_HANDLE remote;
	EVENT_HANDLE errors;
	EVENT_NEW_BUFFER_DATA value;
	BUFFER_HANDLE buffer;
	INFO_DATATYPE type;
	uint64_t id;
	GC_ERROR error;
	size_t length;
	size_t size;

	CHECK(GCRegisterEvent(device, EVENT_REMOTE_DEVICE, &remote) == GC_ERR_SUCCESS);
	size = sizeof(notify);
	CHECK(GCWritePort(port, 0x10000, notify, &size) == GC_ERR_SUCCESS);
	length = sizeof(record);
	CHECK(EventGetData(remote, record, &length, 1000) == GC_ERR_SUCCESS && length == 28);
	size = sizeof(id);
	CHECK(EventGetDataInfo(remote, record, length, EVENT_DATA_NUMID, &type,
			       &id, &size) == GC_ERR_SUCCESS && id == 0xcf51);
	size = sizeof(text);
	CHECK(EventGetDataInfo(remote, record, length, EVENT_DATA_ID, &type,
			       text, &size) == GC_ERR_SUCCESS && !strcmp(text, "CF51"));
	size = sizeof(text);
	CHECK(EventGetDataInfo(remote, record, length, EVENT_DATA_VALUE, &type,
			       text, &size) == GC_ERR_SUCCESS && size == length &&
	      !memcmp(text + 24, "EVT!", 4));
	CHECK(GCUnregisterEvent(device, EVENT_REMOTE_DEVICE) == GC_ERR_SUCCESS);

	CHECK(GCRegisterEvent(stream, EVENT_ERROR, &errors) == GC_ERR_SUCCESS);
	CHECK(DSAllocAndAnnounceBuffer(stream, 4, NULL, &buffer) == GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffer) == GC_ERR_SUCCESS);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_SUCCESS);
	size = sizeof(start);
	CHECK(GCWritePort(port, 0x10000, start, &size) == GC_ERR_SUCCESS);
	length = sizeof(record);
	CHECK(EventGetData(errors, record, &length, 1000) == GC_ERR_SUCCESS);
	size = sizeof(error);
	CHECK(EventGetDataInfo(errors, record, length, EVENT_DATA_ID, &type, &error, &size) ==
	      GC_ERR_SUCCESS && error == GC_ERR_BUFFER_TOO_SMALL);
	size = sizeof(value);
	CHECK(EventGetData(event, &value, &size, 1000) == GC_ERR_SUCCESS);
	CHECK(value.BufferHandle == buffer);
	CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);
	CHECK(DSRevokeBuffer(stream, buffer, NULL, NULL) == GC_ERR_SUCCESS);
	CHECK(GCUnregisterEvent(stream, EVENT_ERROR) == GC_ERR_SUCCESS);
}

static void test_capture(IF_HANDLE iface, const uint8_t *pixels)
{
	char url[128];
	uint8_t xml[sizeof(camera_xml) - 1];
	const uint8_t start[] = { 0, 0, 0, 2 };
	const uint8_t start_gendc[] = { 0, 0, 1, 1 };
	uint8_t first[256];
	uint8_t prefetch[176];
	struct gc_gendc_view view;
	struct gc_gendc_part part;
	DEV_HANDLE device;
	DEV_HANDLE other;
	DS_HANDLE stream;
	PORT_HANDLE port;
	BUFFER_HANDLE buffers[2];
	BUFFER_HANDLE buffer;
	EVENT_HANDLE event;
	EVENT_NEW_BUFFER_DATA value;
	INFO_DATATYPE type;
	uint64_t address;
	uint64_t length;
	uint64_t ticks;
	void *data;
	void *user;
	size_t size;
	size_t result_size;
	uint32_t count;
	unsigned int i;
	osal_socket socket;
	struct osal_endpoint endpoint = { .address = 0x7f000001 };

	CHECK(IFGetNumDevices(iface, &count) == GC_ERR_SUCCESS && count);
	CHECK(IFOpenDevice(iface, "127.0.0.1", DEVICE_ACCESS_READONLY, &other) == GC_ERR_SUCCESS);
	CHECK(DevGetPort(other, &port) == GC_ERR_SUCCESS);
	size = sizeof(start);
	CHECK(GCWritePort(port, 0x10000, start, &size) == GC_ERR_ACCESS_DENIED);
	CHECK(DevClose(other) == GC_ERR_SUCCESS);
	CHECK(IFOpenDevice(iface, "127.0.0.1", DEVICE_ACCESS_EXCLUSIVE, &device) ==
	      GC_ERR_SUCCESS);
	CHECK(IFOpenDevice(iface, "127.0.0.1", DEVICE_ACCESS_READONLY, &other) ==
	      GC_ERR_ACCESS_DENIED);
	CHECK(DevGetPort(device, &port) == GC_ERR_SUCCESS);
	CHECK(GCGetNumPortURLs(port, &count) == GC_ERR_SUCCESS && count == 1);
	size = sizeof(url);
	CHECK(GCGetPortURL(port, url, &size) == GC_ERR_SUCCESS);
	CHECK(!strncmp(url, "Local:camera.xml;", 17));
	size = sizeof(address);
	CHECK(GCGetPortURLInfo(port, 0, URL_INFO_FILE_REGISTER_ADDRESS, &type,
			       &address, &size) == GC_ERR_SUCCESS);
	CHECK(type == INFO_DATATYPE_UINT64 && address);
	size = sizeof(length);
	CHECK(GCGetPortURLInfo(port, 0, URL_INFO_FILE_SIZE, &type, &length, &size) ==
	      GC_ERR_SUCCESS && length == sizeof(xml));
	size = sizeof(xml);
	CHECK(GCReadPort(port, address, xml, &size) == GC_ERR_SUCCESS);
	CHECK(!memcmp(xml, camera_xml, size));

	CHECK(DevOpenDataStream(device, "0", &stream) == GC_ERR_SUCCESS);
	CHECK(DSGetNumFlows(stream, &count) == GC_ERR_SUCCESS && count == 1);
	size = sizeof(result_size);
	CHECK(DSGetFlowInfo(stream, 0, FLOW_INFO_SIZE, &type, &result_size, &size) ==
	      GC_ERR_SUCCESS && result_size == sizeof(first));
	size = sizeof(prefetch);
	CHECK(DSGetInfo(stream, STREAM_INFO_GENDC_PREFETCH_DESCRIPTOR, &type,
			prefetch, &size) == GC_ERR_SUCCESS);
	CHECK(type == INFO_DATATYPE_BUFFER && size == sizeof(prefetch) &&
	      !memcmp(prefetch, "GNDC", 4) && prefetch[24] == 0x20);
	CHECK(DSAnnounceBuffer(stream, first, sizeof(first), &first, &buffers[0]) ==
	      GC_ERR_SUCCESS);
	CHECK(DSAnnounceBuffer(stream, first + 1, sizeof(first) - 1, NULL, &buffer) ==
	      GC_ERR_RESOURCE_IN_USE);
	CHECK(DSAllocAndAnnounceBuffer(stream, sizeof(first), &buffers, &buffers[1]) ==
	      GC_ERR_SUCCESS);
	for (i = 0; i < 2; i++)
		CHECK(DSQueueBuffer(stream, buffers[i]) == GC_ERR_SUCCESS);
	CHECK(DSQueueBuffer(stream, buffers[0]) == GC_ERR_RESOURCE_IN_USE);
	CHECK(GCRegisterEvent(stream, EVENT_NEW_BUFFER, &event) == GC_ERR_SUCCESS);
	CHECK(EventKill(event) == GC_ERR_SUCCESS);
	size = sizeof(value);
	CHECK(EventGetData(event, &value, &size, 0) == GC_ERR_ABORT);
	CHECK(EventGetData(event, &value, &size, 0) == GC_ERR_TIMEOUT);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 2) == GC_ERR_SUCCESS);
	size = sizeof(start);
	CHECK(GCWritePort(port, 0x10000, start, &size) == GC_ERR_SUCCESS);

	for (i = 0; i < 2; i++) {
		size = sizeof(value);
		CHECK(EventGetData(event, &value, &size, 1000) == GC_ERR_SUCCESS);
		CHECK(value.BufferHandle == buffers[i]);
		CHECK(value.pUserPointer == (i ? (void *)&buffers : (void *)&first));
		size = sizeof(data);
		CHECK(EventGetDataInfo(event, &value, sizeof(value), EVENT_DATA_ID, &type,
				       &data, &size) == GC_ERR_SUCCESS && data == buffers[i]);
		size = sizeof(data);
		CHECK(EventGetDataInfo(event, &value, sizeof(value), EVENT_DATA_VALUE, &type,
				       &data, &size) == GC_ERR_SUCCESS && data == value.pUserPointer);
		size = sizeof(data);
		CHECK(DSGetBufferInfo(stream, value.BufferHandle, BUFFER_INFO_BASE, &type,
				      &data, &size) == GC_ERR_SUCCESS);
		CHECK(type == INFO_DATATYPE_PTR && !memcmp(data, pixels, 32));
		size = sizeof(ticks);
		CHECK(DSGetBufferInfo(stream, value.BufferHandle, BUFFER_INFO_TIMESTAMP_NS, &type,
				      &ticks, &size) == GC_ERR_SUCCESS && ticks == 42000);
	}
	CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);

	CHECK(DSQueueBuffer(stream, buffers[0]) == GC_ERR_SUCCESS);
	CHECK(DSStartAcquisition(stream, ACQ_START_FLAGS_DEFAULT, 1) == GC_ERR_SUCCESS);
	size = sizeof(start_gendc);
	CHECK(GCWritePort(port, 0x10000, start_gendc, &size) == GC_ERR_SUCCESS);
	size = sizeof(value);
	CHECK(EventGetData(event, &value, &size, 1000) == GC_ERR_SUCCESS);
	CHECK(value.BufferHandle == buffers[0]);
	size = sizeof(result_size);
	CHECK(DSGetBufferInfo(stream, buffers[0], BUFFER_INFO_PAYLOADTYPE, &type,
			      &result_size, &size) == GC_ERR_SUCCESS);
	CHECK(type == INFO_DATATYPE_SIZET && result_size == PAYLOAD_TYPE_GENDC);
	size = sizeof(result_size);
	CHECK(DSGetBufferInfo(stream, buffers[0], BUFFER_INFO_SIZE_FILLED, &type,
			      &result_size, &size) == GC_ERR_SUCCESS);
	CHECK(gc_gendc_open(first, result_size, &view) == GC_OK && view.id == 43);
	CHECK(gc_gendc_get_part(&view, 0, 0, &part) == GC_OK && part.size == 32);
	CHECK(!memcmp(part.data, pixels, part.size));
	CHECK(DSStopAcquisition(stream, ACQ_STOP_FLAGS_DEFAULT) == GC_ERR_SUCCESS);
	CHECK(DSRevokeBuffer(stream, buffers[0], &data, &user) == GC_ERR_SUCCESS);
	CHECK(data == first && user == &first);
	CHECK(DSRevokeBuffer(stream, buffers[1], &data, &user) == GC_ERR_SUCCESS);
	CHECK(!data && user == &buffers);
	CHECK(osal_udp_open(endpoint, 0, 0, &socket) == GC_OK);
	test_chunks(stream, port, event, socket);
	test_multipart(stream, port, event, socket);
	osal_udp_close(socket);
	test_composite(stream, port, event);
	test_events(device, stream, port, event);
	CHECK(DevClose(device) == GC_ERR_SUCCESS);
}

int main(void)
{
	struct camera camera = { 0 };
	struct gc_gige_server_config config = {
		.address = "127.0.0.1",
		.netmask = "255.0.0.0",
		.broadcast_discovery = 1,
		.model = "GenTL integration camera",
		.serial = "GENTL-TEST",
		.xml = camera_xml,
		.xml_size = sizeof(camera_xml) - 1,
		.context = &camera,
		.read = read_prefetch,
		.write = trigger,
		.timestamp_hz = 1000000,
		.gendc_max_size = sizeof(camera.container),
		.gendc_descriptor_address = 0x10010,
		.gendc_descriptor_size = sizeof(camera.prefetch),
		.enable_events = 1,
	};
	char path[4096];
	struct osal_thread *thread;
	TL_HANDLE system;
	TL_HANDLE other;
	IF_HANDLE iface;
	size_t size;
	size_t i;

	for (i = 0; i < sizeof(camera.image); i++)
		camera.image[i] = (uint8_t)(i * 7);
	CHECK(gc_gige_server_open(&config, &camera.server) == GC_OK);
	thread = osal_thread_create(serve, &camera);
	CHECK(thread);

	CHECK(TLOpen(&system) == GC_ERR_NOT_INITIALIZED);
	CHECK(GCInitLib() == GC_ERR_SUCCESS);
	CHECK(GCInitLib() == GC_ERR_RESOURCE_IN_USE);
	size = sizeof(path);
	CHECK(GCGetInfo(TL_INFO_PATHNAME, NULL, path, &size) == GC_ERR_SUCCESS);
	CHECK(path[0] == '/' && strstr(path, "genicam-gentl.cti"));
	CHECK(TLOpen(&system) == GC_ERR_SUCCESS);
	CHECK(TLOpen(&other) == GC_ERR_RESOURCE_IN_USE);
	CHECK(TLUpdateInterfaceList(system, NULL, 200) == GC_ERR_SUCCESS);
	CHECK(TLOpenInterface(system, "127.0.0.1", &iface) == GC_ERR_SUCCESS);
	CHECK(IFUpdateDeviceList(iface, NULL, 150) == GC_ERR_SUCCESS);
	test_capture(iface, camera.image);
	CHECK(TLClose(system) == GC_ERR_SUCCESS);
	CHECK(GCCloseLib() == GC_ERR_SUCCESS);

	atomic_store(&camera.stop, 1);
	osal_thread_join(thread);
	gc_gige_server_close(camera.server);
	return EXIT_SUCCESS;
}
