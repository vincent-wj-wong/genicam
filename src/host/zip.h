#ifndef GC_HOST_ZIP_H
#define GC_HOST_ZIP_H

#include "common/internal.h"

struct gc_zip {
	const uint8_t *data;
	const uint8_t *directory;
	size_t length;
	uint16_t count;
};

struct gc_zip_entry {
	const uint8_t *record;
	const uint8_t *name;
	size_t name_size;
	uint32_t size;
	uint16_t method;
};

int gc_zip_open(const void *bytes, size_t size, struct gc_zip *zip);
/* Initialize *cursor to zero. */
int gc_zip_next(const struct gc_zip *zip, size_t *cursor, struct gc_zip_entry *entry);
int gc_zip_find(const struct gc_zip *zip, const char *name, struct gc_zip_entry *entry);
int gc_zip_unpack(const struct gc_zip *zip, const struct gc_zip_entry *entry,
		   size_t limit, void **data, size_t *length);

#endif /* GC_HOST_ZIP_H */
