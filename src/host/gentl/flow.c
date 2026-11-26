/* GenICam GenTL 1.6 section 5.7 GenDC flow metadata. */
#include "stream.h"

#include "common/internal.h"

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

static GC_ERROR flow_table(struct tl_stream *stream, uint32_t *count)
{
	uint8_t header[16];
	size_t length;
	size_t bytes = sizeof(header);
	int rc;

	rc = read_blob(stream, GC_STREAM_FLOW_TABLE, 0, NULL, &length);
	if (rc == GC_NOT_FOUND || rc == GC_UNSUPPORTED)
		return tl_result(GC_ERR_NO_DATA);
	if (rc)
		return tl_status(rc);
	if (length < sizeof(header))
		return tl_result(GC_ERR_IO);
	rc = read_blob(stream, GC_STREAM_FLOW_TABLE, 0, header, &bytes);
	if (rc || bytes != sizeof(header))
		return tl_status(rc ? rc : GC_PROTOCOL);
	*count = gc_le32(header + 12);
	if (gc_le16(header) != 0x7000 || header[8] != 1 || gc_le32(header + 4) != length ||
	    !*count || *count > UINT16_MAX + 1U ||
	    length != sizeof(header) + *count * 8U)
		return tl_result(GC_ERR_IO);
	return GC_ERR_SUCCESS;
}

GC_ERROR tl_flow_limits(struct tl_stream *stream, size_t **sizes, size_t *count)
{
	uint8_t *wire;
	size_t *result;
	uint32_t flows;
	size_t bytes;
	uint32_t i;
	uint64_t length;
	GC_ERROR rc;

	*sizes = NULL;
	*count = 0;
	rc = flow_table(stream, &flows);
	if (rc == GC_ERR_NO_DATA)
		return GC_ERR_SUCCESS;
	if (rc)
		return rc;
	if (flows > TL_MAX_SEGMENTS)
		return tl_result(GC_ERR_RESOURCE_EXHAUSTED);
	wire = malloc((size_t)flows * 8);
	result = malloc((size_t)flows * sizeof(*result));
	if (!wire || !result) {
		rc = GC_ERR_OUT_OF_MEMORY;
		goto out;
	}
	bytes = (size_t)flows * 8;
	rc = tl_status(read_blob(stream, GC_STREAM_FLOW_TABLE, 16, wire, &bytes));
	if (rc || bytes != (size_t)flows * 8) {
		if (!rc)
			rc = GC_ERR_IO;
		goto out;
	}
	for (i = 0; i < flows; i++) {
		length = gc_le64(wire + (size_t)i * 8);
		if (length > SIZE_MAX) {
			rc = GC_ERR_INVALID_VALUE;
			goto out;
		}
		result[i] = (size_t)length;
	}
	*sizes = result;
	*count = flows;
	result = NULL;
out:
	free(result);
	free(wire);
	return tl_result(rc);
}

GC_API DSGetNumFlows(DS_HANDLE handle, uint32_t *count)
{
	if (!tl_is(handle, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*count = 0;
	return flow_table(handle, count);
}

GC_API DSGetFlowInfo(DS_HANDLE handle, uint32_t index, FLOW_INFO_CMD cmd,
		      INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_stream *stream = handle;
	uint8_t data_bytes[8];
	size_t bytes = sizeof(data_bytes);
	uint32_t count;
	uint64_t flow_size;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (cmd != FLOW_INFO_SIZE)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	rc = flow_table(stream, &count);
	if (rc)
		return rc;
	if (index >= count)
		return tl_result(GC_ERR_INVALID_INDEX);
	rc = tl_status(read_blob(stream, GC_STREAM_FLOW_TABLE, 16 + (size_t)index * 8,
				  data_bytes, &bytes));
	if (rc)
		return rc;
	if (bytes != sizeof(data_bytes))
		return tl_result(GC_ERR_IO);
	flow_size = gc_le64(data_bytes);
	if (flow_size > SIZE_MAX)
		return tl_result(GC_ERR_INVALID_VALUE);
	return TL_NUM(SIZET, size_t, (size_t)flow_size);
}
