/* PFNC image layout with transport padding. */
#include <genicam/pfnc.h>

#include "internal.h"

static int image_layout(struct gc_frame *frame, enum gc_pfnc_packing packing, size_t *size)
{
	struct gc_pfnc_layout layout;
	int rc;

	if (!frame->width || !frame->height)
		return GC_PROTOCOL;
	rc = gc_pfnc_get_layout(frame->pixel_format, frame->width, frame->height, packing,
				frame->x_padding, frame->y_padding, &layout);
	if (rc == GC_INVALID || (!rc && layout.size > GC_IMAGE_LIMIT))
		return GC_PROTOCOL;
	if (rc)
		return rc;
	frame->stride = layout.planes[0].stride;
	*size = layout.size;
	return GC_OK;
}

int gc_image_layout(struct gc_frame *frame, size_t *size)
{
	return image_layout(frame, GC_PFNC_LINE_PADDING, size);
}

int gc_gvsp_image_layout(struct gc_frame *frame, size_t *size)
{
	return image_layout(frame, frame->x_padding ? GC_PFNC_LINE_PADDING :
						     GC_PFNC_IMAGE_PADDING, size);
}
