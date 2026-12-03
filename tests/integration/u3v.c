/* USB3 Vision 1.x host control and image stream over a simulated bulk link. */
#include "transport/u3v/host/internal.h"
#include "transport/u3v/wire/u3vcp.h"
#include "transport/u3v/wire/u3vsp.h"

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

#define SBRM 0x1000
#define SIRM 0x2000
#define MANIFEST 0x3000
#define XML 0x3100
#define PAYLOAD 32

struct fake_device {
	uint8_t memory[0x4000];
	uint8_t reply[U3V_CONTROL_MAX];
	struct u3v_header request;
	size_t reply_size;
	unsigned int stage;
	unsigned int closed;
	unsigned int batches;
	size_t depth;
	size_t remaining;
	uint32_t transfers;
	struct osal_event *entered;
	struct osal_event *cancel;
	int pending;
	int bad_trailer;
	int time_out;
};

static void init(struct fake_device *fake)
{
	static const char xml[] =
		"<RegisterDescription><Integer Name='PayloadSize'><Value>32</Value>"
		"</Integer></RegisterDescription>";

	gc_put_le32(fake->memory + U3V_ABRM_RESPONSE, 250);
	gc_put_le64(fake->memory + U3V_ABRM_MANIFEST, MANIFEST);
	gc_put_le64(fake->memory + U3V_ABRM_SBRM, SBRM);
	gc_put_le32(fake->memory + SBRM + U3V_SBRM_CMD_MAX, 128);
	gc_put_le32(fake->memory + SBRM + U3V_SBRM_ACK_MAX, 128);
	gc_put_le32(fake->memory + SBRM + U3V_SBRM_STREAM_COUNT, 1);
	gc_put_le64(fake->memory + SBRM + U3V_SBRM_STREAM_ADDR, SIRM);
	gc_put_le32(fake->memory + SBRM + U3V_SBRM_STREAM_LENGTH, U3V_SIRM_SIZE);
	gc_put_le64(fake->memory + SIRM + U3V_SIRM_PAYLOAD, PAYLOAD);
	gc_put_le32(fake->memory + SIRM + U3V_SIRM_LEADER, U3V_LEADER_SIZE);
	gc_put_le32(fake->memory + SIRM + U3V_SIRM_TRAILER, U3V_TRAILER_SIZE);
	gc_put_le64(fake->memory + MANIFEST, 2);
	gc_put_le32(fake->memory + MANIFEST + 12, 1);
	gc_put_le64(fake->memory + MANIFEST + 16, XML + sizeof(xml));
	gc_put_le64(fake->memory + MANIFEST + 24, 32);
	gc_put_le64(fake->memory + MANIFEST + U3V_MANIFEST_ENTRY + 16, XML);
	gc_put_le64(fake->memory + MANIFEST + U3V_MANIFEST_ENTRY + 24, sizeof(xml) - 1);
	memcpy(fake->memory + XML, xml, sizeof(xml) - 1);
	fake->pending = 1;
}

static void control(struct fake_device *fake, const uint8_t *bytes, size_t size)
{
	const uint8_t *body = bytes + U3V_HEADER_SIZE;
	uint8_t *output = fake->reply + U3V_HEADER_SIZE;
	uint64_t address;
	size_t length;
	size_t reply;

	CHECK(u3v_read_header(bytes, size, &fake->request) == GC_OK);
	CHECK(fake->request.flags == U3V_ACK_REQUIRED);
	CHECK(fake->request.id);
	address = gc_le64(body);
	if (fake->request.code == U3V_READ_MEM) {
		CHECK(fake->request.size == 12 && !gc_le16(body + 8));
		length = gc_le16(body + 10);
		CHECK(address < sizeof(fake->memory) && length <= sizeof(fake->memory) - address);
		memcpy(output, fake->memory + address, length);
		reply = length;
	} else {
		CHECK(fake->request.code == U3V_WRITE_MEM && fake->request.size > 8);
		length = fake->request.size - 8;
		CHECK(address < sizeof(fake->memory) && length <= sizeof(fake->memory) - address);
		memcpy(fake->memory + address, body + 8, length);
		gc_put_le16(output, 0);
		gc_put_le16(output + 2, (uint16_t)length);
		reply = 4;
	}
	u3v_write_header(fake->reply, 0, fake->request.code + 1, (uint16_t)reply, fake->request.id);
	fake->reply_size = U3V_HEADER_SIZE + reply;
}

static size_t image(struct fake_device *fake, uint8_t *bytes, size_t size)
{
	const uint8_t *sirm = fake->memory + SIRM;
	const uint32_t payload = (uint32_t)gc_le64(sirm + U3V_SIRM_PAYLOAD);
	struct u3v_stream_plan plan;
	struct gc_frame frame = {
		.width = 8, .height = payload / 8, .pixel_format = 0x01080001,
	};
	size_t used;

	CHECK(gc_le32(sirm + U3V_SIRM_CONTROL) == 1);
	u3v_read_plan(sirm + U3V_SIRM_MAX_LEADER, &plan);
	fake->transfers++;
	if (!fake->stage) {
		CHECK(size == plan.leader);
		u3v_write_leader(bytes, &frame, 7, 1234000);
		fake->remaining = payload;
		fake->stage = plan.count + !!plan.final[0] + 1;
		return U3V_LEADER_SIZE;
	}
	if (!--fake->stage) {
		CHECK(!fake->remaining && size == plan.trailer);
		u3v_write_trailer(bytes, fake->bad_trailer ? 8 : 7, payload);
		return U3V_TRAILER_SIZE;
	}
	used = size < fake->remaining ? size : fake->remaining;
	memset(bytes, 0x5a, used);
	fake->remaining -= used;
	return used;
}

static int bulk(void *context, enum u3v_pipe pipe, void *data, size_t size,
		 size_t *actual, unsigned int timeout)
{
	struct fake_device *fake = context;
	uint8_t *bytes = data;

	CHECK(timeout);
	switch (pipe) {
	case U3V_COMMAND_OUT:
		control(fake, bytes, size);
		*actual = size;
		break;
	case U3V_ACK_IN:
		if (fake->pending) {
			fake->pending = 0;
			CHECK(size >= U3V_HEADER_SIZE + 4);
			u3v_write_header(bytes, 0, U3V_PENDING_ACK, 4, fake->request.id);
			gc_put_le32(bytes + U3V_HEADER_SIZE, 10U << 16);
			*actual = U3V_HEADER_SIZE + 4;
		} else {
			CHECK(size >= fake->reply_size);
			memcpy(bytes, fake->reply, fake->reply_size);
			*actual = fake->reply_size;
		}
		break;
	case U3V_IMAGE_IN:
		*actual = image(fake, bytes, size);
		break;
	}
	return GC_OK;
}

static int reset_stream(void *context)
{
	struct fake_device *fake = context;

	fake->stage = 0;
	return GC_OK;
}

static void close_device(void *context)
{
	struct fake_device *fake = context;

	fake->closed++;
}

static int read_image(void *context, struct u3v_rx *rx, size_t count, unsigned int timeout)
{
	struct fake_device *fake = context;
	size_t i;

	CHECK(count && count <= U3V_RX_BATCH_MAX && timeout > 0);
	if (fake->entered) {
		osal_event_set(fake->entered);
		CHECK(osal_event_wait(fake->cancel, timeout) == GC_OK);
		return GC_STOPPED;
	}
	if (fake->time_out) {
		if (fake->time_out > 1)
			rx[count - 1].actual = 1;
		return GC_TIMEOUT;
	}
	fake->batches++;
	if (fake->depth < count)
		fake->depth = count;
	for (i = 0; i < count; i++)
		rx[i].actual = image(fake, rx[i].data, rx[i].size);
	return GC_OK;
}

static void cancel_image(void *context)
{
	struct fake_device *fake = context;

	if (fake->cancel)
		osal_event_set(fake->cancel);
}

struct waiting_receive {
	struct gc_stream *stream;
	struct gc_frame *frame;
	int status;
};

static void receive(void *context)
{
	struct waiting_receive *waiting = context;

	waiting->status = gc_stream_receive(waiting->stream, waiting->frame, 2000);
}

int main(void)
{
	struct fake_device fake = { 0 };
	const struct u3v_link link = {
		.context = &fake, .close = close_device, .bulk = bulk, .reset_stream = reset_stream,
		.read_image = read_image, .cancel_image = cancel_image,
	};
	const struct u3v_stream_plan final_transfer = {
		.leader = U3V_LEADER_SIZE, .size = 1024 * 1024,
		.final = { PAYLOAD, 0 }, .trailer = U3V_TRAILER_SIZE,
	};
	struct gc_device *device;
	struct gc_nodemap *map;
	struct gc_stream *stream;
	struct gc_stream_stats stats;
	struct osal_thread *thread;
	struct waiting_receive waiting;
	size_t large = U3V_RX_BATCH_MAX * U3V_TRANSFER_MAX + 4096;
	uint8_t pixels[PAYLOAD + 1];
	struct gc_frame frame = { .data = pixels, .capacity = 1 };
	int64_t payload;
	uint64_t timestamp;

	CHECK(u3v_timestamp_ns(1234, 1000000, &timestamp) == GC_OK && timestamp == 1234000);
	CHECK(u3v_timestamp_ns(1, 3, &timestamp) == GC_OK && timestamp == 333333333);
	CHECK(u3v_timestamp_ns(UINT64_MAX, 1000000, &timestamp) == GC_INVALID);
	CHECK(u3v_check_plan(&final_transfer, PAYLOAD) == GC_OK);
	CHECK(u3v_check_plan(&final_transfer, PAYLOAD + 1) == GC_PROTOCOL);
	init(&fake);
	CHECK(u3v_host_open(link, 0, &device) == GC_OK);
	CHECK(gc_nodemap_open(device, &map) == GC_OK);
	CHECK(gc_feature_get_integer(map, "PayloadSize", &payload) == GC_OK && payload == PAYLOAD);
	CHECK(gc_stream_open(device, &stream) == GC_OK);
	CHECK(gc_stream_start(stream) == GC_OK);
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_BUFFER_SMALL);
	CHECK(fake.batches == 3 && fake.depth == 1);
	frame.capacity = PAYLOAD;
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_OK);
	CHECK(fake.batches == 4 && fake.depth == 3);
	CHECK(frame.size == PAYLOAD && frame.block_id == 7 && frame.timestamp == 1234000 &&
	      frame.timestamp_hz == U3V_TIMESTAMP_HZ && pixels[0] == 0x5a &&
	      pixels[PAYLOAD - 1] == 0x5a);
	fake.bad_trailer = 1;
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_PROTOCOL);
	CHECK(gc_stream_get_stats(stream, &stats) == GC_OK && stats.completed == 1 &&
	      stats.incomplete == 2 && stats.invalid_packets == 1);
	CHECK(gc_stream_stop(stream) == GC_OK);
	fake.bad_trailer = 0;
	fake.time_out = 1;
	gc_put_le32(fake.memory + SIRM + U3V_SIRM_INFO, 6U << 24);
	CHECK(gc_stream_start(stream) == GC_OK);
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_TIMEOUT);
	fake.time_out = 0;
	pixels[PAYLOAD] = 0x42;
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_OK);
	CHECK(frame.size == PAYLOAD && pixels[PAYLOAD - 1] == 0x5a && pixels[PAYLOAD] == 0x42);
	fake.time_out = 2;
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_TIMEOUT);
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_PROTOCOL);
	CHECK(gc_stream_stop(stream) == GC_OK);
	fake.time_out = 0;
	gc_put_le32(fake.memory + SIRM + U3V_SIRM_INFO, 0);
	gc_put_le64(fake.memory + SIRM + U3V_SIRM_PAYLOAD, large);
	frame.data = malloc(large);
	CHECK(frame.data);
	frame.capacity = large;
	CHECK(gc_stream_start(stream) == GC_OK);
	fake.batches = 0;
	fake.transfers = 0;
	CHECK(gc_stream_receive(stream, &frame, 500) == GC_OK);
	CHECK(fake.batches == 2 && fake.transfers == U3V_RX_BATCH_MAX + 3);
	CHECK(frame.size == large && ((uint8_t *)frame.data)[large - 1] == 0x5a);
	fake.entered = osal_event_create();
	fake.cancel = osal_event_create();
	CHECK(fake.entered && fake.cancel);
	waiting = (struct waiting_receive){ stream, &frame, GC_IO };
	thread = osal_thread_create(receive, &waiting);
	CHECK(thread);
	CHECK(osal_event_wait(fake.entered, 1000) == GC_OK);
	CHECK(gc_stream_stop(stream) == GC_OK);
	osal_thread_join(thread);
	CHECK(waiting.status == GC_STOPPED);
	gc_stream_close(stream);
	osal_event_destroy(fake.cancel);
	osal_event_destroy(fake.entered);
	free(frame.data);
	gc_nodemap_close(map);
	gc_device_close(device);
	CHECK(fake.closed == 1);
	return EXIT_SUCCESS;
}
