/* USB3 Vision 1.x camera stream configuration and image transmission. */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

void u3v_camera_init_stream(struct u3v_camera *camera)
{
	gc_put_le64(camera->sirm + U3V_SIRM_PAYLOAD, camera->payload);
	gc_put_le32(camera->sirm + U3V_SIRM_LEADER, U3V_LEADER_SIZE);
	gc_put_le32(camera->sirm + U3V_SIRM_TRAILER, U3V_TRAILER_SIZE);
}

void u3v_camera_reset_stream(struct u3v_camera *camera)
{
	camera->enabled = 0;
	gc_put_le32(camera->sirm + U3V_SIRM_CONTROL, 0);
}

int u3v_camera_write_sirm(struct u3v_camera *camera, size_t offset, const void *data, size_t size)
{
	struct u3v_stream_plan plan;
	uint8_t *padding;
	size_t extra;
	uint32_t control;
	int rc;

	if (offset == U3V_SIRM_CONTROL && size == 4) {
		control = gc_le32(data);
		if (control > 1)
			return GC_INVALID;
		if (control) {
			u3v_read_plan(camera->sirm + U3V_SIRM_MAX_LEADER, &plan);
			rc = u3v_check_plan(&plan, camera->payload);
			if (rc)
				return rc;
			extra = (size_t)(u3v_plan_payload(&plan) - camera->payload);
			if (extra > camera->padding_size) {
				padding = realloc(camera->padding, extra);
				if (!padding)
					return GC_NOMEM;
				memset(padding + camera->padding_size, 0,
				       extra - camera->padding_size);
				camera->padding = padding;
				camera->padding_size = extra;
			}
			camera->plan = plan;
		}
		camera->enabled = control;
	} else if (offset < U3V_SIRM_MAX_LEADER || offset % 4 || size % 4 ||
		   size > sizeof(camera->sirm) - offset || camera->enabled) {
		return GC_ACCESS;
	}
	memcpy(camera->sirm + offset, data, size);
	return GC_OK;
}

int u3v_camera_send_image(void *context, const struct gc_frame *frame)
{
	struct u3v_camera *camera = context;
	struct u3v_stream_plan *plan = &camera->plan;
	const uint8_t *data = frame->data;
	uint8_t header[U3V_LEADER_SIZE];
	uint64_t timestamp;
	size_t remaining = frame->size;
	size_t used;
	size_t size;
	uint32_t i;
	int rc;

	if (!camera->enabled)
		return GC_STOPPED;
	if (frame->payload_type != GC_PAYLOAD_IMAGE || remaining != camera->payload ||
	    frame->y_padding)
		return GC_INVALID;
	rc = u3v_timestamp_ns(frame->timestamp, camera->config.timestamp_hz, &timestamp);
	if (rc)
		return rc;
	if (++camera->block == 0)
		camera->block++;
	u3v_write_leader(header, frame, camera->block, timestamp);
	rc = u3v_usb_gadget_send(camera->link, 1, header, U3V_LEADER_SIZE, U3V_STREAM_TIMEOUT);
	if (rc)
		return rc;
	for (i = 0; i < plan->count + 2; i++) {
		size = i < plan->count ? plan->size : plan->final[i - plan->count];
		if (!size)
			continue;
		used = remaining < size ? remaining : size;
		if (used == size)
			rc = u3v_usb_gadget_send(camera->link, 1, data, size, U3V_STREAM_TIMEOUT);
		else
			rc = u3v_usb_gadget_send_padded(camera->link, data, used, camera->padding,
							size - used, U3V_STREAM_TIMEOUT);
		if (rc)
			return rc;
		remaining -= used;
		data += used;
	}
	u3v_write_trailer(header, camera->block, frame->size);
	return u3v_usb_gadget_send(camera->link, 1, header, U3V_TRAILER_SIZE, U3V_STREAM_TIMEOUT);
}
