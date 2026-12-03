/* GigE Vision 1.2 GVCP framing. */
#include "gvcp.h"

int gvcp_decode(const uint8_t *buffer, size_t size, struct gvcp_packet *packet)
{
	if (size < GVCP_HEADER || size - GVCP_HEADER != gc_be16(buffer + 4))
		return GC_PROTOCOL;
	packet->status = gc_be16(buffer);
	packet->command = gc_be16(buffer + 2);
	packet->size = size - GVCP_HEADER;
	packet->id = gc_be16(buffer + 6);
	packet->body = buffer + GVCP_HEADER;
	return GC_OK;
}
