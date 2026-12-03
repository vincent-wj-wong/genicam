/* Synthetic USB3 Vision 1.x camera for a configured FunctionFS gadget. */
#include <genicam/pfnc.h>
#include <genicam/u3v/camera.h>

#include "common/internal.h"
#include "osal/osal.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH		320
#define HEIGHT		240
#define PAYLOAD		(WIDTH * HEIGHT)
#define REG_ACQUIRE	0x10000
#define REG_EXPOSURE	0x10004

struct demo_camera {
	uint8_t pixels[PAYLOAD];
	uint32_t exposure;
	unsigned int phase;
	int acquiring;
};

static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
	(void)signal_number;
	stopping = 1;
}

static int camera_read(void *context, uint64_t address, void *data, size_t size)
{
	struct demo_camera *demo = context;

	if (address != REG_EXPOSURE || size != 4)
		return GC_NOT_FOUND;
	gc_put_le32(data, demo->exposure);
	return GC_OK;
}

static int camera_write(void *context, uint64_t address, const void *data, size_t size)
{
	struct demo_camera *demo = context;
	uint32_t value;
	float exposure;

	if (size != 4)
		return GC_INVALID;
	value = gc_le32(data);
	if (address == REG_ACQUIRE) {
		if (value > 1)
			return GC_INVALID;
		demo->acquiring = value != 0;
	} else if (address == REG_EXPOSURE) {
		memcpy(&exposure, &value, sizeof(value));
		if (!(exposure >= 1 && exposure <= 100000))
			return GC_INVALID;
		demo->exposure = value;
	} else {
		return GC_NOT_FOUND;
	}
	return GC_OK;
}

static uint8_t *read_xml(const char *path, size_t *size)
{
	FILE *file = fopen(path, "rb");
	uint8_t *bytes = NULL;
	long length;

	if (!file)
		return NULL;
	if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
	    length > GC_MAX_XML_SIZE || fseek(file, 0, SEEK_SET))
		goto out;
	bytes = malloc((size_t)length);
	if (!bytes)
		goto out;
	*size = (size_t)length;
	if (fread(bytes, 1, *size, file) != *size) {
		free(bytes);
		bytes = NULL;
	}
out:
	fclose(file);
	return bytes;
}

static void done(void *context, const struct gc_frame *frame, int status)
{
	struct demo_camera *demo = context;

	(void)frame;
	if (status == GC_STOPPED)
		demo->acquiring = 0;
}

static int run(struct gc_camera *camera, struct demo_camera *demo)
{
	struct gc_frame frame = {
		.data = demo->pixels, .size = PAYLOAD, .capacity = PAYLOAD,
		.width = WIDTH, .height = HEIGHT, .pixel_format = GC_PFNC_MONO8,
		.payload_type = GC_PAYLOAD_IMAGE,
	};
	uint64_t next = 0;
	uint64_t now;
	unsigned int delay;
	unsigned int x;
	unsigned int y;
	int rc;

	while (!stopping) {
		now = osal_monotonic_us();
		delay = 1000;
		if (demo->acquiring)
			delay = now < next ? (unsigned int)((next - now + 999) / 1000) : 0;
		rc = gc_camera_poll(camera, delay);
		if (rc && rc != GC_TIMEOUT)
			return rc;
		frame.timestamp = osal_monotonic_us();
		if (!demo->acquiring || frame.timestamp < next)
			continue;
		for (y = 0; y < HEIGHT; y++) {
			for (x = 0; x < WIDTH; x++)
				demo->pixels[y * WIDTH + x] = (uint8_t)(x + y + demo->phase);
		}
		demo->phase++;
		next = frame.timestamp + 50000;
		rc = gc_camera_submit_frame(camera, &frame, done, demo);
		if (rc)
			return rc;
	}
	return GC_OK;
}

int main(int argc, char **argv)
{
	static struct demo_camera demo;
	const float initial_exposure = 1000;
	struct gc_camera_config config = {
		.manufacturer = "GenICam", .model = "U3VDemo", .serial = "U3V-DEMO-001",
		.read = camera_read, .write = camera_write, .context = &demo,
		.timestamp_hz = 1000000,
	};
	struct gc_u3v_camera_options options = { .payload_size = PAYLOAD };
	struct gc_camera *camera = NULL;
	uint8_t *xml;
	int rc;

	if (argc != 3) {
		fprintf(stderr, "Usage: %s FUNCTIONFS_DIRECTORY XML_FILE\n", argv[0]);
		return EXIT_FAILURE;
	}
	options.functionfs = argv[1];
	xml = read_xml(argv[2], &config.xml_size);
	if (!xml) {
		fprintf(stderr, "Could not load %s\n", argv[2]);
		return EXIT_FAILURE;
	}
	config.xml = xml;
	memcpy(&demo.exposure, &initial_exposure, sizeof(demo.exposure));
	signal(SIGINT, stop);
	signal(SIGTERM, stop);
	rc = gc_u3v_camera_open(&config, &options, 1, &camera);
	if (!rc) {
		puts("USB3 Vision FunctionFS ready");
		fflush(stdout);
		rc = run(camera, &demo);
	}
	gc_camera_close(camera);
	free(xml);
	if (rc)
		fprintf(stderr, "%s\n", gc_status_string(rc));
	return rc ? EXIT_FAILURE : EXIT_SUCCESS;
}
