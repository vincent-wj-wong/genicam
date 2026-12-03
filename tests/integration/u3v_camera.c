/* USB3 Vision 1.x camera control and streaming over simulated endpoints. */
#include <genicam/pfnc.h>
#include <genicam/u3v/camera.h>

#include "osal/osal.h"
#include "transport/u3v/camera/usb.h"
#include "transport/u3v/wire/u3vcp.h"
#include "transport/u3v/wire/u3vsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {						\
	if (!(condition)) {						\
		fprintf(stderr, "%d: %s\n", __LINE__, #condition);	\
		exit(EXIT_FAILURE);					\
	}								\
} while (0)

struct u3v_usb_gadget {
	uint8_t command[U3V_HEADER_SIZE + 12];
	uint8_t ack[U3V_HEADER_SIZE + 4];
	uint8_t image[3][U3V_LEADER_SIZE];
	size_t command_size;
	size_t ack_size;
	size_t image_size[3];
	const void *pixels;
	struct osal_event *waiting;
	struct osal_event *wake;
	unsigned int sent;
	unsigned int padded;
	int closed;
};

static struct u3v_usb_gadget fake;

int u3v_usb_gadget_open(const char *path, struct u3v_usb_gadget **link)
{
	CHECK(!strcmp(path, "simulated"));
	*link = &fake;
	return GC_OK;
}

void u3v_usb_gadget_close(struct u3v_usb_gadget *link)
{
	CHECK(link == &fake);
	link->closed = 1;
}

void u3v_usb_gadget_wake(struct u3v_usb_gadget *link)
{
	CHECK(link == &fake);
	osal_event_set(link->wake);
}

int u3v_usb_gadget_receive(struct u3v_usb_gadget *link, const void **command, size_t *length,
			   unsigned int timeout, int *disabled)
{
	*disabled = 0;
	if (!link->command_size) {
		if (link->waiting) {
			osal_event_set(link->waiting);
			CHECK(osal_event_wait(link->wake, timeout) == GC_OK);
		}
		return GC_TIMEOUT;
	}
	*command = link->command;
	*length = link->command_size;
	link->command_size = 0;
	return GC_OK;
}

int u3v_usb_gadget_send(struct u3v_usb_gadget *link, int image, const void *data, size_t length,
			unsigned int timeout)
{
	CHECK(timeout > 0);
	if (image) {
		CHECK(link->sent < 3 && length <= U3V_LEADER_SIZE);
		if (link->sent == 1)
			CHECK(data == link->pixels);
		link->image_size[link->sent] = length;
		memcpy(link->image[link->sent++], data, length);
	} else {
		CHECK(length <= sizeof(link->ack));
		link->ack_size = length;
		memcpy(link->ack, data, length);
	}
	return GC_OK;
}

int u3v_usb_gadget_send_padded(struct u3v_usb_gadget *link, const void *data, size_t length,
			       const void *padding, size_t pad_size, unsigned int timeout)
{
	const uint8_t *zeros = padding;
	size_t i;
	int rc;

	CHECK(length + pad_size <= U3V_LEADER_SIZE);
	rc = u3v_usb_gadget_send(link, 1, data, length, timeout);
	memcpy(link->image[link->sent - 1] + length, padding, pad_size);
	link->image_size[link->sent - 1] += pad_size;
	for (i = 0; i < pad_size; i++)
		CHECK(!zeros[i]);
	link->padded++;
	return rc;
}

static void reg_write(struct gc_camera *camera, uint64_t address, uint32_t value)
{
	struct u3v_header ack;

	fake.ack_size = 0;
	u3v_write_header(fake.command, U3V_ACK_REQUIRED, U3V_WRITE_MEM, 12, 42);
	gc_put_le64(fake.command + U3V_HEADER_SIZE, address);
	gc_put_le32(fake.command + U3V_HEADER_SIZE + 8, value);
	fake.command_size = sizeof(fake.command);
	CHECK(gc_camera_poll(camera, 10) == GC_OK);
	CHECK(u3v_read_header(fake.ack, fake.ack_size, &ack) == GC_OK);
	CHECK(ack.code == U3V_WRITE_MEM + 1 && ack.id == 42 && ack.size == 4 && !ack.flags);
}

static void done(void *context, const struct gc_frame *frame, int status)
{
	int *result = context;

	CHECK(frame->size == 32);
	*result = status;
}

static void poll_camera(void *context)
{
	CHECK(gc_camera_poll(context, 2000) == GC_OK);
}

int main(void)
{
	const char xml[] = "<RegisterDescription/>";
	const struct gc_camera_config config = {
		.xml = xml, .xml_size = sizeof(xml) - 1, .timestamp_hz = 1000000,
	};
	uint8_t pixels[32];
	const struct gc_u3v_camera_options options = {
		.functionfs = "simulated", .payload_size = sizeof(pixels),
	};
	const struct gc_frame input = {
		.data = pixels, .size = sizeof(pixels), .capacity = sizeof(pixels),
		.width = 8, .height = 4, .timestamp = 1234, .pixel_format = GC_PFNC_MONO8,
		.payload_type = GC_PAYLOAD_IMAGE,
	};
	const uint64_t sirm = 0x2000;
	struct gc_camera *camera;
	struct gc_frame output;
	struct osal_thread *thread;
	int result = GC_STOPPED;

	memset(pixels, 0x5a, sizeof(pixels));
	fake.pixels = pixels;
	CHECK(gc_u3v_camera_open(&config, &options, 1, &camera) == GC_OK);
	reg_write(camera, sirm + U3V_SIRM_TRANSFER_SIZE, 1024 * 1024);
	reg_write(camera, sirm + U3V_SIRM_TRANSFER_COUNT, 0);
	reg_write(camera, sirm + U3V_SIRM_MAX_LEADER, U3V_LEADER_SIZE);
	reg_write(camera, sirm + U3V_SIRM_MAX_TRAILER, U3V_TRAILER_SIZE);
	reg_write(camera, sirm + U3V_SIRM_FINAL1, sizeof(pixels));
	reg_write(camera, sirm + U3V_SIRM_FINAL2, 0);
	reg_write(camera, sirm + U3V_SIRM_CONTROL, 1);
	CHECK(gc_camera_submit_frame(camera, &input, done, &result) == GC_OK);
	CHECK(gc_camera_poll(camera, 10) == GC_OK && result == GC_OK && fake.sent == 3);
	CHECK(u3v_read_leader(fake.image[0], fake.image_size[0], &output) == GC_OK);
	CHECK(output.width == 8 && output.height == 4 && output.timestamp == 1234000);
	CHECK(fake.image_size[1] == sizeof(pixels));
	CHECK(!memcmp(fake.image[1], pixels, sizeof(pixels)));
	CHECK(u3v_read_trailer(fake.image[2], fake.image_size[2], output.block_id,
			       sizeof(pixels)) == GC_OK);
	CHECK(!fake.padded);
	reg_write(camera, sirm + U3V_SIRM_CONTROL, 0);
	CHECK(gc_camera_submit_frame(camera, &input, done, &result) == GC_OK);
	CHECK(gc_camera_poll(camera, 10) == GC_OK && result == GC_STOPPED && fake.sent == 3);
	fake.sent = 0;
	reg_write(camera, sirm + U3V_SIRM_FINAL1, sizeof(pixels) + 8);
	reg_write(camera, sirm + U3V_SIRM_CONTROL, 1);
	fake.waiting = osal_event_create();
	fake.wake = osal_event_create();
	CHECK(fake.waiting && fake.wake);
	thread = osal_thread_create(poll_camera, camera);
	CHECK(thread && osal_event_wait(fake.waiting, 1000) == GC_OK);
	result = GC_IO;
	CHECK(gc_camera_submit_frame(camera, &input, done, &result) == GC_OK);
	osal_thread_join(thread);
	CHECK(result == GC_OK && fake.sent == 3);
	CHECK(fake.padded == 1 && fake.image_size[1] == sizeof(pixels) + 8);
	CHECK(!memcmp(fake.image[1], pixels, sizeof(pixels)));
	gc_camera_close(camera);
	CHECK(fake.closed);
	osal_event_destroy(fake.wake);
	osal_event_destroy(fake.waiting);
	return EXIT_SUCCESS;
}
