#ifndef GC_CAMERA_INTERNAL_H
#define GC_CAMERA_INTERNAL_H

#include <genicam/camera.h>

struct gc_camera_ops {
	int (*poll)(void *context, unsigned int timeout_ms);
	void (*wake)(void *context);
	int (*send)(void *context, const struct gc_frame *frame);
	void (*close)(void *context);
	int (*image_layout)(struct gc_frame *frame, size_t *size);
};

int gc_camera_create(const struct gc_camera_ops *ops, void *context,
		      size_t capacity, struct gc_camera **result);

#endif /* GC_CAMERA_INTERNAL_H */
