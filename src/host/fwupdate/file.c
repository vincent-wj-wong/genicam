/* GenICam FWUpdate 1.0.1 and SFNC 2.8 File Access Control. */
#include "internal.h"
#include "host/genapi/nodemap.h"

#include <genicam/sfnc.h>

#include <stdlib.h>
#include <string.h>

int fw_execute(struct gc_nodemap *map, const char *name, unsigned int timeout)
{
	uint64_t deadline = osal_deadline(timeout);
	unsigned int remaining;
	int done;
	int rc;

	rc = gc_feature_execute(map, name);
	if (rc)
		return rc;
	for (;;) {
		rc = gc_feature_command_done(map, name, &done);
		if (rc || done)
			return rc;
		remaining = osal_remaining_ms(deadline);
		if (!remaining)
			return GC_TIMEOUT;
		osal_msleep(remaining > 10 ? 10 : remaining);
		if (!osal_remaining_ms(deadline))
			return GC_TIMEOUT;
	}
}

static int select_value(struct gc_nodemap *map, const char *feature, const char *value)
{
	char current[128];
	int rc;

	rc = gc_feature_set_string(map, feature, value);
	if (rc == GC_ACCESS && !gc_feature_get_string(map, feature, current, sizeof(current)) &&
	    !strcmp(current, value))
		return GC_OK;
	return rc;
}

static int file_execute(struct gc_nodemap *map)
{
	char status[64];
	int rc;

	rc = fw_execute(map, GC_SFNC_FILE_OPERATION_EXECUTE, FW_COMMAND_TIMEOUT_MS);
	if (!rc)
		rc = gc_feature_get_string(map, GC_SFNC_FILE_OPERATION_STATUS, status, sizeof(status));
	if (rc)
		return rc;
	return strcmp(status, "Success") ? GC_IO : GC_OK;
}

static int file_operation(struct gc_nodemap *map, const char *operation)
{
	int rc;

	rc = select_value(map, GC_SFNC_FILE_OPERATION_SELECTOR, operation);
	return rc ? rc : file_execute(map);
}

static int file_write(struct gc_nodemap *map, const uint8_t *data, size_t length)
{
	size_t capacity;
	size_t count;
	size_t offset = 0;
	size_t size;
	int64_t limit;
	int64_t written;
	uint8_t *buffer;
	int rc;

	if (!length)
		return GC_OK;
	rc = select_value(map, GC_SFNC_FILE_OPERATION_SELECTOR, "Write");
	if (!rc)
		rc = gc_feature_set_register(map, GC_SFNC_FILE_ACCESS_BUFFER, NULL, &capacity);
	if (rc)
		return rc;
	if (!capacity || capacity > FW_FILE_BUFFER_LIMIT)
		return GC_UNSUPPORTED;
	count = capacity;
	rc = gc_genapi_integer_max(map, GC_SFNC_FILE_ACCESS_LENGTH, &limit);
	if (rc != GC_OK && rc != GC_NOT_FOUND)
		return rc;
	if (!rc) {
		if (limit <= 0)
			return GC_PROTOCOL;
		if ((uint64_t)limit < count)
			count = (size_t)limit;
	}
	buffer = calloc(1, capacity);
	if (!buffer)
		return GC_NOMEM;
	while (offset < length) {
		size_t chunk = length - offset < count ? length - offset : count;

		rc = gc_feature_set_integer(map, GC_SFNC_FILE_ACCESS_OFFSET, (int64_t)offset);
		if (!rc)
			rc = gc_feature_set_integer(map, GC_SFNC_FILE_ACCESS_LENGTH, (int64_t)chunk);
		if (!rc)
			rc = gc_feature_set_register(map, GC_SFNC_FILE_ACCESS_BUFFER, NULL, &size);
		if (rc)
			break;
		if (size < chunk || size > capacity) {
			rc = GC_PROTOCOL;
			break;
		}
		memcpy(buffer, data + offset, chunk);
		memset(buffer + chunk, 0, size - chunk);
		rc = gc_feature_set_register(map, GC_SFNC_FILE_ACCESS_BUFFER, buffer, &size);
		if (!rc)
			rc = file_execute(map);
		if (!rc)
			rc = gc_feature_get_integer(map, GC_SFNC_FILE_OPERATION_RESULT, &written);
		if (rc)
			break;
		if (written <= 0 || (uint64_t)written > chunk) {
			rc = GC_IO;
			break;
		}
		offset += (size_t)written;
	}
	free(buffer);
	return rc;
}

int fw_upload(struct gc_nodemap *map, const char *file, const void *data, size_t length)
{
	int rc;
	int close_rc;

	rc = select_value(map, GC_SFNC_FILE_SELECTOR, file);
	if (!rc)
		rc = select_value(map, GC_SFNC_FILE_OPEN_MODE, "Write");
	if (!rc)
		rc = file_operation(map, "Open");
	if (rc)
		return rc;
	rc = file_write(map, data, length);
	close_rc = file_operation(map, "Close");
	return rc ? rc : close_rc;
}
