#ifndef GC_FWUPDATE_INTERNAL_H
#define GC_FWUPDATE_INTERNAL_H

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <genicam/fwupdate.h>

#include "host/zip.h"

#define FW_PACKAGE_LIMIT (256U * 1024U * 1024U)
#define FW_XML_LIMIT (1024U * 1024U)
#define FW_FILE_BUFFER_LIMIT (4U * 1024U * 1024U)
#define FW_COMMAND_TIMEOUT_MS 5000U
#define FW_REDISCOVER_TIMEOUT_MS 10000U

enum fw_tag {
	FW_ROOT = 1,
	FW_PROCEDURE,
	FW_UPDATE,
	FW_INFO,
	FW_ENTRY,
	FW_CONDITION,
	FW_WRITE,
	FW_EXECUTE,
	FW_UPLOAD,
	FW_ASSERT,
	FW_RESET,
	FW_DESCRIPTION,
	FW_DURATION,
	FW_FEATURE,
	FW_VALUE,
	FW_VERIFY,
	FW_TIMEOUT,
	FW_FILENAME,
	FW_DEVICE_FILENAME,
	FW_PATTERN,
	FW_MESSAGE,
	FW_DELAY,
};

struct fw_node {
	enum fw_tag tag;
	size_t child;
	size_t next;
	size_t last_child;
	uint32_t child_tags;
	char *key;
	char *language;
	char *text;
	size_t length;
	size_t capacity;
	unsigned int number;
	pcre2_code *regex;
};

struct gc_fwupdate {
	void *package;
	struct gc_zip archive;
	struct fw_node *nodes;
	size_t count;
	size_t capacity;
	size_t updates;
};

int fw_parse(struct gc_fwupdate *update, const void *xml, size_t length);
const struct fw_node *fw_child(const struct gc_fwupdate *update,
			      const struct fw_node *parent, enum fw_tag tag);
const struct fw_node *fw_update_at(const struct gc_fwupdate *update, size_t index);
const struct fw_node *fw_procedure(const struct gc_fwupdate *update, const char *id);
int fw_file_path(const char *name, size_t length);
int fw_upload(struct gc_nodemap *map, const char *file, const void *data, size_t length);
int fw_execute(struct gc_nodemap *map, const char *name, unsigned int timeout);

#endif /* GC_FWUPDATE_INTERNAL_H */
