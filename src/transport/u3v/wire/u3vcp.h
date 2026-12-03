/* USB3 Vision 1.x control channel and GenCP 1.3.1 ReadMem/WriteMem. */
#ifndef GC_U3VCP_H
#define GC_U3VCP_H

#include "common/internal.h"

#define U3V_CONTROL_MAGIC	0x43563355U
#define U3V_HEADER_SIZE		12
#define U3V_ACK_REQUIRED	0x4000
#define U3V_READ_MEM		0x0800
#define U3V_WRITE_MEM		0x0802
#define U3V_PENDING_ACK		0x0805
#define U3V_CONTROL_MAX		4096
#define U3V_CONTROL_TIMEOUT	250

#define U3V_ABRM_VENDOR		0x0004
#define U3V_ABRM_MODEL		0x0044
#define U3V_ABRM_SERIAL		0x0144
#define U3V_ABRM_USER		0x0184
#define U3V_ABRM_RESPONSE	0x01cc
#define U3V_ABRM_MANIFEST	0x01d0
#define U3V_ABRM_SBRM		0x01d8

#define U3V_SBRM_CMD_MAX	0x14
#define U3V_SBRM_ACK_MAX	0x18
#define U3V_SBRM_STREAM_COUNT	0x1c
#define U3V_SBRM_STREAM_ADDR	0x20
#define U3V_SBRM_STREAM_LENGTH	0x28
#define U3V_SBRM_SPEED		0x40

#define U3V_MANIFEST_ENTRY	64
#define U3V_XML_RAW		0
#define U3V_XML_ZIP		1

struct u3v_header {
	uint16_t flags;
	uint16_t code;
	uint16_t size;
	uint16_t id;
};

void u3v_write_header(uint8_t *bytes, uint16_t flags, uint16_t code,
		      uint16_t size, uint16_t id);
int u3v_read_header(const void *data, size_t size, struct u3v_header *header);
int u3v_status(uint16_t status);
uint16_t u3v_wire_status(int status);

#endif /* GC_U3VCP_H */
