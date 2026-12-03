/* GenICam PFNC 2.5 layout rules and the 2026-05-13 pixel format value list. */
#include <genicam/pfnc.h>

#include "common/internal.h"

#include <string.h>

struct pixel_format {
	struct gc_pfnc_format info;
	uint8_t bits;
	uint8_t group;
	uint8_t chroma_divisor;
};

static const struct pixel_format formats[] = {
#define GC_PFNC_FORMAT(symbol, name, code, family, bits, group, planes, subsample) \
	{ { #name, code, GC_PFNC_NAMESPACE_##family, planes }, bits, group, subsample },
#include <genicam/standard/pfnc-formats.inc>
#undef GC_PFNC_FORMAT
};

static const struct pixel_format *find_format(uint32_t code)
{
	size_t low = 0;
	size_t high = ARRAY_SIZE(formats);
	size_t middle;

	while (low < high) {
		middle = low + (high - low) / 2;
		if (code < formats[middle].info.code)
			high = middle;
		else if (code > formats[middle].info.code)
			low = middle + 1;
		else
			return &formats[middle];
	}
	return NULL;
}

size_t gc_pfnc_count(void)
{
	return ARRAY_SIZE(formats);
}

const struct gc_pfnc_format *gc_pfnc_at(size_t index)
{
	return index < ARRAY_SIZE(formats) ? &formats[index].info : NULL;
}

const struct gc_pfnc_format *gc_pfnc_find(uint32_t code)
{
	const struct pixel_format *format = find_format(code);

	return format ? &format->info : NULL;
}

const struct gc_pfnc_format *gc_pfnc_find_name(const char *name)
{
	size_t i;

	if (!name)
		return NULL;
	for (i = 0; i < ARRAY_SIZE(formats); i++) {
		if (!strcmp(formats[i].info.name, name))
			return &formats[i].info;
	}
	return NULL;
}

const char *gc_pfnc_name(uint32_t code)
{
	const struct gc_pfnc_format *format = gc_pfnc_find(code);

	return format ? format->name : NULL;
}

static int bytes_for_pixels(uint64_t pixels, unsigned int bits,
			    unsigned int group, size_t *bytes)
{
	uint64_t groups = pixels / group + !!(pixels % group);
	unsigned int group_bits = bits * group;
	unsigned int tail = ((unsigned int)(groups % 8) * group_bits + 7) / 8;
	uint64_t size;

	if (groups / 8 > (UINT64_MAX - tail) / group_bits)
		return GC_INVALID;
	size = (groups / 8) * group_bits + tail;
	if (size > SIZE_MAX)
		return GC_INVALID;
	*bytes = (size_t)size;
	return GC_OK;
}

int gc_pfnc_row_size(uint32_t code, uint32_t width, size_t *size)
{
	const struct pixel_format *format = find_format(code);

	if (!size || !width)
		return GC_INVALID;
	if (!format)
		return GC_UNSUPPORTED;
	return bytes_for_pixels(width, format->bits, format->group, size);
}

int gc_pfnc_get_layout(uint32_t code, uint32_t width, uint32_t height,
			enum gc_pfnc_packing packing, size_t x_padding, size_t y_padding,
			struct gc_pfnc_layout *layout)
{
	const struct pixel_format *format = find_format(code);
	struct gc_pfnc_layout result = { 0 };
	struct gc_pfnc_plane *plane;
	unsigned int bits;
	unsigned int i;
	int rc;

	if (!layout || !width || !height ||
	    (packing != GC_PFNC_LINE_PADDING && packing != GC_PFNC_IMAGE_PADDING) ||
	    (packing == GC_PFNC_IMAGE_PADDING && x_padding))
		return GC_INVALID;
	if (!format)
		return GC_UNSUPPORTED;
	result.plane_count = format->info.plane_count;
	for (i = 0; i < result.plane_count; i++) {
		plane = &result.planes[i];
		plane->width = width;
		plane->height = height;
		bits = format->bits;
		if (i && format->chroma_divisor) {
			plane->width = width / 2 + width % 2;
			plane->height = height / format->chroma_divisor +
					!!(height % format->chroma_divisor);
			bits = 16;
		}

		rc = bytes_for_pixels(plane->width, bits, format->group, &plane->stride);
		if (rc || x_padding > SIZE_MAX - plane->stride)
			return GC_INVALID;
		plane->stride += x_padding;
		if (packing == GC_PFNC_IMAGE_PADDING) {
			rc = bytes_for_pixels((uint64_t)plane->width * plane->height,
					      bits, format->group, &plane->size);
			if (rc)
				return rc;
			if (plane->width % format->group || (uint64_t)plane->width * bits % 8)
				plane->stride = 0;
		} else {
			if (plane->height > SIZE_MAX / plane->stride)
				return GC_INVALID;
			plane->size = plane->stride * plane->height;
		}
		if (plane->size > SIZE_MAX - result.size)
			return GC_INVALID;
		plane->offset = result.size;
		result.size += plane->size;
	}
	if (y_padding > SIZE_MAX - result.size)
		return GC_INVALID;
	result.size += y_padding;
	*layout = result;
	return GC_OK;
}
