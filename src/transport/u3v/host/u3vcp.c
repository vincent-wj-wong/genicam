/* USB3 Vision 1.x host control via GenCP 1.3.1 and device XML discovery. */
#include "internal.h"
#include "transport/u3v/wire/u3vcp.h"
#include "transport/u3v/wire/u3vsp.h"

#include <stdlib.h>
#include <string.h>

#define U3V_BOOT_TIMEOUT 250
#define U3V_COMMAND_LIMIT 5000

static int command(struct u3v_device *dev, uint16_t code, uint64_t address,
		    void *output, const void *input, size_t size)
{
	uint8_t tx[U3V_CONTROL_MAX];
	uint8_t rx[U3V_CONTROL_MAX];
	struct u3v_header reply;
	uint64_t hard_deadline = osal_deadline(U3V_COMMAND_LIMIT);
	uint64_t deadline = osal_deadline(dev->timeout);
	uint64_t next;
	size_t tx_size;
	size_t actual;
	unsigned int remaining;
	int rc;

	if (++dev->request == 0)
		dev->request++;
	tx_size = output ? 12 : 8 + size;
	u3v_write_header(tx, U3V_ACK_REQUIRED, code, (uint16_t)tx_size, dev->request);
	gc_put_le64(tx + U3V_HEADER_SIZE, address);
	if (output) {
		gc_put_le16(tx + U3V_HEADER_SIZE + 8, 0);
		gc_put_le16(tx + U3V_HEADER_SIZE + 10, (uint16_t)size);
	} else {
		memcpy(tx + U3V_HEADER_SIZE + 8, input, size);
	}
	tx_size += U3V_HEADER_SIZE;
	rc = dev->link.bulk(dev->link.context, U3V_COMMAND_OUT, tx, tx_size, &actual,
			    dev->timeout);
	if (rc || actual != tx_size)
		return rc ? rc : GC_IO;
	while ((remaining = osal_remaining_ms(deadline))) {
		rc = dev->link.bulk(dev->link.context, U3V_ACK_IN, rx,
				    U3V_HEADER_SIZE + (output && size > 4 ? size : 4),
				    &actual, remaining);
		if (rc)
			return rc;
		rc = u3v_read_header(rx, actual, &reply);
		if (rc)
			return rc;
		if (reply.id != dev->request)
			continue;
		rc = u3v_status(reply.flags);
		if (rc)
			return rc;
		if (reply.code == U3V_PENDING_ACK && reply.size == 4) {
			next = osal_deadline(gc_le16(rx + U3V_HEADER_SIZE + 2));
			deadline = next < hard_deadline ? next : hard_deadline;
			continue;
		}
		if (reply.code != code + 1)
			return GC_PROTOCOL;
		if (output) {
			if (reply.size != size)
				return GC_PROTOCOL;
			memcpy(output, rx + U3V_HEADER_SIZE, size);
		} else if (reply.size != 4 || gc_le16(rx + U3V_HEADER_SIZE + 2) != size) {
			return GC_PROTOCOL;
		}
		return GC_OK;
	}
	return GC_TIMEOUT;
}

static int memory(struct u3v_device *dev, uint64_t address,
		   uint8_t *output, const uint8_t *input, size_t size)
{
	size_t limit = output ? dev->read_max : dev->write_max;
	size_t chunk;
	int rc = GC_OK;

	if (size && size - 1 > UINT64_MAX - address)
		return GC_INVALID;
	if (input && dev->monitor)
		return GC_ACCESS;
	osal_mutex_lock(dev->lock);
	while (size) {
		chunk = size < limit ? size : limit;
		rc = command(dev, output ? U3V_READ_MEM : U3V_WRITE_MEM, address, output,
			     input, chunk);
		if (rc)
			break;
		address += chunk;
		size -= chunk;
		if (output)
			output += chunk;
		else
			input += chunk;
	}
	osal_mutex_unlock(dev->lock);
	return rc;
}

static int host_read(void *context, uint64_t address, void *data, size_t size)
{
	return memory(context, address, data, NULL, size);
}

static int host_write(void *context, uint64_t address, const void *data, size_t size)
{
	return memory(context, address, NULL, data, size);
}

static int host_read_reg(void *context, uint64_t address, uint32_t *value)
{
	uint8_t bytes[4];
	int rc = host_read(context, address, bytes, sizeof(bytes));

	if (!rc)
		*value = gc_le32(bytes);
	return rc;
}

static int host_write_reg(void *context, uint64_t address, uint32_t value)
{
	uint8_t bytes[4];

	gc_put_le32(bytes, value);
	return host_write(context, address, bytes, sizeof(bytes));
}

static int host_xml(void *context, void **xml, size_t *size)
{
	struct u3v_device *dev = context;
	void *bytes = malloc(dev->xml_size);
	int rc;

	if (!bytes)
		return GC_NOMEM;
	rc = host_read(dev, dev->xml_address, bytes, dev->xml_size);
	if (rc) {
		free(bytes);
		return rc;
	}
	*xml = bytes;
	*size = dev->xml_size;
	return GC_OK;
}

static void host_close(void *context)
{
	struct u3v_device *dev = context;

	dev->link.close(dev->link.context);
	osal_mutex_destroy(dev->lock);
	free(dev);
}

static const struct gc_device_ops ops = {
	.close = host_close,
	.read = host_read,
	.write = host_write,
	.read_reg = host_read_reg,
	.write_reg = host_write_reg,
	.xml = host_xml,
	.stream_open = u3v_stream_open,
};

struct u3v_device *u3v_host_device(struct gc_device *device)
{
	return device && device->ops == &ops ? device->context : NULL;
}

static int manifest(struct u3v_device *dev, uint64_t address)
{
	uint8_t entry[U3V_MANIFEST_ENTRY];
	uint8_t bytes[8];
	uint64_t count;
	uint64_t length;
	uint32_t format;
	uint64_t i;
	int rc;

	rc = host_read(dev, address, bytes, sizeof(bytes));
	if (rc)
		return rc;
	count = gc_le64(bytes);
	if (!count || count > 256 || address > UINT64_MAX - 8 - count * sizeof(entry))
		return GC_PROTOCOL;
	for (i = 0; i < count; i++) {
		rc = host_read(dev, address + 8 + i * sizeof(entry), entry, sizeof(entry));
		if (rc)
			return rc;
		format = gc_le32(entry + 4);
		length = gc_le64(entry + 16);
		if ((format & 7) || !length || length > GC_MAX_XML_SIZE)
			continue;
		format = (format >> 10) & 0x3f;
		if (format != U3V_XML_RAW && format != U3V_XML_ZIP)
			continue;
		dev->xml_address = gc_le64(entry + 8);
		dev->xml_size = (size_t)length;
		dev->zipped = format == U3V_XML_ZIP;
		return GC_OK;
	}
	return GC_UNSUPPORTED;
}

static int bootstrap(struct u3v_device *dev)
{
	uint8_t abrm[20];
	uint8_t sbrm[24];
	uint64_t pointer;
	uint32_t size;
	int rc;

	rc = host_read(dev, U3V_ABRM_RESPONSE, abrm, sizeof(abrm));
	if (rc)
		return rc;
	size = gc_le32(abrm);
	if (size > dev->timeout)
		dev->timeout = size < U3V_COMMAND_LIMIT ? size : U3V_COMMAND_LIMIT;
	pointer = gc_le64(abrm + 12);
	if (!pointer || pointer > UINT64_MAX - U3V_SBRM_STREAM_LENGTH - 4)
		return GC_PROTOCOL;
	rc = host_read(dev, pointer + U3V_SBRM_CMD_MAX, sbrm, sizeof(sbrm));
	if (rc)
		return rc;
	size = gc_le32(sbrm);
	if (size < U3V_HEADER_SIZE + 12)
		return GC_PROTOCOL;
	if (size > U3V_CONTROL_MAX)
		size = U3V_CONTROL_MAX;
	dev->write_max = size - U3V_HEADER_SIZE - 8;
	size = gc_le32(sbrm + 4);
	if (size < U3V_HEADER_SIZE + 4)
		return GC_PROTOCOL;
	if (size > U3V_CONTROL_MAX)
		size = U3V_CONTROL_MAX;
	dev->read_max = size - U3V_HEADER_SIZE;
	if (!gc_le32(sbrm + 8))
		return GC_UNSUPPORTED;
	dev->sirm = gc_le64(sbrm + 12);
	if (!dev->sirm || dev->sirm > UINT64_MAX - U3V_SIRM_SIZE ||
	    gc_le32(sbrm + 20) < U3V_SIRM_SIZE)
		return GC_PROTOCOL;
	return manifest(dev, gc_le64(abrm + 4));
}

int u3v_host_open(struct u3v_link link, int monitor, struct gc_device **out)
{
	struct u3v_device *dev;
	int rc;

	dev = calloc(1, sizeof(*dev));
	if (!dev) {
		link.close(link.context);
		return GC_NOMEM;
	}
	dev->link = link;
	dev->lock = osal_mutex_create();
	if (!dev->lock) {
		link.close(link.context);
		free(dev);
		return GC_NOMEM;
	}
	dev->device = (struct gc_device){ .ops = &ops, .context = dev };
	dev->monitor = monitor;
	dev->timeout = U3V_BOOT_TIMEOUT;
	dev->read_max = 512 - U3V_HEADER_SIZE;
	dev->write_max = 512 - U3V_HEADER_SIZE - 8;
	rc = bootstrap(dev);
	if (rc) {
		host_close(dev);
		return rc;
	}
	*out = &dev->device;
	return GC_OK;
}
