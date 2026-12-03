/* GenICam PFNC 2.5 and the 2026-05-13 pixel format value list. */
#ifndef GENICAM_PFNC_H
#define GENICAM_PFNC_H

#include <genicam/frame.h>
#include <genicam/status.h>

#ifdef __cplusplus
extern "C" {
#endif

enum gc_pfnc_code {
#define GC_PFNC_FORMAT(symbol, name, code, family, bits, group, planes, subsample) \
	GC_PFNC_##symbol = code,
#include <genicam/standard/pfnc-formats.inc>
#undef GC_PFNC_FORMAT
};

enum gc_pfnc_namespace {
	GC_PFNC_NAMESPACE_PFNC,
	GC_PFNC_NAMESPACE_GVSP,
};

struct gc_pfnc_format {
	const char *name;
	uint32_t code;
	enum gc_pfnc_namespace code_namespace;
	unsigned int plane_count;
};

enum gc_pfnc_packing {
	GC_PFNC_LINE_PADDING,
	GC_PFNC_IMAGE_PADDING,
};

#define GC_PFNC_MAX_PLANES 3

struct gc_pfnc_plane {
	size_t offset;
	size_t size;
	size_t stride;	/* Zero when pixels are packed across line boundaries. */
	uint32_t width;
	uint32_t height;
};

struct gc_pfnc_layout {
	size_t size;
	unsigned int plane_count;
	struct gc_pfnc_plane planes[GC_PFNC_MAX_PLANES];
};

size_t gc_pfnc_count(void);
const struct gc_pfnc_format *gc_pfnc_at(size_t index);
const struct gc_pfnc_format *gc_pfnc_find(uint32_t code);
const struct gc_pfnc_format *gc_pfnc_find_name(const char *name);
const char *gc_pfnc_name(uint32_t code);
/* Return the first plane row size with line padding. */
int gc_pfnc_row_size(uint32_t code, uint32_t width, size_t *size);
/* Planes are consecutive. Add x_padding to each row and y_padding to the image. */
int gc_pfnc_get_layout(uint32_t code, uint32_t width, uint32_t height,
			enum gc_pfnc_packing packing, size_t x_padding, size_t y_padding,
			struct gc_pfnc_layout *layout);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_PFNC_H */
