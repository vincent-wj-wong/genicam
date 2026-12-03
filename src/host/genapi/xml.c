/* GenICam GenApi 2.1.1 node map, tested with XML schema 1.1. */
#include "nodemap.h"
#include "common/log.h"

#include <ctype.h>
#include <expat.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NODES	16384
#define MAX_PROPERTIES	64
#define MAX_NODE_NAME	255
#define MAX_FIELD_SIZE	4096

struct xml_state {
	XML_Parser parser;
	struct gc_nodemap *map;
	unsigned int depth;
	unsigned int group_depth;
	unsigned int node_depth;
	unsigned int property_depth;
	size_t current;
	int valid_root;
	int status;
	enum property_key key;
	char property_name[MAX_NODE_NAME + 1];
	char text[MAX_FIELD_SIZE + 1];
	size_t length;
};

static const char *const type_names[] = {
	[NODE_CATEGORY] = "Category",
	[NODE_INTEGER] = "Integer",
	[NODE_FLOAT] = "Float",
	[NODE_BOOLEAN] = "Boolean",
	[NODE_ENUM] = "Enumeration",
	[NODE_ENTRY] = "EnumEntry",
	[NODE_COMMAND] = "Command",
	[NODE_INT_REG] = "IntReg",
	[NODE_MASKED_REG] = "MaskedIntReg",
	[NODE_FLOAT_REG] = "FloatReg",
	[NODE_STRING] = "String",
	[NODE_STRING_REG] = "StringReg",
	[NODE_REGISTER] = "Register",
	[NODE_CONVERTER] = "Converter",
	[NODE_INT_CONVERTER] = "IntConverter",
	[NODE_SWISS_KNIFE] = "SwissKnife",
	[NODE_INT_SWISS_KNIFE] = "IntSwissKnife",
	[NODE_PORT] = "Port",
	[NODE_STRUCT_REG] = "StructReg",
};

static const char *const property_names[] = {
	[PROP_VALUE] = "Value",
	[PROP_PVALUE] = "pValue",
	[PROP_ADDRESS] = "Address",
	[PROP_PADDRESS] = "pAddress",
	[PROP_PORT] = "pPort",
	[PROP_INDEX] = "pIndex",
	[PROP_VALUE_INDEXED] = "ValueIndexed",
	[PROP_PVALUE_INDEXED] = "pValueIndexed",
	[PROP_VALUE_DEFAULT] = "ValueDefault",
	[PROP_PVALUE_DEFAULT] = "pValueDefault",
	[PROP_CHUNK_ID] = "ChunkID",
	[PROP_PCHUNK_ID] = "pChunkID",
	[PROP_SWAP_ENDIAN] = "SwapEndianess",
	[PROP_EVENT_ID] = "EventID",
	[PROP_LENGTH] = "Length",
	[PROP_PLENGTH] = "pLength",
	[PROP_ACCESS] = "AccessMode",
	[PROP_IMPOSED_ACCESS] = "ImposedAccessMode",
	[PROP_ENDIAN] = "Endianess",
	[PROP_SIGN] = "Sign",
	[PROP_MIN] = "Min",
	[PROP_PMIN] = "pMin",
	[PROP_MAX] = "Max",
	[PROP_PMAX] = "pMax",
	[PROP_INC] = "Inc",
	[PROP_PINC] = "pInc",
	[PROP_IMPLEMENTED] = "pIsImplemented",
	[PROP_AVAILABLE] = "pIsAvailable",
	[PROP_LOCKED] = "pIsLocked",
	[PROP_COMMAND] = "CommandValue",
	[PROP_PCOMMAND] = "pCommandValue",
	[PROP_ON] = "OnValue",
	[PROP_OFF] = "OffValue",
	[PROP_ENUM_ENTRY] = "pEnumEntry",
	[PROP_SYMBOLIC] = "Symbolic",
	[PROP_REPRESENTATION] = "Representation",
	[PROP_DISPLAY_NOTATION] = "DisplayNotation",
	[PROP_DISPLAY_PRECISION] = "DisplayPrecision",
	[PROP_BIT] = "Bit",
	[PROP_MSB] = "MSB",
	[PROP_LSB] = "LSB",
	[PROP_FORMULA] = "Formula",
	[PROP_FORMULA_TO] = "FormulaTo",
	[PROP_FORMULA_FROM] = "FormulaFrom",
	[PROP_VARIABLE] = "pVariable",
	[PROP_CONSTANT] = "Constant",
};

static const char *local_name(const char *name)
{
	const char *separator = strrchr(name, '|');

	return separator ? separator + 1 : name;
}

static unsigned int lookup(const char *name, const char *const *table,
			   size_t count)
{
	unsigned int i;

	for (i = 1; i < count; i++) {
		if (table[i] && !strcmp(name, table[i]))
			return i;
	}
	return 0;
}

static const char *find_attribute(const XML_Char **attrs, const char *key)
{
	while (*attrs) {
		if (!strcmp(local_name(attrs[0]), key))
			return attrs[1];
		attrs += 2;
	}
	return NULL;
}

static void fail_xml(struct xml_state *state, int status)
{
	state->status = status;
	XML_StopParser(state->parser, XML_FALSE);
}

static char *duplicate_text(const char *text, size_t length)
{
	char *value = malloc(length + 1);

	if (value) {
		memcpy(value, text, length);
		value[length] = '\0';
	}
	return value;
}

static int add_node(struct gc_nodemap *map, const char *name,
		    enum node_type type, size_t parent)
{
	struct node *nodes;
	struct node *node;
	size_t capacity;
	size_t length;

	if (map->count == MAX_NODES)
		return GC_BUFFER_SMALL;
	if (!name)
		return GC_PROTOCOL;
	length = strlen(name);
	if (!length || length > MAX_NODE_NAME)
		return GC_PROTOCOL;
	if (map->count == map->capacity) {
		capacity = map->capacity ? map->capacity * 2 : 64;
		nodes = realloc(map->nodes, capacity * sizeof(*nodes));
		if (!nodes)
			return GC_NOMEM;
		map->nodes = nodes;
		map->capacity = capacity;
	}
	node = &map->nodes[map->count];
	memset(node, 0, sizeof(*node));
	node->name = duplicate_text(name, length);
	if (!node->name)
		return GC_NOMEM;
	node->type = type;
	node->parent = parent;
	map->count++;
	return GC_OK;
}

static int add_property(struct node *node, enum property_key key,
			const char *name, const char *value, size_t length)
{
	struct property *properties;
	struct property *entry;

	if (node->count == MAX_PROPERTIES)
		return GC_BUFFER_SMALL;
	properties = realloc(node->properties,
			     (node->count + 1) * sizeof(*properties));
	if (!properties)
		return GC_NOMEM;
	node->properties = properties;
	entry = &properties[node->count];
	entry->value = duplicate_text(value, length);
	if (!entry->value)
		return GC_NOMEM;
	entry->name = NULL;
	if (*name) {
		entry->name = duplicate_text(name, strlen(name));
		if (!entry->name) {
			free(entry->value);
			return GC_NOMEM;
		}
	}
	entry->key = key;
	entry->value_set = 0;
	node->count++;
	return GC_OK;
}

static int set_property_attribute(struct xml_state *state, const XML_Char **attrs)
{
	const char *label = NULL;
	size_t length;

	state->property_name[0] = '\0';
	switch (state->key) {
	case PROP_VARIABLE:
	case PROP_CONSTANT:
		label = find_attribute(attrs, "Name");
		if (!label)
			return GC_PROTOCOL;
		break;
	case PROP_VALUE_INDEXED:
	case PROP_PVALUE_INDEXED:
		label = find_attribute(attrs, "Index");
		if (!label)
			return GC_PROTOCOL;
		break;
	case PROP_INDEX:
		label = find_attribute(attrs, "Offset");
		if (find_attribute(attrs, "pOffset")) {
			if (label)
				return GC_PROTOCOL;
			state->key = PROP_DYNAMIC_INDEX;
			label = find_attribute(attrs, "pOffset");
		}
		break;
	default:
		break;
	}
	if (!label)
		return GC_OK;
	length = strlen(label);
	if (!length || length > MAX_NODE_NAME)
		return GC_PROTOCOL;
	memcpy(state->property_name, label, length + 1);
	return GC_OK;
}

static void XMLCALL start(void *context, const XML_Char *element,
			  const XML_Char **attrs)
{
	struct xml_state *state = context;
	const char *name = local_name(element);
	unsigned int node_level;
	size_t parent = 0;
	enum node_type type;
	int rc;

	if (++state->depth > GENAPI_DEPTH) {
		fail_xml(state, GC_PROTOCOL);
		return;
	}
	if (state->depth == 1) {
		state->valid_root = !strcmp(name, "RegisterDescription");
		if (!state->valid_root)
			fail_xml(state, GC_PROTOCOL);
		return;
	}
	node_level = state->group_depth + 2;
	if (state->depth == node_level && !strcmp(name, "Group")) {
		state->group_depth++;
		return;
	}
	if (state->depth == node_level ||
	    (state->depth == node_level + 1 && state->node_depth == node_level &&
	     ((state->map->nodes[state->current].type == NODE_ENUM &&
	       !strcmp(name, "EnumEntry")) ||
	      (state->map->nodes[state->current].type == NODE_STRUCT_REG &&
	       !strcmp(name, "StructEntry"))))) {
		type = state->depth == node_level ?
		       lookup(name, type_names, ARRAY_SIZE(type_names)) :
		       !strcmp(name, "StructEntry") ? NODE_MASKED_REG : NODE_ENTRY;
		if (!type)
			return;
		if (state->depth != node_level)
			parent = state->current + 1;
		rc = add_node(state->map, type == NODE_STRUCT_REG ? "StructReg" :
			      find_attribute(attrs, "Name"), type, parent);
		if (rc) {
			fail_xml(state, rc);
			return;
		}
		state->current = state->map->count - 1;
		state->node_depth = state->depth;
		return;
	}

	if (!state->node_depth || state->depth != state->node_depth + 1)
		return;
	state->key = lookup(name, property_names, ARRAY_SIZE(property_names));
	if (state->key) {
		rc = set_property_attribute(state, attrs);
		if (rc) {
			fail_xml(state, rc);
			return;
		}
		state->length = 0;
		state->property_depth = state->depth;
	}
}

static void XMLCALL text(void *context, const XML_Char *data, int length)
{
	struct xml_state *state = context;

	if (!state->property_depth || state->depth != state->property_depth)
		return;
	if ((size_t)length > MAX_FIELD_SIZE - state->length) {
		fail_xml(state, GC_BUFFER_SMALL);
		return;
	}
	memcpy(state->text + state->length, data, (size_t)length);
	state->length += (size_t)length;
}

static void XMLCALL end(void *context, const XML_Char *name)
{
	struct xml_state *state = context;
	struct node *node;
	const char *begin;
	const char *finish;
	int rc;

	if (state->depth == state->property_depth) {
		begin = state->text;
		finish = begin + state->length;
		node = &state->map->nodes[state->current];
		if (node->type != NODE_STRING || state->key != PROP_VALUE) {
			while (begin < finish && isspace((unsigned char)*begin))
				begin++;
			while (finish > begin && isspace((unsigned char)finish[-1]))
				finish--;
		}
		rc = add_property(node, state->key,
				  state->property_name, begin, (size_t)(finish - begin));
		state->property_depth = 0;
		if (rc)
			fail_xml(state, rc);
	}
	if (state->depth == state->node_depth) {
		node = &state->map->nodes[state->current];
		if (node->parent) {
			state->current = node->parent - 1;
			state->node_depth = state->depth - 1;
		} else {
			state->node_depth = 0;
		}
	}
	if (state->group_depth && state->depth == state->group_depth + 1 &&
	    !strcmp(local_name(name), "Group"))
		state->group_depth--;
	state->depth--;
}

static void XMLCALL doctype(void *context, const XML_Char *name,
			   const XML_Char *sysid, const XML_Char *pubid,
			   int internal)
{
	(void)name;
	(void)sysid;
	(void)pubid;
	(void)internal;
	fail_xml(context, GC_PROTOCOL);
}

static int parse_xml(struct gc_nodemap *map, const void *xml, size_t size)
{
	struct xml_state state = { .map = map };
	int rc;

	state.parser = XML_ParserCreateNS(NULL, '|');
	if (!state.parser)
		return GC_NOMEM;
	XML_SetUserData(state.parser, &state);
	XML_SetElementHandler(state.parser, start, end);
	XML_SetCharacterDataHandler(state.parser, text);
	XML_SetStartDoctypeDeclHandler(state.parser, doctype);
	rc = XML_Parse(state.parser, xml, (int)size, XML_TRUE);
	if (rc != XML_STATUS_OK)
		gc_log_emit(GC_LOG_WARN, "genapi", "XML rejected at line %lu: %s",
			    (unsigned long)XML_GetCurrentLineNumber(state.parser),
			    XML_ErrorString(XML_GetErrorCode(state.parser)));
	else if (!state.valid_root)
		gc_log_emit(GC_LOG_WARN, "genapi", "XML has no GenApi root");
	XML_ParserFree(state.parser);
	if (state.status)
		return state.status;
	return rc == XML_STATUS_OK && state.valid_root ? GC_OK : GC_PROTOCOL;
}

const char *gc_node_property(const struct node *node, enum property_key key)
{
	size_t i;

	for (i = 0; i < node->count; i++) {
		if (node->properties[i].key == key)
			return node->properties[i].value;
	}
	return NULL;
}

static int compare_names(const void *a, const void *b)
{
	const struct node *left = *(struct node *const *)a;
	const struct node *right = *(struct node *const *)b;
	int order = strcmp(left->name, right->name);

	return order ? order : (left > right) - (left < right);
}

static int inherit_register(struct node *entry, const struct node *reg)
{
	size_t own = entry->count;
	size_t i;
	size_t j;
	int rc;

	for (i = 0; i < reg->count; i++) {
		const struct property *property = &reg->properties[i];

		for (j = 0; j < own; j++) {
			if (entry->properties[j].key == property->key)
				break;
		}
		if (j != own)
			continue;
		rc = add_property(entry, property->key, property->name ? property->name : "",
				  property->value, strlen(property->value));
		if (rc)
			return rc;
	}
	return GC_OK;
}

static int is_named_node(const struct node *node)
{
	return node->type != NODE_STRUCT_REG &&
	       (!node->parent || node->type == NODE_MASKED_REG);
}

static int index_names(struct gc_nodemap *map)
{
	size_t count = 0;
	size_t ports = 0;
	size_t i;
	int rc;

	for (i = 0; i < map->count; i++)
		count += is_named_node(&map->nodes[i]);
	if (!count)
		return GC_OK;
	map->by_name = malloc(count * sizeof(*map->by_name));
	if (!map->by_name)
		return GC_NOMEM;
	for (i = 0; i < map->count; i++) {
		struct node *node = &map->nodes[i];

		if (!is_named_node(node))
			continue;
		if (node->parent) {
			rc = inherit_register(node, &map->nodes[node->parent - 1]);
			if (rc)
				return rc;
		}
		map->by_name[map->name_count++] = node;
		if (node->type == NODE_PORT &&
		    !gc_node_property(node, PROP_CHUNK_ID) &&
		    !gc_node_property(node, PROP_PCHUNK_ID) &&
		    !gc_node_property(node, PROP_EVENT_ID)) {
			map->default_port = node->name;
			ports++;
		}
	}
	if (ports != 1)
		map->default_port = NULL;
	qsort(map->by_name, count, sizeof(*map->by_name), compare_names);
	return GC_OK;
}

struct node *gc_node_find(struct gc_nodemap *map, const char *name)
{
	size_t first = 0;
	size_t end = map->name_count;

	while (first < end) {
		size_t mid = first + (end - first) / 2;

		if (strcmp(map->by_name[mid]->name, name) < 0)
			first = mid + 1;
		else
			end = mid;
	}
	if (first == map->name_count || strcmp(map->by_name[first]->name, name))
		return NULL;
	return map->by_name[first];
}

int gc_feature_get_type(struct gc_nodemap *map, const char *name,
			enum gc_feature_type *type)
{
	const struct node *node;

	if (!map || !name || !type)
		return GC_INVALID;
	node = gc_node_find(map, name);
	if (!node)
		return GC_NOT_FOUND;
	switch (node->type) {
	case NODE_INTEGER:
	case NODE_INT_REG:
	case NODE_MASKED_REG:
	case NODE_INT_CONVERTER:
	case NODE_INT_SWISS_KNIFE:
		*type = GC_FEATURE_INTEGER;
		return GC_OK;
	case NODE_FLOAT:
	case NODE_FLOAT_REG:
	case NODE_CONVERTER:
	case NODE_SWISS_KNIFE:
		*type = GC_FEATURE_FLOAT;
		return GC_OK;
	case NODE_BOOLEAN:
		*type = GC_FEATURE_BOOLEAN;
		return GC_OK;
	case NODE_ENUM:
		*type = GC_FEATURE_ENUMERATION;
		return GC_OK;
	case NODE_STRING:
	case NODE_STRING_REG:
		*type = GC_FEATURE_STRING;
		return GC_OK;
	case NODE_COMMAND:
		*type = GC_FEATURE_COMMAND;
		return GC_OK;
	case NODE_REGISTER:
		*type = GC_FEATURE_REGISTER;
		return GC_OK;
	default:
		return GC_UNSUPPORTED;
	}
}

size_t gc_nodemap_count(const struct gc_nodemap *map)
{
	return map ? map->count : 0;
}

const char *gc_nodemap_name(const struct gc_nodemap *map, size_t index)
{
	return map && index < map->count ? map->nodes[index].name : NULL;
}

void gc_nodemap_close(struct gc_nodemap *map)
{
	size_t i;
	size_t j;

	if (!map)
		return;
	for (i = 0; i < map->count; i++) {
		free(map->nodes[i].name);
		for (j = 0; j < map->nodes[i].count; j++) {
			free(map->nodes[i].properties[j].name);
			free(map->nodes[i].properties[j].value);
		}
		free(map->nodes[i].properties);
	}
	free(map->by_name);
	free(map->nodes);
	osal_mutex_destroy(map->lock);
	free(map);
}

static size_t xml_text_size(const uint8_t *bytes, size_t size)
{
	int utf16 = size >= 2 && ((bytes[0] == 0xff && bytes[1] == 0xfe) ||
				  (bytes[0] == 0xfe && bytes[1] == 0xff) ||
				  (bytes[0] == '<' && bytes[1] == 0) ||
				  (bytes[0] == 0 && bytes[1] == '<'));

	if (utf16) {
		while (size >= 4 && !bytes[size - 1] && !bytes[size - 2])
			size -= 2;
	} else {
		while (size && !bytes[size - 1])
			size--;
	}
	return size;
}

int gc_nodemap_open_xml(struct gc_device *device, const void *data, size_t size,
			struct gc_nodemap **result)
{
	struct gc_nodemap *map;
	const void *xml = data;
	void *unpacked = NULL;
	int rc;

	if (!device || !result || !data || !size || size > GC_MAX_XML_SIZE)
		return GC_INVALID;
	*result = NULL;
	map = calloc(1, sizeof(*map));
	if (!map)
		return GC_NOMEM;
	map->device = device;
	map->lock = osal_mutex_create();
	if (!map->lock) {
		free(map);
		return GC_NOMEM;
	}

	if (size >= 4 && !memcmp(data, "PK\003\004", 4)) {
		rc = gc_zip_xml(data, size, &unpacked, &size);
		if (rc) {
			gc_log_emit(GC_LOG_WARN, "genapi", "Could not extract device XML: %s",
				    gc_status_string(rc));
			goto out;
		}
		xml = unpacked;
	}
	rc = parse_xml(map, xml, xml_text_size(xml, size));
	if (!rc)
		rc = index_names(map);
out:
	free(unpacked);
	if (rc) {
		gc_nodemap_close(map);
	} else {
		*result = map;
		gc_log_emit(GC_LOG_DEBUG, "genapi", "Loaded %zu nodes", map->count);
	}
	return rc;
}

int gc_nodemap_open(struct gc_device *device, struct gc_nodemap **result)
{
	void *xml;
	size_t size;
	int rc;

	if (!device || !result)
		return GC_INVALID;
	*result = NULL;
	rc = gc_device_get_xml(device, &xml, &size);
	if (rc)
		return rc;
	rc = gc_nodemap_open_xml(device, xml, size, result);
	gc_device_free_xml(xml);
	return rc;
}
