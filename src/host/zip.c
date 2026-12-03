/* Bounded ZIP32 input for GenICam GenApi 2.1.1 and FWUpdate 1.0.1. */
#include "host/zip.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

int gc_zip_open(const void *bytes, size_t size, struct gc_zip *zip)
{
	const uint8_t *data = bytes;
	size_t cursor;
	size_t end;
	uint32_t offset, length;
	uint16_t count;
	struct gc_zip_entry entry;
	int rc;

	if (!data || !zip || size < 22)
		return GC_PROTOCOL;
	end = size - 22;
	while (gc_le32(data + end) != 0x06054b50 ||
	       gc_le16(data + end + 20) != size - end - 22) {
		if (!end || size - end >= 65557)
			return GC_PROTOCOL;
		end--;
	}
	count = gc_le16(data + end + 10);
	if (gc_le16(data + end + 4) || gc_le16(data + end + 6) ||
	    count != gc_le16(data + end + 8) || count == UINT16_MAX)
		return GC_UNSUPPORTED;
	offset = gc_le32(data + end + 16);
	length = gc_le32(data + end + 12);
	if (offset > end || length > end - offset)
		return GC_PROTOCOL;
	*zip = (struct gc_zip){ data, data + offset, length, count };
	cursor = 0;
	while (count--) {
		rc = gc_zip_next(zip, &cursor, &entry);
		if (rc)
			return GC_PROTOCOL;
	}
	return cursor == length ? GC_OK : GC_PROTOCOL;
}

int gc_zip_next(const struct gc_zip *zip, size_t *cursor, struct gc_zip_entry *entry)
{
	const uint8_t *record;
	size_t length;

	if (*cursor == zip->length)
		return GC_NOT_FOUND;
	if (*cursor > zip->length || zip->length - *cursor < 46)
		return GC_PROTOCOL;
	record = zip->directory + *cursor;
	if (gc_le32(record) != 0x02014b50 || gc_le16(record + 34))
		return GC_PROTOCOL;
	*entry = (struct gc_zip_entry){
		.record = record,
		.name = record + 46,
		.name_size = gc_le16(record + 28),
		.size = gc_le32(record + 24),
		.method = gc_le16(record + 10),
	};
	length = 46 + entry->name_size + gc_le16(record + 30) + gc_le16(record + 32);
	if (!entry->name_size || length > zip->length - *cursor)
		return GC_PROTOCOL;
	*cursor += length;
	return GC_OK;
}

int gc_zip_find(const struct gc_zip *zip, const char *name, struct gc_zip_entry *entry)
{
	struct gc_zip_entry candidate;
	size_t length = strlen(name);
	size_t cursor = 0;
	int found = 0;
	int rc;

	while (!(rc = gc_zip_next(zip, &cursor, &candidate))) {
		if (candidate.name_size != length || memcmp(candidate.name, name, length))
			continue;
		if (found)
			return GC_PROTOCOL;
		*entry = candidate;
		found = 1;
	}
	return rc == GC_NOT_FOUND && found ? GC_OK : rc;
}

int gc_zip_unpack(const struct gc_zip *zip, const struct gc_zip_entry *entry,
		   size_t limit, void **out, size_t *length)
{
	const uint8_t *record = entry->record;
	const uint8_t *local;
	size_t end = (size_t)(zip->directory - zip->data);
	uint32_t offset = gc_le32(record + 42);
	uint32_t compressed = gc_le32(record + 20);
	uint32_t expanded = entry->size;
	uint16_t flags = gc_le16(record + 8);
	uint8_t *data;
	size_t local_size;
	size_t start;
	z_stream stream = { 0 };
	int rc;

	if (flags & ~(uint16_t)0x080e || (entry->method && entry->method != 8))
		return GC_UNSUPPORTED;
	if (expanded > limit || compressed > UINT_MAX || expanded > UINT_MAX ||
	    offset > end || end - offset < 30)
		return GC_PROTOCOL;
	local = zip->data + offset;
	local_size = 30 + (size_t)gc_le16(local + 26) + gc_le16(local + 28);
	if (gc_le32(local) != 0x04034b50 || gc_le16(local + 6) != flags ||
	    gc_le16(local + 8) != entry->method ||
	    gc_le16(local + 26) != entry->name_size || local_size > end - offset ||
	    compressed > end - offset - local_size ||
	    memcmp(local + 30, entry->name, entry->name_size))
		return GC_PROTOCOL;
	if (!(flags & 8) &&
	    (gc_le32(local + 14) != gc_le32(record + 16) ||
	     gc_le32(local + 18) != compressed || gc_le32(local + 22) != expanded))
		return GC_PROTOCOL;

	start = offset + local_size;
	data = malloc(expanded ? expanded : 1);
	if (!data)
		return GC_NOMEM;
	if (entry->method == 0) {
		if (compressed != expanded)
			goto malformed;
		memcpy(data, zip->data + start, expanded);
	} else {
		stream.next_in = (Bytef *)(zip->data + start);
		stream.avail_in = compressed;
		stream.next_out = data;
		stream.avail_out = expanded ? expanded : 1;
		if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
			goto malformed;
		rc = inflate(&stream, Z_FINISH);
		inflateEnd(&stream);
		if (rc != Z_STREAM_END || stream.total_out != expanded ||
		    stream.total_in != compressed)
			goto malformed;
	}
	if (crc32(0, data, expanded) != gc_le32(record + 16))
		goto malformed;
	*out = data;
	*length = expanded;
	return GC_OK;

malformed:
	free(data);
	return GC_PROTOCOL;
}
