/* GenICam GenTL 1.6 sections 5 and 6, system and device modules. */
#include "internal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_uint libraries;
static atomic_uint systems;
#ifdef _MSC_VER
static __declspec(thread) GC_ERROR last_error;
#else
static _Thread_local GC_ERROR last_error;
#endif

GC_ERROR tl_result(GC_ERROR error)
{
	if (error)
		last_error = error;
	return error;
}

GC_ERROR tl_status(int status)
{
	switch (status) {
	case GC_OK:
		return GC_ERR_SUCCESS;
	case GC_INVALID:
		return tl_result(GC_ERR_INVALID_PARAMETER);
	case GC_NOMEM:
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	case GC_ACCESS:
		return tl_result(GC_ERR_ACCESS_DENIED);
	case GC_TIMEOUT:
		return tl_result(GC_ERR_TIMEOUT);
	case GC_NOT_FOUND:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	case GC_BUFFER_SMALL:
		return tl_result(GC_ERR_BUFFER_TOO_SMALL);
	case GC_BUSY:
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	case GC_UNSUPPORTED:
		return tl_result(GC_ERR_NOT_IMPLEMENTED);
	case GC_STOPPED:
		return tl_result(GC_ERR_ABORT);
	default:
		return tl_result(GC_ERR_IO);
	}
}

GC_ERROR tl_info(INFO_DATATYPE *type, void *data, size_t *size,
		   INFO_DATATYPE actual, const void *value, size_t length)
{
	size_t capacity;

	if (!size)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	capacity = data ? *size : 0;
	*size = length;
	if (type)
		*type = actual;
	if (!data)
		return GC_ERR_SUCCESS;
	if (capacity < length)
		return tl_result(GC_ERR_BUFFER_TOO_SMALL);
	memcpy(data, value, length);
	return GC_ERR_SUCCESS;
}

GC_ERROR tl_string(INFO_DATATYPE *type, void *data, size_t *size, const char *value)
{
	return tl_info(type, data, size, INFO_DATATYPE_STRING, value, strlen(value) + 1);
}

GC_API GCInitLib(void)
{
	if (atomic_exchange(&libraries, 1))
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	return GC_ERR_SUCCESS;
}

GC_API GCCloseLib(void)
{
	if (atomic_load(&systems))
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	if (!atomic_exchange(&libraries, 0))
		return tl_result(GC_ERR_NOT_INITIALIZED);
	return GC_ERR_SUCCESS;
}

GC_API GCGetLastError(GC_ERROR *error, char *data, size_t *size)
{
	char message[48];

	if (error)
		*error = last_error;
	if (!size)
		return data ? GC_ERR_INVALID_PARAMETER : GC_ERR_SUCCESS;
	snprintf(message, sizeof(message), "GenTL error %d", (int)last_error);
	return tl_string(NULL, data, size, message);
}

static const struct gc_host_transport *module_transport(const void *handle)
{
	switch (*(const enum tl_kind *)handle) {
	case TL_INTERFACE:
		return ((const struct tl_interface *)handle)->link.transport;
	case TL_DEVICE:
		return tl_device_transport(handle);
	case TL_REMOTE:
		return tl_device_transport(((const struct tl_remote *)handle)->parent);
	case TL_STREAM:
		return tl_device_transport(((const struct tl_stream *)handle)->parent);
	default:
		return gc_host_transports[1] ? NULL : gc_host_transports[0];
	}
}

const char *tl_transport_name(const void *handle)
{
	const struct gc_host_transport *transport = module_transport(handle);

	return transport ? transport->name : TLTypeMixedName;
}

enum gc_transport_type tl_transport_type(const void *handle)
{
	const struct gc_host_transport *transport = module_transport(handle);

	return transport ? transport->type : GC_TRANSPORT_MIXED;
}

GC_API GCGetInfo(TL_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	char path[4096];
	int rc;

	if (!atomic_load(&libraries))
		return tl_result(GC_ERR_NOT_INITIALIZED);
	switch (cmd) {
	case TL_INFO_ID:
		return TL_STR(TL_ID);
	case TL_INFO_VENDOR:
		return TL_STR(TL_VENDOR);
	case TL_INFO_MODEL:
		return TL_STR(TL_MODEL);
	case TL_INFO_VERSION:
		return TL_STR(TL_VERSION);
	case TL_INFO_TLTYPE:
		return TL_STR(gc_host_transports[1] ? TLTypeMixedName : gc_host_transports[0]->name);
	case TL_INFO_NAME:
		return TL_STR(TL_NAME);
	case TL_INFO_PATHNAME:
		rc = osal_module_path(&libraries, path, sizeof(path));
		return rc ? tl_status(rc) : TL_STR(path);
	case TL_INFO_DISPLAYNAME:
		return TL_STR(TL_VENDOR " " TL_MODEL);
	case TL_INFO_CHAR_ENCODING:
		return TL_NUM(INT32, int32_t, TL_CHAR_ENCODING_ASCII);
	case TL_INFO_GENTL_VER_MAJOR:
		return TL_NUM(UINT32, uint32_t, 1);
	case TL_INFO_GENTL_VER_MINOR:
		return TL_NUM(UINT32, uint32_t, 6);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

GC_API TLOpen(TL_HANDLE *handle)
{
	struct tl_system *system;

	if (!handle)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*handle = NULL;
	if (!atomic_load(&libraries))
		return tl_result(GC_ERR_NOT_INITIALIZED);
	if (atomic_exchange(&systems, 1))
		return tl_result(GC_ERR_RESOURCE_IN_USE);
	system = calloc(1, sizeof(*system));
	if (!system) {
		atomic_store(&systems, 0);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	system->lock = osal_mutex_create();
	if (!system->lock) {
		free(system);
		atomic_store(&systems, 0);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	if (tl_local_events_init(&system->local, system->lock)) {
		osal_mutex_destroy(system->lock);
		free(system);
		atomic_store(&systems, 0);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	system->local.timeout = TL_DEFAULT_UPDATE_TIMEOUT;
	system->kind = TL_SYSTEM;
	*handle = system;
	return GC_ERR_SUCCESS;
}

GC_API TLClose(TL_HANDLE handle)
{
	struct tl_system *system = handle;
	GC_ERROR rc;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	while (system->children) {
		rc = IFClose(system->children);
		if (rc)
			return rc;
	}
	tl_local_events_destroy(&system->local);
	osal_mutex_destroy(system->lock);
	free(system);
	atomic_store(&systems, 0);
	return GC_ERR_SUCCESS;
}

GC_API TLGetInfo(TL_HANDLE system, TL_INFO_CMD cmd, INFO_DATATYPE *type,
		   void *data, size_t *size)
{
	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	return GCGetInfo(cmd, type, data, size);
}

static int network_equal(const struct gc_transport_network *a,
			  const struct gc_transport_network *b)
{
	return a->address == b->address && a->netmask == b->netmask &&
	       a->gateway == b->gateway && a->mac == b->mac;
}

int tl_update_interfaces(struct tl_system *system, bool8_t *changed, unsigned int timeout)
{
	struct gc_transport_interface found[TL_MAX_INTERFACES] = { 0 };
	const struct gc_host_transport *const *transport;
	struct tl_interface *iface;
	size_t count = 0;
	size_t added;
	size_t i;
	int different;
	int rc;

	for (transport = gc_host_transports; *transport; transport++) {
		added = 0;
		rc = (*transport)->interfaces(found + count, TL_MAX_INTERFACES - count,
					     &added, timeout);
		if (rc)
			return rc;
		if (added > TL_MAX_INTERFACES - count)
			return GC_PROTOCOL;
		count += added;
	}
	different = count != system->count;
	for (i = 0; i < count && !different; i++) {
		const struct gc_transport_interface *old = &system->interfaces[i];

		different = found[i].transport != old->transport ||
			    strcmp(found[i].id, old->id) ||
			    !network_equal(&found[i].network, &old->network);
	}
	for (iface = system->children; iface; iface = iface->next) {
		for (i = 0; i < count && strcmp(found[i].id, iface->link.id); i++)
			;
		if (i < count)
			iface->link.network = found[i].network;
		else if (iface->present)
			tl_emit_module(&iface->local, TL_EVENT_INTERFACE_LOST, 1);
		iface->present = i < count;
	}
	memcpy(system->interfaces, found, sizeof(found));
	system->count = count;
	if (system->local.selection >= count)
		system->local.selection = 0;
	if (different) {
		tl_invalidate(&system->local, "InterfaceSelector");
		tl_emit_module(&system->local, TL_EVENT_INTERFACE_LIST, count);
	}
	if (changed)
		*changed = (bool8_t)different;
	return GC_OK;
}

GC_API TLUpdateInterfaceList(TL_HANDLE handle, bool8_t *changed, uint64_t timeout)
{
	struct tl_system *system = handle;
	int rc;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(system->lock);
	rc = tl_update_interfaces(system, changed, tl_timeout(timeout));
	osal_mutex_unlock(system->lock);
	return tl_status(rc);
}

GC_API TLGetNumInterfaces(TL_HANDLE handle, uint32_t *count)
{
	struct tl_system *system = handle;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(system->lock);
	*count = (uint32_t)system->count;
	osal_mutex_unlock(system->lock);
	return GC_ERR_SUCCESS;
}

GC_API TLGetInterfaceID(TL_HANDLE handle, uint32_t index, char *data, size_t *size)
{
	struct tl_system *system = handle;
	GC_ERROR rc;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(system->lock);
	rc = index < system->count ? tl_string(NULL, data, size, system->interfaces[index].id) :
				     tl_result(GC_ERR_INVALID_INDEX);
	osal_mutex_unlock(system->lock);
	return rc;
}

static const struct gc_transport_interface *find_interface(const struct tl_system *system,
							     const char *id)
{
	size_t i;

	for (i = 0; i < system->count; i++) {
		if (!strcmp(id, system->interfaces[i].id))
			return &system->interfaces[i];
	}
	return NULL;
}

static GC_ERROR interface_info(const struct gc_transport_interface *interface,
				 INTERFACE_INFO_CMD cmd, INFO_DATATYPE *type,
				 void *data, size_t *size)
{
	switch (cmd) {
	case INTERFACE_INFO_ID:
	case INTERFACE_INFO_DISPLAYNAME:
		return TL_STR(interface->id);
	case INTERFACE_INFO_TLTYPE:
		return TL_STR(interface->transport->name);
	default:
		return tl_result(GC_ERR_INVALID_PARAMETER);
	}
}

GC_API TLGetInterfaceInfo(TL_HANDLE handle, const char *address, INTERFACE_INFO_CMD cmd,
			    INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_system *system = handle;
	const struct gc_transport_interface *interface;
	GC_ERROR rc;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!address)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(system->lock);
	interface = find_interface(system, address);
	rc = interface ? interface_info(interface, cmd, type, data, size) :
			 tl_result(GC_ERR_INVALID_ID);
	osal_mutex_unlock(system->lock);
	return rc;
}

GC_API TLOpenInterface(TL_HANDLE handle, const char *address, IF_HANDLE *result)
{
	struct tl_system *system = handle;
	struct tl_interface *iface;
	const struct gc_transport_interface *interface;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!address || !result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	osal_mutex_lock(system->lock);
	interface = find_interface(system, address);
	if (!interface) {
		osal_mutex_unlock(system->lock);
		return tl_result(GC_ERR_INVALID_ID);
	}
	for (iface = system->children; iface; iface = iface->next) {
		if (!strcmp(iface->link.id, address)) {
			osal_mutex_unlock(system->lock);
			return tl_result(GC_ERR_RESOURCE_IN_USE);
		}
	}
	iface = calloc(1, sizeof(*iface));
	if (!iface) {
		osal_mutex_unlock(system->lock);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	if (tl_local_events_init(&iface->local, system->lock)) {
		free(iface);
		osal_mutex_unlock(system->lock);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	iface->local.timeout = TL_DEFAULT_UPDATE_TIMEOUT;
	iface->kind = TL_INTERFACE;
	iface->present = 1;
	iface->parent = system;
	iface->link = *interface;
	iface->next = system->children;
	system->children = iface;
	osal_mutex_unlock(system->lock);
	*result = iface;
	return GC_ERR_SUCCESS;
}

GC_API IFClose(IF_HANDLE handle)
{
	struct tl_interface *iface = handle;
	struct tl_interface **link;
	struct tl_system *system;
	GC_ERROR rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	system = iface->parent;
	while (iface->children) {
		rc = DevClose(iface->children);
		if (rc)
			return rc;
	}
	osal_mutex_lock(system->lock);
	for (link = &system->children; *link != iface; link = &(*link)->next)
		;
	*link = iface->next;
	osal_mutex_unlock(system->lock);
	tl_local_events_destroy(&iface->local);
	free(iface);
	return GC_ERR_SUCCESS;
}

GC_API IFGetParentTL(IF_HANDLE handle, TL_HANDLE *result)
{
	struct tl_interface *iface = handle;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = iface->parent;
	return GC_ERR_SUCCESS;
}

GC_API IFGetInfo(IF_HANDLE handle, INTERFACE_INFO_CMD cmd, INFO_DATATYPE *type,
		   void *data, size_t *size)
{
	struct tl_interface *iface = handle;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	return interface_info(&iface->link, cmd, type, data, size);
}

static int device_equal(const struct gc_transport_device *a,
			const struct gc_transport_device *b)
{
	return !strcmp(a->id, b->id) && !strcmp(a->manufacturer, b->manufacturer) &&
	       !strcmp(a->model, b->model) && !strcmp(a->serial, b->serial) &&
	       !strcmp(a->version, b->version) && !strcmp(a->user_name, b->user_name) &&
	       a->version_major == b->version_major && a->version_minor == b->version_minor &&
	       network_equal(&a->network, &b->network);
}

int tl_update_devices(struct tl_interface *iface, bool8_t *changed, unsigned int timeout)
{
	struct gc_transport_device found[TL_MAX_DEVICES] = { 0 };
	struct tl_device *dev;
	size_t count = 0;
	size_t i;
	int different;
	int rc;

	rc = iface->link.transport->discover(iface->link.id, found, TL_MAX_DEVICES,
					    &count, timeout);
	if (count > TL_MAX_DEVICES)
		return GC_PROTOCOL;
	if (rc && rc != GC_BUFFER_SMALL)
		return rc;
	different = count != iface->count;
	for (i = 0; i < count && !different; i++)
		different = !device_equal(&found[i], &iface->devices[i]);
	for (dev = iface->children; dev; dev = dev->next) {
		for (i = 0; i < count && strcmp(found[i].id, dev->info.id); i++)
			;
		if (i < count) {
			dev->info.network = found[i].network;
			dev->present = 1;
		} else if (!rc && dev->present) {
			dev->present = 0;
			tl_emit_module(&dev->local, TL_EVENT_DEVICE_LOST, 1);
		}
	}
	memcpy(iface->devices, found, sizeof(found));
	iface->count = count;
	if (iface->local.selection >= count)
		iface->local.selection = 0;
	if (different) {
		tl_invalidate(&iface->local, "DeviceSelector");
		tl_emit_module(&iface->local, TL_EVENT_DEVICE_LIST, count);
	}
	if (changed)
		*changed = (bool8_t)different;
	return rc;
}

GC_API IFUpdateDeviceList(IF_HANDLE handle, bool8_t *changed, uint64_t timeout)
{
	struct tl_interface *iface = handle;
	int rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(iface->parent->lock);
	rc = tl_update_devices(iface, changed, tl_timeout(timeout));
	osal_mutex_unlock(iface->parent->lock);
	return tl_status(rc);
}

GC_API IFGetNumDevices(IF_HANDLE handle, uint32_t *count)
{
	struct tl_interface *iface = handle;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(iface->parent->lock);
	*count = (uint32_t)iface->count;
	osal_mutex_unlock(iface->parent->lock);
	return GC_ERR_SUCCESS;
}

GC_API IFGetDeviceID(IF_HANDLE handle, uint32_t index, char *data, size_t *size)
{
	struct tl_interface *iface = handle;
	GC_ERROR rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(iface->parent->lock);
	rc = index < iface->count ? tl_string(NULL, data, size, iface->devices[index].id) :
				    tl_result(GC_ERR_INVALID_INDEX);
	osal_mutex_unlock(iface->parent->lock);
	return rc;
}

static const struct gc_transport_device *find_device(struct tl_interface *iface,
						      const char *id)
{
	size_t i;

	for (i = 0; i < iface->count; i++) {
		if (!strcmp(id, iface->devices[i].id))
			return &iface->devices[i];
	}
	return NULL;
}

static GC_ERROR device_info(const struct gc_host_transport *transport,
			      const struct gc_transport_device *info, struct tl_device *dev,
			      DEVICE_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	char display[2 * GC_TRANSPORT_NAME_SIZE + GC_TRANSPORT_ID_SIZE + 4];
	char value[GC_TRANSPORT_NAME_SIZE] = { 0 };
	uint64_t hz;

	switch (cmd) {
	case DEVICE_INFO_ID:
		return TL_STR(info->id);
	case DEVICE_INFO_VENDOR:
		return TL_STR(info->manufacturer);
	case DEVICE_INFO_MODEL:
		return TL_STR(info->model);
	case DEVICE_INFO_TLTYPE:
		return TL_STR(transport->name);
	case DEVICE_INFO_DISPLAYNAME:
		snprintf(display, sizeof(display), "%s %s (%s)", info->manufacturer,
			 info->model, info->id);
		return TL_STR(display);
	case DEVICE_INFO_ACCESS_STATUS:
		return TL_NUM(INT32, int32_t, !dev ? DEVICE_ACCESS_STATUS_UNKNOWN :
			      dev->mode == DEVICE_ACCESS_READONLY ?
			      DEVICE_ACCESS_STATUS_OPEN_READONLY : DEVICE_ACCESS_STATUS_OPEN_READWRITE);
	case DEVICE_INFO_SERIAL_NUMBER:
		return TL_STR(info->serial);
	case DEVICE_INFO_USER_DEFINED_NAME:
	case DEVICE_INFO_VERSION:
		if (!dev || !transport->read_identity)
			return TL_STR(cmd == DEVICE_INFO_VERSION ? info->version : info->user_name);
		if (transport->read_identity(dev->device, cmd == DEVICE_INFO_USER_DEFINED_NAME,
					     value, sizeof(value)))
			return tl_result(GC_ERR_NOT_AVAILABLE);
		return TL_STR(value);
	case DEVICE_INFO_TIMESTAMP_FREQUENCY:
		if (!dev || !transport->timestamp_frequency ||
		    transport->timestamp_frequency(dev->device, &hz))
			return tl_result(GC_ERR_NOT_AVAILABLE);
		return TL_NUM(UINT64, uint64_t, hz);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

GC_API IFGetDeviceInfo(IF_HANDLE handle, const char *id, DEVICE_INFO_CMD cmd,
			INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_interface *iface = handle;
	const struct gc_transport_device *info;
	struct tl_device *dev;
	GC_ERROR rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!id)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(iface->parent->lock);
	info = find_device(iface, id);
	for (dev = iface->children; dev && strcmp(dev->info.id, id); dev = dev->next)
		;
	rc = info ? device_info(iface->link.transport, info, dev, cmd, type, data, size) : tl_result(GC_ERR_INVALID_ID);
	osal_mutex_unlock(iface->parent->lock);
	return rc;
}

GC_API IFOpenDevice(IF_HANDLE handle, const char *id, DEVICE_ACCESS_FLAGS mode,
		      DEV_HANDLE *result)
{
	struct tl_interface *iface = handle;
	enum gc_transport_access access = GC_TRANSPORT_CONTROL;
	const struct gc_transport_device *info;
	struct tl_device *dev;
	int rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!id || !result || mode < DEVICE_ACCESS_READONLY || mode > DEVICE_ACCESS_EXCLUSIVE)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	osal_mutex_lock(iface->parent->lock);
	info = find_device(iface, id);
	if (!info) {
		osal_mutex_unlock(iface->parent->lock);
		return tl_result(GC_ERR_INVALID_ID);
	}
	dev = calloc(1, sizeof(*dev));
	if (!dev) {
		osal_mutex_unlock(iface->parent->lock);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	if (mode == DEVICE_ACCESS_READONLY)
		access = GC_TRANSPORT_READONLY;
	if (mode == DEVICE_ACCESS_EXCLUSIVE)
		access = GC_TRANSPORT_EXCLUSIVE;
	rc = tl_local_events_init(&dev->local, iface->parent->lock);
	if (!rc)
		rc = tl_device_event_init(dev);
	if (!rc)
		rc = iface->link.transport->open(iface->link.id, info->id, access, &dev->device);
	if (rc) {
		osal_mutex_unlock(iface->parent->lock);
		tl_device_event_destroy(dev);
		tl_local_events_destroy(&dev->local);
		free(dev);
		return tl_status(rc);
	}
	dev->info = *info;
	dev->mode = mode;
	dev->present = 1;
	dev->parent = iface;
	dev->kind = TL_DEVICE;
	dev->remote.kind = TL_REMOTE;
	dev->remote.parent = dev;
	dev->next = iface->children;
	iface->children = dev;
	osal_mutex_unlock(iface->parent->lock);
	*result = dev;
	return GC_ERR_SUCCESS;
}

GC_API DevGetInfo(DEV_HANDLE handle, DEVICE_INFO_CMD cmd, INFO_DATATYPE *type,
		    void *data, size_t *size)
{
	struct tl_device *dev = handle;

	if (!tl_is(dev, TL_DEVICE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	return device_info(tl_device_transport(dev), &dev->info, dev, cmd, type, data, size);
}

GC_API DevGetPort(DEV_HANDLE handle, PORT_HANDLE *result)
{
	struct tl_device *dev = handle;

	if (!tl_is(dev, TL_DEVICE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = &dev->remote;
	return GC_ERR_SUCCESS;
}

GC_API DevGetParentIF(DEV_HANDLE handle, IF_HANDLE *result)
{
	struct tl_device *dev = handle;

	if (!tl_is(dev, TL_DEVICE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = dev->parent;
	return GC_ERR_SUCCESS;
}

GC_API DevGetNumDataStreams(DEV_HANDLE handle, uint32_t *count)
{
	struct tl_device *dev = handle;
	int rc;

	if (!tl_is(dev, TL_DEVICE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	rc = tl_device_transport(dev)->stream_count(dev->device, count);
	return tl_status(rc);
}

GC_API DevGetDataStreamID(DEV_HANDLE handle, uint32_t index, char *data, size_t *size)
{
	uint32_t count;
	GC_ERROR rc = DevGetNumDataStreams(handle, &count);

	if (rc)
		return rc;
	if (index >= count)
		return tl_result(GC_ERR_INVALID_INDEX);
	return tl_string(NULL, data, size, TL_STREAM_ID);
}

GC_API DevClose(DEV_HANDLE handle)
{
	struct tl_device *dev = handle;
	struct tl_interface *iface;
	struct tl_device **link;
	GC_ERROR rc;

	if (!tl_is(dev, TL_DEVICE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	iface = dev->parent;
	if (dev->stream) {
		rc = DSClose(dev->stream);
		if (rc)
			return rc;
	}
	tl_device_event_destroy(dev);
	osal_mutex_lock(iface->parent->lock);
	for (link = &iface->children; *link != dev; link = &(*link)->next)
		;
	*link = dev->next;
	gc_device_close(dev->device);
	osal_mutex_unlock(iface->parent->lock);
	tl_local_events_destroy(&dev->local);
	free(dev);
	return GC_ERR_SUCCESS;
}
