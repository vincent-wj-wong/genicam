/* GenICam GenTL 1.6 section 5.7 GenDC flow metadata. */
#include "stream.h"

#include <genicam/gendc.h>

#include <stdlib.h>

static int read_blob(const struct tl_stream *stream, enum gc_stream_blob blob,
		      size_t offset, void *data, size_t *size)
{
	const struct gc_host_transport *transport = tl_device_transport(stream->parent);

	if (!transport->stream_blob)
		return GC_UNSUPPORTED;
	return transport->stream_blob(stream->parent->device, blob, offset, data, size);
}

GC_ERROR tl_stream_blob_info(const struct tl_stream *stream, enum gc_stream_blob blob,
			       INFO_DATATYPE *type, void *data, size_t *size)
{
	size_t capacity;
	size_t length;
	int rc;

	if (!size)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	rc = read_blob(stream, blob, 0, NULL, &length);
	if (rc)
		return tl_status(rc);
	capacity = data ? *size : 0;
	*size = length;
	if (type)
		*type = INFO_DATATYPE_BUFFER;
	if (!data)
		return GC_ERR_SUCCESS;
	if (capacity < length)
		return tl_result(GC_ERR_BUFFER_TOO_SMALL);
	return tl_status(read_blob(stream, blob, 0, data, size));
}

static GC_ERROR flow_table(const struct tl_stream *stream, struct gc_gendc_flow_table *table)
{
	uint8_t *wire;
	size_t length;
	size_t bytes;
	int rc;

	rc = read_blob(stream, GC_STREAM_FLOW_TABLE, 0, NULL, &length);
	if (rc == GC_NOT_FOUND || rc == GC_UNSUPPORTED)
		return tl_result(GC_ERR_NO_DATA);
	if (rc)
		return tl_status(rc);
	if (length < GC_GENDC_FLOW_TABLE_SIZE(1) ||
	    length > GC_GENDC_FLOW_TABLE_SIZE(GC_GENDC_MAX_FLOWS))
		return tl_status(GC_PROTOCOL);
	wire = malloc(length);
	if (!wire)
		return tl_status(GC_NOMEM);
	bytes = length;
	rc = read_blob(stream, GC_STREAM_FLOW_TABLE, 0, wire, &bytes);
	if (!rc)
		rc = bytes == length ? gc_gendc_flow_table_open(wire, bytes, table) : GC_PROTOCOL;
	if (rc)
		free(wire);
	return tl_status(rc);
}

GC_ERROR tl_flow_limits(struct tl_stream *stream, size_t **sizes, size_t *count)
{
	struct gc_gendc_flow_table table;
	size_t *result = NULL;
	uint64_t length;
	uint32_t i;
	GC_ERROR rc;

	*sizes = NULL;
	*count = 0;
	rc = flow_table(stream, &table);
	if (rc == GC_ERR_NO_DATA)
		return GC_ERR_SUCCESS;
	if (rc)
		return rc;
	if (table.count > TL_MAX_SEGMENTS) {
		rc = GC_ERR_RESOURCE_EXHAUSTED;
		goto out;
	}
	result = malloc(table.count * sizeof(*result));
	if (!result) {
		rc = GC_ERR_OUT_OF_MEMORY;
		goto out;
	}
	for (i = 0; i < table.count; i++) {
		gc_gendc_flow_size(&table, i, &length);
		if (length > SIZE_MAX) {
			rc = GC_ERR_INVALID_VALUE;
			goto out;
		}
		result[i] = (size_t)length;
	}
	*sizes = result;
	*count = table.count;
	result = NULL;
out:
	free(result);
	free((void *)table.data);
	return tl_result(rc);
}

GC_API DSGetNumFlows(DS_HANDLE handle, uint32_t *count)
{
	struct gc_gendc_flow_table table;
	GC_ERROR rc;

	if (!tl_is(handle, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*count = 0;
	rc = flow_table(handle, &table);
	if (!rc) {
		*count = table.count;
		free((void *)table.data);
	}
	return rc;
}

GC_API DSGetFlowInfo(DS_HANDLE handle, uint32_t index, FLOW_INFO_CMD cmd,
		      INFO_DATATYPE *type, void *data, size_t *size)
{
	struct gc_gendc_flow_table table;
	uint64_t flow_size;
	GC_ERROR rc;
	int status;

	if (!tl_is(handle, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (cmd != FLOW_INFO_SIZE)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	rc = flow_table(handle, &table);
	if (rc)
		return rc;
	status = gc_gendc_flow_size(&table, index, &flow_size);
	free((void *)table.data);
	if (status)
		return tl_result(GC_ERR_INVALID_INDEX);
	if (flow_size > SIZE_MAX)
		return tl_result(GC_ERR_INVALID_VALUE);
	return TL_NUM(SIZET, size_t, (size_t)flow_size);
}
