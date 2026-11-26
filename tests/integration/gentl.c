/* GenICam GenTL 1.6 C application against a simulated GigE camera. */
#include <GenTL.h>
#include <genicam/gendc.h>
#include <genicam/gige/camera.h>
#include <genicam/pfnc.h>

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
