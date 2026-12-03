/* GigE Vision 1.2/2.x image and 3.0.00 section 25.4 GenDC reception. */
#include "gige.h"
#include "common/log.h"
#include "gvsp_chunk.h"
#include "gvsp_gendc.h"
#include "gvsp_multipart.h"
#include "transport/gige/wire/gvcp.h"
#include "transport/gige/wire/gvsp.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define DATA_LIMIT		(GEV_MIN_PACKET - GEV_UDP_OVERHEAD - GVSP_EXT_HEADER)
#define PACKET_LIMIT		(GC_IMAGE_LIMIT / DATA_LIMIT + 2)
#define PACKET_BITMAP		((PACKET_LIMIT + 7) / 8)
#define RESEND_INTERVAL_MS	10
#define RESEND_ATTEMPTS		3

struct gige_stream {
	struct gc_stream stream;
	struct gige_device *device;
	struct osal_mutex *lock;
	struct osal_wake *wake;
	osal_socket socket;
	struct osal_endpoint local;
	struct gc_stream_stats stats;
	uint32_t packet_size;
	uint32_t gendc_packets;
	uint32_t previous_config;
	struct gendc_range *ranges;
	struct multipart_rx multipart;
	struct osal_udp_rx *rx;
	size_t packet_offset;
	size_t packet_count;
	size_t packet_stride;
	const struct osal_datagram *packets;
	uint8_t seen[PACKET_BITMAP];
	size_t seen_bytes;
	int running;
	int receiving;
	int restore_config;
	int port_pending;
};

struct assembly {
	struct gc_frame frame;
	struct gendc_block gendc;
	unsigned int received;
	uint32_t last_data;
	uint32_t trailer;
	uint32_t short_packet;
	uint32_t max_data_id;
	size_t payload_size;
	size_t received_size;
	size_t expected_size;
	size_t image_size;
	uint64_t next_resend;
	unsigned int resend_attempts;
	uint16_t type;
	int extended;
	int active;
	int chunks;
};

static int newer_block(uint64_t previous, const struct gvsp_packet *packet)
{
	if (packet->extended)
		return packet->block - previous < (UINT64_C(1) << 63);
	return (uint16_t)(packet->block - previous) < 0x8000;
}

static int frame_leader(struct gige_stream *stream, struct assembly *assembly,
			const struct gvsp_packet *packet, struct gc_frame *frame)
{
	size_t expected = 0;
	uint16_t type;
	int rc;

	if (packet->size < 4)
		return GC_PROTOCOL;
	type = gc_be16(packet->body + 2);
	if (packet->id &&
	    (packet->extended || (type & ~GVSP_CHUNK_BIT) != GC_PAYLOAD_MULTIPART ||
	     packet->id != (packet->info & 0xff)))
		return GC_PROTOCOL;
	if (assembly->last_data)
		stream->seen_bytes = assembly->last_data / 8 + 1;
	memset(stream->seen, 0, stream->seen_bytes);
	stream->seen_bytes = 0;
	memset(assembly, 0, sizeof(*assembly));
	assembly->type = type;
	assembly->frame.data = frame->data;
	assembly->frame.capacity = frame->capacity;
	assembly->frame.timestamp_hz = stream->device->timestamp_hz;
	if (type == GC_PAYLOAD_GENDC) {
		if (!stream->gendc_packets)
			return GC_UNSUPPORTED;
		rc = gendc_read_leader(packet, &assembly->frame, &assembly->gendc);
		if (rc)
			return rc;
	} else if ((type & ~GVSP_CHUNK_BIT) == GC_PAYLOAD_MULTIPART) {
		rc = gige_multipart_leader(&stream->multipart, packet, &assembly->frame, type);
		if (rc)
			return rc;
	} else if (type == GC_PAYLOAD_CHUNK) {
		if (packet->size != GVSP_CHUNK_LEADER)
			return GC_PROTOCOL;
		assembly->frame.payload_type = GC_PAYLOAD_CHUNK;
		assembly->frame.block_id = packet->block;
		assembly->frame.timestamp = gc_be64(packet->body + 4);
		assembly->chunks = 1;
	} else {
		rc = gvsp_read_image_leader(packet, &assembly->frame);
		if (rc)
			return rc;
		rc = gc_gvsp_image_layout(&assembly->frame, &expected);
		if (rc && rc != GC_UNSUPPORTED)
			return rc;
		if (expected > frame->capacity)
			return GC_BUFFER_SMALL;
		assembly->chunks = type == GVSP_LEGACY_CHUNK || (type & GVSP_CHUNK_BIT);
		assembly->image_size = expected;
		if (!assembly->chunks)
			assembly->expected_size = expected;
	}
	assembly->payload_size = stream->packet_size - GEV_UDP_OVERHEAD -
				 (packet->extended ? GVSP_EXT_HEADER : GVSP_HEADER);
	assembly->max_data_id = (uint32_t)(GC_IMAGE_LIMIT / assembly->payload_size) + 1;
	assembly->extended = packet->extended;
	assembly->active = 1;
	assembly->next_resend = osal_deadline(RESEND_INTERVAL_MS);
	return GC_OK;
}

static int frame_data(struct gige_stream *stream, struct assembly *assembly,
		      const struct gvsp_packet *packet)
{
	uint32_t id = packet->id;
	size_t offset;
	size_t end;
	size_t copy;
	uint8_t *word;
	uint8_t bit;

	if (!id || id >= PACKET_LIMIT || !packet->size ||
	    packet->size > assembly->payload_size ||
	    id > assembly->max_data_id ||
	    (assembly->trailer && id >= assembly->trailer))
		return GC_PROTOCOL;
	offset = (id - 1) * assembly->payload_size;
	end = offset + packet->size;
	if (end > GC_IMAGE_LIMIT)
		return GC_PROTOCOL;
	if (!assembly->chunks && assembly->expected_size &&
	    (end > assembly->expected_size ||
	     (packet->size < assembly->payload_size &&
	      end != assembly->expected_size)))
		return GC_PROTOCOL;
	if (offset >= assembly->frame.capacity ||
	    (!assembly->chunks && end > assembly->frame.capacity))
		return GC_BUFFER_SMALL;
	copy = assembly->frame.capacity - offset;
	if (copy > packet->size)
		copy = packet->size;
	if ((assembly->short_packet && id > assembly->short_packet) ||
	    (packet->size < assembly->payload_size && id < assembly->last_data))
		return GC_PROTOCOL;

	word = &stream->seen[id / 8];
	bit = (uint8_t)(1U << (id % 8));
	if (*word & bit) {
		stream->stats.duplicates++;
		return GC_OK;
	}

	memcpy((uint8_t *)assembly->frame.data + offset, packet->body, copy);
	*word |= bit;
	if (id > assembly->last_data) {
		assembly->last_data = id;
		assembly->received_size = end;
	}
	if (packet->size < assembly->payload_size)
		assembly->short_packet = id;
	assembly->received++;
	return GC_OK;
}

static int frame_trailer(struct assembly *assembly,
			 const struct gvsp_packet *packet)
{
	int rc;

	if (packet->id < 2 ||
	    packet->id > PACKET_LIMIT ||
	    packet->id <= assembly->last_data ||
	    (assembly->trailer && assembly->trailer != packet->id) ||
	    (assembly->short_packet && assembly->short_packet != packet->id - 1))
		return GC_PROTOCOL;
	if (assembly->trailer)
		return GC_OK;
	if (assembly->chunks) {
		if (packet->size < 4 || gc_be16(packet->body + 2) != assembly->type)
			return GC_PROTOCOL;
		rc = gige_chunk_trailer(&assembly->frame, packet->body, packet->size);
		if (rc)
			return rc;
		assembly->expected_size = assembly->frame.chunk_size;
	} else if (gvsp_read_image_trailer(packet->body, packet->size,
					   assembly->frame.height) ||
		   (gc_be16(packet->body + 2) & GVSP_CHUNK_BIT)) {
		return GC_PROTOCOL;
	}
	if (assembly->expected_size &&
	    (assembly->expected_size - 1) / assembly->payload_size + 2 !=
	    packet->id)
		return GC_PROTOCOL;
	assembly->trailer = packet->id;
	return GC_OK;
}

static int packet_seen(const struct gige_stream *stream, uint32_t id)
{
	return stream->seen[id / 8] & (1U << (id % 8));
}

static int assemble_offset(struct gige_stream *stream, struct assembly *assembly,
			    const struct gvsp_packet *packet)
{
	uint32_t id = packet->id;
	int multipart = assembly->frame.payload_type == GC_PAYLOAD_MULTIPART;
	uint32_t limit = multipart ? PACKET_LIMIT : stream->gendc_packets;
	int rc;

	if (!id || id >= limit)
		return GC_PROTOCOL;
	if (packet->kind == GVSP_TRAILER) {
		if (id < 2 || id <= assembly->last_data ||
		    (assembly->trailer && id != assembly->trailer))
			return GC_PROTOCOL;
		if (assembly->trailer)
			return GC_OK;
		if (multipart) {
			rc = gige_multipart_trailer(&stream->multipart, packet,
						     &assembly->frame, assembly->type);
			if (rc)
				return rc;
		} else if (packet->size != GVSP_GENDC_TRAILER_SIZE ||
			   gc_be16(packet->body + 2) != GC_PAYLOAD_GENDC) {
			return GC_PROTOCOL;
		}
		assembly->trailer = id;
		return GC_OK;
	}
	if (packet->kind != (multipart ? GVSP_MULTIPART_DATA : GVSP_GENDC_DATA) ||
	    packet->size > assembly->payload_size ||
	    (assembly->trailer && id >= assembly->trailer))
		return GC_PROTOCOL;
	if (packet_seen(stream, id)) {
		stream->stats.duplicates++;
		return GC_OK;
	}
	if (multipart)
		rc = gige_multipart_data(&stream->multipart, packet, &assembly->frame, limit);
	else
		rc = gendc_read_data(packet, &assembly->frame, &assembly->gendc,
				     &stream->ranges[id - 1]);
	if (rc)
		return rc;
	stream->seen[id / 8] |= (uint8_t)(1U << (id % 8));
	if (id > assembly->last_data)
		assembly->last_data = id;
	assembly->received++;
	return GC_OK;
}

static int frame_all_in(struct gige_stream *stream, const struct gvsp_packet *packet,
			 struct gc_frame *frame)
{
	struct gc_frame image = { .data = frame->data, .capacity = frame->capacity };
	size_t leader = GVSP_IMAGE_LEADER;
	size_t trailer = GVSP_IMAGE_TRAILER;
	const uint8_t *body = packet->body;
	size_t expected = 0;
	size_t size;
	uint16_t type;
	int chunks;
	int rc;

	if (packet->size < 4 || packet->id)
		return GC_PROTOCOL;
	type = gc_be16(body + 2);
	chunks = type == GC_PAYLOAD_CHUNK || type == GVSP_LEGACY_CHUNK ||
		 (type & GVSP_CHUNK_BIT);
	if (type == GC_PAYLOAD_CHUNK) {
		leader = GVSP_CHUNK_LEADER;
		trailer = GVSP_CHUNK_TRAILER;
	} else if (chunks) {
		trailer += GVSP_EXT_CHUNK_FIELDS;
	}
	if (packet->size <= leader + trailer || gc_be16(body + leader + 2) != type)
		return GC_PROTOCOL;
	if (type == GC_PAYLOAD_CHUNK) {
		image.block_id = packet->block;
		image.timestamp = gc_be64(body + 4);
		image.payload_type = GC_PAYLOAD_CHUNK;
	} else {
		rc = gvsp_read_image_leader(packet, &image);
		if (rc)
			return rc;
	rc = gc_gvsp_image_layout(&image, &expected);
		if (rc && rc != GC_UNSUPPORTED)
			return rc;
	}
	size = packet->size - leader - trailer;
	if (chunks) {
		rc = gige_chunk_trailer(&image, body + leader, trailer);
		if (rc)
			return rc;
		if (size < image.chunk_size)
			return GC_PROTOCOL;
		size = image.chunk_size;
	} else if (gvsp_read_image_trailer(body + leader, trailer, image.height) ||
		   (expected && expected != size)) {
		return GC_PROTOCOL;
	}
	if (size > frame->capacity)
		return GC_BUFFER_SMALL;
	image.size = size;
	image.timestamp_hz = stream->device->timestamp_hz;
	memcpy(image.data, body + leader + trailer, size);
	if (chunks && gige_validate_chunks(&image, expected))
		return GC_PROTOCOL;
	*frame = image;
	return GC_OK;
}

static int assemble(struct gige_stream *stream, struct assembly *assembly,
		    const struct gvsp_packet *packet, struct gc_frame *frame,
		    int *complete)
{
	int rc;

	if (packet->kind == GVSP_ALL_IN) {
		if (assembly->active && (assembly->frame.block_id == packet->block ||
		    !newer_block(assembly->frame.block_id, packet)))
			return GC_OK;
		rc = frame_all_in(stream, packet, frame);
		if (rc)
			return rc;
		if (assembly->active)
			stream->stats.incomplete++;
		*complete = 1;
		return GC_OK;
	}
	if (packet->kind == GVSP_LEADER) {
		if (assembly->active) {
			if (assembly->frame.block_id == packet->block) {
				stream->stats.duplicates++;
				return GC_OK;
			}
			if (!newer_block(assembly->frame.block_id, packet))
				return GC_OK;
			stream->stats.incomplete++;
			assembly->active = 0;
		}
		return frame_leader(stream, assembly, packet, frame);
	}
	if (!assembly->active || assembly->frame.block_id != packet->block ||
	    assembly->extended != packet->extended)
		return GC_OK;
	if (assembly->gendc.max_size || assembly->frame.payload_type == GC_PAYLOAD_MULTIPART) {
		rc = assemble_offset(stream, assembly, packet);
	} else {
		switch (packet->kind) {
		case GVSP_DATA:
			rc = frame_data(stream, assembly, packet);
			break;
		case GVSP_TRAILER:
			rc = frame_trailer(assembly, packet);
			break;
		default:
			return GC_PROTOCOL;
		}
	}
	if (rc)
		return rc;

	if (assembly->trailer && assembly->received == assembly->trailer - 1) {
		if (assembly->gendc.max_size) {
			rc = gendc_finish(&assembly->frame, &assembly->gendc, stream->ranges,
					  assembly->received);
			if (rc) {
				assembly->active = 0;
				stream->stats.incomplete++;
				return rc;
			}
		} else if (assembly->frame.payload_type == GC_PAYLOAD_MULTIPART) {
			rc = gige_multipart_finish(&stream->multipart, &assembly->frame,
						    assembly->received);
			if (rc) {
				assembly->active = 0;
				stream->stats.incomplete++;
				return rc;
			}
		} else if (assembly->chunks) {
			if (assembly->received_size < assembly->expected_size)
				return GC_PROTOCOL;
			assembly->frame.size = assembly->expected_size;
			rc = gige_validate_chunks(&assembly->frame, assembly->image_size);
			if (rc) {
				assembly->active = 0;
				stream->stats.incomplete++;
				return rc;
			}
		} else {
			if (assembly->expected_size &&
			    assembly->expected_size != assembly->received_size)
				return GC_PROTOCOL;
			assembly->frame.size = assembly->received_size;
		}
		*frame = assembly->frame;
		*complete = 1;
	}
	return GC_OK;
}

static void request_missing(struct gige_stream *stream, struct assembly *assembly)
{
	uint32_t first;
	uint32_t last;
	uint32_t limit;

	if (!assembly->active ||
	    !(stream->device->capability & GEV_CAP_RESEND) ||
	    assembly->resend_attempts == RESEND_ATTEMPTS ||
	    osal_remaining_ms(assembly->next_resend))
		return;

	limit = assembly->trailer ? assembly->trailer - 1 : assembly->last_data;
	if (assembly->received == limit) {
		if (assembly->trailer || !assembly->expected_size ||
		    (assembly->expected_size - 1) / assembly->payload_size + 1 != limit)
			return;
		first = last = limit + 1;
	} else {
		for (first = 1; first <= limit && packet_seen(stream, first); first++)
			;
		for (last = first; last < limit && !packet_seen(stream, last + 1); last++)
			;
	}
	assembly->resend_attempts++;
	assembly->next_resend = osal_deadline(RESEND_INTERVAL_MS);
	if (!gige_request_resend(stream->device, assembly->frame.block_id,
				 assembly->extended, first, last))
		stream->stats.resend_requests++;
}

static unsigned int receive_timeout(const struct gige_stream *stream,
				     const struct assembly *assembly, uint64_t deadline)
{
	unsigned int remaining = osal_remaining_ms(deadline);
	unsigned int resend;

	if (!assembly->active || !(stream->device->capability & GEV_CAP_RESEND) ||
	    assembly->resend_attempts == RESEND_ATTEMPTS)
		return remaining;
	resend = osal_remaining_ms(assembly->next_resend);
	if (!resend)
		resend = RESEND_INTERVAL_MS;
	return remaining < resend ? remaining : resend;
}

static int stream_receive(void *context, struct gc_frame *frame,
			  unsigned int timeout_ms)
{
	struct gige_stream *stream = context;
	const struct osal_datagram *datagram;
	const struct osal_datagram *packets;
	struct gvsp_packet packet;
	struct assembly assembly = { 0 };
	uint64_t deadline = osal_deadline(timeout_ms);
	unsigned int remaining;
	size_t count;
	size_t slot;
	int complete = 0;
	int rc;

	osal_mutex_lock(stream->lock);
	if (stream->receiving) {
		osal_mutex_unlock(stream->lock);
		return GC_BUSY;
	}
	stream->receiving = 1;
	while (stream->running) {
		if (stream->packet_offset == stream->packet_count) {
			remaining = receive_timeout(stream, &assembly, deadline);
			osal_mutex_unlock(stream->lock);
			rc = osal_udp_receive_batch(stream->socket, stream->rx, stream->wake,
						    &packets, &count, remaining);
			osal_mutex_lock(stream->lock);
			if (!stream->running)
				break;
			if (rc && rc != GC_TIMEOUT)
				goto done;
			stream->packets = packets;
			stream->packet_offset = 0;
			stream->packet_count = count;
		}
		while (stream->packet_offset < stream->packet_count) {
			slot = stream->packet_offset++;
			datagram = &stream->packets[slot];
			if (datagram->truncated) {
				stream->stats.invalid_packets++;
				continue;
			}
			if (datagram->peer.address != stream->device->peer.address)
				continue;
			rc = gvsp_decode(datagram->data, datagram->size, &packet);
			if (!rc)
				rc = assemble(stream, &assembly, &packet, frame, &complete);
			if (rc == GC_PROTOCOL)
				stream->stats.invalid_packets++;
			else if (rc || complete)
				goto done;
		}
		if (!osal_remaining_ms(deadline)) {
			rc = GC_TIMEOUT;
			goto done;
		}
		request_missing(stream, &assembly);
	}
	rc = GC_STOPPED;
done:
	if (assembly.last_data)
		stream->seen_bytes = assembly.last_data / 8 + 1;
	if (complete)
		stream->stats.completed++;
	else if (assembly.active)
		stream->stats.incomplete++;
	stream->receiving = 0;
	osal_mutex_unlock(stream->lock);
	return rc;
}

static int restore_payload_config(struct gige_stream *stream)
{
	int rc;

	stream->gendc_packets = 0;
	if (!stream->restore_config)
		return GC_OK;
	rc = gc_device_write_register(&stream->device->device, GEV_STREAM_CONFIG,
				       stream->previous_config);
	if (!rc)
		stream->restore_config = 0;
	return rc;
}

static int reset_stream(struct gige_stream *stream)
{
	int rc;

	stream->running = 0;
	if (stream->receiving)
		osal_wake_signal(stream->wake);
	if (stream->port_pending) {
		rc = gc_device_write_register(&stream->device->device, GEV_STREAM_PORT, 0);
		if (rc)
			return rc;
		stream->port_pending = 0;
	}
	return restore_payload_config(stream);
}

static int enable_payloads(struct gige_stream *stream)
{
	struct gc_device *dev = &stream->device->device;
	struct gendc_range *ranges;
	uint32_t capability;
	uint32_t config;
	uint32_t requested = 0;
	uint32_t count;
	int rc;

	rc = gc_device_read_register(dev, GEV_STREAM_CAPABILITY, &capability);
	if ((rc == GC_NOT_FOUND || rc == GC_UNSUPPORTED) &&
	    stream->device->enable_gendc != GC_GIGE_GENDC_REQUIRE)
		return GC_OK;
	if (rc)
		return rc;
	if (stream->device->enable_gendc) {
		if ((capability & (GEV_GENDC_MODE | GEV_MAX_PACKETS_SUPPORT)) ==
		    (GEV_GENDC_MODE | GEV_MAX_PACKETS_SUPPORT))
			requested |= GEV_GENDC_MODE;
		else if (stream->device->enable_gendc == GC_GIGE_GENDC_REQUIRE)
			return GC_UNSUPPORTED;
	}
	if (stream->device->enable_multipart && (capability & GEV_MULTIPART_MODE))
		requested |= capability & (GEV_MULTIPART_MODE | GEV_LARGE_HEADERS);
	if (stream->device->enable_legacy_chunks)
		requested |= capability & GEV_LEGACY_CHUNK;
	if (!requested)
		return GC_OK;
	rc = gc_device_read_register(dev, GEV_STREAM_CONFIG, &config);
	if (rc)
		return rc;
	if ((config & requested) != requested) {
		rc = gc_device_write_register(dev, GEV_STREAM_CONFIG, config | requested);
		if (rc)
			return rc;
		stream->previous_config = config;
		stream->restore_config = 1;
	}
	if (!(requested & GEV_GENDC_MODE))
		return GC_OK;
	rc = gc_device_read_register(dev, GEV_STREAM_MAX_PACKETS, &count);
	if (rc)
		return rc;
	if (count < 3)
		return GC_PROTOCOL;
	if (count > PACKET_LIMIT)
		return GC_UNSUPPORTED;
	ranges = realloc(stream->ranges, (count - 2) * sizeof(*ranges));
	if (!ranges)
		return GC_NOMEM;
	stream->ranges = ranges;
	stream->gendc_packets = count;
	return GC_OK;
}

static int prepare_packets(struct gige_stream *stream)
{
	const struct osal_datagram *packets;
	struct osal_udp_rx *rx;
	size_t count;
	unsigned int i;

	if (stream->packet_stride != stream->packet_size) {
		rx = osal_udp_rx_create(stream->packet_size);
		if (!rx)
			return GC_NOMEM;
		osal_udp_rx_destroy(stream->rx);
		stream->rx = rx;
		stream->packet_stride = stream->packet_size;
	}
	stream->packet_offset = 0;
	stream->packet_count = 0;
	osal_wake_reset(stream->wake);

	/* Discard queued datagrams from the previous acquisition. */
	for (i = 0; i < 4096; i += OSAL_UDP_BATCH_MAX) {
		if (osal_udp_receive_batch(stream->socket, stream->rx, NULL, &packets, &count, 0))
			break;
	}
	return GC_OK;
}

static int stream_start(void *context)
{
	struct gige_stream *stream = context;
	struct gige_device *dev = stream->device;
	uint32_t packet;
	int rc = GC_OK;

	osal_mutex_lock(stream->lock);
	if (stream->running)
		goto out;
	if (stream->receiving) {
		rc = GC_BUSY;
		goto out;
	}
	rc = reset_stream(stream);
	if (rc)
		goto out;

	rc = gc_device_read_register(&dev->device, GEV_PACKET_SIZE, &packet);
	if (!rc)
		rc = gc_device_write_register(&dev->device, GEV_PACKET_SIZE,
					     (packet & 0x60000000) | dev->packet_size);
	if (!rc) {
		rc = gc_device_read_register(&dev->device, GEV_PACKET_SIZE, &packet);
		if (!rc) {
			stream->packet_size = packet & 0xffff;
			if (stream->packet_size < GEV_MIN_PACKET ||
			    stream->packet_size > GEV_MAX_PACKET)
				rc = GC_PROTOCOL;
		}
	}
	if (!rc)
		rc = prepare_packets(stream);
	if (!rc)
		rc = gc_device_write_register(&dev->device, GEV_STREAM_IP,
					     stream->local.address);
	if (!rc && (dev->enable_gendc || dev->enable_multipart || dev->enable_legacy_chunks))
		rc = enable_payloads(stream);
	if (!rc) {
		stream->port_pending = 1;
		rc = gc_device_write_register(&dev->device, GEV_STREAM_PORT,
					     stream->local.port);
	}
	if (!rc)
		stream->running = 1;
	else
		reset_stream(stream);
out:
	osal_mutex_unlock(stream->lock);
	return rc;
}

static int stream_stop(void *context)
{
	struct gige_stream *stream = context;
	int rc;

	osal_mutex_lock(stream->lock);
	rc = reset_stream(stream);
	osal_mutex_unlock(stream->lock);
	return rc;
}

static int stream_stats(void *context, struct gc_stream_stats *stats)
{
	struct gige_stream *stream = context;

	osal_mutex_lock(stream->lock);
	*stats = stream->stats;
	osal_mutex_unlock(stream->lock);
	return GC_OK;
}

static void stream_close(void *context)
{
	struct gige_stream *stream = context;
	struct gige_device *dev = stream->device;

	stream_stop(stream);
	osal_udp_close(stream->socket);
	osal_wake_destroy(stream->wake);
	osal_mutex_destroy(stream->lock);
	osal_mutex_lock(dev->lock);
	dev->stream_open = 0;
	osal_mutex_unlock(dev->lock);
	gc_log_emit(GC_LOG_DEBUG, "gige.gvsp",
		    "Stream closed: %" PRIu64 " complete, %" PRIu64 " incomplete, "
		    "%" PRIu64 " invalid packets, %" PRIu64 " resend requests",
		    stream->stats.completed, stream->stats.incomplete,
		    stream->stats.invalid_packets, stream->stats.resend_requests);
	osal_udp_rx_destroy(stream->rx);
	free(stream->ranges);
	free(stream->multipart.ranges);
	free(stream);
}

static const struct gc_stream_ops stream_ops = {
	.close = stream_close,
	.start = stream_start,
	.stop = stream_stop,
	.receive = stream_receive,
	.stats = stream_stats,
};

int gige_stream_open(void *context, struct gc_stream **result)
{
	struct gige_device *dev = context;
	struct gige_stream *stream;
	uint32_t channels;
	int rc;

	if (dev->monitor)
		return GC_ACCESS;
	rc = gc_device_read_register(&dev->device, GEV_STREAM_CHANNELS, &channels);
	if (rc)
		return rc;
	if (!channels)
		return GC_UNSUPPORTED;
	stream = calloc(1, sizeof(*stream));
	if (!stream)
		return GC_NOMEM;
	stream->device = dev;
	stream->stream.ops = &stream_ops;
	stream->stream.context = stream;
	stream->socket = OSAL_INVALID_SOCKET;
	stream->local.address = dev->local.address;
	stream->lock = osal_mutex_create();
	if (!stream->lock) {
		rc = GC_NOMEM;
		goto free_stream;
	}
	stream->wake = osal_wake_create();
	if (!stream->wake) {
		rc = GC_NOMEM;
		goto close_socket;
	}
	rc = osal_udp_open(stream->local, 0, 4 * 1024 * 1024, &stream->socket);
	if (!rc)
		rc = osal_udp_local(stream->socket, &stream->local);
	if (rc)
		goto close_socket;

	osal_mutex_lock(dev->lock);
	if (dev->stream_open) {
		osal_mutex_unlock(dev->lock);
		rc = GC_BUSY;
		goto close_socket;
	}
	dev->stream_open = 1;
	osal_mutex_unlock(dev->lock);
	*result = &stream->stream;
	return GC_OK;

close_socket:
	osal_udp_close(stream->socket);
	osal_wake_destroy(stream->wake);
	osal_mutex_destroy(stream->lock);
free_stream:
	free(stream);
	return rc;
}
