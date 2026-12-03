/* Verify the full PFNC value list and SFNC reference catalogs. */
#include <genicam/pfnc.h>
#include <genicam/sfnc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(GC_PFNC_MONO10PACKED == 0x010c0004, "Mono10Packed");
_Static_assert(GC_PFNC_MONO10P == 0x010a0046, "Mono10p");
_Static_assert(GC_PFNC_COORD3D_ABC64F_PLANAR == 0x02c0012a, "Coord3D_ABC64f_Planar");
_Static_assert(GC_PFNC_MONO32F == 0x0120012f, "Mono32f");
_Static_assert(GC_PFNC_RGB32F == 0x02600130, "RGB32f");
_Static_assert(GC_PFNC_BGR32F == 0x02600131, "BGR32f");

#define CHECK(condition) do {						\
	if (!(condition)) {						\
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,		\
			#condition);						\
		exit(EXIT_FAILURE);					\
	}								\
} while (0)

static void check_formats(void)
{
	const struct gc_pfnc_format *format;
	struct gc_pfnc_layout layout;
	size_t i;
	size_t legacy = 0;

	CHECK(gc_pfnc_count() == 288);
	for (i = 0; i < gc_pfnc_count(); i++) {
		format = gc_pfnc_at(i);
		CHECK(format && gc_pfnc_find(format->code) == format);
		CHECK(gc_pfnc_find_name(format->name) == format);
		CHECK(gc_pfnc_get_layout(format->code, 8, 4, GC_PFNC_LINE_PADDING,
					  0, 0, &layout) == GC_OK);
		CHECK(layout.plane_count == format->plane_count && layout.size);
		legacy += format->code_namespace == GC_PFNC_NAMESPACE_GVSP;
	}
	CHECK(legacy == 12 && !gc_pfnc_at(i));
	CHECK(!gc_pfnc_find(0) && !gc_pfnc_find_name("Unknown"));
	CHECK(gc_pfnc_get_layout(GC_PFNC_COORD3D_ABC64F, UINT32_MAX, UINT32_MAX,
				  GC_PFNC_IMAGE_PADDING, 0, 0, &layout) == GC_INVALID);
	CHECK(gc_pfnc_get_layout(GC_PFNC_MONO8, 1, 1, GC_PFNC_LINE_PADDING,
				  SIZE_MAX, 0, &layout) == GC_INVALID);
}

static void check_layouts(void)
{
	struct gc_pfnc_layout layout;
	size_t row;

	CHECK(gc_pfnc_get_layout(GC_PFNC_MONO1P, 5, 3, GC_PFNC_LINE_PADDING,
				  0, 0, &layout) == GC_OK);
	CHECK(layout.size == 3 && layout.planes[0].stride == 1);
	CHECK(gc_pfnc_get_layout(GC_PFNC_MONO1P, 5, 3, GC_PFNC_IMAGE_PADDING,
				  0, 0, &layout) == GC_OK);
	CHECK(layout.size == 2 && layout.planes[0].stride == 0);
	CHECK(gc_pfnc_row_size(GC_PFNC_MONO10PACKED, 5, &row) == GC_OK && row == 9);
	CHECK(gc_pfnc_row_size(GC_PFNC_YCBCR422_10P, 3, &row) == GC_OK && row == 10);
	CHECK(gc_pfnc_row_size(GC_PFNC_YUV411_8_UYYVYY, 5, &row) == GC_OK && row == 12);
	CHECK(gc_pfnc_row_size(GC_PFNC_R10_DEPRECATED, 5, &row) == GC_OK && row == 10);
	CHECK(gc_pfnc_get_layout(GC_PFNC_RGB8_PLANAR, 3, 2, GC_PFNC_LINE_PADDING,
				  2, 3, &layout) == GC_OK);
	CHECK(layout.size == 33 && layout.plane_count == 3 && layout.planes[2].offset == 20);
	CHECK(gc_pfnc_get_layout(GC_PFNC_YCBCR420_8_YY_CBCR_SEMIPLANAR, 5, 3,
				  GC_PFNC_LINE_PADDING, 0, 0, &layout) == GC_OK);
	CHECK(layout.size == 27 && layout.plane_count == 2 && layout.planes[1].stride == 6 &&
	      layout.planes[1].width == 3 && layout.planes[1].height == 2);
}

static void check_sfnc(void)
{
	const size_t counts[] = { 811, 30, 52, 33, 35, 35 };
	const struct gc_sfnc_feature *feature;
	enum gc_sfnc_scope scope;
	size_t i;

	for (scope = GC_SFNC_SCOPE_DEVICE; scope <= GC_SFNC_SCOPE_TL_BUFFER; scope++) {
		CHECK(gc_sfnc_count(scope) == counts[scope]);
		for (i = 0; i < counts[scope]; i++) {
			feature = gc_sfnc_at(scope, i);
			CHECK(feature && gc_sfnc_find(scope, feature->name) == feature);
		}
		CHECK(!gc_sfnc_at(scope, i));
	}
	feature = gc_sfnc_find(GC_SFNC_SCOPE_DEVICE, GC_SFNC_EXPOSURE_TIME);
	CHECK(feature && feature->type == GC_SFNC_TYPE_FLOAT && !strcmp(feature->unit, "us"));
	feature = gc_sfnc_find(GC_SFNC_SCOPE_DEVICE, GC_SFNC_TRIGGER_MODE);
	CHECK(feature && feature->type == GC_SFNC_TYPE_ENUMERATION && feature->enum_count == 2);
	CHECK(!strcmp(feature->enum_entries[0], "Off") && !strcmp(feature->enum_entries[1], "On"));
	feature = gc_sfnc_find(GC_SFNC_SCOPE_TL_BUFFER, GC_TL_SFNC_BUFFER_PIXEL_FORMAT);
	CHECK(feature && feature->enum_count == 258 && feature->access == GC_SFNC_READ_ONLY);
	CHECK(!gc_sfnc_find(GC_SFNC_SCOPE_TL_SYSTEM, GC_SFNC_TRIGGER_MODE));
}

int main(void)
{
	check_formats();
	check_layouts();
	check_sfnc();
	return EXIT_SUCCESS;
}
