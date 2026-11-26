/* GenICam GenTL 1.6 sections 5 and 6, GigE Vision system and device modules. */
#include "internal.h"

#include "transport/gige/wire/protocol.h"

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
		return TL_STR(TLTypeGEVName);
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

GC_API TLUpdateInterfaceList(TL_HANDLE handle, bool8_t *changed, uint64_t timeout)
{
	struct tl_system *system = handle;
	struct osal_interface interfaces[TL_MAX_INTERFACES];
	char found[TL_MAX_INTERFACES][GC_GIGE_IPV4_SIZE] = { 0 };
	size_t count;
	size_t i;
	int rc;

	(void)timeout;
	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	osal_mutex_lock(system->lock);
	rc = osal_ipv4_interfaces(interfaces, TL_MAX_INTERFACES, &count);
	if (!rc) {
		for (i = 0; i < count; i++)
			osal_ipv4_format(interfaces[i].address, found[i]);
		if (changed)
			*changed = count != system->count ||
				   memcmp(system->interfaces, found, sizeof(found));
		memcpy(system->interfaces, found, sizeof(found));
		system->count = count;
	}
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
	rc = index < system->count ? tl_string(NULL, data, size, system->interfaces[index]) :
				     tl_result(GC_ERR_INVALID_INDEX);
	osal_mutex_unlock(system->lock);
	return rc;
}

static int interface_exists(const struct tl_system *system, const char *address)
{
	size_t i;

	for (i = 0; i < system->count; i++) {
		if (!strcmp(address, system->interfaces[i]))
			return 1;
	}
	return 0;
}

static GC_ERROR interface_info(const char *address, INTERFACE_INFO_CMD cmd,
				 INFO_DATATYPE *type, void *data, size_t *size)
{
	switch (cmd) {
	case INTERFACE_INFO_ID:
	case INTERFACE_INFO_DISPLAYNAME:
		return TL_STR(address);
	case INTERFACE_INFO_TLTYPE:
		return TL_STR(TLTypeGEVName);
	default:
		return tl_result(GC_ERR_INVALID_PARAMETER);
	}
}

GC_API TLGetInterfaceInfo(TL_HANDLE handle, const char *address, INTERFACE_INFO_CMD cmd,
			    INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_system *system = handle;
	GC_ERROR rc;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!address)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(system->lock);
	rc = interface_exists(system, address) ? interface_info(address, cmd, type, data, size) :
						 tl_result(GC_ERR_INVALID_ID);
	osal_mutex_unlock(system->lock);
	return rc;
}

GC_API TLOpenInterface(TL_HANDLE handle, const char *address, IF_HANDLE *result)
{
	struct tl_system *system = handle;
	struct tl_interface *iface;

	if (!tl_is(system, TL_SYSTEM))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!address || !result)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	*result = NULL;
	osal_mutex_lock(system->lock);
	if (!interface_exists(system, address)) {
		osal_mutex_unlock(system->lock);
		return tl_result(GC_ERR_INVALID_ID);
	}
	for (iface = system->children; iface; iface = iface->next) {
		if (!strcmp(iface->address, address)) {
			osal_mutex_unlock(system->lock);
			return tl_result(GC_ERR_RESOURCE_IN_USE);
		}
	}
	iface = calloc(1, sizeof(*iface));
	if (!iface) {
		osal_mutex_unlock(system->lock);
		return tl_result(GC_ERR_OUT_OF_MEMORY);
	}
	iface->kind = TL_INTERFACE;
	iface->parent = system;
	snprintf(iface->address, sizeof(iface->address), "%s", address);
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
	return interface_info(iface->address, cmd, type, data, size);
}

GC_API IFUpdateDeviceList(IF_HANDLE handle, bool8_t *changed, uint64_t timeout)
{
	struct tl_interface *iface = handle;
	struct gc_gige_options options = { .timeout_ms = tl_timeout(timeout) };
	struct gc_gige_device_info found[TL_MAX_DEVICES] = { 0 };
	size_t count;
	int rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	options.interface = iface->address;
	osal_mutex_lock(iface->parent->lock);
	rc = gc_gige_discover(&options, found, TL_MAX_DEVICES, &count);
	if (rc == GC_NOT_FOUND)
		rc = GC_OK;
	if (!rc || rc == GC_BUFFER_SMALL) {
		if (changed)
			*changed = count != iface->count ||
				   memcmp(iface->devices, found, sizeof(found));
		memcpy(iface->devices, found, sizeof(found));
		iface->count = count;
	}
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
	rc = index < iface->count ? tl_string(NULL, data, size, iface->devices[index].address) :
				    tl_result(GC_ERR_INVALID_INDEX);
	osal_mutex_unlock(iface->parent->lock);
	return rc;
}

static const struct gc_gige_device_info *find_device(struct tl_interface *iface,
						      const char *id)
{
	size_t i;

	for (i = 0; i < iface->count; i++) {
		if (!strcmp(id, iface->devices[i].address))
			return &iface->devices[i];
	}
	return NULL;
}

static GC_ERROR device_info(const struct gc_gige_device_info *info, struct tl_device *dev,
			      DEVICE_INFO_CMD cmd, INFO_DATATYPE *type, void *data, size_t *size)
{
	char display[90];
	char value[33] = { 0 };
	uint32_t high;
	uint32_t low;

	switch (cmd) {
	case DEVICE_INFO_ID:
		return TL_STR(info->address);
	case DEVICE_INFO_VENDOR:
		return TL_STR(info->manufacturer);
	case DEVICE_INFO_MODEL:
		return TL_STR(info->model);
	case DEVICE_INFO_TLTYPE:
		return TL_STR(TLTypeGEVName);
	case DEVICE_INFO_DISPLAYNAME:
		snprintf(display, sizeof(display), "%s %s (%s)", info->manufacturer,
			 info->model, info->address);
		return TL_STR(display);
	case DEVICE_INFO_ACCESS_STATUS:
		return TL_NUM(INT32, int32_t, !dev ? DEVICE_ACCESS_STATUS_UNKNOWN :
			      dev->mode == DEVICE_ACCESS_READONLY ?
			      DEVICE_ACCESS_STATUS_OPEN_READONLY : DEVICE_ACCESS_STATUS_OPEN_READWRITE);
	case DEVICE_INFO_SERIAL_NUMBER:
		return TL_STR(info->serial);
	case DEVICE_INFO_USER_DEFINED_NAME:
	case DEVICE_INFO_VERSION:
		if (!dev)
			return TL_STR(cmd == DEVICE_INFO_VERSION ? info->device_version :
								 info->user_name);
		if (gc_device_read(dev->device, cmd == DEVICE_INFO_VERSION ? GEV_DEVICE_VERSION :
				   GEV_USER_NAME, value,
				   cmd == DEVICE_INFO_VERSION ? 32 : 16))
			return tl_result(GC_ERR_NOT_AVAILABLE);
		return TL_STR(value);
	case DEVICE_INFO_TIMESTAMP_FREQUENCY:
		if (!dev || gc_device_read_register(dev->device, GEV_TICK_HI, &high) ||
		    gc_device_read_register(dev->device, GEV_TICK_LO, &low))
			return tl_result(GC_ERR_NOT_AVAILABLE);
		return TL_NUM(UINT64, uint64_t, (uint64_t)high << 32 | low);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

GC_API IFGetDeviceInfo(IF_HANDLE handle, const char *id, DEVICE_INFO_CMD cmd,
			INFO_DATATYPE *type, void *data, size_t *size)
{
	struct tl_interface *iface = handle;
	const struct gc_gige_device_info *info;
	struct tl_device *dev;
	GC_ERROR rc;

	if (!tl_is(iface, TL_INTERFACE))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!id)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	osal_mutex_lock(iface->parent->lock);
	info = find_device(iface, id);
	for (dev = iface->children; dev && strcmp(dev->info.address, id); dev = dev->next)
		;
	rc = info ? device_info(info, dev, cmd, type, data, size) : tl_result(GC_ERR_INVALID_ID);
	osal_mutex_unlock(iface->parent->lock);
	return rc;
}

GC_API IFOpenDevice(IF_HANDLE handle, const char *id, DEVICE_ACCESS_FLAGS mode,
		      DEV_HANDLE *result)
{
	struct tl_interface *iface = handle;
	struct gc_gige_options options = { 0 };
	const struct gc_gige_device_info *info;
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
	options.address = info->address;
	options.interface = iface->address;
	options.port = info->port;
	options.monitor = mode == DEVICE_ACCESS_READONLY;
	options.exclusive = mode == DEVICE_ACCESS_EXCLUSIVE;
	options.enable_gendc = GC_GIGE_GENDC_IF_AVAILABLE;
	rc = gc_gige_open(&options, &dev->device);
	if (rc) {
		osal_mutex_unlock(iface->parent->lock);
		free(dev);
		return tl_status(rc);
	}
	dev->info = *info;
	dev->mode = mode;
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
	return device_info(&dev->info, dev, cmd, type, data, size);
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
	rc = gc_device_read_register(dev->device, GEV_STREAM_CHANNELS, count);
	if (!rc && *count > 1)
		*count = 1;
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
	osal_mutex_lock(iface->parent->lock);
	for (link = &iface->children; *link != dev; link = &(*link)->next)
		;
	*link = dev->next;
	gc_device_close(dev->device);
	osal_mutex_unlock(iface->parent->lock);
	free(dev);
	return GC_ERR_SUCCESS;
}
