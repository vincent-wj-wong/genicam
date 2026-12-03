/* GenICam FWUpdate 1.0.1 sections 4.2 and 5. */
#include "internal.h"

#include <expat.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define FW_NS "http://www.genicam.org/GenFwUpdate/Version_1_0|"
#define FW_NODE_LIMIT 8192U
#define TAG_BIT(tag) (UINT32_C(1) << (tag))
#define STEP_BITS (TAG_BIT(FW_WRITE) | TAG_BIT(FW_EXECUTE) | TAG_BIT(FW_UPLOAD) | \
		   TAG_BIT(FW_ASSERT) | TAG_BIT(FW_RESET))
#define STEP_FIELDS (TAG_BIT(FW_DESCRIPTION) | TAG_BIT(FW_DURATION))

static const char *const names[] = {
	[FW_ROOT] = "GufRuleSet",
	[FW_PROCEDURE] = "Procedure",
	[FW_UPDATE] = "Update",
	[FW_INFO] = "Info",
	[FW_ENTRY] = "Entry",
	[FW_CONDITION] = "Condition",
	[FW_WRITE] = "FeatureWrite",
	[FW_EXECUTE] = "FeatureExecute",
	[FW_UPLOAD] = "FileUpload",
	[FW_ASSERT] = "FeatureAssert",
	[FW_RESET] = "DeviceReset",
	[FW_DESCRIPTION] = "Description",
	[FW_DURATION] = "ExpectedDurationMs",
	[FW_FEATURE] = "FeatureName",
	[FW_VALUE] = "Value",
	[FW_VERIFY] = "Verify",
	[FW_TIMEOUT] = "MaximumExecutionTimeoutMs",
	[FW_FILENAME] = "FileName",
	[FW_DEVICE_FILENAME] = "DeviceFileName",
	[FW_PATTERN] = "AssertPattern",
	[FW_MESSAGE] = "Message",
	[FW_DELAY] = "DeviceDiscoveryDelayMs",
};

static const uint32_t allowed[] = {
	[FW_ROOT] = TAG_BIT(FW_PROCEDURE) | TAG_BIT(FW_UPDATE),
	[FW_PROCEDURE] = STEP_BITS,
	[FW_UPDATE] = TAG_BIT(FW_INFO) | TAG_BIT(FW_CONDITION),
	[FW_INFO] = TAG_BIT(FW_ENTRY),
	[FW_WRITE] = STEP_FIELDS | TAG_BIT(FW_FEATURE) | TAG_BIT(FW_VALUE) | TAG_BIT(FW_VERIFY),
	[FW_EXECUTE] = STEP_FIELDS | TAG_BIT(FW_FEATURE) | TAG_BIT(FW_TIMEOUT),
	[FW_UPLOAD] = STEP_FIELDS | TAG_BIT(FW_FILENAME) | TAG_BIT(FW_DEVICE_FILENAME),
	[FW_ASSERT] = STEP_FIELDS | TAG_BIT(FW_FEATURE) | TAG_BIT(FW_PATTERN) | TAG_BIT(FW_MESSAGE),
	[FW_RESET] = STEP_FIELDS | TAG_BIT(FW_DELAY),
};

static const uint32_t repeatable = STEP_BITS | TAG_BIT(FW_PROCEDURE) | TAG_BIT(FW_UPDATE) |
				   TAG_BIT(FW_DESCRIPTION) | TAG_BIT(FW_ENTRY) | TAG_BIT(FW_CONDITION);

struct fw_parser {
	XML_Parser parser;
	struct gc_fwupdate *update;
	size_t stack[4];
	unsigned int depth;
	int rc;
};

static int whitespace(unsigned char c)
{
	return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static void fail(struct fw_parser *state, int rc)
{
	state->rc = rc;
	XML_StopParser(state->parser, XML_FALSE);
}

static enum fw_tag element_tag(const char *name)
{
	size_t i;

	if (strncmp(name, FW_NS, sizeof(FW_NS) - 1))
		return 0;
	for (i = 1; i < ARRAY_SIZE(names); i++) {
		if (!strcmp(name + sizeof(FW_NS) - 1, names[i]))
			return (enum fw_tag)i;
	}
	return 0;
}

static const char *attribute(const XML_Char **attributes, const char *name)
{
	for (; *attributes; attributes += 2) {
		if (!strcmp(*attributes, name))
			return attributes[1];
	}
	return NULL;
}

static int ascii_alpha(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int digit(unsigned char c)
{
	return c >= '0' && c <= '9';
}

static int identifier(const char *name)
{
	if (!name || !ascii_alpha((unsigned char)*name))
		return 0;
	while (*++name) {
		if (!ascii_alpha((unsigned char)*name) && !digit((unsigned char)*name) && *name != '_')
			return 0;
	}
	return 1;
}

int fw_file_path(const char *name, size_t length)
{
	size_t begin = 0;
	size_t i;

	for (i = 0; i <= length; i++) {
		if (i == length || name[i] == '/') {
			size_t n = i - begin;

			if (!n || (n == 1 && name[begin] == '.') ||
			    (n == 2 && !memcmp(name + begin, "..", 2)))
				return 0;
			begin = i + 1;
		} else if (!ascii_alpha((unsigned char)name[i]) && !digit((unsigned char)name[i]) &&
			   name[i] != '.' && name[i] != '_' && name[i] != '-') {
			return 0;
		}
	}
	return 1;
}

static int copy_text(char **out, const char *text)
{
	size_t length = strlen(text) + 1;

	*out = malloc(length);
	if (!*out)
		return GC_NOMEM;
	memcpy(*out, text, length);
	return GC_OK;
}

static int attributes(struct fw_node *node, const XML_Char **attrs)
{
	const char *key = NULL;
	const char *language = NULL;
	const char *major;
	const char *minor;
	int rc;

	switch (node->tag) {
	case FW_ROOT:
		major = attribute(attrs, "SchemaMajorVersion");
		minor = attribute(attrs, "SchemaMinorVersion");
		if (!major || !minor)
			return GC_PROTOCOL;
		return !strcmp(major, "1") && !strcmp(minor, "0") ? GC_OK : GC_UNSUPPORTED;
	case FW_PROCEDURE:
		key = attribute(attrs, "Id");
		break;
	case FW_UPDATE:
		key = attribute(attrs, "ProcedureId");
		break;
	case FW_CONDITION:
		key = attribute(attrs, "Feature");
		break;
	case FW_ENTRY:
		key = attribute(attrs, "Key");
		if (!key || !*key)
			return GC_PROTOCOL;
		/* Fall through */
	case FW_DESCRIPTION:
		language = attribute(attrs, "Lang");
		break;
	default:
		return GC_OK;
	}
	if (node->tag != FW_ENTRY && node->tag != FW_DESCRIPTION && !identifier(key))
		return GC_PROTOCOL;
	if (key) {
		rc = copy_text(&node->key, key);
		if (rc)
			return rc;
	}
	return language && *language ? copy_text(&node->language, language) : GC_OK;
}

static void XMLCALL start(void *context, const XML_Char *name, const XML_Char **attrs)
{
	struct fw_parser *state = context;
	struct gc_fwupdate *update = state->update;
	struct fw_node *parent;
	struct fw_node *nodes;
	size_t parent_index = 0;
	size_t index;
	size_t capacity;
	enum fw_tag tag = element_tag(name);
	uint32_t bit;
	int rc;

	if (!tag || state->depth >= ARRAY_SIZE(state->stack) || update->count >= FW_NODE_LIMIT ||
	    (!state->depth && (tag != FW_ROOT || update->count != 1))) {
		fail(state, GC_PROTOCOL);
		return;
	}
	bit = TAG_BIT(tag);
	if (state->depth) {
		parent_index = state->stack[state->depth - 1];
		parent = &update->nodes[parent_index];
		if (parent->tag >= ARRAY_SIZE(allowed) || !(allowed[parent->tag] & bit) ||
		    ((parent->child_tags & bit) && !(repeatable & bit))) {
			fail(state, GC_PROTOCOL);
			return;
		}
	}
	if (update->count >= update->capacity) {
		capacity = update->capacity ? update->capacity * 2 : 32;
		nodes = realloc(update->nodes, capacity * sizeof(*nodes));
		if (!nodes) {
			fail(state, GC_NOMEM);
			return;
		}
		update->nodes = nodes;
		update->capacity = capacity;
	}
	index = update->count++;
	update->nodes[index] = (struct fw_node){ .tag = tag };
	rc = attributes(&update->nodes[index], attrs);
	if (rc) {
		fail(state, rc);
		return;
	}
	if (parent_index) {
		parent = &update->nodes[parent_index];
		if (parent->child)
			update->nodes[parent->last_child].next = index;
		else
			parent->child = index;
		parent->last_child = index;
		parent->child_tags |= bit;
	}
	state->stack[state->depth++] = index;
}

static void XMLCALL characters(void *context, const XML_Char *text, int length)
{
	struct fw_parser *state = context;
	struct fw_node *node;
	char *buffer;
	size_t size;
	size_t i;

	if (!state->depth)
		return;
	node = &state->update->nodes[state->stack[state->depth - 1]];
	if (node->tag < ARRAY_SIZE(allowed) && allowed[node->tag]) {
		for (i = 0; i < (size_t)length; i++) {
			if (!whitespace(text[i])) {
				fail(state, GC_PROTOCOL);
				break;
			}
		}
		return;
	}
	size = node->length + (size_t)length + 1;
	if (size > FW_XML_LIMIT + 1) {
		fail(state, GC_PROTOCOL);
		return;
	}
	if (size > node->capacity) {
		size_t capacity = node->capacity * 2;

		if (capacity < size)
			capacity = size;
		buffer = realloc(node->text, capacity);
		if (!buffer) {
			fail(state, GC_NOMEM);
			return;
		}
		node->text = buffer;
		node->capacity = capacity;
	}
	memcpy(node->text + node->length, text, (size_t)length);
	node->length += (size_t)length;
	node->text[node->length] = '\0';
}

static void XMLCALL end(void *context, const XML_Char *name)
{
	struct fw_parser *state = context;

	(void)name;
	state->depth--;
}

static void XMLCALL doctype(void *context, const XML_Char *name,
			     const XML_Char *system_id, const XML_Char *public_id,
			     int subset)
{
	(void)name;
	(void)system_id;
	(void)public_id;
	(void)subset;
	fail(context, GC_PROTOCOL);
}

const struct fw_node *fw_child(const struct gc_fwupdate *update,
			      const struct fw_node *parent, enum fw_tag tag)
{
	size_t index;

	for (index = parent->child; index; index = update->nodes[index].next) {
		if (update->nodes[index].tag == tag)
			return &update->nodes[index];
	}
	return NULL;
}

const struct fw_node *fw_procedure(const struct gc_fwupdate *update, const char *id)
{
	const struct fw_node *node;
	size_t index;

	for (index = update->nodes[1].child; index; index = node->next) {
		node = &update->nodes[index];
		if (node->tag == FW_PROCEDURE && !strcmp(node->key, id))
			return node;
	}
	return NULL;
}

const struct fw_node *fw_update_at(const struct gc_fwupdate *update, size_t index)
{
	const struct fw_node *node;
	size_t slot;

	if (!update || index >= update->updates)
		return NULL;
	for (slot = update->nodes[1].child; slot; slot = node->next) {
		node = &update->nodes[slot];
		if (node->tag == FW_UPDATE && !index--)
			return node;
	}
	return NULL;
}

static int same_language(const struct fw_node *a, const struct fw_node *b)
{
	if (!a->language || !b->language)
		return a->language == b->language;
	return !strcmp(a->language, b->language);
}

static int validate_localized(const struct gc_fwupdate *update, const struct fw_node *parent)
{
	const struct fw_node *other, *node;
	size_t i, j;

	for (i = parent->child; i; i = node->next) {
		node = &update->nodes[i];
		if (node->tag != FW_DESCRIPTION && node->tag != FW_ENTRY)
			continue;
		for (j = node->next; j; j = other->next) {
			other = &update->nodes[j];
			if (other->tag == node->tag && same_language(node, other) &&
			    (!node->key || !strcmp(node->key, other->key)))
				return GC_PROTOCOL;
		}
	}
	return GC_OK;
}

static int validate_step(const struct gc_fwupdate *update, const struct fw_node *step)
{
	uint32_t required;

	switch (step->tag) {
	case FW_WRITE:
		required = TAG_BIT(FW_FEATURE) | TAG_BIT(FW_VALUE);
		break;
	case FW_EXECUTE:
		required = TAG_BIT(FW_FEATURE);
		break;
	case FW_UPLOAD:
		required = TAG_BIT(FW_FILENAME) | TAG_BIT(FW_DEVICE_FILENAME);
		break;
	case FW_ASSERT:
		required = TAG_BIT(FW_FEATURE) | TAG_BIT(FW_PATTERN);
		break;
	case FW_RESET:
		required = 0;
		break;
	default:
		return GC_PROTOCOL;
	}
	return (step->child_tags & required) == required ? validate_localized(update, step) :
							   GC_PROTOCOL;
}

static int number_node(struct fw_node *node)
{
	const char *text = node->text;
	unsigned int value = 0;
	unsigned int n;

	while (whitespace(*text))
		text++;
	if (*text == '+')
		text++;
	if (!digit(*text))
		return GC_PROTOCOL;
	do {
		n = (unsigned int)(*text++ - '0');
		if (value > (UINT_MAX - n) / 10)
			return GC_PROTOCOL;
		value = value * 10 + n;
	} while (digit(*text));
	while (whitespace(*text))
		text++;
	if (*text)
		return GC_PROTOCOL;
	node->number = value;
	return GC_OK;
}

static int validate_node(struct gc_fwupdate *update, struct fw_node *node)
{
	int error;
	PCRE2_SIZE offset;
	const struct fw_node *info;
	size_t i;

	switch (node->tag) {
	case FW_ROOT:
		return fw_child(update, node, FW_PROCEDURE) && fw_child(update, node, FW_UPDATE) ?
		       GC_OK : GC_PROTOCOL;
	case FW_PROCEDURE:
		return node->child && fw_procedure(update, node->key) == node ? GC_OK : GC_PROTOCOL;
	case FW_UPDATE:
		info = fw_child(update, node, FW_INFO);
		if (!info || !fw_procedure(update, node->key))
			return GC_PROTOCOL;
		i = update->updates++;
		return gc_fwupdate_info(update, i, "Description", NULL) &&
		       gc_fwupdate_info(update, i, "Version", NULL) ? GC_OK : GC_PROTOCOL;
	case FW_INFO:
		return validate_localized(update, node);
	case FW_WRITE:
	case FW_EXECUTE:
	case FW_UPLOAD:
	case FW_ASSERT:
	case FW_RESET:
		return validate_step(update, node);
	case FW_CONDITION:
	case FW_PATTERN:
		node->regex = pcre2_compile((PCRE2_SPTR)node->text, PCRE2_ZERO_TERMINATED,
					   PCRE2_UTF, &error, &offset, NULL);
		return node->regex ? GC_OK : GC_PROTOCOL;
	case FW_FEATURE:
	case FW_DEVICE_FILENAME:
		return identifier(node->text) ? GC_OK : GC_PROTOCOL;
	case FW_FILENAME:
		return fw_file_path(node->text, node->length) ? GC_OK : GC_PROTOCOL;
	case FW_DURATION:
	case FW_TIMEOUT:
	case FW_DELAY:
		return number_node(node);
	case FW_VERIFY:
		if (!strcmp(node->text, "false") || !strcmp(node->text, "0"))
			return GC_OK;
		if (strcmp(node->text, "true") && strcmp(node->text, "1"))
			return GC_PROTOCOL;
		node->number = 1;
		return GC_OK;
	default:
		return GC_OK;
	}
}

int fw_parse(struct gc_fwupdate *update, const void *xml, size_t length)
{
	struct fw_parser state = { .update = update };
	struct fw_node *node;
	size_t i;
	int rc;

	if (!length || length > FW_XML_LIMIT)
		return GC_PROTOCOL;
	state.parser = XML_ParserCreateNS("UTF-8", '|');
	if (!state.parser)
		return GC_NOMEM;
	update->count = 1;
	XML_SetUserData(state.parser, &state);
	XML_SetElementHandler(state.parser, start, end);
	XML_SetCharacterDataHandler(state.parser, characters);
	XML_SetStartDoctypeDeclHandler(state.parser, doctype);
	rc = XML_Parse(state.parser, xml, (int)length, XML_TRUE);
	XML_ParserFree(state.parser);
	if (rc != XML_STATUS_OK)
		return state.rc ? state.rc : GC_PROTOCOL;
	for (i = 1; i < update->count; i++) {
		node = &update->nodes[i];
		if (!node->text && (node->tag >= ARRAY_SIZE(allowed) || !allowed[node->tag])) {
			rc = copy_text(&node->text, "");
			if (rc)
				return rc;
		}
	}
	for (i = 1; i < update->count; i++) {
		rc = validate_node(update, &update->nodes[i]);
		if (rc)
			return rc;
	}
	return GC_OK;
}
