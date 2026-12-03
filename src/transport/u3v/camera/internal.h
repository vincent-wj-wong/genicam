#ifndef GC_U3V_CAMERA_INTERNAL_H
#define GC_U3V_CAMERA_INTERNAL_H

#include <genicam/camera.h>

#include "usb.h"
#include "transport/u3v/wire/u3vcp.h"
#include "transport/u3v/wire/u3vsp.h"

struct u3v_camera {
	struct u3v_usb_gadget *link;
	struct gc_camera_config config;
	struct u3v_stream_plan plan;
	size_t payload;
	uint64_t block;
	uint8_t abrm[0x220];
	uint8_t sbrm[0x48];
	uint8_t sirm[U3V_SIRM_SIZE];
	uint8_t manifest[8 + U3V_MANIFEST_ENTRY];
	uint8_t reply[U3V_CONTROL_MAX];
	uint8_t *padding;
	size_t padding_size;
	int enabled;
};

void u3v_camera_init_control(struct u3v_camera *camera);
int u3v_camera_poll_control(void *context, unsigned int timeout);

void u3v_camera_init_stream(struct u3v_camera *camera);
void u3v_camera_reset_stream(struct u3v_camera *camera);
int u3v_camera_write_sirm(struct u3v_camera *camera, size_t offset, const void *data, size_t size);
int u3v_camera_send_image(void *context, const struct gc_frame *frame);

#endif /* GC_U3V_CAMERA_INTERNAL_H */
