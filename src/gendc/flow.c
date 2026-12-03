/* GenICam GenDC 1.2 section 3.2.1 Flow Mapping Table. */
#include <genicam/gendc.h>

#include "common/internal.h"

#define FLOW_HEADER_TYPE 0x7000
#define FLOW_HEADER_SIZE GC_GENDC_FLOW_TABLE_SIZE(0)

int gc_gendc_flow_table_open(const void *data, size_t size,
			    struct gc_gendc_flow_table *table)
{
	const uint8_t *bytes = data;
	uint32_t count;

	if (!data || !table)
		return GC_INVALID;
	*table = (struct gc_gendc_flow_table){ 0 };
	if (size < FLOW_HEADER_SIZE || gc_le16(bytes) != FLOW_HEADER_TYPE)
		return GC_PROTOCOL;
	if (bytes[8] != 1 || bytes[9])
		return GC_UNSUPPORTED;
	count = gc_le32(bytes + 12);
	if (!count || count > GC_GENDC_MAX_FLOWS ||
	    size != GC_GENDC_FLOW_TABLE_SIZE(count) || gc_le32(bytes + 4) != size)
		return GC_PROTOCOL;
	*table = (struct gc_gendc_flow_table){ bytes, count };
	return GC_OK;
}

int gc_gendc_flow_size(const struct gc_gendc_flow_table *table, uint32_t index,
		       uint64_t *size)
{
	if (!table || !table->data || !size)
		return GC_INVALID;
	if (index >= table->count)
		return GC_NOT_FOUND;
	*size = gc_le64(table->data + GC_GENDC_FLOW_TABLE_SIZE(index));
	return GC_OK;
}

int gc_gendc_encode_flow_table(void *data, size_t size, const uint64_t *sizes,
			       uint32_t count)
{
	uint8_t *bytes = data;
	uint32_t length;
	uint32_t i;

	if (!data || !sizes || !count || count > GC_GENDC_MAX_FLOWS)
		return GC_INVALID;
	length = GC_GENDC_FLOW_TABLE_SIZE(count);
	if (size < length)
		return GC_BUFFER_SMALL;
	gc_put_le16(bytes, FLOW_HEADER_TYPE);
	gc_put_le16(bytes + 2, 0);
	gc_put_le32(bytes + 4, length);
	gc_put_le32(bytes + 8, 1);
	gc_put_le32(bytes + 12, count);
	for (i = 0; i < count; i++)
		gc_put_le64(bytes + GC_GENDC_FLOW_TABLE_SIZE(i), sizes[i]);
	return GC_OK;
}
