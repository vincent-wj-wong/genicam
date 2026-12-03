/* USB3 Vision 1.x camera backend lifecycle. */
#include <genicam/u3v/camera.h>

#include "camera/internal.h"
#include "internal.h"

#include <stdlib.h>

static void camera_wake(void *context)
{
	struct u3v_camera *camera = context;

	u3v_usb_gadget_wake(camera->link);
}

static void camera_close(void *context)
{
	struct u3v_camera *camera = context;

	u3v_usb_gadget_close(camera->link);
	free(camera->padding);
	free(camera);
}

int gc_u3v_camera_open(const struct gc_camera_config *config,
			const struct gc_u3v_camera_options *options,
			size_t capacity, struct gc_camera **out)
{
	static const struct gc_camera_ops ops = {
		.poll = u3v_camera_poll_control,
		.send = u3v_camera_send_image,
		.wake = camera_wake,
		.close = camera_close,
	};
	struct u3v_camera *camera;
	int rc;

	if (!out)
		return GC_INVALID;
	*out = NULL;
	if (!config || !config->xml || !config->xml_size || config->xml_size > GC_MAX_XML_SIZE ||
	    config->timestamp_hz > U3V_TIMESTAMP_HZ ||
	    !options || !options->functionfs || !options->payload_size ||
	    options->payload_size > GC_IMAGE_LIMIT)
		return GC_INVALID;
	camera = calloc(1, sizeof(*camera));
	if (!camera)
		return GC_NOMEM;
	camera->config = *config;
	camera->payload = options->payload_size;
	u3v_camera_init_control(camera);
	u3v_camera_init_stream(camera);
	rc = u3v_usb_gadget_open(options->functionfs, &camera->link);
	if (!rc)
		rc = gc_camera_create(&ops, camera, capacity, out);
	if (rc)
		camera_close(camera);
	return rc;
}
