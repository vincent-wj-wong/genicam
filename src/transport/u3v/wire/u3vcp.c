/* USB3 Vision 1.x control channel and GenCP 1.3.1 packet codec. */
#include "u3vcp.h"

void u3v_write_header(uint8_t *bytes, uint16_t flags, uint16_t code,
		      uint16_t size, uint16_t id)
{
	gc_put_le32(bytes, U3V_CONTROL_MAGIC);
	gc_put_le16(bytes + 4, flags);
	gc_put_le16(bytes + 6, code);
	gc_put_le16(bytes + 8, size);
	gc_put_le16(bytes + 10, id);
}

int u3v_read_header(const void *data, size_t size, struct u3v_header *header)
{
	const uint8_t *bytes = data;

	if (size < U3V_HEADER_SIZE || gc_le32(bytes) != U3V_CONTROL_MAGIC ||
	    size - U3V_HEADER_SIZE != gc_le16(bytes + 8))
		return GC_PROTOCOL;
	*header = (struct u3v_header){
		.flags = gc_le16(bytes + 4),
		.code = gc_le16(bytes + 6),
		.size = gc_le16(bytes + 8),
		.id = gc_le16(bytes + 10),
	};
	return GC_OK;
}

int u3v_status(uint16_t status)
{
	switch (status) {
	case 0:
		return GC_OK;
	case 0x8001:
		return GC_UNSUPPORTED;
	case 0x8002:
		return GC_INVALID;
	case 0x8003:
		return GC_NOT_FOUND;
	case 0x8004:
	case 0x8006:
		return GC_ACCESS;
	case 0x8007:
		return GC_BUSY;
	case 0x800b:
		return GC_TIMEOUT;
	default:
		return GC_PROTOCOL;
	}
}

uint16_t u3v_wire_status(int status)
{
	switch (status) {
	case GC_OK:
		return 0;
	case GC_UNSUPPORTED:
		return 0x8001;
	case GC_INVALID:
		return 0x8002;
	case GC_NOT_FOUND:
		return 0x8003;
	case GC_ACCESS:
		return 0x8006;
	case GC_BUSY:
		return 0x8007;
	default:
		return 0x8fff;
	}
}
