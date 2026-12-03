/* GenICam GenTL SFNC 1.2 sections 3.1–3.4, local module features. */
#include "local.h"
#include "stream.h"
#include "common/internal.h"

#include <string.h>

struct local_value {
	uint8_t bytes[TL_LOCAL_STRIDE];
	size_t size;
};

struct tl_local *tl_local_state(void *handle)
{
	if (!handle)
		return NULL;
	switch (*(enum tl_kind *)handle) {
	case TL_SYSTEM:
		return &((struct tl_system *)handle)->local;
	case TL_INTERFACE:
		return &((struct tl_interface *)handle)->local;
	case TL_DEVICE:
		return &((struct tl_device *)handle)->local;
	case TL_STREAM:
		return &((struct tl_stream *)handle)->local;
	default:
		return NULL;
	}
}

struct osal_mutex *tl_local_lock(void *handle)
{
	switch (*(enum tl_kind *)handle) {
	case TL_SYSTEM:
		return ((struct tl_system *)handle)->lock;
	case TL_INTERFACE:
		return ((struct tl_interface *)handle)->parent->lock;
	case TL_DEVICE:
		return ((struct tl_device *)handle)->parent->parent->lock;
	case TL_STREAM:
		return ((struct tl_stream *)handle)->lock;
	default:
		return NULL;
	}
}

static GC_ERROR word(struct local_value *out, uint32_t value)
{
	out->size = 4;
	gc_put_be32(out->bytes, value);
	return GC_ERR_SUCCESS;
}

static GC_ERROR wide(struct local_value *out, uint64_t value)
{
	out->size = 8;
	gc_put_be64(out->bytes, value);
	return GC_ERR_SUCCESS;
}

static GC_ERROR string(struct local_value *out, const char *value)
{
	out->size = GC_TRANSPORT_ID_SIZE;
	memcpy(out->bytes, value, strlen(value) + 1);
	return GC_ERR_SUCCESS;
}

static const struct gc_transport_interface *selected_interface(const struct tl_system *system)
{
	return system->count ? &system->interfaces[system->local.selection] : NULL;
}

static const struct gc_transport_device *selected_device(const struct tl_interface *iface)
{
	return iface->count ? &iface->devices[iface->local.selection] : NULL;
}

static GC_ERROR interface_read(const struct gc_transport_interface *iface,
				 enum tl_local_register reg, struct local_value *out)
{
	if (!iface)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	if (reg == TL_REG_IS_GEV)
		return word(out, iface->transport->type == GC_TRANSPORT_GEV);
	switch (reg) {
	case TL_REG_IF_ID:
		return string(out, iface->id);
	case TL_REG_IF_MAJOR:
		return word(out, iface->transport->version_major);
	case TL_REG_IF_MINOR:
		return word(out, iface->transport->version_minor);
	default:
		break;
	}
	if (iface->transport->type != GC_TRANSPORT_GEV)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	switch (reg) {
	case TL_REG_IF_MAC:
		return wide(out, iface->network.mac);
	case TL_REG_IF_IP:
		return word(out, iface->network.address);
	case TL_REG_IF_MASK:
		return word(out, iface->network.netmask);
	case TL_REG_IF_GATEWAY:
		return word(out, iface->network.gateway);
	case TL_REG_IF_GATEWAY_SELECTOR:
	case TL_REG_IF_SUBNET_SELECTOR:
		return word(out, 0);
	default:
		return tl_result(GC_ERR_INVALID_ADDRESS);
	}
}

static GC_ERROR system_read(const struct tl_system *system, enum tl_local_register reg,
			     struct local_value *out)
{
	size_t size;
	uint32_t number;
	char name[GC_TRANSPORT_ID_SIZE];
	TL_INFO_CMD cmd;

	switch (reg) {
	case TL_REG_TL_ID:
		cmd = TL_INFO_ID;
		break;
	case TL_REG_TL_VENDOR:
		cmd = TL_INFO_VENDOR;
		break;
	case TL_REG_TL_MODEL:
		cmd = TL_INFO_MODEL;
		break;
	case TL_REG_TL_VERSION:
		cmd = TL_INFO_VERSION;
		break;
	case TL_REG_TL_FILE:
		cmd = TL_INFO_NAME;
		break;
	case TL_REG_TL_DISPLAY:
		cmd = TL_INFO_DISPLAYNAME;
		break;
	case TL_REG_TL_PATH:
		out->size = sizeof(out->bytes);
		size = out->size;
		return GCGetInfo(TL_INFO_PATHNAME, NULL, out->bytes, &size);
	case TL_REG_GENTL_MAJOR:
	case TL_REG_GENTL_MINOR:
		cmd = reg == TL_REG_GENTL_MAJOR ? TL_INFO_GENTL_VER_MAJOR : TL_INFO_GENTL_VER_MINOR;
		size = sizeof(number);
		if (GCGetInfo(cmd, NULL, &number, &size))
			return tl_result(GC_ERR_NOT_AVAILABLE);
		return word(out, number);
	case TL_REG_SFNC_MAJOR:
		return word(out, 1);
	case TL_REG_SFNC_MINOR:
		return word(out, 2);
	case TL_REG_SELECT_MAX:
		return word(out, system->count ? (uint32_t)system->count - 1 : 0);
	case TL_REG_IS_GEV:
		if (!system->count)
			return word(out, 0);
		/* Fall through */
	default:
		return interface_read(selected_interface(system), reg, out);
	}
	size = sizeof(name);
	if (GCGetInfo(cmd, NULL, name, &size))
		return tl_result(GC_ERR_NOT_AVAILABLE);
	return string(out, name);
}

static GC_ERROR identity_read(const struct gc_host_transport *transport,
			       const struct gc_transport_device *info, DEVICE_ACCESS_STATUS access,
			       enum tl_local_register reg, struct local_value *out)
{
	if (!info)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	switch (reg) {
	case TL_REG_DEV_ID:
		return string(out, info->id);
	case TL_REG_DEV_VENDOR:
		return string(out, info->manufacturer);
	case TL_REG_DEV_MODEL:
		return string(out, info->model);
	case TL_REG_DEV_SERIAL:
		return string(out, info->serial);
	case TL_REG_DEV_USER:
		return string(out, info->user_name);
	case TL_REG_DEV_VERSION:
		return string(out, info->version);
	case TL_REG_DEV_MAJOR:
		return word(out, info->version_major);
	case TL_REG_DEV_MINOR:
		return word(out, info->version_minor);
	case TL_REG_DEV_ACCESS:
		return word(out, access);
	default:
		break;
	}
	if (transport->type != GC_TRANSPORT_GEV)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	switch (reg) {
	case TL_REG_DEV_MAC:
		return wide(out, info->network.mac);
	case TL_REG_DEV_IP:
		return word(out, info->network.address);
	case TL_REG_DEV_MASK:
		return word(out, info->network.netmask);
	case TL_REG_DEV_GATEWAY:
		return word(out, info->network.gateway);
	default:
		return tl_result(GC_ERR_INVALID_ADDRESS);
	}
}

static DEVICE_ACCESS_STATUS device_access(const struct tl_device *dev)
{
	if (!dev)
		return DEVICE_ACCESS_STATUS_UNKNOWN;
	if (!dev->present)
		return DEVICE_ACCESS_STATUS_NOACCESS;
	return dev->mode == DEVICE_ACCESS_READONLY ? DEVICE_ACCESS_STATUS_OPEN_READONLY :
						    DEVICE_ACCESS_STATUS_OPEN_READWRITE;
}

static GC_ERROR read_interface(const struct tl_interface *iface, enum tl_local_register reg,
				struct local_value *out)
{
	const struct gc_transport_device *info;
	const struct tl_device *dev;

	if (reg == TL_REG_SELECT_MAX)
		return word(out, iface->count ? (uint32_t)iface->count - 1 : 0);
	if (reg < TL_REG_DEV_ID)
		return interface_read(&iface->link, reg, out);
	info = selected_device(iface);
	if (!info)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	for (dev = iface->children; dev && strcmp(dev->info.id, info->id); dev = dev->next)
		;
	return identity_read(iface->link.transport, info, device_access(dev), reg, out);
}

static GC_ERROR device_read(struct tl_device *device, enum tl_local_register reg,
			     struct local_value *out)
{
	char value[GC_TRANSPORT_ID_SIZE];
	uint32_t count;
	uint64_t ticks;
	size_t size;
	GC_ERROR rc;

	switch (reg) {
	case TL_REG_SELECT_MAX:
		rc = DevGetNumDataStreams(device, &count);
		return rc ? rc : word(out, count ? count - 1 : 0);
	case TL_REG_STREAM_ID:
		size = sizeof(value);
		rc = DevGetDataStreamID(device, device->local.selection, value, &size);
		return rc ? rc : string(out, value);
	case TL_REG_DEV_TICKS:
		size = sizeof(ticks);
		rc = DevGetInfo(device, DEVICE_INFO_TIMESTAMP_FREQUENCY, NULL, &ticks, &size);
		return rc ? rc : wide(out, ticks);
	case TL_REG_DEV_DISPLAY:
		size = TL_DEVICE_DISPLAY_SIZE;
		rc = DevGetInfo(device, DEVICE_INFO_DISPLAYNAME, NULL, out->bytes, &size);
		out->size = TL_DEVICE_DISPLAY_SIZE;
		return rc;
	case TL_REG_DEV_USER:
	case TL_REG_DEV_VERSION:
		size = sizeof(value);
		rc = DevGetInfo(device, reg == TL_REG_DEV_USER ? DEVICE_INFO_USER_DEFINED_NAME :
				DEVICE_INFO_VERSION, NULL, value, &size);
		return rc ? rc : string(out, value);
	case TL_REG_DEV_ENDIAN:
		if (tl_transport_type(device) != GC_TRANSPORT_GEV)
			return tl_result(GC_ERR_NOT_AVAILABLE);
		return word(out, device->standard_endian);
	default:
		return identity_read(tl_device_transport(device), &device->info,
				     device_access(device), reg, out);
	}
}

static GC_ERROR stream_read(struct tl_stream *stream, enum tl_local_register reg,
			     struct local_value *out)
{
	size_t payload;
	size_t size = sizeof(payload);
	GC_ERROR rc;

	switch (reg) {
	case TL_REG_STREAM_ID:
		return string(out, TL_STREAM_ID);
	case TL_REG_STREAM_MODE:
		return word(out, 0);
	case TL_REG_STREAM_MINIMUM:
	case TL_REG_STREAM_ALIGNMENT:
		return wide(out, 1);
	case TL_REG_STREAM_ANNOUNCED:
		return wide(out, stream->announced);
	case TL_REG_STREAM_DELIVERED:
		return wide(out, stream->delivered);
	case TL_REG_STREAM_LOST:
		return wide(out, stream->underruns);
	case TL_REG_STREAM_INPUT:
		return wide(out, stream->num_in + stream->num_filling);
	case TL_REG_STREAM_OUTPUT:
		return wide(out, stream->num_out);
	case TL_REG_STREAM_STARTED:
		return wide(out, stream->started);
	case TL_REG_STREAM_PAYLOAD:
		rc = tl_stream_info(stream, STREAM_INFO_PAYLOAD_SIZE, NULL, &payload, &size);
		return rc ? rc : wide(out, payload);
	case TL_REG_STREAM_GRABBING:
		return word(out, stream->running);
	default:
		return tl_result(GC_ERR_INVALID_ADDRESS);
	}
}

static unsigned int event_limit(enum tl_kind kind)
{
	switch (kind) {
	case TL_SYSTEM:
		return TL_EVENT_INTERFACE_LIST;
	case TL_INTERFACE:
		return TL_EVENT_DEVICE_LIST;
	case TL_DEVICE:
		return TL_EVENT_DEVICE_LOST;
	case TL_STREAM:
		return TL_EVENT_BUFFERS_DISCARDED;
	default:
		return 0;
	}
}

static GC_ERROR read_value(void *handle, enum tl_local_register reg, struct local_value *out)
{
	const struct tl_local *local = tl_local_state(handle);
	enum tl_kind kind = *(enum tl_kind *)handle;

	switch (reg) {
	case TL_REG_TYPE:
		return word(out, tl_transport_type(handle));
	case TL_REG_IS_GEV:
		if (kind != TL_SYSTEM)
			return word(out, tl_transport_type(handle) == GC_TRANSPORT_GEV);
		break;
	case TL_REG_EVENT_SELECTOR:
		return word(out, local->event_selector);
	case TL_REG_EVENT_NOTIFICATION:
		return word(out, local->notifications[local->event_selector]);
	case TL_REG_SELECT:
		if (kind != TL_STREAM)
			return word(out, local->selection);
		break;
	case TL_REG_TIMEOUT:
	case TL_REG_UPDATE:
		if (kind == TL_SYSTEM || kind == TL_INTERFACE)
			return word(out, reg == TL_REG_TIMEOUT ? local->timeout : 0);
		break;
	default:
		break;
	}
	switch (kind) {
	case TL_SYSTEM:
		return system_read(handle, reg, out);
	case TL_INTERFACE:
		return read_interface(handle, reg, out);
	case TL_DEVICE:
		return device_read(handle, reg, out);
	case TL_STREAM:
		return stream_read(handle, reg, out);
	default:
		return tl_result(GC_ERR_INVALID_HANDLE);
	}
}

static GC_ERROR select_item(void *handle, struct tl_local *local, uint32_t selection)
{
	struct local_value limit;
	GC_ERROR rc = read_value(handle, TL_REG_SELECT_MAX, &limit);

	if (rc)
		return rc;
	if (selection > gc_be32(limit.bytes))
		return tl_result(GC_ERR_INVALID_VALUE);
	local->selection = selection;
	return GC_ERR_SUCCESS;
}

static GC_ERROR write_value(void *handle, enum tl_local_register reg, uint32_t value)
{
	struct tl_local *local = tl_local_state(handle);
	enum tl_kind kind = *(enum tl_kind *)handle;

	switch (reg) {
	case TL_REG_EVENT_SELECTOR:
		if (value > event_limit(kind))
			return tl_result(GC_ERR_INVALID_VALUE);
		local->event_selector = value;
		return GC_ERR_SUCCESS;
	case TL_REG_EVENT_NOTIFICATION:
		if (value > 2)
			return tl_result(GC_ERR_INVALID_VALUE);
		local->notifications[local->event_selector] = (uint8_t)value;
		return GC_ERR_SUCCESS;
	case TL_REG_SELECT:
		return select_item(handle, local, value);
	case TL_REG_TIMEOUT:
		if (kind == TL_SYSTEM || kind == TL_INTERFACE) {
			local->timeout = value;
			return GC_ERR_SUCCESS;
		}
		break;
	case TL_REG_UPDATE:
		if (value != 1)
			return tl_result(GC_ERR_INVALID_VALUE);
		if (kind == TL_SYSTEM)
			return tl_status(tl_update_interfaces(handle, NULL, local->timeout));
		if (kind == TL_INTERFACE)
			return tl_status(tl_update_devices(handle, NULL, local->timeout));
		break;
	case TL_REG_IF_SUBNET_SELECTOR:
	case TL_REG_IF_GATEWAY_SELECTOR:
		if (kind == TL_INTERFACE && tl_transport_type(handle) == GC_TRANSPORT_GEV)
			return value ? tl_result(GC_ERR_INVALID_VALUE) : GC_ERR_SUCCESS;
		break;
	case TL_REG_DEV_ENDIAN:
		if (kind == TL_DEVICE && tl_transport_type(handle) == GC_TRANSPORT_GEV) {
			struct tl_device *device = handle;

			if (value > 1)
				return tl_result(GC_ERR_INVALID_VALUE);
			device->standard_endian = value;
			return GC_ERR_SUCCESS;
		}
		break;
	default:
		break;
	}
	return tl_result(GC_ERR_ACCESS_DENIED);
}

GC_ERROR tl_local_read(void *handle, uint64_t address, void *data, size_t size)
{
	struct local_value value = { 0 };
	struct osal_mutex *lock = tl_local_lock(handle);
	size_t offset = (size_t)(address % TL_LOCAL_STRIDE);
	GC_ERROR rc;

	osal_mutex_lock(lock);
	rc = read_value(handle, (enum tl_local_register)(address / TL_LOCAL_STRIDE), &value);
	if (!rc) {
		if (offset >= value.size || size > value.size - offset)
			rc = tl_result(GC_ERR_INVALID_ADDRESS);
		else
			memcpy(data, value.bytes + offset, size);
	}
	osal_mutex_unlock(lock);
	return rc;
}

GC_ERROR tl_local_write(void *handle, uint64_t address, const void *data, size_t size)
{
	struct osal_mutex *lock = tl_local_lock(handle);
	GC_ERROR rc;

	if (address >= TL_LOCAL_XML_ADDRESS)
		return tl_result(GC_ERR_ACCESS_DENIED);
	if (address % TL_LOCAL_STRIDE || size != 4)
		return tl_result(GC_ERR_INVALID_ADDRESS);
	osal_mutex_lock(lock);
	rc = write_value(handle, (enum tl_local_register)(address / TL_LOCAL_STRIDE), gc_be32(data));
	osal_mutex_unlock(lock);
	return rc;
}
