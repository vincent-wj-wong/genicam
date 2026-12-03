/* USB3 Vision 1.x camera bootstrap and GenCP 1.3.1 control requests. */
#include "internal.h"

#include <string.h>

#define SBRM_ADDRESS 0x1000U
#define SIRM_ADDRESS 0x2000U
#define MANIFEST_ADDRESS 0x3000U
#define XML_ADDRESS 0x10000000U

static void boot_string(uint8_t *bytes, const char *text)
{
	size_t size;

	if (!text)
		return;
	size = strlen(text);
	if (size > 63)
		size = 63;
	memcpy(bytes, text, size);
}

void u3v_camera_init_control(struct u3v_camera *camera)
{
	gc_put_le32(camera->abrm, 0x00010000);
	boot_string(camera->abrm + U3V_ABRM_VENDOR, camera->config.manufacturer);
	boot_string(camera->abrm + U3V_ABRM_MODEL, camera->config.model);
	boot_string(camera->abrm + 0x00c4, "1.0");
	boot_string(camera->abrm + U3V_ABRM_SERIAL, camera->config.serial);
	gc_put_le32(camera->abrm + U3V_ABRM_RESPONSE, U3V_CONTROL_TIMEOUT);
	gc_put_le64(camera->abrm + U3V_ABRM_MANIFEST, MANIFEST_ADDRESS);
	gc_put_le64(camera->abrm + U3V_ABRM_SBRM, SBRM_ADDRESS);

	gc_put_le32(camera->sbrm, 0x00010000);
	gc_put_le64(camera->sbrm + 4, 1);
	gc_put_le32(camera->sbrm + U3V_SBRM_CMD_MAX, U3V_CONTROL_MAX);
	gc_put_le32(camera->sbrm + U3V_SBRM_ACK_MAX, U3V_CONTROL_MAX);
	gc_put_le32(camera->sbrm + U3V_SBRM_STREAM_COUNT, 1);
	gc_put_le64(camera->sbrm + U3V_SBRM_STREAM_ADDR, SIRM_ADDRESS);
	gc_put_le32(camera->sbrm + U3V_SBRM_STREAM_LENGTH, U3V_SIRM_SIZE);

	gc_put_le64(camera->manifest, 1);
	gc_put_le32(camera->manifest + 8, 0x01000000);
	if (camera->config.xml_size >= 4 && !memcmp(camera->config.xml, "PK\003\004", 4))
		gc_put_le32(camera->manifest + 12, U3V_XML_ZIP << 10);
	gc_put_le64(camera->manifest + 16, XML_ADDRESS);
	gc_put_le64(camera->manifest + 24, camera->config.xml_size);
}

static int read_region(const void *from, size_t capacity, uint64_t offset,
		       void *to, size_t size)
{
	if (offset > capacity || size > capacity - offset)
		return GC_NOT_FOUND;
	memcpy(to, (const uint8_t *)from + (size_t)offset, size);
	return GC_OK;
}

static int camera_read(struct u3v_camera *camera, uint64_t address, void *data, size_t size)
{
	if (address < sizeof(camera->abrm))
		return read_region(camera->abrm, sizeof(camera->abrm), address, data, size);
	if (address >= SBRM_ADDRESS && address < SBRM_ADDRESS + sizeof(camera->sbrm))
		return read_region(camera->sbrm, sizeof(camera->sbrm), address - SBRM_ADDRESS,
				   data, size);
	if (address >= SIRM_ADDRESS && address < SIRM_ADDRESS + sizeof(camera->sirm))
		return read_region(camera->sirm, sizeof(camera->sirm), address - SIRM_ADDRESS,
				   data, size);
	if (address >= MANIFEST_ADDRESS && address < MANIFEST_ADDRESS + sizeof(camera->manifest))
		return read_region(camera->manifest, sizeof(camera->manifest),
				   address - MANIFEST_ADDRESS, data, size);
	if (address >= XML_ADDRESS)
		return read_region(camera->config.xml, camera->config.xml_size, address - XML_ADDRESS,
				   data, size);
	if (camera->config.read)
		return camera->config.read(camera->config.context, address, data, size);
	return GC_NOT_FOUND;
}

static int camera_write(struct u3v_camera *camera, uint64_t address, const void *data,
			size_t size)
{
	if (address >= SIRM_ADDRESS && address < SIRM_ADDRESS + U3V_SIRM_SIZE)
		return u3v_camera_write_sirm(camera, (size_t)(address - SIRM_ADDRESS), data, size);
	if (address < MANIFEST_ADDRESS + sizeof(camera->manifest) || address >= XML_ADDRESS)
		return GC_ACCESS;
	if (camera->config.write)
		return camera->config.write(camera->config.context, address, data, size);
	return GC_NOT_FOUND;
}

static int request(struct u3v_camera *camera, const void *bytes, size_t size)
{
	const uint8_t *body = (const uint8_t *)bytes + U3V_HEADER_SIZE;
	uint8_t *output = camera->reply + U3V_HEADER_SIZE;
	struct u3v_header header;
	uint16_t count = 0;
	uint16_t reply;
	int rc;

	rc = u3v_read_header(bytes, size, &header);
	if (rc)
		return GC_OK;
	reply = (uint16_t)(header.code + 1);
	if (header.code == U3V_READ_MEM && header.size == 12 && !gc_le16(body + 8)) {
		count = gc_le16(body + 10);
		rc = count && count <= U3V_CONTROL_MAX - U3V_HEADER_SIZE ?
		     camera_read(camera, gc_le64(body), output, count) : GC_INVALID;
	} else if (header.code == U3V_WRITE_MEM && header.size > 8) {
		rc = camera_write(camera, gc_le64(body), body + 8, header.size - 8);
		count = 4;
		gc_put_le16(output, 0);
		gc_put_le16(output + 2, header.size - 8);
	} else {
		rc = header.code == U3V_READ_MEM || header.code == U3V_WRITE_MEM ?
		     GC_INVALID : GC_UNSUPPORTED;
	}
	if (!(header.flags & U3V_ACK_REQUIRED))
		return GC_OK;
	if (rc)
		count = 0;
	u3v_write_header(camera->reply, u3v_wire_status(rc), reply, count, header.id);
	return u3v_usb_gadget_send(camera->link, 0, camera->reply, U3V_HEADER_SIZE + count,
				   U3V_CONTROL_TIMEOUT);
}

int u3v_camera_poll_control(void *context, unsigned int timeout)
{
	struct u3v_camera *camera = context;
	const void *bytes;
	size_t size;
	int disabled;
	int rc;

	rc = u3v_usb_gadget_receive(camera->link, &bytes, &size, timeout, &disabled);
	if (disabled)
		u3v_camera_reset_stream(camera);
	if (!rc)
		rc = request(camera, bytes, size);
	return rc == GC_STOPPED ? GC_TIMEOUT : rc;
}
