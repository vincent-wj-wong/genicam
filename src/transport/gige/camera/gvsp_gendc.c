/* GigE Vision 3.0.00 section 25.4, GenDC packet transmission. */
#include "server.h"
#include "transport/gige/wire/gvsp_gendc.h"

#include <string.h>

static size_t gendc_data_size(uint32_t packet_size)
{
	return packet_size - GEV_UDP_OVERHEAD - GVSP_EXT_HEADER - GVSP_GENDC_DATA_SIZE;
}

void gige_camera_set_gendc_max_packets(struct gc_gige_server *server, uint32_t packet_size)
{
	size_t data = gendc_data_size(packet_size);

	/* The descriptor can use one additional packet at the data boundary. */
	gige_camera_set_reg(server, GEV_STREAM_MAX_PACKETS,
		(uint32_t)((server->gendc_max_size - 1) / data + 4));
}

int gige_camera_gendc_layout(const struct gc_gige_server *server,
			    const struct gc_frame *frame, struct packet_layout *layout)
{
	struct gc_gendc_view view;
	struct gc_gendc_component component;
	struct gc_gendc_part part;
	uint32_t i;
	uint16_t j;
	size_t data;
	int rc;

	if (!server->gendc_max_size)
		return GC_UNSUPPORTED;
	if (!(gige_camera_get_reg(server, GEV_STREAM_CONFIG) & GEV_GENDC_MODE))
		return GC_STOPPED;
	if (frame->size > server->gendc_max_size)
		return GC_INVALID;
	rc = gc_gendc_open(frame->data, frame->size, &view);
	if (rc)
		return rc;
	if (frame->size != view.data_offset + view.data_size)
		return GC_INVALID;
	for (i = 0; i < view.component_count; i++) {
		rc = gc_gendc_get_component(&view, i, &component);
		if (rc)
			return rc;
		if (component.invalid)
			continue;
		for (j = 0; j < component.part_count; j++) {
			rc = gc_gendc_get_part(&view, i, j, &part);
			if (rc)
				return rc;
			if (part.flow_id)
				return GC_UNSUPPORTED;
		}
	}
	layout->descriptor_size = view.descriptor_size;
	layout->data_size = gendc_data_size(gige_camera_get_reg(server, GEV_PACKET_SIZE) & 0xffff);
	layout->descriptor_packets = (uint32_t)((view.descriptor_size - 1) /
						 layout->data_size + 1);
	data = frame->size - view.descriptor_size;
	layout->trailer = layout->descriptor_packets + 1;
	if (data)
		layout->trailer += (uint32_t)((data - 1) / layout->data_size + 1);
	return GC_OK;
}

void gige_camera_write_gendc_packet(uint64_t block, const struct gc_frame *frame,
				    const struct packet_layout *layout, uint32_t id, int resent,
				    uint8_t *header, struct osal_udp_packet *packet)
{
	uint8_t *payload = header + GVSP_EXT_HEADER;
	unsigned int kind;
	size_t offset;
	size_t size;
	uint8_t flags = 0;

	*packet = (struct osal_udp_packet){ .header = header, .header_size = GVSP_EXT_HEADER };
	if (!id) {
		kind = GVSP_LEADER;
		size = GVSP_GENDC_LEADER_SIZE;
		memset(payload, 0, size);
		gc_put_be16(payload + 2, GC_PAYLOAD_GENDC);
		gc_put_be64(payload + 4, frame->timestamp);
		gc_put_be64(payload + 12, frame->size);
		gc_put_be32(payload + 24, (uint32_t)layout->descriptor_size);
	} else if (id == layout->trailer) {
		kind = GVSP_TRAILER;
		size = GVSP_GENDC_TRAILER_SIZE;
		gc_put_be32(payload, GC_PAYLOAD_GENDC);
	} else {
		kind = GVSP_GENDC_DATA;
		if (id <= layout->descriptor_packets) {
			offset = (id - 1) * layout->data_size;
			size = layout->descriptor_size - offset;
			flags = GVSP_GENDC_FINAL;
			if (id == 1)
				flags |= GVSP_GENDC_DESC_FIRST;
			if (id == layout->descriptor_packets)
				flags |= GVSP_GENDC_DESC_LAST;
		} else {
			offset = layout->descriptor_size +
				 (id - layout->descriptor_packets - 1) * layout->data_size;
			size = frame->size - offset;
		}
		if (size > layout->data_size)
			size = layout->data_size;
		gc_put_be32(payload, (uint32_t)size);
		gc_put_be64(payload + 4, offset);
		payload[12] = flags;
		payload[13] = (id == 1 ? GVSP_GENDC_FLOW_FIRST : 0) |
			      (id == layout->trailer - 1 ? GVSP_GENDC_FLOW_LAST : 0);
		gc_put_be16(payload + 14, 0);
		packet->payload = (const uint8_t *)frame->data + offset;
		packet->payload_size = size;
		size = GVSP_GENDC_DATA_SIZE;
	}
	gvsp_write_extended(header, block, id, kind, resent);
	packet->header_size += size;
}
