/* GenICam FWUpdate 1.0.1 GigE Vision controller example. */
#include <genicam/fwupdate.h>
#include <genicam/gige/host.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GUF_LIMIT (256L * 1024L * 1024L)

struct camera_identity {
	struct gc_gige_options gige;
	uint64_t mac;
};

static int read_package(const char *path, void **data, size_t *size)
{
	FILE *file;
	long length;
	int rc = GC_IO;

	file = fopen(path, "rb");
	if (!file)
		return GC_IO;
	if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
	    length > GUF_LIMIT || fseek(file, 0, SEEK_SET))
		goto out;
	*data = malloc((size_t)length);
	if (!*data) {
		rc = GC_NOMEM;
		goto out;
	}
	*size = (size_t)length;
	if (fread(*data, 1, *size, file) == *size)
		rc = GC_OK;
out:
	fclose(file);
	return rc;
}

static int rediscover(void *context, unsigned int timeout, struct gc_device **device)
{
	const struct camera_identity *camera = context;
	struct gc_gige_options opts = camera->gige;
	int rc;

	opts.timeout_ms = timeout < 150 ? timeout : 150;
	rc = gc_gige_open_by_mac(&opts, camera->mac, device);
	if (rc == GC_NOT_FOUND && timeout > 150) {
		opts.address = NULL;
		opts.timeout_ms = timeout - 150 < 150 ? timeout - 150 : 150;
		rc = gc_gige_open_by_mac(&opts, camera->mac, device);
	}
	return rc;
}

static int list_updates(struct gc_fwupdate *update, struct gc_device *device)
{
	struct gc_nodemap *map;
	int matches;
	size_t i;
	int rc;

	rc = gc_nodemap_open(device, &map);
	if (rc)
		return rc;
	for (i = 0; i < gc_fwupdate_count(update); i++) {
		rc = gc_fwupdate_matches(update, i, map, &matches);
		if (rc)
			break;
		printf("%zu %s %s %s\n", i, matches ? "applicable" : "inapplicable",
		       gc_fwupdate_info(update, i, "Version", NULL),
		       gc_fwupdate_info(update, i, "Description", NULL));
	}
	gc_nodemap_close(map);
	return rc;
}

int main(int argc, char **argv)
{
	struct camera_identity camera = { 0 };
	struct gc_fwupdate_options options = {
		.context = &camera,
		.rediscover = rediscover,
	};
	struct gc_fwupdate_result result;
	struct gc_fwupdate *update = NULL;
	struct gc_device *device = NULL;
	void *data = NULL;
	char *end;
	unsigned long index = 0;
	size_t size;
	int apply = argc == 5;
	int rc;

	if (apply) {
		index = strtoul(argv[4], &end, 10);
		apply = !strcmp(argv[3], "--apply") && argv[4][0] >= '0' &&
			argv[4][0] <= '9' && !*end && index <= SIZE_MAX;
	}
	if (argc != 3 && !apply) {
		fprintf(stderr, "Usage: %s CAMERA_IP FILE.guf [--apply INDEX]\n", argv[0]);
		return EXIT_FAILURE;
	}
	camera.gige.address = argv[1];
	camera.gige.exclusive = apply;
	camera.gige.monitor = !apply;
	rc = read_package(argv[2], &data, &size);
	if (!rc)
		rc = gc_fwupdate_open(data, size, NULL, &update);
	free(data);
	if (!rc)
		rc = gc_gige_open(&camera.gige, &device);
	if (!rc && !apply)
		rc = list_updates(update, device);
	if (!rc && apply) {
		rc = gc_gige_get_mac(device, &camera.mac);
		if (!rc) {
			rc = gc_fwupdate_apply(update, (size_t)index, &device, &options, &result);
			printf("Completed steps: %zu\n", result.completed_steps);
			if (result.message)
				fprintf(stderr, "%s\n", result.message);
		}
	}
	if (rc)
		fprintf(stderr, "%s\n", gc_status_string(rc));
	gc_fwupdate_close(update);
	gc_device_close(device);
	return rc ? EXIT_FAILURE : EXIT_SUCCESS;
}
