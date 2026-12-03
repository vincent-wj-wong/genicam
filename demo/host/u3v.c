/* USB3 Vision 1.x enumeration and image acquisition over libusb. */
#include <genicam/u3v/host.h>
#include <genicam/sfnc.h>

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int list_devices(void)
{
	struct gc_u3v_device_info devices[32];
	size_t count;
	size_t i;
	int rc;

	rc = gc_u3v_discover(devices, 32, &count);
	if (rc && rc != GC_BUFFER_SMALL)
		return rc;
	for (i = 0; i < count; i++) {
		printf("%s %04x:%04x %u Mbit/s %s %s [%s]\n", devices[i].id,
		       (unsigned int)devices[i].vendor_id, (unsigned int)devices[i].product_id,
		       devices[i].speed_mbps, devices[i].manufacturer, devices[i].model,
		       devices[i].serial);
	}
	return count ? GC_OK : GC_NOT_FOUND;
}

static int capture(const char *id, unsigned long count)
{
	struct gc_device *device = NULL;
	struct gc_nodemap *map = NULL;
	struct gc_stream *stream = NULL;
	struct gc_frame frame = { 0 };
	int64_t payload;
	double exposure;
	int acquiring = 0;
	unsigned long i;
	uint64_t checksum;
	size_t j;
	int rc;

	rc = gc_u3v_open(id, &device);
	if (!rc)
		rc = gc_nodemap_open(device, &map);
	if (!rc)
		rc = gc_feature_get_integer(map, GC_SFNC_PAYLOAD_SIZE, &payload);
	if (!rc && (payload <= 0 || payload > 256 * 1024 * 1024))
		rc = GC_INVALID;
	if (!rc) {
		frame.capacity = (size_t)payload;
		frame.data = malloc(frame.capacity);
		if (!frame.data)
			rc = GC_NOMEM;
	}
	if (rc)
		goto out;
	rc = gc_feature_get_float(map, GC_SFNC_EXPOSURE_TIME, &exposure);
	if (!rc)
		printf("Exposure %.2f us\n", exposure);
	rc = gc_stream_open(device, &stream);
	if (!rc)
		rc = gc_stream_start(stream);
	if (!rc)
		rc = gc_feature_execute(map, GC_SFNC_ACQUISITION_START);
	if (rc)
		goto out;
	acquiring = 1;
	for (i = 0; i < count; i++) {
		rc = gc_stream_receive(stream, &frame, 2000);
		if (rc)
			break;
		checksum = 0;
		for (j = 0; j < frame.size; j++)
			checksum += ((const uint8_t *)frame.data)[j];
		printf("Frame %" PRIu64 " %" PRIu32 "x%" PRIu32 " %zu bytes checksum %" PRIu64 "\n",
		       frame.block_id, frame.width, frame.height, frame.size, checksum);
	}
out:
	if (acquiring)
		gc_feature_execute(map, GC_SFNC_ACQUISITION_STOP);
	gc_stream_close(stream);
	gc_nodemap_close(map);
	gc_device_close(device);
	free(frame.data);
	return rc;
}

int main(int argc, char **argv)
{
	unsigned long count = 10;
	char *end;
	int rc;

	if (argc == 1 || (argc == 2 && !strcmp(argv[1], "--list"))) {
		rc = list_devices();
	} else if (argc <= 4 && !strcmp(argv[1], "--capture")) {
		if (argc == 4) {
			errno = 0;
			count = strtoul(argv[3], &end, 10);
			if (errno || !count || *end || count > 1000000)
				return EXIT_FAILURE;
		}
		rc = capture(argc >= 3 ? argv[2] : NULL, count);
	} else {
		fprintf(stderr, "Usage: %s [--list | --capture [DEVICE_ID [COUNT]]]\n", argv[0]);
		return EXIT_FAILURE;
	}
	if (rc)
		fprintf(stderr, "%s\n", gc_status_string(rc));
	return rc ? EXIT_FAILURE : EXIT_SUCCESS;
}
