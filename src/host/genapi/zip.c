/* GenICam GenApi 2.1.1 compressed device descriptions. */
#include "host/zip.h"

#include <string.h>

int gc_zip_xml(const uint8_t *bytes, size_t size, void **xml, size_t *xml_size)
{
	struct gc_zip zip;
	struct gc_zip_entry entry;
	size_t cursor = 0;
	int rc;

	if (size > GC_MAX_XML_SIZE)
		return GC_PROTOCOL;
	rc = gc_zip_open(bytes, size, &zip);
	if (rc)
		return rc;
	if (zip.count > 1024)
		return GC_UNSUPPORTED;
	while (!(rc = gc_zip_next(&zip, &cursor, &entry))) {
		if (entry.name_size >= 4 &&
		    !memcmp(entry.name + entry.name_size - 4, ".xml", 4)) {
			if (!entry.size)
				return GC_PROTOCOL;
			return gc_zip_unpack(&zip, &entry, GC_MAX_XML_SIZE, xml, xml_size);
		}
	}
	return rc;
}
