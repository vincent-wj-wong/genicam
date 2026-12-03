/* USB3 Vision 1.x libusb device enumeration and bulk endpoints. */
#include "internal.h"
#include "transport/u3v/wire/usb.h"

#include <libusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct usb_layout {
	int control;
	int stream;
	uint8_t endpoint[3];
	uint8_t guid;
};

struct usb_rx {
	struct libusb_transfer *transfer;
	struct usb_link *link;
	struct u3v_rx *buffer;
};

struct usb_link {
	libusb_context *usb;
	libusb_device_handle *handle;
	struct usb_layout layout;
	struct osal_mutex *image_lock;
	struct usb_rx rx[U3V_RX_BATCH_MAX];
	size_t pending;
	int completed;
	int image_error;
	int image_stopped;
	int control_claimed;
	int stream_claimed;
};

static int usb_status(int rc)
{
	switch (rc) {
	case LIBUSB_SUCCESS:
		return GC_OK;
	case LIBUSB_ERROR_ACCESS:
		return GC_ACCESS;
	case LIBUSB_ERROR_BUSY:
		return GC_BUSY;
	case LIBUSB_ERROR_NO_DEVICE:
		return GC_STOPPED;
	case LIBUSB_ERROR_TIMEOUT:
		return GC_TIMEOUT;
	case LIBUSB_ERROR_NO_MEM:
		return GC_NOMEM;
	case LIBUSB_ERROR_OVERFLOW:
		return GC_BUFFER_SMALL;
	case LIBUSB_ERROR_NOT_SUPPORTED:
		return GC_UNSUPPORTED;
	default:
		return GC_IO;
	}
}

static uint8_t interface_guid(const struct libusb_interface_descriptor *iface)
{
	const uint8_t *extra = iface->extra;
	int length = iface->extra_length;

	while (length >= 2 && extra[0] >= 2 && extra[0] <= length) {
		if (extra[0] >= 20 && extra[1] == U3V_DEVICE_INFO && extra[2] == 1)
			return extra[11];
		length -= extra[0];
		extra += extra[0];
	}
	return 0;
}

static int describe(libusb_device *device, struct usb_layout *layout)
{
	const struct libusb_interface_descriptor *iface;
	struct libusb_config_descriptor *config;
	const struct libusb_endpoint_descriptor *endpoint;
	uint8_t address;
	unsigned int i;
	unsigned int j;
	int alt;

	*layout = (struct usb_layout){ .control = -1, .stream = -1 };
	if (libusb_get_active_config_descriptor(device, &config))
		return 0;
	for (i = 0; i < config->bNumInterfaces; i++) {
		for (alt = 0; alt < config->interface[i].num_altsetting; alt++) {
			iface = &config->interface[i].altsetting[alt];
			if (iface->bAlternateSetting || iface->bInterfaceClass != U3V_CLASS ||
			    iface->bInterfaceSubClass != U3V_SUBCLASS)
				continue;
			if (iface->bInterfaceProtocol == U3V_CONTROL && layout->control < 0) {
				for (j = 0; j < iface->bNumEndpoints; j++) {
					endpoint = &iface->endpoint[j];
					address = endpoint->bEndpointAddress;
					if ((endpoint->bmAttributes & 3) == LIBUSB_TRANSFER_TYPE_BULK)
						layout->endpoint[address & 0x80 ? U3V_ACK_IN :
										 U3V_COMMAND_OUT] = address;
				}
				if (layout->endpoint[U3V_ACK_IN] && layout->endpoint[U3V_COMMAND_OUT]) {
					layout->control = iface->bInterfaceNumber;
					layout->guid = interface_guid(iface);
				} else {
					layout->endpoint[U3V_ACK_IN] = 0;
					layout->endpoint[U3V_COMMAND_OUT] = 0;
				}
			} else if (iface->bInterfaceProtocol == U3V_STREAM && layout->stream < 0) {
				for (j = 0; j < iface->bNumEndpoints; j++) {
					endpoint = &iface->endpoint[j];
					address = endpoint->bEndpointAddress;
					if ((endpoint->bmAttributes & 3) == LIBUSB_TRANSFER_TYPE_BULK &&
					    (address & 0x80)) {
						layout->endpoint[U3V_IMAGE_IN] = address;
						layout->stream = iface->bInterfaceNumber;
						break;
					}
				}
			}
		}
	}
	libusb_free_config_descriptor(config);
	return layout->control >= 0 && layout->stream >= 0;
}

static void topology(libusb_device *device, char *id)
{
	uint8_t ports[8];
	const unsigned int bus = libusb_get_bus_number(device);
	int count = libusb_get_port_numbers(device, ports, sizeof(ports));
	size_t used;
	int i;

	if (count <= 0) {
		snprintf(id, GC_U3V_ID_SIZE, "u3v:%u:address%u", bus,
			 (unsigned int)libusb_get_device_address(device));
		return;
	}
	used = (size_t)snprintf(id, GC_U3V_ID_SIZE, "u3v:%u", bus);
	for (i = 0; i < count; i++)
		used += (size_t)snprintf(id + used, GC_U3V_ID_SIZE - used, ".%u",
					 (unsigned int)ports[i]);
}

static void usb_string(libusb_device_handle *handle, uint8_t index, char *text)
{
	int size;

	if (!index)
		return;
	size = libusb_get_string_descriptor_ascii(handle, index, (unsigned char *)text,
						   GC_U3V_NAME_SIZE - 1);
	if (size <= 0)
		text[0] = '\0';
	else
		text[size] = '\0';
}

static void usb_info(libusb_device *device, const struct usb_layout *layout,
		      struct gc_u3v_device_info *info)
{
	struct libusb_device_descriptor desc;
	libusb_device_handle *handle;

	topology(device, info->id);
	if (libusb_get_device_descriptor(device, &desc))
		return;
	info->vendor_id = desc.idVendor;
	info->product_id = desc.idProduct;
	switch (libusb_get_device_speed(device)) {
	case LIBUSB_SPEED_LOW:
		info->speed_mbps = 1;
		break;
	case LIBUSB_SPEED_FULL:
		info->speed_mbps = 12;
		break;
	case LIBUSB_SPEED_HIGH:
		info->speed_mbps = 480;
		break;
	case LIBUSB_SPEED_SUPER:
		info->speed_mbps = 5000;
		break;
	case LIBUSB_SPEED_SUPER_PLUS:
		info->speed_mbps = 10000;
		break;
	}
	if (!libusb_open(device, &handle)) {
		usb_string(handle, desc.iManufacturer, info->manufacturer);
		usb_string(handle, desc.iProduct, info->model);
		usb_string(handle, desc.iSerialNumber, info->serial);
		usb_string(handle, layout->guid, info->guid);
		libusb_close(handle);
	}
}

int gc_u3v_discover(struct gc_u3v_device_info *devices, size_t capacity, size_t *count)
{
	libusb_context *context;
	libusb_device **list;
	struct usb_layout layout;
	ssize_t n;
	ssize_t i;
	int rc;

	if (!count || (!devices && capacity))
		return GC_INVALID;
	*count = 0;
	rc = libusb_init(&context);
	if (rc)
		return usb_status(rc);
	n = libusb_get_device_list(context, &list);
	if (n < 0) {
		rc = usb_status((int)n);
		goto out;
	}
	for (i = 0; i < n; i++) {
		if (!describe(list[i], &layout))
			continue;
		if (*count == capacity) {
			rc = GC_BUFFER_SMALL;
			break;
		}
		devices[*count] = (struct gc_u3v_device_info){ 0 };
		usb_info(list[i], &layout, &devices[(*count)++]);
	}
	libusb_free_device_list(list, 1);
out:
	libusb_exit(context);
	return rc;
}

static void close_usb(void *context)
{
	struct usb_link *link = context;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(link->rx); i++)
		libusb_free_transfer(link->rx[i].transfer);
	if (link->image_lock)
		osal_mutex_destroy(link->image_lock);
	if (link->stream_claimed)
		libusb_release_interface(link->handle, link->layout.stream);
	if (link->control_claimed)
		libusb_release_interface(link->handle, link->layout.control);
	if (link->handle)
		libusb_close(link->handle);
	libusb_exit(link->usb);
	free(link);
}

static int transfer(void *context, enum u3v_pipe pipe, void *data, size_t size,
		     size_t *actual, unsigned int timeout)
{
	struct usb_link *link = context;
	int transferred = 0;
	int rc;

	rc = libusb_bulk_transfer(link->handle, link->layout.endpoint[pipe], data,
				  (int)size, &transferred, timeout ? timeout : 1);
	*actual = (size_t)transferred;
	return usb_status(rc);
}

static int reset_stream(void *context)
{
	struct usb_link *link = context;

	osal_mutex_lock(link->image_lock);
	link->image_stopped = 0;
	osal_mutex_unlock(link->image_lock);
	return usb_status(libusb_clear_halt(link->handle, link->layout.endpoint[U3V_IMAGE_IN]));
}

static int image_status(enum libusb_transfer_status status)
{
	switch (status) {
	case LIBUSB_TRANSFER_COMPLETED:
		return GC_OK;
	case LIBUSB_TRANSFER_TIMED_OUT:
		return GC_TIMEOUT;
	case LIBUSB_TRANSFER_CANCELLED:
	case LIBUSB_TRANSFER_NO_DEVICE:
		return GC_STOPPED;
	case LIBUSB_TRANSFER_OVERFLOW:
		return GC_PROTOCOL;
	default:
		return GC_IO;
	}
}

static void abort_image(struct usb_link *link, int error)
{
	size_t i;

	if (link->image_error)
		return;
	link->image_error = error;
	for (i = 0; i < ARRAY_SIZE(link->rx); i++) {
		if (link->rx[i].buffer)
			libusb_cancel_transfer(link->rx[i].transfer);
	}
}

static void cancel_image(void *context)
{
	struct usb_link *link = context;

	osal_mutex_lock(link->image_lock);
	link->image_stopped = 1;
	abort_image(link, GC_STOPPED);
	osal_mutex_unlock(link->image_lock);
}

static void LIBUSB_CALL image_complete(struct libusb_transfer *transfer)
{
	struct usb_rx *rx = transfer->user_data;
	struct usb_link *link = rx->link;
	int rc = image_status(transfer->status);

	osal_mutex_lock(link->image_lock);
	rx->buffer->actual = (size_t)transfer->actual_length;
	rx->buffer = NULL;
	/* Publish completion while libusb holds the events lock. */
	if (!--link->pending)
		link->completed = 1;
	if (rc)
		abort_image(link, rc);
	osal_mutex_unlock(link->image_lock);
}

static int read_image(void *context, struct u3v_rx *rx, size_t count, unsigned int timeout)
{
	struct usb_link *link = context;
	struct usb_rx *slot;
	size_t i;
	int rc;

	osal_mutex_lock(link->image_lock);
	if (link->image_stopped) {
		osal_mutex_unlock(link->image_lock);
		return GC_STOPPED;
	}
	link->completed = 0;
	link->image_error = GC_OK;
	for (i = 0; i < count; i++) {
		slot = &link->rx[i];
		libusb_fill_bulk_transfer(slot->transfer, link->handle,
					  link->layout.endpoint[U3V_IMAGE_IN], rx[i].data,
					  (int)rx[i].size, image_complete, slot,
					  timeout ? timeout : 1);
		rc = libusb_submit_transfer(slot->transfer);
		if (rc) {
			abort_image(link, usb_status(rc));
			break;
		}
		slot->buffer = &rx[i];
		link->pending++;
	}
	while (link->pending) {
		osal_mutex_unlock(link->image_lock);
		rc = libusb_handle_events_completed(link->usb, &link->completed);
		osal_mutex_lock(link->image_lock);
		if (rc && rc != LIBUSB_ERROR_INTERRUPTED)
			abort_image(link, usb_status(rc));
	}
	rc = link->image_error;
	osal_mutex_unlock(link->image_lock);
	return rc;
}

static int claim(struct usb_link *link, libusb_device *device, int monitor)
{
	size_t i;
	int rc;

	rc = libusb_open(device, &link->handle);
	if (rc)
		return usb_status(rc);
	rc = libusb_claim_interface(link->handle, link->layout.control);
	if (rc)
		return usb_status(rc);
	link->control_claimed = 1;
	if (monitor)
		return GC_OK;
	rc = libusb_claim_interface(link->handle, link->layout.stream);
	if (rc)
		return usb_status(rc);
	link->stream_claimed = 1;
	link->image_lock = osal_mutex_create();
	if (!link->image_lock)
		return GC_NOMEM;
	for (i = 0; i < ARRAY_SIZE(link->rx); i++) {
		link->rx[i].transfer = libusb_alloc_transfer(0);
		if (!link->rx[i].transfer)
			return GC_NOMEM;
		link->rx[i].link = link;
	}
	return GC_OK;
}

int u3v_usb_open(const char *id, int monitor, struct gc_device **out)
{
	struct usb_link *link;
	libusb_device **list;
	char name[GC_U3V_ID_SIZE];
	ssize_t n;
	ssize_t i;
	int rc;

	if (!out)
		return GC_INVALID;
	*out = NULL;
	link = calloc(1, sizeof(*link));
	if (!link)
		return GC_NOMEM;
	rc = libusb_init(&link->usb);
	if (rc) {
		free(link);
		return usb_status(rc);
	}
	n = libusb_get_device_list(link->usb, &list);
	if (n < 0) {
		rc = usb_status((int)n);
		goto fail;
	}
	rc = GC_NOT_FOUND;
	for (i = 0; i < n; i++) {
		topology(list[i], name);
		if ((id && strcmp(id, name)) || !describe(list[i], &link->layout))
			continue;
		rc = claim(link, list[i], monitor);
		break;
	}
	libusb_free_device_list(list, 1);
	if (!rc) {
		struct u3v_link transport = {
			.context = link, .close = close_usb, .bulk = transfer,
			.reset_stream = reset_stream, .read_image = read_image,
			.cancel_image = cancel_image,
		};

		return u3v_host_open(transport, monitor, out);
	}
fail:
	close_usb(link);
	return rc;
}

int gc_u3v_open(const char *id, struct gc_device **out)
{
	return u3v_usb_open(id, 0, out);
}
