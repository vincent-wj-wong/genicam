/* GenICam GenTL 1.6 sections 5.4-5.5, Chunk and Multipart queries. */
#include "stream.h"

#include <genicam/pfnc.h>

uint64_t tl_pixel_namespace(uint32_t code)
{
	const struct gc_pfnc_format *format = gc_pfnc_find(code);

	if (!code)
		return PIXELFORMAT_NAMESPACE_UNKNOWN;
	return format && format->code_namespace == GC_PFNC_NAMESPACE_GVSP ?
	       PIXELFORMAT_NAMESPACE_GEV : PIXELFORMAT_NAMESPACE_PFNC_32BIT;
}

GC_API DSGetBufferChunkData(DS_HANDLE handle, BUFFER_HANDLE buffer_handle,
			     SINGLE_CHUNK_DATA *entries, size_t *count)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	const struct gc_frame *frame;
	struct gc_transport_chunk chunk;
	const struct gc_host_transport *transport;
	const uint8_t *data;
	GC_ERROR rc = GC_ERR_SUCCESS;
	size_t capacity;
	size_t cursor;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	capacity = entries ? *count : 0;
	*count = 0;
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	if (!buffer) {
		rc = GC_ERR_INVALID_BUFFER;
		goto out;
	}
	frame = &buffer->frame;
	transport = tl_device_transport(stream->parent);
	if (buffer->composite || !frame->chunk_size || !transport->chunk_next) {
		rc = GC_ERR_NO_DATA;
		goto out;
	}
	if (frame->chunk_offset > frame->size ||
	    frame->chunk_size > frame->size - frame->chunk_offset) {
		rc = GC_ERR_PARSING_CHUNK_DATA;
		goto out;
	}
	data = (const uint8_t *)buffer->memory + frame->chunk_offset;
	cursor = frame->chunk_size;
	while (cursor) {
		if (transport->chunk_next(data, &cursor, &chunk)) {
			rc = GC_ERR_PARSING_CHUNK_DATA;
			break;
		}
		if (entries) {
			if (*count == capacity) {
				rc = GC_ERR_BUFFER_TOO_SMALL;
				break;
			}
			entries[*count] = (SINGLE_CHUNK_DATA) {
				.ChunkID = chunk.id,
				.ChunkOffset = (ptrdiff_t)(frame->chunk_offset + chunk.offset),
				.ChunkLength = chunk.size,
			};
		}
		(*count)++;
	}
out:
	osal_mutex_unlock(stream->lock);
	return tl_result(rc);
}

GC_API DSGetNumBufferParts(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t *count)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	GC_ERROR rc = GC_ERR_SUCCESS;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*count = 0;
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	if (!buffer)
		rc = GC_ERR_INVALID_BUFFER;
	else if (buffer->frame.payload_type != GC_PAYLOAD_MULTIPART)
		rc = GC_ERR_NO_DATA;
	else
		*count = (uint32_t)buffer->frame.part_count;
	osal_mutex_unlock(stream->lock);
	return tl_result(rc);
}

static size_t gentl_part_type(uint16_t type)
{
	if (type >= GC_PART_IMAGE_2D && type <= GC_PART_CONFIDENCE_MAP)
		return type;
	if (type == GC_PART_JPEG)
		return PART_DATATYPE_JPEG;
	if (type == GC_PART_JPEG2000)
		return PART_DATATYPE_JPEG2000;
	return PART_DATATYPE_UNKNOWN;
}

static GC_ERROR part_info(const struct tl_buffer *buffer, uint32_t index,
			    BUFFER_PART_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	const struct gc_frame_part *part;
	int image;

	if (buffer->frame.payload_type != GC_PAYLOAD_MULTIPART)
		return tl_result(GC_ERR_NO_DATA);
	if (index >= buffer->frame.part_count)
		return tl_result(GC_ERR_INVALID_INDEX);
	part = &buffer->parts[index];
	image = part->type >= GC_PART_IMAGE_2D && part->type <= GC_PART_CONFIDENCE_MAP;
	switch (cmd) {
	case BUFFER_PART_INFO_BASE:
		return TL_NUM(PTR, void *, (uint8_t *)buffer->segments[0].base + part->offset);
	case BUFFER_PART_INFO_DATA_SIZE:
		return TL_NUM(SIZET, size_t, part->size);
	case BUFFER_PART_INFO_DATA_TYPE:
		return TL_NUM(SIZET, size_t, gentl_part_type(part->type));
	case BUFFER_PART_INFO_DATA_FORMAT:
		return TL_NUM(UINT64, uint64_t, part->format);
	case BUFFER_PART_INFO_DATA_FORMAT_NAMESPACE:
		return TL_NUM(UINT64, uint64_t, image ? tl_pixel_namespace(part->format) :
						      PIXELFORMAT_NAMESPACE_UNKNOWN);
	case BUFFER_PART_INFO_WIDTH:
		return TL_NUM(SIZET, size_t, part->width);
	case BUFFER_PART_INFO_HEIGHT:
		return TL_NUM(SIZET, size_t, part->height);
	case BUFFER_PART_INFO_DELIVERED_IMAGEHEIGHT:
		return TL_NUM(SIZET, size_t, part->delivered_height);
	case BUFFER_PART_INFO_XOFFSET:
		return TL_NUM(SIZET, size_t, part->x_offset);
	case BUFFER_PART_INFO_YOFFSET:
		return TL_NUM(SIZET, size_t, part->y_offset);
	case BUFFER_PART_INFO_XPADDING:
		return TL_NUM(SIZET, size_t, part->x_padding);
	case BUFFER_PART_INFO_SOURCE_ID:
		return TL_NUM(UINT64, uint64_t, part->source_id);
	case BUFFER_PART_INFO_REGION_ID:
		return TL_NUM(UINT64, uint64_t, part->region_id);
	case BUFFER_PART_INFO_DATA_PURPOSE_ID:
		return TL_NUM(UINT64, uint64_t, part->purpose_id);
	default:
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	}
}

GC_API DSGetBufferPartInfo(DS_HANDLE handle, BUFFER_HANDLE buffer_handle, uint32_t index,
			     BUFFER_PART_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	GC_ERROR rc;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	rc = buffer ? part_info(buffer, index, cmd, type, data, size) :
		      tl_result(GC_ERR_INVALID_BUFFER);
	osal_mutex_unlock(stream->lock);
	return rc;
}

GC_API DSGetBufferPartInfoStacked(DS_HANDLE handle, BUFFER_HANDLE buffer_handle,
				    DS_BUFFER_PART_INFO_STACKED *entries, size_t count)
{
	struct tl_stream *stream = handle;
	const struct tl_buffer *buffer;
	INFO_DATATYPE type;
	size_t size;
	size_t i;

	if (!tl_is(stream, TL_STREAM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!entries || !count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(stream->lock);
	buffer = tl_find_buffer(stream, buffer_handle);
	if (!buffer || buffer->frame.payload_type != GC_PAYLOAD_MULTIPART) {
		osal_mutex_unlock(stream->lock);
		return tl_result(buffer ? GC_ERR_NO_DATA : GC_ERR_INVALID_BUFFER);
	}
	for (i = 0; i < count; i++) {
		size = entries[i].iSize;
		type = INFO_DATATYPE_UNKNOWN;
		entries[i].iResult = part_info(buffer, entries[i].iPartIndex, entries[i].iInfoCmd,
					       &type, entries[i].pBuffer, &size);
		entries[i].iSize = size;
		entries[i].iType = type;
	}
	osal_mutex_unlock(stream->lock);
	return GC_ERR_SUCCESS;
}
