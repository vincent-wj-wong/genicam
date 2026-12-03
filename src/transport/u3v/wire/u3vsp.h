/* USB3 Vision 1.x streaming interface registers and image framing. */
#ifndef GC_U3VSP_H
#define GC_U3VSP_H

#include "common/internal.h"

#define U3V_LEADER_MAGIC	0x4c563355U
#define U3V_TRAILER_MAGIC	0x54563355U
#define U3V_LEADER_SIZE		52
#define U3V_TRAILER_SIZE	28
#define U3V_TRANSFER_MAX	(1024U * 1024U)
#define U3V_STREAM_TIMEOUT	250
#define U3V_TIMESTAMP_HZ	UINT64_C(1000000000)

#define U3V_SIRM_INFO		0x00
#define U3V_SIRM_CONTROL	0x04
#define U3V_SIRM_PAYLOAD	0x08
#define U3V_SIRM_LEADER		0x10
#define U3V_SIRM_TRAILER	0x14
#define U3V_SIRM_MAX_LEADER	0x18
#define U3V_SIRM_TRANSFER_SIZE	0x1c
#define U3V_SIRM_TRANSFER_COUNT	0x20
#define U3V_SIRM_FINAL1		0x24
#define U3V_SIRM_FINAL2		0x28
#define U3V_SIRM_MAX_TRAILER	0x2c
#define U3V_SIRM_SIZE		0x30

struct u3v_stream_plan {
	uint32_t leader;
	uint32_t size;
	uint32_t count;
	uint32_t final[2];
	uint32_t trailer;
};

int u3v_timestamp_ns(uint64_t ticks, uint64_t hz, uint64_t *ns);
void u3v_write_leader(uint8_t *bytes, const struct gc_frame *frame, uint64_t id,
		      uint64_t timestamp_ns);
void u3v_write_trailer(uint8_t *bytes, uint64_t id, size_t size);
int u3v_read_leader(const uint8_t *bytes, size_t size, struct gc_frame *frame);
int u3v_read_trailer(const uint8_t *bytes, size_t size, uint64_t id, size_t expected);
void u3v_read_plan(const uint8_t *bytes, struct u3v_stream_plan *plan);
void u3v_write_plan(uint8_t *bytes, const struct u3v_stream_plan *plan);
uint64_t u3v_plan_payload(const struct u3v_stream_plan *plan);
int u3v_check_plan(const struct u3v_stream_plan *plan, size_t payload);

#endif /* GC_U3VSP_H */
