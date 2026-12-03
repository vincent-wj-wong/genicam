/* USB3 Vision single-image acquisition over Linux FunctionFS. */
#ifndef GENICAM_U3V_CAMERA_H
#define GENICAM_U3V_CAMERA_H

#include <genicam/camera.h>

#ifdef __cplusplus
extern "C" {
#endif

struct gc_u3v_camera_options {
	const char *functionfs;
	size_t payload_size;
};

/*
 * Keep the FunctionFS mount, XML and callback context valid until close.
 * Frame timestamps use config->timestamp_hz, or nanoseconds when it is zero.
 */
int gc_u3v_camera_open(const struct gc_camera_config *config,
			const struct gc_u3v_camera_options *options,
			size_t capacity, struct gc_camera **camera);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_U3V_CAMERA_H */
