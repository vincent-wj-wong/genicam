#include <genicam/gendc.h>
#include <genicam/gige/host.h>
#include <genicam/pfnc.h>
#include <genicam/sfnc.h>

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CAPTURE (64U * 1024U * 1024U)
#define MAX_DEVICES 32

static int discover(const struct gc_gige_options *options,
		    struct gc_gige_device_info *devices, size_t capacity,
		    size_t *count)
{
	size_t i;
	int rc;

	rc = gc_gige_discover(options, devices, capacity, count);
	if (rc && rc != GC_BUFFER_SMALL)
		return rc;
	for (i = 0; i < *count; i++) {
		printf("%s:%u on %s  %s %s [%s]\n", devices[i].address,
		       (unsigned int)devices[i].port, devices[i].interface,
		       devices[i].manufacturer, devices[i].model,
		       devices[i].serial);
	}
	return *count ? GC_OK : GC_NOT_FOUND;
}

static int save_pgm(const char *path, const struct gc_frame *frame)
{
	FILE *file;
	uint32_t row;
	int rc = GC_OK;

	if (frame->pixel_format != GC_PFNC_MONO8)
		return GC_UNSUPPORTED;
	file = fopen(path, "wb");
	if (!file)
		return GC_IO;
	if (fprintf(file, "P5\n%" PRIu32 " %" PRIu32 "\n255\n",
		    frame->width, frame->height) < 0)
		rc = GC_IO;
	for (row = 0; !rc && row < frame->height; row++) {
		const uint8_t *start = (const uint8_t *)frame->data + row * frame->stride;

		if (fwrite(start, 1, frame->width, file) != frame->width)
			rc = GC_IO;
	}
	if (fclose(file) && !rc)
		rc = GC_IO;
	return rc;
}

static int frame_image(const struct gc_frame *frame, struct gc_frame *image)
{
	struct gc_gendc_view view;
	struct gc_gendc_component component;
	struct gc_gendc_part part;
	size_t stride;
	uint32_t i;
	uint16_t j;
	int rc;

	*image = *frame;
	if (frame->payload_type == GC_PAYLOAD_IMAGE)
		return GC_OK;
	rc = gc_gendc_open(frame->data, frame->size, &view);
	if (rc)
		return rc;
	printf("GenDC %" PRIu64 "  %" PRIu32 " components  %zu bytes\n",
	       view.id, view.component_count, view.size);
	for (i = 0; i < view.component_count; i++) {
		rc = gc_gendc_get_component(&view, i, &component);
		if (rc)
			return rc;
		if (component.invalid)
			continue;
		for (j = 0; j < component.part_count; j++) {
			rc = gc_gendc_get_part(&view, i, j, &part);
			if (rc)
				return rc;
			if (part.type != GC_GENDC_IMAGE ||
			    gc_pfnc_row_size(part.format, part.width, &stride))
				continue;
			image->data = (void *)part.data;
			image->size = part.size;
			image->width = part.width;
			image->height = part.height;
			image->pixel_format = part.format;
			image->stride = stride + part.x_padding;
			return GC_OK;
		}
	}
	return GC_NOT_FOUND;
}

static int capture(struct gc_gige_options *options, unsigned int frames,
		    const char *path)
{
	struct gc_gige_device_info devices[MAX_DEVICES];
	struct gc_device *device = NULL;
	struct gc_nodemap *map = NULL;
	struct gc_stream *stream = NULL;
	struct gc_stream_queue *queue = NULL;
	struct gc_frame frame = { 0 };
	struct gc_frame image = { 0 };
	struct gc_stream_stats stats;
	const char *exposure_name = GC_SFNC_EXPOSURE_TIME;
	const char *format;
	char pixel[32];
	char previous_mode[32];
	double exposure;
	int64_t payload;
	size_t count;
	unsigned int i;
	int rc;
	int cleanup_rc;
	int acquiring = 0;
	int restore_mode = 0;

	rc = discover(options, devices, MAX_DEVICES, &count);
	if (rc)
		goto out;
	options->interface = devices[0].interface;
	rc = gc_gige_open(options, &device);
	if (rc)
		goto out;
	rc = gc_nodemap_open(device, &map);
	if (rc)
		goto out;
	if (options->enable_gendc) {
		rc = gc_feature_get_string(map, GC_SFNC_GENDC_STREAMING_MODE,
					    previous_mode, sizeof(previous_mode));
		if (!rc && strcmp(previous_mode, "On")) {
			rc = gc_feature_set_string(map, GC_SFNC_GENDC_STREAMING_MODE, "On");
			restore_mode = !rc;
		}
		if (rc && rc != GC_NOT_FOUND)
			goto out;
	}

	rc = gc_feature_set_float(map, exposure_name, 2000.0);
	if (rc == GC_NOT_FOUND) {
		exposure_name = "ExposureTimeAbs";
		rc = gc_feature_set_float(map, exposure_name, 2000.0);
	}
	if (!rc)
		rc = gc_feature_get_float(map, exposure_name, &exposure);
	if (!rc)
		rc = gc_feature_get_string(map, GC_SFNC_PIXEL_FORMAT, pixel, sizeof(pixel));
	if (!rc)
		rc = gc_feature_get_integer(map, GC_SFNC_PAYLOAD_SIZE, &payload);
	if (rc)
		goto out;
	if (payload <= 0 || payload > MAX_CAPTURE) {
		rc = GC_INVALID;
		goto out;
	}
	printf("ExposureTime %.1f us, PixelFormat %s, PayloadSize %" PRId64 "\n",
	       exposure, pixel, payload);

	frame.capacity = (size_t)payload;
	frame.data = malloc(frame.capacity);
	if (!frame.data) {
		rc = GC_NOMEM;
		goto out;
	}
	rc = gc_stream_open(device, &stream);
	if (!rc)
		rc = gc_stream_queue_open(stream, 1, &queue);
	if (!rc)
		rc = gc_stream_queue_push(queue, frame.data, frame.capacity);
	if (!rc)
		rc = gc_stream_start(stream);
	if (!rc)
		rc = gc_feature_execute(map, GC_SFNC_ACQUISITION_START);
	if (rc)
		goto out;
	acquiring = 1;

	for (i = 0; i < frames; i++) {
		rc = gc_stream_queue_receive(queue, &frame, 2000);
		if (rc)
			goto out;
		rc = frame_image(&frame, &image);
		if (rc)
			goto out;
		format = gc_pfnc_name(image.pixel_format);
		printf("Frame %" PRIu64 "  %" PRIu32 "x%" PRIu32
		       "  %s  %zu bytes  ticks=%" PRIu64 "  rate=%" PRIu64 " Hz\n",
		       frame.block_id, image.width, image.height,
		       format ? format : "unknown", image.size,
		       frame.timestamp, frame.timestamp_hz);
		if (i + 1 < frames) {
			rc = gc_stream_queue_push(queue, frame.data, frame.capacity);
			if (rc)
				goto out;
		}
	}
	if (path) {
		rc = save_pgm(path, &image);
		if (rc)
			goto out;
	}
	rc = gc_stream_get_stats(stream, &stats);
	if (!rc)
		printf("Completed %" PRIu64 ", incomplete %" PRIu64 "\n",
		       stats.completed, stats.incomplete);
out:
	if (acquiring) {
		cleanup_rc = gc_feature_execute(map, GC_SFNC_ACQUISITION_STOP);
		if (!rc)
			rc = cleanup_rc;
	}
	if (stream) {
		cleanup_rc = gc_stream_stop(stream);
		if (!rc)
			rc = cleanup_rc;
	}
	if (restore_mode) {
		cleanup_rc = gc_feature_set_string(map, GC_SFNC_GENDC_STREAMING_MODE, previous_mode);
		if (!rc)
			rc = cleanup_rc;
	}
	gc_stream_queue_close(queue);
	gc_stream_close(stream);
	free(frame.data);
	gc_nodemap_close(map);
	gc_device_close(device);
	return rc;
}

static unsigned long parse_number(const char *arg, unsigned long max)
{
	char *end;
	unsigned long value;

	errno = 0;
	value = strtoul(arg, &end, 10);
	return errno || end == arg || *end || value > max ? 0 : value;
}

static int print_feature(struct gc_nodemap *map, const char *name)
{
	enum gc_feature_type type;
	char text[4097];
	int64_t integer;
	double decimal;
	size_t size;
	size_t i;
	int rc;

	rc = gc_feature_get_type(map, name, &type);
	if (rc)
		return rc;
	switch (type) {
	case GC_FEATURE_INTEGER:
		rc = gc_feature_get_integer(map, name, &integer);
		if (!rc)
			printf("%s = %" PRId64 "\n", name, integer);
		return rc;
	case GC_FEATURE_BOOLEAN:
		rc = gc_feature_get_integer(map, name, &integer);
		if (!rc)
			printf("%s = %s\n", name, integer ? "true" : "false");
		return rc;
	case GC_FEATURE_FLOAT:
		rc = gc_feature_get_float(map, name, &decimal);
		if (!rc)
			printf("%s = %.17g\n", name, decimal);
		return rc;
	case GC_FEATURE_ENUMERATION:
	case GC_FEATURE_STRING:
		rc = gc_feature_get_string(map, name, text, sizeof(text));
		if (!rc)
			printf("%s = %s\n", name, text);
		return rc;
	case GC_FEATURE_REGISTER:
		size = sizeof(text);
		rc = gc_feature_get_register(map, name, text, &size);
		if (!rc) {
			printf("%s (%zu bytes) =", name, size);
			for (i = 0; i < size; i++)
				printf(" %02x", (unsigned int)(unsigned char)text[i]);
			printf("\n");
		}
		return rc;
	default:
		return GC_UNSUPPORTED;
	}
}

static void list_features(struct gc_nodemap *map)
{
	static const char *const types[] = {
		[GC_FEATURE_INTEGER] = "integer",
		[GC_FEATURE_FLOAT] = "float",
		[GC_FEATURE_BOOLEAN] = "boolean",
		[GC_FEATURE_ENUMERATION] = "enumeration",
		[GC_FEATURE_STRING] = "string",
		[GC_FEATURE_COMMAND] = "command",
		[GC_FEATURE_REGISTER] = "register",
	};
	enum gc_feature_type type;
	const char *name;
	size_t i;

	for (i = 0; i < gc_nodemap_count(map); i++) {
		name = gc_nodemap_name(map, i);
		if (gc_feature_get_type(map, name, &type) == GC_OK)
			printf("%-26s %s\n", name, types[type]);
	}
}

static int inspect(const struct gc_gige_options *options, const char *name)
{
	struct gc_device *device = NULL;
	struct gc_nodemap *map = NULL;
	int rc;

	rc = gc_gige_open(options, &device);
	if (!rc)
		rc = gc_nodemap_open(device, &map);
	if (!rc) {
		if (name)
			rc = print_feature(map, name);
		else
			list_features(map);
	}
	gc_nodemap_close(map);
	gc_device_close(device);
	return rc;
}

int main(int argc, char **argv)
{
	struct gc_gige_device_info devices[MAX_DEVICES];
	struct gc_gige_options options = { 0 };
	unsigned long frames = 5;
	unsigned long port;
	const char *feature;
	size_t count;
	int required;
	int first = 1;
	int rc;

	if (argc > 1 && !strcmp(argv[1], "--discover")) {
		if (argc > 3)
			goto usage;
		if (argc == 3)
			options.interface = argv[2];
		rc = discover(&options, devices, MAX_DEVICES, &count);
	} else if (argc > 1 && (!strcmp(argv[1], "--get") ||
			       !strcmp(argv[1], "--list"))) {
		required = !strcmp(argv[1], "--get") ? 4 : 3;
		if (argc < required || argc > required + 1)
			goto usage;
		options.address = argv[2];
		options.monitor = 1;
		feature = required == 4 ? argv[3] : NULL;
		if (argc > required) {
			port = parse_number(argv[required], UINT16_MAX);
			if (!port)
				goto usage;
			options.port = (uint16_t)port;
		}
		rc = inspect(&options, feature);
	} else {
		if (argc > first && !strcmp(argv[first], "--gendc")) {
			options.enable_gendc = GC_GIGE_GENDC_REQUIRE;
			first++;
		}
		if (argc > first + 4)
			goto usage;
		options.address = argc > first ? argv[first] : "127.0.0.1";
		if (argc > first + 1) {
			port = parse_number(argv[first + 1], UINT16_MAX);
			if (!port)
				goto usage;
			options.port = (uint16_t)port;
		}
		if (argc > first + 2) {
			frames = parse_number(argv[first + 2], 1000000);
			if (!frames)
				goto usage;
		}
		rc = capture(&options, (unsigned int)frames,
			     argc == first + 4 ? argv[first + 3] : NULL);
	}
	if (rc)
		fprintf(stderr, "Controller: %s\n", gc_status_string(rc));
	return rc ? EXIT_FAILURE : EXIT_SUCCESS;

usage:
	fprintf(stderr, "Usage: %s [--gendc] [address [port [frame-count [image.pgm]]]]\n",
		argv[0]);
	fprintf(stderr, "       %s --discover [interface]\n", argv[0]);
	fprintf(stderr, "       %s --list address [port]\n", argv[0]);
	fprintf(stderr, "       %s --get address feature [port]\n", argv[0]);
	return EXIT_FAILURE;
}
