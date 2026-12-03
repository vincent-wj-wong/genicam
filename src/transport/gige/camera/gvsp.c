/* GigE Vision 1.2 GVSP image transmission and packet resend. */
#include "server.h"
#include "transport/gige/wire/gvsp.h"

#include <string.h>

static size_t packet_data_size(struct gc_gige_server *server)
{
	return (gige_camera_get_reg(server, GEV_PACKET_SIZE) & 0xffff) -
	       GEV_UDP_OVERHEAD - GVSP_HEADER;
}

static void write_image_packet(uint64_t block, const struct gc_frame *image,
			       const struct packet_layout *layout, uint32_t id, int resent,
			       uint8_t *header, struct osal_udp_packet *packet)
{
	unsigned int kind;

	*packet = (struct osal_udp_packet){ .header = header, .header_size = GVSP_HEADER };
	if (!id) {
		kind = GVSP_LEADER;
		gvsp_write_image_leader(header + GVSP_HEADER, image);
		packet->header_size += GVSP_IMAGE_LEADER;
	} else if (id == layout->trailer) {
		kind = GVSP_TRAILER;
		gvsp_write_image_trailer(header + GVSP_HEADER, image->height);
		packet->header_size += GVSP_IMAGE_TRAILER;
	} else {
		size_t offset = (id - 1) * layout->data_size;
		size_t length = image->size - offset;

		kind = GVSP_DATA;
		packet->payload = (const uint8_t *)image->data + offset;
		packet->payload_size = length < layout->data_size ? length : layout->data_size;
	}
	gvsp_write_header(header, resent ? 0x0100 : 0, block, id, kind);
}

static int send_packets(struct gc_gige_server *server, const struct gc_frame *frame,
			  const struct packet_layout *layout, uint32_t first, uint32_t last,
			  int resent)
{
	struct osal_udp_packet packets[OSAL_UDP_BATCH_MAX];
	size_t count;
	int rc;

	do {
		count = 0;
		while (count < ARRAY_SIZE(packets) && first <= last) {
			if (frame->payload_type == GC_PAYLOAD_GENDC)
				gige_camera_write_gendc_packet(server->block, frame, layout, first,
							       resent, server->headers[count],
							       &packets[count]);
			else
				write_image_packet(server->block, frame, layout, first, resent,
						   server->headers[count], &packets[count]);
			first++;
			count++;
		}
		rc = osal_udp_send_batch(server->stream, server->destination, packets, count);
	} while (!rc && first <= last);
	return rc;
}

int gige_camera_gvsp_resend(struct gc_gige_server *server, uint64_t block,
			    uint32_t first, uint32_t last, int extended)
{
	const struct gc_frame *frame = &server->last_frame;

	if (!frame->size || !server->destination.port)
		return GC_NOT_FOUND;
	if (extended != (frame->payload_type == GC_PAYLOAD_GENDC) ||
	    block != (extended ? server->block : (uint16_t)server->block) ||
	    first > last || last > server->last_layout.trailer)
		return GC_INVALID;
	return send_packets(server, frame, &server->last_layout, first, last, 1);
}

int gc_gige_server_send(struct gc_gige_server *server, const struct gc_frame *frame)
{
	struct gc_frame image;
	struct gc_frame *last;
	struct packet_layout layout = { 0 };
	size_t total;
	int gendc;
	int rc;

	if (!server || !frame || !frame->data || !frame->size ||
	    frame->size > frame->capacity)
		return GC_INVALID;
	gige_camera_expire_owner(server);
	if (!server->owner.port || !server->destination.address ||
	    !server->destination.port)
		return GC_STOPPED;

	image = *frame;
	total = image.size;
	gendc = image.payload_type == GC_PAYLOAD_GENDC;
	if (gendc) {
		rc = gige_camera_gendc_layout(server, frame, &layout);
		if (rc)
			return rc;
	} else if (image.payload_type == GC_PAYLOAD_IMAGE) {
		rc = gc_gvsp_image_layout(&image, &total);
		if (rc)
			return rc;
		if (total != image.size)
			return GC_INVALID;
		if (server->gendc_max_size && total > server->gendc_max_size)
			return GC_INVALID;
		layout.data_size = packet_data_size(server);
		layout.trailer = (uint32_t)((total - 1) / layout.data_size + 2);
	} else {
		return GC_UNSUPPORTED;
	}

	if (++server->block == 0 || (!gendc && !(uint16_t)server->block))
		server->block++;
	rc = send_packets(server, &image, &layout, 0, layout.trailer, 0);
	last = &server->last_frame;
	last->size = 0;
	if (last->capacity >= total) {
		void *buffer = last->data;
		size_t capacity = last->capacity;

		memmove(buffer, frame->data, total);
		*last = image;
		last->data = buffer;
		last->capacity = capacity;
		server->last_layout = layout;
	}
	return rc;
}
