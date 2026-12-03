/* GenICam GenTL 1.6 Consumer using the SDK's Producer. */
#include <stdint.h>

#define GC_USER_DEFINED_TYPES
typedef uint8_t bool8_t;
#include <GenTL.h>

#include <genicam/sfnc.h>

#include "host/internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DISCOVERY_TIMEOUT 200
#define ID_SIZE 256

static int port_read(void *context, uint64_t address, void *data, size_t size)
{
	size_t bytes = size;
	GC_ERROR rc = GCReadPort(context, address, data, &bytes);

	if (rc == GC_ERR_INVALID_ADDRESS)
		return GC_NOT_FOUND;
	return !rc && bytes == size ? GC_OK : GC_IO;
}

static int port_write(void *context, uint64_t address, const void *data, size_t size)
{
	size_t bytes = size;
	GC_ERROR rc = GCWritePort(context, address, data, &bytes);

	if (rc == GC_ERR_ACCESS_DENIED)
		return GC_ACCESS;
	return !rc && bytes == size ? GC_OK : GC_IO;
}

static const struct gc_device_ops port_ops = {
	.read = port_read,
	.write = port_write,
};

static int open_nodemap(struct gc_device *port, struct gc_nodemap **map)
{
	uint64_t address, length;
	size_t size = sizeof(address);
	void *xml;
	int rc;

	if (GCGetPortURLInfo(port->context, 0, URL_INFO_FILE_REGISTER_ADDRESS, NULL,
			     &address, &size))
		return GC_UNSUPPORTED;
	size = sizeof(length);
	if (GCGetPortURLInfo(port->context, 0, URL_INFO_FILE_SIZE, NULL, &length, &size) ||
	    !length || length > GC_MAX_XML_SIZE)
		return GC_INVALID;
	xml = malloc((size_t)length);
	if (!xml)
		return GC_NOMEM;
	rc = port_read(port->context, address, xml, (size_t)length);
	if (!rc)
		rc = gc_nodemap_open_xml(port, xml, (size_t)length, map);
	free(xml);
	return rc;
}

static GC_ERROR select_device(TL_HANDLE system, const char *interface_id,
			       const char *device_id, DEV_HANDLE *device)
{
	char id[ID_SIZE];
	uint32_t interfaces, devices;
	IF_HANDLE iface;
	size_t size;
	uint32_t i, j;
	GC_ERROR rc;

	rc = TLUpdateInterfaceList(system, NULL, DISCOVERY_TIMEOUT);
	if (!rc)
		rc = TLGetNumInterfaces(system, &interfaces);
	if (rc)
		return rc;
	for (i = 0; i < interfaces; i++) {
		size = sizeof(id);
		rc = TLGetInterfaceID(system, i, id, &size);
		if (rc || (interface_id && strcmp(id, interface_id)))
			continue;
		rc = TLOpenInterface(system, id, &iface);
		if (rc)
			continue;
		rc = IFUpdateDeviceList(iface, NULL, DISCOVERY_TIMEOUT);
		if (!rc)
			rc = IFGetNumDevices(iface, &devices);
		if (rc) {
			IFClose(iface);
			if (interface_id)
				return rc;
			continue;
		}
		for (j = 0; j < devices; j++) {
			size = sizeof(id);
			rc = IFGetDeviceID(iface, j, id, &size);
			if (rc || (device_id && strcmp(id, device_id)))
				continue;
			rc = IFOpenDevice(iface, id, DEVICE_ACCESS_CONTROL, device);
			if (!rc) {
				printf("Device: %s\n", id);
				return GC_ERR_SUCCESS;
			}
			if (device_id) {
				IFClose(iface);
				return rc;
			}
		}
		IFClose(iface);
	}
	return GC_ERR_INVALID_ID;
}

static GC_ERROR start_stream(DEV_HANDLE device, size_t capacity, DS_HANDLE *stream,
			      EVENT_HANDLE *event)
{
	char id[ID_SIZE];
	BUFFER_HANDLE buffer;
	size_t size = sizeof(id);
	GC_ERROR rc;

	rc = DevGetDataStreamID(device, 0, id, &size);
	if (!rc)
		rc = DevOpenDataStream(device, id, stream);
	if (!rc)
		rc = GCRegisterEvent(*stream, EVENT_NEW_BUFFER, event);
	if (!rc)
		rc = DSAllocAndAnnounceBuffer(*stream, capacity, NULL, &buffer);
	if (!rc)
		rc = DSQueueBuffer(*stream, buffer);
	if (!rc)
		rc = DSStartAcquisition(*stream, ACQ_START_FLAGS_DEFAULT, 1);
	return rc;
}

static GC_ERROR read_frame(DS_HANDLE stream, EVENT_HANDLE event)
{
	EVENT_NEW_BUFFER_DATA buffer;
	size_t width, height, filled;
	bool8_t incomplete;
	size_t size = sizeof(buffer);
	GC_ERROR rc;

	rc = EventGetData(event, &buffer, &size, 3000);
	if (rc)
		return rc;
	size = sizeof(incomplete);
	rc = DSGetBufferInfo(stream, buffer.BufferHandle, BUFFER_INFO_IS_INCOMPLETE,
			     NULL, &incomplete, &size);
	if (rc || incomplete)
		return rc ? rc : GC_ERR_IO;
	size = sizeof(filled);
	rc = DSGetBufferInfo(stream, buffer.BufferHandle, BUFFER_INFO_SIZE_FILLED,
			     NULL, &filled, &size);
	size = sizeof(width);
	if (!rc)
		rc = DSGetBufferInfo(stream, buffer.BufferHandle, BUFFER_INFO_WIDTH,
				     NULL, &width, &size);
	size = sizeof(height);
	if (!rc)
		rc = DSGetBufferInfo(stream, buffer.BufferHandle, BUFFER_INFO_HEIGHT,
				     NULL, &height, &size);
	if (!rc)
		printf("Frame: %zu x %zu, %zu bytes\n", width, height, filled);
	return rc;
}

static int capture(DEV_HANDLE device, double exposure)
{
	struct gc_device port = { .ops = &port_ops };
	struct gc_nodemap *map;
	DS_HANDLE stream = NULL;
	EVENT_HANDLE event;
	const char *feature = GC_SFNC_EXPOSURE_TIME;
	int64_t payload;
	int started = 0;
	int status = GC_OK;
	GC_ERROR rc;
	GC_ERROR cleanup;

	rc = DevGetPort(device, &port.context);
	if (rc)
		goto out;
	status = open_nodemap(&port, &map);
	if (status)
		goto out;
	if (exposure > 0) {
		status = gc_feature_set_float(map, feature, exposure);
		if (status == GC_NOT_FOUND) {
			feature = "ExposureTimeAbs";
			status = gc_feature_set_float(map, feature, exposure);
		}
		if (status)
			goto close_map;
	}
	if (!gc_feature_get_float(map, feature, &exposure))
		printf("ExposureTime: %.3f us\n", exposure);
	status = gc_feature_get_integer(map, GC_SFNC_PAYLOAD_SIZE, &payload);
	if (status || payload <= 0 || payload > GC_IMAGE_LIMIT) {
		if (!status)
			status = GC_INVALID;
		goto close_map;
	}
	rc = start_stream(device, (size_t)payload, &stream, &event);
	if (rc)
		goto close_map;
	status = gc_feature_execute(map, GC_SFNC_ACQUISITION_START);
	if (status)
		goto close_map;
	started = 1;
	rc = read_frame(stream, event);

close_map:
	if (started)
		status = gc_feature_execute(map, GC_SFNC_ACQUISITION_STOP);
	gc_nodemap_close(map);
	if (stream) {
		cleanup = DSClose(stream);
		if (!rc)
			rc = cleanup;
	}
out:
	if (rc)
		fprintf(stderr, "GenTL error %d\n", (int)rc);
	if (status)
		fprintf(stderr, "Camera features: %s\n", gc_status_string(status));
	return rc || status ? EXIT_FAILURE : EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
	TL_HANDLE system = NULL;
	DEV_HANDLE device;
	GC_ERROR rc;
	char *end;
	double exposure = 0;
	int result = EXIT_FAILURE;

	if (argc > 4) {
		fprintf(stderr, "Usage: %s [interface-id [device-id [exposure-us]]]\n", argv[0]);
		return EXIT_FAILURE;
	}
	if (argc == 4) {
		exposure = strtod(argv[3], &end);
		if (*end || !isfinite(exposure) || exposure <= 0) {
			fprintf(stderr, "Exposure must be a positive number in microseconds\n");
			return EXIT_FAILURE;
		}
	}
	rc = GCInitLib();
	if (rc) {
		fprintf(stderr, "GenTL initialization error %d\n", (int)rc);
		return EXIT_FAILURE;
	}
	rc = TLOpen(&system);
	if (!rc)
		rc = select_device(system, argc > 1 ? argv[1] : NULL, argc > 2 ? argv[2] : NULL,
				    &device);
	if (!rc)
		result = capture(device, exposure);
	else
		fprintf(stderr, "GenTL discovery error %d\n", (int)rc);
	if (system && TLClose(system))
		result = EXIT_FAILURE;
	if (GCCloseLib())
		result = EXIT_FAILURE;
	return result;
}
