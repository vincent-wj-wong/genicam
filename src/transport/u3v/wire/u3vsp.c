/* USB3 Vision 1.x single-image streaming codec. */
#include "u3vsp.h"

#include <string.h>

int u3v_timestamp_ns(uint64_t ticks, uint64_t hz, uint64_t *ns)
{
	uint64_t whole;
	uint64_t fraction;

	if (hz > U3V_TIMESTAMP_HZ)
		return GC_INVALID;
	if (!hz || hz == U3V_TIMESTAMP_HZ) {
		*ns = ticks;
		return GC_OK;
	}
	whole = ticks / hz;
	fraction = (ticks % hz) * U3V_TIMESTAMP_HZ / hz;
	if (whole > (UINT64_MAX - fraction) / U3V_TIMESTAMP_HZ)
		return GC_INVALID;
	*ns = whole * U3V_TIMESTAMP_HZ + fraction;
	return GC_OK;
}

void u3v_write_leader(uint8_t *bytes, const struct gc_frame *frame, uint64_t id,
		      uint64_t timestamp_ns)
{
	memset(bytes, 0, U3V_LEADER_SIZE);
	gc_put_le32(bytes, U3V_LEADER_MAGIC);
	gc_put_le16(bytes + 6, U3V_LEADER_SIZE);
	gc_put_le64(bytes + 8, id);
	gc_put_le16(bytes + 18, 1);
	gc_put_le64(bytes + 20, timestamp_ns);
	gc_put_le32(bytes + 28, frame->pixel_format);
	gc_put_le32(bytes + 32, frame->width);
	gc_put_le32(bytes + 36, frame->height);
	gc_put_le32(bytes + 40, frame->x_offset);
	gc_put_le32(bytes + 44, frame->y_offset);
	gc_put_le16(bytes + 48, frame->x_padding);
}

void u3v_write_trailer(uint8_t *bytes, uint64_t id, size_t size)
{
	memset(bytes, 0, U3V_TRAILER_SIZE);
	gc_put_le32(bytes, U3V_TRAILER_MAGIC);
	gc_put_le16(bytes + 6, U3V_TRAILER_SIZE);
	gc_put_le64(bytes + 8, id);
	gc_put_le64(bytes + 20, size);
}

int u3v_read_leader(const uint8_t *bytes, size_t size, struct gc_frame *frame)
{
	if (size < U3V_LEADER_SIZE || gc_le32(bytes) != U3V_LEADER_MAGIC ||
	    gc_le16(bytes + 6) < U3V_LEADER_SIZE || gc_le16(bytes + 6) > size)
		return GC_PROTOCOL;
	if (gc_le16(bytes + 18) != 1)
		return GC_UNSUPPORTED;
	frame->block_id = gc_le64(bytes + 8);
	frame->timestamp = gc_le64(bytes + 20);
	frame->timestamp_hz = U3V_TIMESTAMP_HZ;
	frame->pixel_format = gc_le32(bytes + 28);
	frame->width = gc_le32(bytes + 32);
	frame->height = gc_le32(bytes + 36);
	frame->x_offset = gc_le32(bytes + 40);
	frame->y_offset = gc_le32(bytes + 44);
	frame->x_padding = gc_le16(bytes + 48);
	frame->payload_type = GC_PAYLOAD_IMAGE;
	return frame->width && frame->height ? GC_OK : GC_PROTOCOL;
}

int u3v_read_trailer(const uint8_t *bytes, size_t size, uint64_t id, size_t expected)
{
	if (size < U3V_TRAILER_SIZE || gc_le32(bytes) != U3V_TRAILER_MAGIC ||
	    gc_le16(bytes + 6) < U3V_TRAILER_SIZE || gc_le16(bytes + 6) > size ||
	    gc_le64(bytes + 8) != id || gc_le64(bytes + 20) != expected ||
	    gc_le16(bytes + 16))
		return GC_PROTOCOL;
	return GC_OK;
}

void u3v_read_plan(const uint8_t *bytes, struct u3v_stream_plan *plan)
{
	*plan = (struct u3v_stream_plan){
		.leader = gc_le32(bytes),
		.size = gc_le32(bytes + 4),
		.count = gc_le32(bytes + 8),
		.final = { gc_le32(bytes + 12), gc_le32(bytes + 16) },
		.trailer = gc_le32(bytes + 20),
	};
}

void u3v_write_plan(uint8_t *bytes, const struct u3v_stream_plan *plan)
{
	gc_put_le32(bytes, plan->leader);
	gc_put_le32(bytes + 4, plan->size);
	gc_put_le32(bytes + 8, plan->count);
	gc_put_le32(bytes + 12, plan->final[0]);
	gc_put_le32(bytes + 16, plan->final[1]);
	gc_put_le32(bytes + 20, plan->trailer);
}

uint64_t u3v_plan_payload(const struct u3v_stream_plan *plan)
{
	return (uint64_t)plan->size * plan->count + plan->final[0] + plan->final[1];
}

int u3v_check_plan(const struct u3v_stream_plan *plan, size_t payload)
{
	uint64_t total = u3v_plan_payload(plan);

	if (plan->leader < U3V_LEADER_SIZE || plan->leader > U3V_TRANSFER_MAX ||
	    plan->trailer < U3V_TRAILER_SIZE || plan->trailer > U3V_TRANSFER_MAX ||
	    (plan->count && (!plan->size || plan->size > U3V_TRANSFER_MAX)) ||
	    plan->final[0] > U3V_TRANSFER_MAX || plan->final[1] > U3V_TRANSFER_MAX ||
	    total < payload || total - payload > U3V_TRANSFER_MAX)
		return GC_PROTOCOL;
	return GC_OK;
}
