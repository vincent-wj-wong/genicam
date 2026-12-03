/* GenICam FWUpdate 1.0.1 over a simulated GigE Vision camera. */
#include <genicam/fwupdate.h>
#include <genicam/gige/camera.h>
#include <genicam/gige/host.h>

#include "common/internal.h"
#include "osal/osal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define BASE 0x10000U
#define XML_SIZE 8192
#define ZIP_SIZE 16384
#define CHECK(test) do {							\
	if (!(test)) {								\
		fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #test);	\
		return 1;							\
	}									\
} while (0)

enum mock_register {
	MODE = 0,
	PREPARE = 4,
	FILE_ID = 8,
	OPEN_MODE = 12,
	OPERATION = 16,
	EXECUTE = 20,
	STATUS = 24,
	RESULT = 28,
	OFFSET = 32,
	LENGTH = 36,
	BUFFER = 48,
	VERSION = 64,
	RESET = 80,
	ZERO_PROGRESS = 84,
};

static const uint8_t firmware[] = "GenICam synthetic firmware 2.0\n";
static const uint8_t signature[] = "synthetic-signature";

struct zip_item {
	const char *name;
	const void *data;
	size_t size;
	int deflate;
};

struct mock {
	struct gc_gige_server_config config;
	struct gc_gige_server *server;
	atomic_int stop;
	uint8_t regs[88];
	uint8_t uploaded[sizeof(firmware)];
	size_t offset;
	unsigned int prepare_count;
	unsigned int resets;
	unsigned int closes;
	int opened;
	int reset;
};

struct identity {
	struct gc_gige_options gige;
	uint64_t mac;
	unsigned int attempts;
};

struct verification {
	const uint8_t *package;
	size_t size;
	unsigned int count;
};

static size_t make_zip(uint8_t *data, const struct zip_item *items, size_t count)
{
	uint8_t directory[1024] = { 0 };
	size_t central = 0;
	size_t pos = 0;
	size_t i;

	memset(data, 0, ZIP_SIZE);
	for (i = 0; i < count; i++) {
		const struct zip_item *item = &items[i];
		const size_t name = strlen(item->name);
		uint32_t crc = crc32(0, item->data, (uInt)item->size);
		uint8_t *local = data + pos;
		uint8_t *entry = directory + central;
		uint8_t *payload = local + 30 + name;
		size_t compressed = item->size;

		if (pos + 30 + name + item->size + 128 >= ZIP_SIZE ||
		    central + 46 + name >= sizeof(directory))
			return 0;
		if (item->deflate) {
			z_stream stream = { 0 };
			int rc;

			rc = deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
					  -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
			if (rc != Z_OK)
				return 0;
			stream.next_in = (Bytef *)item->data;
			stream.avail_in = (uInt)item->size;
			stream.next_out = payload;
			stream.avail_out = (uInt)(ZIP_SIZE - pos - 30 - name);
			rc = deflate(&stream, Z_FINISH);
			compressed = stream.total_out;
			deflateEnd(&stream);
			if (rc != Z_STREAM_END)
				return 0;
		} else {
			memcpy(payload, item->data, item->size);
		}
		gc_put_le32(local, 0x04034b50);
		gc_put_le16(local + 4, 20);
		gc_put_le16(local + 8, item->deflate ? 8 : 0);
		gc_put_le32(local + 14, crc);
		gc_put_le32(local + 18, (uint32_t)compressed);
		gc_put_le32(local + 22, (uint32_t)item->size);
		gc_put_le16(local + 26, (uint16_t)name);
		memcpy(local + 30, item->name, name);
		gc_put_le32(entry, 0x02014b50);
		gc_put_le16(entry + 4, 20);
		memcpy(entry + 6, local + 4, 26);
		memcpy(entry + 46, item->name, name);
		gc_put_le32(entry + 42, (uint32_t)pos);
		central += 46 + name;
		pos += 30 + name + compressed;
	}
	if (pos + central + 22 > ZIP_SIZE)
		return 0;
	memcpy(data + pos, directory, central);
	gc_put_le32(data + pos + central, 0x06054b50);
	gc_put_le16(data + pos + central + 8, (uint16_t)count);
	gc_put_le16(data + pos + central + 10, (uint16_t)count);
	gc_put_le32(data + pos + central + 12, (uint32_t)central);
	gc_put_le32(data + pos + central + 16, (uint32_t)pos);
	return pos + central + 22;
}

static size_t read_xml(const char *path, uint8_t *data, size_t capacity)
{
	FILE *file = fopen(path, "rb");
	size_t size;

	if (!file)
		return 0;
	size = fread(data, 1, capacity, file);
	fclose(file);
	return size < capacity ? size : 0;
}

static int mock_read(void *context, uint64_t address, void *data, size_t size)
{
	struct mock *mock = context;
	size_t offset;

	if (address < BASE || address - BASE > sizeof(mock->regs))
		return GC_ACCESS;
	offset = (size_t)(address - BASE);
	if (size > sizeof(mock->regs) - offset)
		return GC_ACCESS;
	if (offset == PREPARE && mock->prepare_count++ % 3 == 2)
		gc_put_be32(mock->regs + PREPARE, 0);
	memcpy(data, mock->regs + offset, size);
	return GC_OK;
}

static void execute_file(struct mock *mock)
{
	uint32_t operation = gc_be32(mock->regs + OPERATION);
	uint32_t length = gc_be32(mock->regs + LENGTH);
	uint32_t offset = gc_be32(mock->regs + OFFSET);
	unsigned int status = 1;
	unsigned int i;

	switch (operation) {
	case 1:
		if (gc_be32(mock->regs + MODE) == 7 && gc_be32(mock->regs + FILE_ID) == 1 &&
		    gc_be32(mock->regs + OPEN_MODE) == 1) {
			mock->offset = 0;
			mock->opened = 1;
			status = 0;
		}
		break;
	case 2:
		if (!mock->opened || !length || length > 7 || offset != mock->offset ||
		    length > sizeof(mock->uploaded) - offset)
			break;
		for (i = length; i < 16; i++) {
			if (mock->regs[BUFFER + i])
				break;
		}
		if (i < 16)
			break;
		if (gc_be32(mock->regs + ZERO_PROGRESS))
			length = 0;
		else if (!offset && length > 3)
			length = 3;
		memcpy(mock->uploaded + offset, mock->regs + BUFFER, length);
		mock->offset += length;
		gc_put_be32(mock->regs + RESULT, length);
		status = 0;
		break;
	case 3:
		if (mock->opened) {
			mock->opened = 0;
			mock->closes++;
			status = 0;
		}
		break;
	}
	gc_put_be32(mock->regs + STATUS, status);
}

static int mock_write(void *context, uint64_t address, const void *data, size_t size)
{
	struct mock *mock = context;
	size_t offset;

	if (address < BASE || address - BASE > sizeof(mock->regs))
		return GC_ACCESS;
	offset = (size_t)(address - BASE);
	if (size > sizeof(mock->regs) - offset)
		return GC_ACCESS;
	memcpy(mock->regs + offset, data, size);
	if (offset == PREPARE)
		mock->prepare_count = 0;
	if (offset == EXECUTE)
		execute_file(mock);
	if (offset == RESET)
		mock->reset = 1;
	return GC_OK;
}

static void server_loop(void *arg)
{
	struct mock *mock = arg;

	while (!atomic_load(&mock->stop)) {
		gc_gige_server_poll(mock->server, 10);
		if (!mock->reset)
			continue;
		mock->reset = 0;
		mock->resets++;
		gc_gige_server_close(mock->server);
		mock->server = NULL;
		osal_msleep(170);
		if (mock->offset == sizeof(firmware) &&
		    !memcmp(mock->uploaded, firmware, sizeof(firmware)))
			memcpy(mock->regs + VERSION, "2.0", 4);
		if (gc_gige_server_open(&mock->config, &mock->server))
			break;
	}
	gc_gige_server_close(mock->server);
}

static uint16_t free_port(void)
{
	struct osal_endpoint local = { .address = 0x7f000001 };
	osal_socket socket;
	int rc;

	rc = osal_udp_open(local, 0, 0, &socket);
	if (rc)
		return 0;
	rc = osal_udp_local(socket, &local);
	osal_udp_close(socket);
	return rc ? 0 : local.port;
}

static int rediscover(void *arg, unsigned int timeout, struct gc_device **device)
{
	struct identity *id = arg;
	struct gc_gige_options opts = id->gige;

	id->attempts++;
	opts.address = NULL;
	opts.interface = "127.0.0.1";
	if (timeout < opts.timeout_ms)
		opts.timeout_ms = timeout;
	return gc_gige_open_by_mac(&opts, id->mac, device);
}

static int verify(void *arg, const void *package, size_t package_size,
		  const void *sig, size_t sig_size)
{
	struct verification *state = arg;

	state->count++;
	return package_size == state->size && !memcmp(package, state->package, package_size) &&
	       sig_size == sizeof(signature) && !memcmp(sig, signature, sig_size) ?
	       GC_OK : GC_ACCESS;
}

static int run_update(struct mock *mock, struct gc_fwupdate *update,
		      struct gc_fwupdate *damaged)
{
	struct identity id = {
		.gige = { .address = "127.0.0.1", .timeout_ms = 40, .exclusive = 1 },
	};
	struct gc_fwupdate_options options = {
		.context = &id,
		.rediscover = rediscover,
		.rediscover_timeout_ms = 1500,
	};
	struct gc_fwupdate_result result;
	struct gc_device *wrong = NULL;
	struct gc_device *device;
	struct gc_nodemap *map;
	uint32_t current;
	int matches;

	id.gige.port = mock->config.port;
	CHECK(gc_gige_open(&id.gige, &device) == GC_OK);
	CHECK(gc_gige_get_mac(device, &id.mac) == GC_OK);
	CHECK(gc_gige_open_by_mac(&id.gige, id.mac ^ 1, &wrong) == GC_NOT_FOUND && !wrong);
	CHECK(gc_nodemap_open(device, &map) == GC_OK);
	CHECK(gc_fwupdate_matches(update, 0, map, &matches) == GC_OK && matches);
	CHECK(gc_fwupdate_matches(update, 3, map, &matches) == GC_OK && !matches);
	gc_nodemap_close(map);
	CHECK(gc_fwupdate_apply(update, 3, &device, &options, NULL) == GC_NOT_FOUND);
	CHECK(gc_fwupdate_apply(update, 0, &device, NULL, &result) == GC_UNSUPPORTED);
	CHECK(result.completed_steps == 0);
	CHECK(gc_fwupdate_apply(damaged, 0, &device, &options, &result) == GC_PROTOCOL);
	CHECK(result.completed_steps == 0);
	CHECK(gc_device_read_register(device, BASE + MODE, &current) == GC_OK && !current);
	CHECK(gc_fwupdate_apply(update, 1, &device, &options, &result) == GC_TIMEOUT);
	CHECK(result.completed_steps == 0);
	CHECK(gc_fwupdate_apply(update, 2, &device, &options, &result) == GC_PROTOCOL);
	CHECK(result.message && !strcmp(result.message, "Unexpected version."));
	CHECK(gc_device_write_register(device, BASE + ZERO_PROGRESS, 1) == GC_OK);
	CHECK(gc_fwupdate_apply(update, 0, &device, &options, &result) == GC_IO);
	CHECK(result.completed_steps == 2 && id.attempts == 0);
	CHECK(gc_device_write_register(device, BASE + ZERO_PROGRESS, 0) == GC_OK);
	CHECK(gc_fwupdate_apply(update, 0, &device, &options, &result) == GC_OK);
	CHECK(result.completed_steps == 5 && !result.message && id.attempts > 1);
	gc_device_close(device);
	return 0;
}

int main(void)
{
	uint8_t xml[XML_SIZE];
	uint8_t control[XML_SIZE];
	uint8_t package[ZIP_SIZE];
	uint8_t guf[ZIP_SIZE];
	struct gc_fwupdate *update;
	struct gc_fwupdate *damaged;
	struct gc_fwupdate *signed_update;
	struct verification verification = { .package = package };
	struct gc_fwupdate_trust trust = { .context = &verification, .verify = verify,
					     .require_signature = 1 };
	struct zip_item inner[] = {
		{ "control.xml", control, 0, 0 },
		{ "payload/firmware.bin", firmware, sizeof(firmware), 1 },
	};
	struct zip_item outer[] = {
		{ "package.zip", package, 0, 0 },
		{ "META-INF/signature.p7s", signature, sizeof(signature), 0 },
	};
	struct mock mock = {
		.config = { .address = "127.0.0.1", .broadcast_discovery = 1, .xml = xml,
			    .read = mock_read, .write = mock_write },
	};
	struct osal_thread *worker;
	char *pattern;
	size_t size;
	int rc;

	mock.config.context = &mock;
	mock.config.xml_size = read_xml(FW_CAMERA_XML, xml, sizeof(xml));
	inner[0].size = read_xml(FW_CONTROL_XML, control, sizeof(control));
	CHECK(mock.config.xml_size && inner[0].size);
	memcpy(mock.regs + VERSION, "1.0", 4);
	outer[0].size = make_zip(package, inner, ARRAY_SIZE(inner));
	CHECK(outer[0].size);
	verification.size = outer[0].size;
	size = make_zip(guf, outer, 1);
	CHECK(size);
	CHECK(gc_fwupdate_open(guf, size, &trust, &signed_update) == GC_ACCESS);
	CHECK(gc_fwupdate_open(guf, size, NULL, &update) == GC_OK);
	CHECK(gc_fwupdate_count(update) == 4);
	CHECK(!strcmp(gc_fwupdate_info(update, 0, "Description", "de"), "Test-Firmware"));
	CHECK(!strcmp(gc_fwupdate_info(update, 1, "Description", "fr"), "Timed command"));
	size = make_zip(guf, outer, ARRAY_SIZE(outer));
	CHECK(size);
	CHECK(gc_fwupdate_open(guf, size, NULL, &signed_update) == GC_ACCESS);
	CHECK(gc_fwupdate_open(guf, size, &trust, &signed_update) == GC_OK);
	CHECK(verification.count == 1);
	gc_fwupdate_close(signed_update);
	verification.size--;
	CHECK(gc_fwupdate_open(guf, size, &trust, &signed_update) == GC_ACCESS);
	package[30 + strlen(inner[0].name) + inner[0].size +
		30 + strlen(inner[1].name)] ^= 0x80;
	size = make_zip(guf, outer, 1);
	CHECK(size);
	CHECK(gc_fwupdate_open(guf, size, NULL, &damaged) == GC_OK);
	control[inner[0].size] = '\0';
	pattern = strstr((char *)control, "^U-test$");
	CHECK(pattern);
	*pattern = '[';
	CHECK(make_zip(package, inner, ARRAY_SIZE(inner)) == outer[0].size);
	size = make_zip(guf, outer, 1);
	CHECK(size && gc_fwupdate_open(guf, size, NULL, &signed_update) == GC_PROTOCOL);

	mock.config.port = free_port();
	CHECK(mock.config.port);
	CHECK(gc_gige_server_open(&mock.config, &mock.server) == GC_OK);
	worker = osal_thread_create(server_loop, &mock);
	CHECK(worker);
	rc = run_update(&mock, update, damaged);
	atomic_store(&mock.stop, 1);
	osal_thread_join(worker);
	gc_fwupdate_close(damaged);
	gc_fwupdate_close(update);
	CHECK(!rc && mock.resets == 1 && mock.closes == 2);
	return 0;
}
