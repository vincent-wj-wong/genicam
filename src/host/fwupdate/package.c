/* GenICam FWUpdate 1.0.1 GUF containers and localized metadata. */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

static int name_is(const struct gc_zip_entry *entry, const char *name)
{
	return entry->name_size == strlen(name) && !memcmp(entry->name, name, entry->name_size);
}

static int open_outer(const struct gc_zip *zip, const struct gc_fwupdate_trust *trust,
		      struct gc_fwupdate *update, size_t *package_size)
{
	struct gc_zip_entry signature = { 0 };
	struct gc_zip_entry package = { 0 };
	struct gc_zip_entry entry;
	size_t signature_size;
	void *bytes;
	size_t cursor = 0;
	int meta = 0;
	int rc;

	while (!(rc = gc_zip_next(zip, &cursor, &entry))) {
		if (entry.method)
			return GC_UNSUPPORTED;
		if (name_is(&entry, "package.zip")) {
			if (package.record)
				return GC_PROTOCOL;
			package = entry;
		} else if (name_is(&entry, "META-INF/")) {
			if (meta || entry.size)
				return GC_PROTOCOL;
			meta = 1;
		} else if (name_is(&entry, "META-INF/signature.p7s")) {
			if (signature.record || !entry.size)
				return GC_PROTOCOL;
			signature = entry;
		} else if (entry.name_size >= 9 && !memcmp(entry.name, "META-INF/", 9)) {
			return GC_PROTOCOL;
		}
	}
	if (rc != GC_NOT_FOUND || !package.record || (meta && !signature.record))
		return GC_PROTOCOL;
	if (signature.record ? !trust || !trust->verify : trust && trust->require_signature)
		return GC_ACCESS;
	rc = gc_zip_unpack(zip, &package, FW_PACKAGE_LIMIT, &update->package, package_size);
	if (rc || !signature.record)
		return rc;
	rc = gc_zip_unpack(zip, &signature, FW_XML_LIMIT, &bytes, &signature_size);
	if (rc)
		return rc;
	rc = trust->verify(trust->context, update->package, *package_size, bytes, signature_size);
	free(bytes);
	return rc > 0 ? GC_ACCESS : rc;
}

static int open_inner(struct gc_fwupdate *update, size_t package_size)
{
	struct gc_zip_entry entry;
	size_t cursor = 0;
	size_t length;
	void *xml;
	int rc;

	rc = gc_zip_open(update->package, package_size, &update->archive);
	if (rc)
		return rc;
	while (!(rc = gc_zip_next(&update->archive, &cursor, &entry))) {
		length = entry.name_size;
		if (entry.name[length - 1] == '/' && !entry.size)
			length--;
		if (!fw_file_path((const char *)entry.name, length))
			return GC_PROTOCOL;
		if (entry.method != 0 && entry.method != 8)
			return GC_UNSUPPORTED;
	}
	if (rc != GC_NOT_FOUND)
		return rc;
	rc = gc_zip_find(&update->archive, "control.xml", &entry);
	if (rc)
		return rc == GC_NOT_FOUND ? GC_PROTOCOL : rc;
	rc = gc_zip_unpack(&update->archive, &entry, FW_XML_LIMIT, &xml, &length);
	if (rc)
		return rc;
	rc = fw_parse(update, xml, length);
	free(xml);
	return rc;
}

int gc_fwupdate_open(const void *guf, size_t size, const struct gc_fwupdate_trust *trust,
		      struct gc_fwupdate **out)
{
	struct gc_fwupdate *update;
	struct gc_zip zip;
	size_t package_size;
	int rc;

	if (!out)
		return GC_INVALID;
	*out = NULL;
	if (!guf || !size || size > FW_PACKAGE_LIMIT)
		return GC_INVALID;
	rc = gc_zip_open(guf, size, &zip);
	if (rc)
		return rc;
	update = calloc(1, sizeof(*update));
	if (!update)
		return GC_NOMEM;
	rc = open_outer(&zip, trust, update, &package_size);
	if (!rc)
		rc = open_inner(update, package_size);
	if (rc) {
		gc_fwupdate_close(update);
		return rc;
	}
	*out = update;
	return GC_OK;
}

void gc_fwupdate_close(struct gc_fwupdate *update)
{
	struct fw_node *node;
	size_t i;

	if (!update)
		return;
	for (i = 1; i < update->count; i++) {
		node = &update->nodes[i];
		free(node->key);
		free(node->language);
		free(node->text);
		pcre2_code_free(node->regex);
	}
	free(update->nodes);
	free(update->package);
	free(update);
}

size_t gc_fwupdate_count(const struct gc_fwupdate *update)
{
	return update ? update->updates : 0;
}

const char *gc_fwupdate_info(const struct gc_fwupdate *update, size_t index,
			     const char *key, const char *language)
{
	const struct fw_node *item = fw_update_at(update, index);
	const struct fw_node *info;
	const struct fw_node *entry;
	const char *fallback = NULL;
	const char *english = NULL;
	size_t slot;

	if (!item || !key)
		return NULL;
	info = fw_child(update, item, FW_INFO);
	if (!info)
		return NULL;
	for (slot = info->child; slot; slot = entry->next) {
		entry = &update->nodes[slot];
		if (strcmp(entry->key, key))
			continue;
		if (!entry->language)
			fallback = entry->text;
		else if (language && !strcmp(entry->language, language))
			return entry->text;
		else if (!strcmp(entry->language, "en"))
			english = entry->text;
	}
	return fallback ? fallback : english;
}
