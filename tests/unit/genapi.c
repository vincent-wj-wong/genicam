/* GenApi 2.1.1 groups, register fields and indexed features. */
#include "host/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {						\
	if (!(condition)) {						\
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,		\
			#condition);						\
		exit(EXIT_FAILURE);					\
	}								\
} while (0)

static const char xml[] =
	"<RegisterDescription><Group Comment='Controls'><Group Comment='Selectors'>"
	"<Integer Name='Index'><Value>0</Value></Integer>"
	"<Integer Name='Step'><Value>8</Value></Integer>"
	"<Integer Name='IntegerTable'><pIndex>Index</pIndex>"
	"<ValueIndexed Index='0'>17</ValueIndexed><pValueIndexed Index='1'>Indexed</pValueIndexed>"
	"<ValueDefault>21</ValueDefault></Integer>"
	"<Float Name='FloatingGain'><Value>1.25</Value></Float>"
	"<Float Name='FloatTable'><pIndex>Index</pIndex><ValueIndexed Index='0'>0.5</ValueIndexed>"
	"<pValueIndexed Index='2'>FloatingGain</pValueIndexed><ValueDefault>0.75</ValueDefault>"
	"</Float></Group>"
	"<IntReg Name='Indexed'><Address>0x10</Address><pIndex>Index</pIndex>"
	"<Length>4</Length><AccessMode>RW</AccessMode><pPort>ControlPort</pPort>"
	"<Endianess>LittleEndian</Endianess></IntReg>"
	"<IntReg Name='Explicit'><Address>0x20</Address><pIndex Offset='4'>Index</pIndex>"
	"<Length>2</Length><AccessMode>RW</AccessMode><pPort>ControlPort</pPort>"
	"<Endianess>LittleEndian</Endianess></IntReg>"
	"<IntReg Name='Dynamic'><Address>0x30</Address><pIndex pOffset='Step'>Index</pIndex>"
	"<Length>4</Length><AccessMode>RW</AccessMode><pPort>ControlPort</pPort>"
	"<Endianess>LittleEndian</Endianess></IntReg>"
	"<StructReg Comment='Flags'><Address>0x50</Address><Length>4</Length><AccessMode>RW</AccessMode>"
	"<pPort>ControlPort</pPort><Endianess>LittleEndian</Endianess>"
	"<StructEntry Name='LowFlag'><Bit>0</Bit></StructEntry>"
	"<StructEntry Name='HighFlag'><AccessMode>RO</AccessMode><Bit>7</Bit></StructEntry>"
	"</StructReg><Port Name='ControlPort'/><Port Name='EventPort'><EventID>0001</EventID></Port>"
	"</Group></RegisterDescription>";

struct memory {
	uint8_t bytes[128];
	size_t reads;
};

static int read_memory(void *context, uint64_t address, void *out, size_t size)
{
	struct memory *memory = context;

	if (address > sizeof(memory->bytes) || size > sizeof(memory->bytes) - address)
		return GC_PROTOCOL;
	memory->reads++;
	memcpy(out, memory->bytes + address, size);
	return GC_OK;
}

static int write_memory(void *context, uint64_t address, const void *data, size_t size)
{
	struct memory *memory = context;

	if (address > sizeof(memory->bytes) || size > sizeof(memory->bytes) - address)
		return GC_PROTOCOL;
	memcpy(memory->bytes + address, data, size);
	return GC_OK;
}

int main(void)
{
	static const struct gc_device_ops ops = { .read = read_memory, .write = write_memory };
	struct memory memory = { 0 };
	struct gc_device device = { .ops = &ops, .context = &memory };
	struct gc_nodemap *map;
	size_t reads;
	int64_t value;
	double real;

	CHECK(gc_nodemap_open_xml(&device, xml, sizeof(xml) - 1, &map) == GC_OK);
	CHECK(gc_feature_get_integer(map, "IntegerTable", &value) == GC_OK && value == 17);
	CHECK(gc_feature_set_integer(map, "IntegerTable", 31) == GC_OK);
	CHECK(gc_feature_get_float(map, "FloatTable", &real) == GC_OK && real == 0.5);
	CHECK(gc_feature_set_integer(map, "Index", 1) == GC_OK);
	CHECK(gc_feature_set_integer(map, "IntegerTable", 37) == GC_OK);
	CHECK(gc_le32(memory.bytes + 0x14) == 37);
	CHECK(gc_feature_get_integer(map, "IntegerTable", &value) == GC_OK && value == 37);
	CHECK(gc_feature_set_integer(map, "Explicit", 42) == GC_OK);
	CHECK(gc_le16(memory.bytes + 0x24) == 42);
	CHECK(gc_feature_set_integer(map, "Dynamic", 51) == GC_OK);
	CHECK(gc_le32(memory.bytes + 0x38) == 51);
	CHECK(gc_feature_set_integer(map, "Step", -8) == GC_OK);
	CHECK(gc_feature_set_integer(map, "Dynamic", 52) == GC_OK);
	CHECK(gc_le32(memory.bytes + 0x28) == 52);
	CHECK(gc_feature_set_integer(map, "Index", 2) == GC_OK);
	CHECK(gc_feature_get_integer(map, "IntegerTable", &value) == GC_OK && value == 21);
	CHECK(gc_feature_set_float(map, "FloatTable", 1.5) == GC_OK);
	CHECK(gc_feature_get_float(map, "FloatingGain", &real) == GC_OK && real == 1.5);
	CHECK(gc_feature_set_integer(map, "Index", 0) == GC_OK);
	CHECK(gc_feature_get_integer(map, "IntegerTable", &value) == GC_OK && value == 31);
	CHECK(gc_feature_set_integer(map, "Index", INT64_MAX) == GC_OK);
	reads = memory.reads;
	CHECK(gc_feature_get_integer(map, "Explicit", &value) == GC_PROTOCOL);
	CHECK(memory.reads == reads);
	memory.bytes[0x50] = 0x80;
	CHECK(gc_feature_set_integer(map, "LowFlag", 1) == GC_OK && memory.bytes[0x50] == 0x81);
	CHECK(gc_feature_get_integer(map, "HighFlag", &value) == GC_OK && value == 1);
	CHECK(gc_feature_set_integer(map, "HighFlag", 0) == GC_ACCESS);
	gc_nodemap_close(map);
	return EXIT_SUCCESS;
}
