/* GenICam GenTL 1.6 section 4.1, local and remote module ports. */
#include "internal.h"

#include "common/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define LOCAL_XML_ADDRESS UINT64_C(0x10000)

static const uint8_t local_xml[] = {
#include "gentl-port.inc"
};

static const uint8_t local_xml_sha1[] = {
#include "gentl-port-sha1.inc"
};

static const char *module_name(const void *handle)
{
	if (!handle)
		return NULL;
	switch (*(const enum tl_kind *)handle) {
	case TL_SYSTEM:
		return TLSystemModuleName;
	case TL_INTERFACE:
		return TLInterfaceModuleName;
	case TL_DEVICE:
		return TLDeviceModuleName;
	case TL_STREAM:
		return TLDataStreamModuleName;
	case TL_REMOTE:
		return TLRemoteDeviceModuleName;
	default:
		return NULL;
	}
}

GC_API GCReadPort(PORT_HANDLE handle, uint64_t address, void *data, size_t *size)
{
	const struct tl_remote *remote = handle;
	int rc;

	if (!module_name(handle))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!size || (!data && *size))
		return tl_result(GC_ERR_INVALID_PARAMETER);
	if (!*size)
		return GC_ERR_SUCCESS;
	if (remote->kind == TL_REMOTE) {
		rc = gc_device_read(remote->parent->device, address, data, *size);
		return rc == GC_NOT_FOUND ? tl_result(GC_ERR_INVALID_ADDRESS) : tl_status(rc);
	}
	if (address < 4 && *size <= 4 - address) {
		uint8_t value[4];

		gc_put_be32(value, tl_transport_type(handle));
		memcpy(data, value + address, *size);
		return GC_ERR_SUCCESS;
	}
	if (address < LOCAL_XML_ADDRESS || address - LOCAL_XML_ADDRESS > sizeof(local_xml) ||
	    *size > sizeof(local_xml) - (size_t)(address - LOCAL_XML_ADDRESS))
		return tl_result(GC_ERR_INVALID_ADDRESS);
	memcpy(data, local_xml + (size_t)(address - LOCAL_XML_ADDRESS), *size);
	return GC_ERR_SUCCESS;
}

GC_API GCWritePort(PORT_HANDLE handle, uint64_t address, const void *data, size_t *size)
{
	const struct tl_remote *remote = handle;
	int rc;

	if (!module_name(handle))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (!size || (!data && *size))
		return tl_result(GC_ERR_INVALID_PARAMETER);
	if (!*size)
		return GC_ERR_SUCCESS;
	if (remote->kind != TL_REMOTE || remote->parent->mode == DEVICE_ACCESS_READONLY)
		return tl_result(GC_ERR_ACCESS_DENIED);
	rc = gc_device_write(remote->parent->device, address, data, *size);
	return rc == GC_NOT_FOUND ? tl_result(GC_ERR_INVALID_ADDRESS) : tl_status(rc);
}

static GC_ERROR ports_stacked(PORT_HANDLE handle, PORT_REGISTER_STACK_ENTRY *entries,
				size_t *count, int write)
{
	size_t size;
	size_t i;
	GC_ERROR rc;

	if (!count || (!entries && *count))
		return tl_result(GC_ERR_INVALID_PARAMETER);
	for (i = 0; i < *count; i++) {
		size = entries[i].Size;
		rc = write ? GCWritePort(handle, entries[i].Address, entries[i].pBuffer, &size) :
			     GCReadPort(handle, entries[i].Address, entries[i].pBuffer, &size);
		entries[i].Size = size;
		if (rc) {
			*count = i;
			return rc;
		}
	}
	return GC_ERR_SUCCESS;
}

GC_API GCReadPortStacked(PORT_HANDLE handle, PORT_REGISTER_STACK_ENTRY *entries, size_t *count)
{
	return ports_stacked(handle, entries, count, 0);
}

GC_API GCWritePortStacked(PORT_HANDLE handle, PORT_REGISTER_STACK_ENTRY *entries, size_t *count)
{
	return ports_stacked(handle, entries, count, 1);
}

GC_API GCGetPortInfo(PORT_HANDLE handle, PORT_INFO_CMD cmd, INFO_DATATYPE *type,
		       void *data, size_t *size)
{
	const struct tl_remote *remote = handle;
	const char *module = module_name(handle);
	int is_remote;

	if (!module)
		return tl_result(GC_ERR_INVALID_HANDLE);
	is_remote = remote->kind == TL_REMOTE;
	switch (cmd) {
	case PORT_INFO_ID:
		return TL_STR(is_remote ? remote->parent->info.id : module);
	case PORT_INFO_MODULE:
		return TL_STR(module);
	case PORT_INFO_PORTNAME:
		return TL_STR(is_remote ? "Device" : "Port");
	case PORT_INFO_TLTYPE:
		return TL_STR(tl_transport_name(handle));
	case PORT_INFO_MODEL:
		return TL_STR(is_remote ? remote->parent->info.model : TL_MODEL);
	case PORT_INFO_VENDOR:
		return TL_STR(is_remote ? remote->parent->info.manufacturer : TL_VENDOR);
	case PORT_INFO_VERSION:
		if (is_remote)
			return DevGetInfo(remote->parent, DEVICE_INFO_VERSION, type, data, size);
		return TL_STR(TL_VERSION);
	case PORT_INFO_BIG_ENDIAN:
		return TL_NUM(BOOL8, bool8_t, !is_remote ||
			      tl_device_transport(remote->parent)->big_endian_port);
	case PORT_INFO_ACCESS_READ:
		return TL_NUM(BOOL8, bool8_t, 1);
	case PORT_INFO_ACCESS_WRITE:
		return TL_NUM(BOOL8, bool8_t,
			      is_remote && remote->parent->mode != DEVICE_ACCESS_READONLY);
	case PORT_INFO_ACCESS_NA:
	case PORT_INFO_ACCESS_NI:
		return TL_NUM(BOOL8, bool8_t, 0);
	case PORT_INFO_LITTLE_ENDIAN:
		return TL_NUM(BOOL8, bool8_t, is_remote &&
			      !tl_device_transport(remote->parent)->big_endian_port);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}

static GC_ERROR url_for_port(PORT_HANDLE handle, uint32_t index,
			      char url[GC_TRANSPORT_URL_SIZE])
{
	const struct tl_remote *remote = handle;
	const struct gc_host_transport *transport;
	int rc;

	if (!module_name(handle))
		return tl_result(GC_ERR_INVALID_HANDLE);
	if (remote->kind != TL_REMOTE) {
		if (index)
			return tl_result(GC_ERR_INVALID_INDEX);
		snprintf(url, GC_TRANSPORT_URL_SIZE, "Local:port.xml;%" PRIx64 ";%zx",
			 LOCAL_XML_ADDRESS, sizeof(local_xml));
		return GC_ERR_SUCCESS;
	}
	transport = tl_device_transport(remote->parent);
	if (!transport->read_url)
		return tl_result(GC_ERR_INVALID_INDEX);
	rc = transport->read_url(remote->parent->device, index, url, GC_TRANSPORT_URL_SIZE);
	return rc == GC_NOT_FOUND ? tl_result(GC_ERR_INVALID_INDEX) : tl_status(rc);
}

GC_API GCGetNumPortURLs(PORT_HANDLE handle, uint32_t *count)
{
	char url[GC_TRANSPORT_URL_SIZE] = { 0 };
	GC_ERROR rc;

	if (!count)
		return tl_result(GC_ERR_INVALID_PARAMETER);
	for (*count = 0; *count < 16; (*count)++) {
		rc = url_for_port(handle, *count, url);
		if (rc == GC_ERR_INVALID_INDEX)
			return GC_ERR_SUCCESS;
		if (rc)
			return rc;
	}
	return GC_ERR_SUCCESS;
}

GC_API GCGetPortURL(PORT_HANDLE handle, char *data, size_t *size)
{
	char url[GC_TRANSPORT_URL_SIZE] = { 0 };
	GC_ERROR rc = url_for_port(handle, 0, url);

	return rc ? rc : tl_string(NULL, data, size, url);
}

GC_API GCGetPortURLInfo(PORT_HANDLE handle, uint32_t index, URL_INFO_CMD cmd,
			  INFO_DATATYPE *type, void *data, size_t *size)
{
	char url[GC_TRANSPORT_URL_SIZE] = { 0 };
	uint64_t address;
	uint64_t length;
	char *fields;
	char *filename;
	char *end;
	int local = !tl_is(handle, TL_REMOTE);
	GC_ERROR rc = url_for_port(handle, index, url);

	if (rc)
		return rc;
	if (cmd == URL_INFO_URL)
		return TL_STR(url);
	if (local) {
		switch (cmd) {
		case URL_INFO_SCHEMA_VER_MAJOR:
		case URL_INFO_SCHEMA_VER_MINOR:
		case URL_INFO_FILE_VER_MAJOR:
			return TL_NUM(INT32, int32_t, 1);
		case URL_INFO_FILE_VER_MINOR:
		case URL_INFO_FILE_VER_SUBMINOR:
			return TL_NUM(INT32, int32_t, 0);
		case URL_INFO_FILE_SHA1_HASH:
			return tl_info(type, data, size, INFO_DATATYPE_BUFFER,
				       local_xml_sha1, sizeof(local_xml_sha1));
		default:
			break;
		}
	}
	if (cmd == URL_INFO_SCHEME) {
		if (!strncmp(url, "http", 4))
			return TL_NUM(INT32, int32_t, URL_SCHEME_HTTP);
		if (!strncmp(url, "file:", 5))
			return TL_NUM(INT32, int32_t, URL_SCHEME_FILE);
		if (!strncmp(url, "Local:", 6) || !strncmp(url, "local:", 6))
			return TL_NUM(INT32, int32_t, URL_SCHEME_LOCAL);
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
	if (cmd == URL_INFO_FILENAME) {
		if (!strncmp(url, "Local:", 6) || !strncmp(url, "local:", 6))
			filename = url + 6;
		else if (!strncmp(url, "file:", 5))
			filename = url + 5;
		else
			return tl_result(GC_ERR_NOT_AVAILABLE);
		end = filename + strcspn(filename, ";?#");
		*end = '\0';
		return *filename ? TL_STR(filename) : tl_result(GC_ERR_NOT_AVAILABLE);
	}
	fields = strchr(url, ';');
	if (!fields || sscanf(fields + 1, "%" SCNx64 ";%" SCNx64, &address, &length) != 2)
		return tl_result(GC_ERR_NOT_AVAILABLE);
	switch (cmd) {
	case URL_INFO_FILE_REGISTER_ADDRESS:
		return TL_NUM(UINT64, uint64_t, address);
	case URL_INFO_FILE_SIZE:
		return TL_NUM(UINT64, uint64_t, length);
	default:
		return tl_result(GC_ERR_NOT_AVAILABLE);
	}
}
