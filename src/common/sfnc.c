/* GenICam SFNC 2.8.0 and GenTL SFNC 1.2.0 reference lookup. */
#include <genicam/sfnc.h>

#include "common/internal.h"

#include <string.h>

#include "sfnc-features.inc"

struct sfnc_catalog {
	const struct gc_sfnc_feature *features;
	size_t count;
};

static const struct sfnc_catalog catalogs[] = {
	[GC_SFNC_SCOPE_DEVICE] = { device_features, ARRAY_SIZE(device_features) },
	[GC_SFNC_SCOPE_TL_SYSTEM] = { tl_system_features, ARRAY_SIZE(tl_system_features) },
	[GC_SFNC_SCOPE_TL_INTERFACE] = { tl_interface_features, ARRAY_SIZE(tl_interface_features) },
	[GC_SFNC_SCOPE_TL_DEVICE] = { tl_device_features, ARRAY_SIZE(tl_device_features) },
	[GC_SFNC_SCOPE_TL_STREAM] = { tl_stream_features, ARRAY_SIZE(tl_stream_features) },
	[GC_SFNC_SCOPE_TL_BUFFER] = { tl_buffer_features, ARRAY_SIZE(tl_buffer_features) },
};

size_t gc_sfnc_count(enum gc_sfnc_scope scope)
{
	return (unsigned int)scope < ARRAY_SIZE(catalogs) ? catalogs[scope].count : 0;
}

const struct gc_sfnc_feature *gc_sfnc_at(enum gc_sfnc_scope scope, size_t index)
{
	return index < gc_sfnc_count(scope) ? &catalogs[scope].features[index] : NULL;
}

const struct gc_sfnc_feature *gc_sfnc_find(enum gc_sfnc_scope scope, const char *name)
{
	size_t low = 0;
	size_t high = gc_sfnc_count(scope);
	const struct gc_sfnc_feature *feature;
	size_t middle;
	int cmp;

	if (!name)
		return NULL;
	while (low < high) {
		middle = low + (high - low) / 2;
		feature = &catalogs[scope].features[middle];
		cmp = strcmp(name, feature->name);
		if (cmp < 0)
			high = middle;
		else if (cmp > 0)
			low = middle + 1;
		else
			return feature;
	}
	return NULL;
}
