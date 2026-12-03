#ifndef GC_GENDC_INTERNAL_H
#define GC_GENDC_INTERNAL_H

#include <genicam/gendc.h>

/* Descriptor bytes must be present within descriptor_limit. */
int gc_gendc_open_bounded(const void *data, size_t size, size_t descriptor_limit,
			  struct gc_gendc_view *view);

#endif /* GC_GENDC_INTERNAL_H */
