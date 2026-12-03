/* GenICam GenApi 2.1.1 feature access and register mapping subset. */
#include "nodemap.h"

#include <errno.h>
#include <inttypes.h>
#include <locale.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STRING_LIMIT 4096
#define MAX_EXACT_INTEGER INT64_C(9007199254740991)

struct reg_info {
	uint64_t address;
	size_t length;
	int little_endian;
};

static int read_int(struct gc_nodemap *map, struct node *node, unsigned int depth,
		    int64_t *value);
static int read_float(struct gc_nodemap *map, struct node *node, unsigned int depth,
		      double *value);
static int write_int(struct gc_nodemap *map, struct node *node, unsigned int depth,
		     int64_t value);
static int write_float(struct gc_nodemap *map, struct node *node,
		       unsigned int depth, double value);

static int parse_int(const char *text, int64_t *value)
{
	long long result;
	const char *digits;
	char *end;
	int base;

	if (!text || !*text)
		return GC_PROTOCOL;
	digits = *text == '-' || *text == '+' ? text + 1 : text;
	base = digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X') ? 16 : 10;
	errno = 0;
	result = strtoll(text, &end, base);
	if (errno || *end || end == text)
		return GC_PROTOCOL;
	*value = (int64_t)result;
	return GC_OK;
}

static int parse_double(const char *text, double *value)
{
	const char *separator = localeconv()->decimal_point;
	const char *point;
	char *local = NULL;
	char *end;
	size_t prefix;
	size_t length;
	double result;
	int valid;

	if (!text || !*text)
		return GC_PROTOCOL;
	point = strchr(text, '.');
	if (*separator && strcmp(separator, ".") && point) {
		length = strlen(separator);
		prefix = (size_t)(point - text);
		local = malloc(strlen(text) + length);
		if (!local)
			return GC_NOMEM;
		memcpy(local, text, prefix);
		memcpy(local + prefix, separator, length);
		strcpy(local + prefix + length, point + 1);
		text = local;
	}
	errno = 0;
	result = strtod(text, &end);
	valid = !errno && end != text && !*end && isfinite(result);
	free(local);
	if (!valid)
		return GC_PROTOCOL;
	*value = result;
	return GC_OK;
}

static int parse_boolean(const char *text, int64_t *value)
{
	if (!strcmp(text, "true") || !strcmp(text, "True") || !strcmp(text, "1"))
		*value = 1;
	else if (!strcmp(text, "false") || !strcmp(text, "False") || !strcmp(text, "0"))
		*value = 0;
	else
		return GC_PROTOCOL;
	return GC_OK;
}

static int integer_property(struct gc_nodemap *map, const struct node *node,
			    enum property_key literal, enum property_key reference,
			    unsigned int depth, int64_t *value)
{
	const char *name = gc_node_property(node, reference);
	const char *text;

	if (name) {
		struct node *target = gc_node_find(map, name);

		return target ? read_int(map, target, depth + 1, value) : GC_PROTOCOL;
	}
	text = gc_node_property(node, literal);
	return text ? parse_int(text, value) : GC_NOT_FOUND;
}

static int check_access(struct gc_nodemap *map, const struct node *node,
			unsigned int depth, int write)
{
	const char *flags[2];
	const char *name;
	int64_t value;
	unsigned int i;
	int rc;

	if (depth >= GENAPI_DEPTH)
		return GC_PROTOCOL;
	if (!node)
		return GC_NOT_FOUND;

	flags[0] = gc_node_property(node, PROP_ACCESS);
	flags[1] = gc_node_property(node, PROP_IMPOSED_ACCESS);
	for (i = 0; i < 2; i++) {
		if (!flags[i] || !strcmp(flags[i], "RW"))
			continue;
		if ((write && !strcmp(flags[i], "WO")) ||
		    (!write && !strcmp(flags[i], "RO")))
			continue;
		return GC_ACCESS;
	}
	for (i = PROP_IMPLEMENTED; i <= PROP_LOCKED; i++) {
		if (i == PROP_LOCKED && !write)
			break;
		name = gc_node_property(node, i);
		if (!name)
			continue;
		rc = read_int(map, gc_node_find(map, name), depth + 1, &value);
		if (rc)
			return rc;
		if ((i == PROP_LOCKED) == (value != 0))
			return GC_ACCESS;
	}
	return GC_OK;
}

static uint64_t magnitude(int64_t value)
{
	return value < 0 ? (uint64_t)(-(value + 1)) + 1 : (uint64_t)value;
}

static int add_index_address(struct gc_nodemap *map, const struct property *property,
			     unsigned int depth, int64_t length, uint64_t *address)
{
	int64_t offset = length;
	int64_t index;
	uint64_t delta;
	uint64_t step;
	int rc;

	rc = read_int(map, gc_node_find(map, property->value), depth + 1, &index);
	if (rc)
		return rc;
	if (property->key == PROP_DYNAMIC_INDEX)
		rc = read_int(map, gc_node_find(map, property->name), depth + 1, &offset);
	else if (property->name)
		rc = parse_int(property->name, &offset);
	if (rc)
		return rc;
	delta = magnitude(index);
	step = magnitude(offset);
	if (step && delta > UINT64_MAX / step)
		return GC_PROTOCOL;
	delta *= step;
	if ((index < 0) != (offset < 0)) {
		if (delta > *address)
			return GC_PROTOCOL;
		*address -= delta;
	} else {
		if (delta > UINT64_MAX - *address)
			return GC_PROTOCOL;
		*address += delta;
	}
	return GC_OK;
}

static int get_reg_info(struct gc_nodemap *map, const struct node *node,
			unsigned int depth, struct reg_info *info)
{
	const char *endian = gc_node_property(node, PROP_ENDIAN);
	const char *port = gc_node_property(node, PROP_PORT);
	const struct node *port_node;
	const char *swap;
	uint64_t address = 0;
	int have_address = 0;
	int64_t value;
	size_t i;
	int rc;

	if (port) {
		if (strcmp(port, "Device") && (!map->default_port || strcmp(port, map->default_port)))
			return GC_UNSUPPORTED;
		port_node = gc_node_find(map, port);
		if (port_node && port_node->type == NODE_PORT) {
			swap = gc_node_property(port_node, PROP_SWAP_ENDIAN);
			if (gc_node_property(port_node, PROP_CHUNK_ID) ||
			    gc_node_property(port_node, PROP_PCHUNK_ID) ||
			    gc_node_property(port_node, PROP_EVENT_ID) ||
			    (swap && strcmp(swap, "No")))
				return GC_UNSUPPORTED;
		}
	}
	for (i = 0; i < node->count; i++) {
		const struct property *property = &node->properties[i];

		if (property->key == PROP_ADDRESS)
			rc = parse_int(property->value, &value);
		else if (property->key == PROP_PADDRESS)
			rc = read_int(map, gc_node_find(map, property->value),
				      depth + 1, &value);
		else
			continue;
		if (rc)
			return rc;
		if (value < 0 || (uint64_t)value > UINT64_MAX - address)
			return GC_PROTOCOL;
		address += (uint64_t)value;
		have_address = 1;
	}
	rc = integer_property(map, node, PROP_LENGTH, PROP_PLENGTH, depth, &value);
	if (rc)
		return rc;
	if (value < 1 || (uint64_t)value > SIZE_MAX ||
	    (node->type != NODE_REGISTER && value > STRING_LIMIT))
		return GC_PROTOCOL;
	for (i = 0; i < node->count; i++) {
		const struct property *property = &node->properties[i];

		if (property->key == PROP_INDEX || property->key == PROP_DYNAMIC_INDEX) {
			rc = add_index_address(map, property, depth, value, &address);
			if (rc)
				return rc;
			have_address = 1;
		}
	}
	if (!have_address)
		return GC_PROTOCOL;
	info->address = address;
	info->length = (size_t)value;
	info->little_endian = endian && !strcmp(endian, "LittleEndian");
	return GC_OK;
}

static uint64_t get_bytes(const uint8_t *bytes, size_t size, int little)
{
	uint64_t result = 0;
	size_t i;

	for (i = 0; i < size; i++)
		result = result << 8 | bytes[little ? size - 1 - i : i];
	return result;
}

static void put_bytes(uint8_t *bytes, size_t size, int little, uint64_t value)
{
	size_t i;

	for (i = 0; i < size; i++) {
		bytes[little ? i : size - 1 - i] = (uint8_t)value;
		value >>= 8;
	}
}

static int reg_field(const struct node *node, const struct reg_info *info,
		     unsigned int *shift, uint64_t *mask)
{
	unsigned int bits = (unsigned int)info->length * 8;
	const char *bit = gc_node_property(node, PROP_BIT);
	int64_t msb;
	int64_t lsb;
	int rc;

	if (bits > 64)
		return GC_UNSUPPORTED;
	*shift = 0;
	*mask = UINT64_MAX >> (64 - bits);
	if (node->type != NODE_MASKED_REG)
		return GC_OK;

	if (bit) {
		rc = parse_int(bit, &lsb);
		if (rc)
			return rc;
		msb = lsb;
	} else {
		rc = parse_int(gc_node_property(node, PROP_LSB), &lsb);
		if (!rc)
			rc = parse_int(gc_node_property(node, PROP_MSB), &msb);
		if (rc)
			return rc;
	}
	if (lsb < 0 || msb < 0 || lsb >= bits || msb >= bits)
		return GC_PROTOCOL;
	if (!info->little_endian) {
		lsb = bits - 1 - lsb;
		msb = bits - 1 - msb;
	}
	if (lsb > msb)
		return GC_PROTOCOL;
	*shift = (unsigned int)lsb;
	*mask = UINT64_MAX >> (63 - (msb - lsb));
	return GC_OK;
}

static int signed_reg(const struct node *node)
{
	const char *sign = gc_node_property(node, PROP_SIGN);

	return sign && !strcmp(sign, "Signed");
}

static int read_int_reg(struct gc_nodemap *map, const struct node *node,
			unsigned int depth, int64_t *value)
{
	struct reg_info info;
	uint8_t data[8];
	uint64_t mask;
	uint64_t raw;
	unsigned int shift;
	int rc;

	rc = get_reg_info(map, node, depth, &info);
	if (!rc)
		rc = reg_field(node, &info, &shift, &mask);
	if (!rc)
		rc = gc_device_read(map->device, info.address, data, info.length);
	if (rc)
		return rc;
	raw = (get_bytes(data, info.length, info.little_endian) >> shift) & mask;
	if (signed_reg(node) && raw > mask / 2) {
		*value = -1 - (int64_t)(mask ^ raw);
		return GC_OK;
	}
	if (raw > INT64_MAX)
		return GC_UNSUPPORTED;
	*value = (int64_t)raw;
	return GC_OK;
}

static int write_int_reg(struct gc_nodemap *map, const struct node *node,
			 unsigned int depth, int64_t value)
{
	struct reg_info info;
	uint8_t data[8];
	uint64_t mask;
	uint64_t raw = 0;
	unsigned int shift;
	int rc;

	rc = get_reg_info(map, node, depth, &info);
	if (!rc)
		rc = reg_field(node, &info, &shift, &mask);
	if (rc)
		return rc;
	if (signed_reg(node)) {
		if (value > (int64_t)(mask / 2) || value < -1 - (int64_t)(mask / 2))
			return GC_INVALID;
	} else if (value < 0 || (uint64_t)value > mask) {
		return GC_INVALID;
	}

	if (node->type == NODE_MASKED_REG) {
		rc = gc_device_read(map->device, info.address, data, info.length);
		if (rc)
			return rc;
		raw = get_bytes(data, info.length, info.little_endian);
		raw &= ~(mask << shift);
	}
	raw |= ((uint64_t)value & mask) << shift;
	put_bytes(data, info.length, info.little_endian, raw);
	return gc_device_write(map->device, info.address, data, info.length);
}

static int bool_value(const struct node *node, int on, int64_t *value)
{
	const char *text = gc_node_property(node, on ? PROP_ON : PROP_OFF);

	*value = !!on;
	return text ? parse_int(text, value) : GC_OK;
}

struct formula_context {
	struct gc_nodemap *map;
	struct node *node;
	unsigned int depth;
	const char *argument;
	double input;
};

static int is_float_node(const struct node *node)
{
	return node->type == NODE_FLOAT || node->type == NODE_FLOAT_REG ||
	       node->type == NODE_CONVERTER || node->type == NODE_SWISS_KNIFE;
}

static int integer_formula(const struct node *node)
{
	return node->type == NODE_INT_CONVERTER || node->type == NODE_INT_SWISS_KNIFE;
}

static int read_number(struct gc_nodemap *map, struct node *node, unsigned int depth,
		       double *value)
{
	int64_t number;
	int rc;

	if (!node)
		return GC_PROTOCOL;
	if (is_float_node(node))
		return read_float(map, node, depth, value);
	rc = read_int(map, node, depth, &number);
	if (rc)
		return rc;
	if (number < -MAX_EXACT_INTEGER || number > MAX_EXACT_INTEGER)
		return GC_UNSUPPORTED;
	*value = (double)number;
	return GC_OK;
}

static int resolve_formula(void *context, const char *name, size_t length, double *value)
{
	struct formula_context *formula = context;
	const struct property *prop;
	size_t i;

	if (formula->argument && strlen(formula->argument) == length &&
	    !memcmp(formula->argument, name, length)) {
		*value = formula->input;
		return GC_OK;
	}
	for (i = 0; i < formula->node->count; i++) {
		prop = &formula->node->properties[i];
		if (!prop->name || strlen(prop->name) != length ||
		    memcmp(prop->name, name, length))
			continue;
		if (prop->key == PROP_CONSTANT)
			return parse_double(prop->value, value);
		if (prop->key == PROP_VARIABLE)
			return read_number(formula->map,
					   gc_node_find(formula->map, prop->value),
					   formula->depth + 1, value);
	}
	return GC_UNSUPPORTED;
}

static int read_formula(struct gc_nodemap *map, struct node *node,
			unsigned int depth, double *value)
{
	struct formula_context formula = { .map = map, .node = node, .depth = depth };
	enum property_key key = PROP_FORMULA;
	const char *source;
	int rc;

	if (node->type == NODE_CONVERTER || node->type == NODE_INT_CONVERTER) {
		source = gc_node_property(node, PROP_PVALUE);
		if (!source)
			return GC_PROTOCOL;
		rc = read_number(map, gc_node_find(map, source), depth + 1, &formula.input);
		if (rc)
			return rc;
		formula.argument = "TO";
		key = PROP_FORMULA_FROM;
	}
	return gc_eval_formula(gc_node_property(node, key), integer_formula(node),
			       resolve_formula, &formula, value);
}

static int write_formula(struct gc_nodemap *map, struct node *node,
			 unsigned int depth, double value)
{
	struct formula_context formula = {
		.map = map,
		.node = node,
		.depth = depth,
		.argument = "FROM",
		.input = value,
	};
	const char *name = gc_node_property(node, PROP_PVALUE);
	struct node *target;
	double result;
	int rc;

	if (!name)
		return GC_PROTOCOL;
	target = gc_node_find(map, name);
	if (!target)
		return GC_PROTOCOL;
	rc = gc_eval_formula(gc_node_property(node, PROP_FORMULA_TO),
			     integer_formula(node), resolve_formula, &formula, &result);
	if (rc)
		return rc;
	if (is_float_node(target))
		return write_float(map, target, depth + 1, result);
	if (result < -MAX_EXACT_INTEGER || result > MAX_EXACT_INTEGER)
		return GC_UNSUPPORTED;
	return write_int(map, target, depth + 1, (int64_t)result);
}

static struct property *find_property(struct node *node, enum property_key key)
{
	size_t i;

	for (i = 0; i < node->count; i++) {
		if (node->properties[i].key == key)
			return &node->properties[i];
	}
	return NULL;
}

static int number_property(struct gc_nodemap *map, struct node *node, unsigned int depth,
			    struct property **value)
{
	struct property *selector = find_property(node, PROP_INDEX);
	struct property *entry;
	int64_t index;
	int64_t entry_index;
	size_t i;
	int rc;

	if (!selector) {
		*value = find_property(node, PROP_PVALUE);
		if (!*value)
			*value = find_property(node, PROP_VALUE);
		return *value ? GC_OK : GC_NOT_FOUND;
	}
	rc = read_int(map, gc_node_find(map, selector->value), depth + 1, &index);
	if (rc)
		return rc;
	for (i = 0; i < node->count; i++) {
		entry = &node->properties[i];
		if (entry->key != PROP_VALUE_INDEXED && entry->key != PROP_PVALUE_INDEXED)
			continue;
		rc = parse_int(entry->name, &entry_index);
		if (rc)
			return rc;
		if (entry_index == index) {
			*value = entry;
			return GC_OK;
		}
	}
	*value = find_property(node, PROP_PVALUE_DEFAULT);
	if (!*value)
		*value = find_property(node, PROP_VALUE_DEFAULT);
	return *value ? GC_OK : GC_PROTOCOL;
}

static int property_reference(const struct property *property)
{
	return property->key == PROP_PVALUE || property->key == PROP_PVALUE_INDEXED ||
	       property->key == PROP_PVALUE_DEFAULT;
}

static int read_int(struct gc_nodemap *map, struct node *node, unsigned int depth,
		    int64_t *value)
{
	const char *literal;
	struct property *property;
	double result;
	int64_t on;
	int64_t off;
	int rc;

	rc = check_access(map, node, depth, 0);
	if (rc)
		return rc;
	switch (node->type) {
	case NODE_INT_REG:
	case NODE_MASKED_REG:
		return read_int_reg(map, node, depth, value);
	case NODE_INT_CONVERTER:
	case NODE_INT_SWISS_KNIFE:
		rc = read_formula(map, node, depth, &result);
		if (!rc)
			*value = (int64_t)result;
		return rc;
	case NODE_INTEGER:
		rc = number_property(map, node, depth, &property);
		if (rc)
			return rc;
		if (property_reference(property))
			return read_int(map, gc_node_find(map, property->value), depth + 1, value);
		if (!property->value_set)
			return parse_int(property->value, value);
		*value = property->variable.integer;
		return GC_OK;
	case NODE_ENUM:
	case NODE_ENTRY:
		return integer_property(map, node, PROP_VALUE, PROP_PVALUE, depth,
					value);
	case NODE_BOOLEAN:
		literal = gc_node_property(node, PROP_VALUE);
		if (literal && !gc_node_property(node, PROP_PVALUE))
			return parse_boolean(literal, value);
		rc = integer_property(map, node, PROP_VALUE, PROP_PVALUE, depth,
				       value);
		if (!rc)
			rc = bool_value(node, 1, &on);
		if (!rc)
			rc = bool_value(node, 0, &off);
		if (rc)
			return rc;
		if (*value != on && *value != off)
			return GC_PROTOCOL;
		*value = *value == on;
		return GC_OK;
	default:
		return GC_UNSUPPORTED;
	}
}

static int check_int_bounds(struct gc_nodemap *map, const struct node *node,
			    unsigned int depth, int64_t value)
{
	int64_t min = 0;
	int64_t max;
	int64_t inc;
	int rc;

	rc = integer_property(map, node, PROP_MIN, PROP_PMIN, depth, &min);
	if (rc != GC_NOT_FOUND && rc)
		return rc;
	if (!rc && value < min)
		return GC_INVALID;
	rc = integer_property(map, node, PROP_MAX, PROP_PMAX, depth, &max);
	if (rc != GC_NOT_FOUND && rc)
		return rc;
	if (!rc && value > max)
		return GC_INVALID;
	rc = integer_property(map, node, PROP_INC, PROP_PINC, depth, &inc);
	if (rc != GC_NOT_FOUND && rc)
		return rc;
	if (!rc && inc > 1 && ((uint64_t)value - (uint64_t)min) % (uint64_t)inc)
		return GC_INVALID;
	return GC_OK;
}

static struct node *enum_entry(struct gc_nodemap *map, const struct node *node,
			       size_t *index)
{
	size_t parent = (size_t)(node - map->nodes) + 1;
	struct node *entry;
	size_t i;

	if (!*index)
		*index = parent;
	if (*index < map->count) {
		entry = &map->nodes[*index];
		if (entry->parent == parent)
			return entry;
		*index = map->count;
	}
	for (i = *index - map->count; i < node->count; i++, (*index)++) {
		if (node->properties[i].key != PROP_ENUM_ENTRY)
			continue;
		entry = gc_node_find(map, node->properties[i].value);
		if (entry && entry->type == NODE_ENTRY)
			return entry;
	}
	return NULL;
}

static const char *entry_symbol(const struct node *entry)
{
	const char *symbol = gc_node_property(entry, PROP_SYMBOLIC);

	return symbol ? symbol : entry->name;
}

static struct node *find_enum(struct gc_nodemap *map, const struct node *node,
			      const char *name, int64_t value, unsigned int depth)
{
	struct node *entry;
	int64_t current;
	size_t index = 0;

	for (; (entry = enum_entry(map, node, &index)); index++) {
		if (read_int(map, entry, depth + 1, &current))
			continue;
		if (name ? !strcmp(name, entry_symbol(entry)) : current == value)
			return entry;
	}
	return NULL;
}

static int write_int(struct gc_nodemap *map, struct node *node, unsigned int depth,
		     int64_t value)
{
	const char *name;
	struct property *property;
	int rc;

	rc = check_access(map, node, depth, 1);
	if (rc)
		return rc;
	switch (node->type) {
	case NODE_INT_REG:
	case NODE_MASKED_REG:
		return write_int_reg(map, node, depth, value);
	case NODE_INT_CONVERTER:
		if (value < -MAX_EXACT_INTEGER || value > MAX_EXACT_INTEGER)
			return GC_UNSUPPORTED;
		return write_formula(map, node, depth, (double)value);
	case NODE_INTEGER:
		rc = map->skip_bounds ? GC_OK : check_int_bounds(map, node, depth, value);
		if (!rc)
			rc = number_property(map, node, depth, &property);
		if (rc)
			return rc;
		if (property_reference(property))
			return write_int(map, gc_node_find(map, property->value), depth + 1,
					 value);
		property->variable.integer = value;
		property->value_set = 1;
		return GC_OK;
	case NODE_ENUM:
		if (!find_enum(map, node, NULL, value, depth))
			return GC_INVALID;
		break;
	case NODE_BOOLEAN:
		if (value != 0 && value != 1)
			return GC_INVALID;
		rc = bool_value(node, value != 0, &value);
		if (rc)
			return rc;
		break;
	default:
		return GC_UNSUPPORTED;
	}
	name = gc_node_property(node, PROP_PVALUE);
	return name ? write_int(map, gc_node_find(map, name), depth + 1, value) :
		      GC_ACCESS;
}

static int read_float(struct gc_nodemap *map, struct node *node, unsigned int depth,
		      double *value)
{
	struct reg_info info;
	struct property *property;
	uint8_t data[8];
	uint64_t raw;
	uint32_t single;
	float number;
	int rc;

	rc = check_access(map, node, depth, 0);
	if (rc)
		return rc;
	if (node->type == NODE_CONVERTER || node->type == NODE_SWISS_KNIFE)
		return read_formula(map, node, depth, value);
	if (node->type == NODE_FLOAT) {
		rc = number_property(map, node, depth, &property);
		if (rc)
			return rc;
		if (property_reference(property))
			return read_float(map, gc_node_find(map, property->value), depth + 1, value);
		if (!property->value_set)
			return parse_double(property->value, value);
		*value = property->variable.real;
		return GC_OK;
	}
	if (node->type != NODE_FLOAT_REG)
		return GC_UNSUPPORTED;
	rc = get_reg_info(map, node, depth, &info);
	if (rc)
		return rc;
	if (info.length != 4 && info.length != 8)
		return GC_UNSUPPORTED;
	rc = gc_device_read(map->device, info.address, data, info.length);
	if (rc)
		return rc;
	raw = get_bytes(data, info.length, info.little_endian);
	if (info.length == 4) {
		single = (uint32_t)raw;
		memcpy(&number, &single, sizeof(single));
		*value = number;
	} else {
		memcpy(value, &raw, sizeof(raw));
	}
	return isfinite(*value) ? GC_OK : GC_PROTOCOL;
}

static int check_float_bounds(struct gc_nodemap *map, const struct node *node,
			      unsigned int depth, double value)
{
	const char *text;
	const char *name;
	double bound;
	unsigned int i;
	int rc;

	for (i = PROP_MIN; i <= PROP_MAX; i += 2) {
		name = gc_node_property(node, i + 1);
		text = gc_node_property(node, i);
		if (name)
			rc = read_number(map, gc_node_find(map, name), depth + 1, &bound);
		else if (text)
			rc = parse_double(text, &bound);
		else
			continue;
		if (rc)
			return rc;
		if ((i == PROP_MIN && value < bound) ||
		    (i == PROP_MAX && value > bound))
			return GC_INVALID;
	}
	return GC_OK;
}

static int write_float(struct gc_nodemap *map, struct node *node,
		       unsigned int depth, double value)
{
	struct reg_info info;
	struct property *property;
	uint8_t data[8];
	uint64_t raw;
	uint32_t single;
	float number;
	int rc;

	rc = check_access(map, node, depth, 1);
	if (rc)
		return rc;
	if (node->type == NODE_CONVERTER)
		return write_formula(map, node, depth, value);
	if (node->type == NODE_FLOAT) {
		rc = map->skip_bounds ? GC_OK : check_float_bounds(map, node, depth, value);
		if (!rc)
			rc = number_property(map, node, depth, &property);
		if (rc)
			return rc;
		if (property_reference(property))
			return write_float(map, gc_node_find(map, property->value), depth + 1, value);
		property->variable.real = value;
		property->value_set = 1;
		return GC_OK;
	}
	if (node->type != NODE_FLOAT_REG)
		return GC_UNSUPPORTED;
	rc = get_reg_info(map, node, depth, &info);
	if (rc)
		return rc;
	if (info.length == 4) {
		number = (float)value;
		if (!isfinite(number))
			return GC_INVALID;
		memcpy(&single, &number, sizeof(single));
		raw = single;
	} else if (info.length == 8) {
		memcpy(&raw, &value, sizeof(raw));
	} else {
		return GC_UNSUPPORTED;
	}
	put_bytes(data, info.length, info.little_endian, raw);
	return gc_device_write(map->device, info.address, data, info.length);
}

int gc_feature_get_integer(struct gc_nodemap *map, const char *name,
			   int64_t *value)
{
	int rc;

	if (!map || !name || !value)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	rc = read_int(map, gc_node_find(map, name), 0, value);
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_set_integer(struct gc_nodemap *map, const char *name,
			   int64_t value)
{
	int rc;

	if (!map || !name)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	rc = write_int(map, gc_node_find(map, name), 0, value);
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_get_float(struct gc_nodemap *map, const char *name, double *value)
{
	int rc;

	if (!map || !name || !value)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	rc = read_float(map, gc_node_find(map, name), 0, value);
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_set_float(struct gc_nodemap *map, const char *name, double value)
{
	int rc;

	if (!map || !name || !isfinite(value))
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	rc = write_float(map, gc_node_find(map, name), 0, value);
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_get_register(struct gc_nodemap *map, const char *name, void *data,
			     size_t *size)
{
	struct reg_info info;
	const struct node *node;
	size_t capacity;
	int rc;

	if (!map || !name || !size)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	node = gc_node_find(map, name);
	rc = check_access(map, node, 0, 0);
	if (!rc)
		rc = node->type == NODE_REGISTER ? get_reg_info(map, node, 0, &info) :
						 GC_UNSUPPORTED;
	if (!rc) {
		capacity = data ? *size : 0;
		*size = info.length;
		if (data)
			rc = capacity < info.length ? GC_BUFFER_SMALL :
			     gc_device_read(map->device, info.address, data, info.length);
	}
	osal_mutex_unlock(map->lock);
	return rc;
}

static int copy_string(char *out, size_t capacity, const char *data, size_t length)
{
	if (length >= capacity)
		return GC_BUFFER_SMALL;
	memcpy(out, data, length);
	out[length] = '\0';
	return GC_OK;
}

static int string_target(struct gc_nodemap *map, const char *name, int write,
			  struct node **target, unsigned int *depth)
{
	struct node *node;
	int rc;

	for (*depth = 0; ; (*depth)++) {
		node = gc_node_find(map, name);
		rc = check_access(map, node, *depth, write);
		if (rc)
			return rc;
		if (node->type != NODE_STRING)
			break;
		name = gc_node_property(node, PROP_PVALUE);
		if (!name)
			break;
	}
	*target = node;
	return GC_OK;
}

int gc_feature_get_string(struct gc_nodemap *map, const char *name, char *value,
			  size_t capacity)
{
	char data[STRING_LIMIT];
	struct reg_info info;
	struct node *node;
	struct node *entry;
	const char *end;
	int64_t number;
	unsigned int depth;
	int rc;

	if (!map || !name || !value || !capacity)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	rc = string_target(map, name, 0, &node, &depth);
	if (rc)
		goto out;
	if (node->type == NODE_ENUM) {
		rc = read_int(map, node, depth, &number);
		if (rc)
			goto out;
		entry = find_enum(map, node, NULL, number, depth);
		rc = entry ? copy_string(value, capacity, entry_symbol(entry),
					 strlen(entry_symbol(entry))) : GC_NOT_FOUND;
	} else if (node->type == NODE_STRING_REG) {
		rc = get_reg_info(map, node, depth, &info);
		if (!rc)
			rc = gc_device_read(map->device, info.address, data, info.length);
		if (rc)
			goto out;
		end = memchr(data, 0, info.length);
		rc = copy_string(value, capacity, data,
				 end ? (size_t)(end - data) : info.length);
	} else if (node->type == NODE_STRING) {
		end = gc_node_property(node, PROP_VALUE);
		rc = end ? copy_string(value, capacity, end, strlen(end)) : GC_PROTOCOL;
	} else {
		rc = GC_UNSUPPORTED;
	}
out:
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_set_string(struct gc_nodemap *map, const char *name,
			  const char *value)
{
	char data[STRING_LIMIT] = { 0 };
	struct reg_info info;
	struct node *node;
	struct node *entry;
	int64_t number;
	size_t length;
	unsigned int depth;
	int rc;

	if (!map || !name || !value)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	rc = string_target(map, name, 1, &node, &depth);
	if (rc)
		goto out;
	if (node->type == NODE_ENUM) {
		entry = find_enum(map, node, value, 0, depth);
		if (!entry) {
			rc = GC_NOT_FOUND;
			goto out;
		}
		rc = read_int(map, entry, depth + 1, &number);
		if (!rc)
			rc = write_int(map, node, depth, number);
	} else if (node->type == NODE_STRING_REG) {
		rc = get_reg_info(map, node, depth, &info);
		if (rc)
			goto out;
		length = strlen(value);
		if (length >= info.length) {
			rc = GC_BUFFER_SMALL;
			goto out;
		}
		memcpy(data, value, length);
		rc = gc_device_write(map->device, info.address, data, info.length);
	} else if (node->type == NODE_STRING) {
		rc = GC_ACCESS;
	} else {
		rc = GC_UNSUPPORTED;
	}
out:
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_execute(struct gc_nodemap *map, const char *name)
{
	const char *ref;
	struct node *node;
	int64_t value;
	int rc;

	if (!map || !name)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	node = gc_node_find(map, name);
	rc = check_access(map, node, 0, 1);
	if (rc)
		goto out;
	if (node->type != NODE_COMMAND) {
		rc = GC_UNSUPPORTED;
		goto out;
	}
	ref = gc_node_property(node, PROP_PVALUE);
	if (!ref) {
		rc = GC_PROTOCOL;
		goto out;
	}
	rc = integer_property(map, node, PROP_COMMAND, PROP_PCOMMAND, 0, &value);
	if (!rc)
		rc = write_int(map, gc_node_find(map, ref), 1, value);
out:
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_set_register(struct gc_nodemap *map, const char *name, const void *data,
			     size_t *size)
{
	struct reg_info info;
	const struct node *node;
	size_t length;
	int rc;

	if (!map || !name || !size)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	node = gc_node_find(map, name);
	rc = check_access(map, node, 0, 1);
	if (!rc)
		rc = node->type == NODE_REGISTER ? get_reg_info(map, node, 0, &info) :
						 GC_UNSUPPORTED;
	if (!rc) {
		length = data ? *size : 0;
		*size = info.length;
		if (data)
			rc = length != info.length ? GC_INVALID :
			     gc_device_write(map->device, info.address, data, length);
	}
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_feature_command_done(struct gc_nodemap *map, const char *name, int *done)
{
	const char *ref;
	const struct node *node;
	struct node *target;
	int64_t command;
	int64_t current;
	int rc;

	if (!map || !name || !done)
		return GC_INVALID;
	osal_mutex_lock(map->lock);
	node = gc_node_find(map, name);
	rc = check_access(map, node, 0, 0);
	if (rc == GC_ACCESS)
		rc = check_access(map, node, 0, 1);
	if (rc)
		goto out;
	if (node->type != NODE_COMMAND) {
		rc = GC_UNSUPPORTED;
		goto out;
	}
	ref = gc_node_property(node, PROP_PVALUE);
	target = ref ? gc_node_find(map, ref) : NULL;
	if (!target) {
		rc = GC_PROTOCOL;
		goto out;
	}
	rc = integer_property(map, node, PROP_COMMAND, PROP_PCOMMAND, 0, &command);
	if (rc)
		goto out;
	rc = read_int(map, target, 1, &current);
	if (!rc)
		*done = current != command;
	else if (rc == GC_ACCESS && !check_access(map, target, 1, 1)) {
		*done = 1;
		rc = GC_OK;
	}
out:
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_genapi_integer_max(struct gc_nodemap *map, const char *name, int64_t *value)
{
	const struct node *node;
	int rc;

	osal_mutex_lock(map->lock);
	node = gc_node_find(map, name);
	rc = check_access(map, node, 0, 1);
	if (!rc)
		rc = integer_property(map, node, PROP_MAX, PROP_PMAX, 0, value);
	osal_mutex_unlock(map->lock);
	return rc;
}

static int parse_formatted_int(const struct node *node, const char *text,
			       int64_t *value)
{
	const char *format = gc_node_property(node, PROP_REPRESENTATION);
	unsigned int bytes[6];
	unsigned long long number;
	uint32_t ip;
	size_t i;
	int consumed = 0;
	char *end;
	int rc;

	if (format && !strcmp(format, "IPV4Address")) {
		rc = osal_ipv4_parse(text, &ip);
		if (!rc)
			*value = ip;
		return rc;
	}
	if (format && !strcmp(format, "MACAddress")) {
		if (strlen(text) != 17 ||
		    sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x%n", &bytes[0], &bytes[1],
			   &bytes[2], &bytes[3], &bytes[4], &bytes[5], &consumed) != 6 ||
		    consumed != 17)
			return GC_PROTOCOL;
		*value = 0;
		for (i = 0; i < ARRAY_SIZE(bytes); i++) {
			if (bytes[i] > UINT8_MAX)
				return GC_PROTOCOL;
			*value = (*value << 8) | bytes[i];
		}
		return GC_OK;
	}
	if (text[0] != '0' || (text[1] != 'x' && text[1] != 'X'))
		return parse_int(text, value);
	errno = 0;
	number = strtoull(text, &end, 16);
	if (errno || *end || end - text < 3)
		return GC_PROTOCOL;
	*value = number <= INT64_MAX ? (int64_t)number :
		 -1 - (int64_t)(UINT64_MAX - number);
	return GC_OK;
}

static void format_int(const struct node *node, int64_t value, char *text, size_t size)
{
	const char *format = gc_node_property(node, PROP_REPRESENTATION);
	uint64_t raw = (uint64_t)value;

	if (format && !strcmp(format, "HexNumber"))
		snprintf(text, size, "0x%" PRIx64, raw);
	else if (format && !strcmp(format, "IPV4Address"))
		osal_ipv4_format((uint32_t)value, text);
	else if (format && !strcmp(format, "MACAddress"))
		snprintf(text, size, "%02x:%02x:%02x:%02x:%02x:%02x",
			 (unsigned int)(raw >> 40 & 0xff), (unsigned int)(raw >> 32 & 0xff),
			 (unsigned int)(raw >> 24 & 0xff), (unsigned int)(raw >> 16 & 0xff),
			 (unsigned int)(raw >> 8 & 0xff), (unsigned int)(raw & 0xff));
	else
		snprintf(text, size, "%" PRId64, value);
}

static void format_float(const struct node *node, double value, char *text, size_t size)
{
	const char *notation = gc_node_property(node, PROP_DISPLAY_NOTATION);
	const char *format = "%.*g";
	const char *separator = localeconv()->decimal_point;
	size_t length = strlen(separator);
	int64_t precision;
	char *point;

	if (parse_int(gc_node_property(node, PROP_DISPLAY_PRECISION), &precision) ||
	    precision < 0 || precision > 1024)
		precision = 6;
	if (notation && !strcmp(notation, "Fixed"))
		format = "%.*f";
	else if (notation && !strcmp(notation, "Scientific"))
		format = "%.*e";
	snprintf(text, size, format, (int)precision, value);
	if (length && strcmp(separator, ".") && (point = strstr(text, separator))) {
		*point = '.';
		memmove(point + 1, point + length, strlen(point + length) + 1);
	}
}

int gc_genapi_from_string(struct gc_nodemap *map, const char *name, const char *text,
			   int verify)
{
	enum gc_feature_type type;
	struct node *node;
	int64_t integer;
	double real;
	int rc;

	rc = gc_feature_get_type(map, name, &type);
	if (rc)
		return rc;
	switch (type) {
	case GC_FEATURE_ENUMERATION:
	case GC_FEATURE_STRING:
		return gc_feature_set_string(map, name, text);
	case GC_FEATURE_FLOAT:
		rc = parse_double(text, &real);
		break;
	case GC_FEATURE_BOOLEAN:
		rc = parse_boolean(text, &integer);
		break;
	case GC_FEATURE_INTEGER:
		rc = parse_formatted_int(gc_node_find(map, name), text, &integer);
		break;
	default:
		return GC_UNSUPPORTED;
	}
	if (rc)
		return rc;
	osal_mutex_lock(map->lock);
	map->skip_bounds = !verify;
	node = gc_node_find(map, name);
	rc = type == GC_FEATURE_FLOAT ? write_float(map, node, 0, real) :
					 write_int(map, node, 0, integer);
	map->skip_bounds = 0;
	osal_mutex_unlock(map->lock);
	return rc;
}

static int match_enum(struct gc_nodemap *map, const char *name,
		      int (*predicate)(void *context, const char *value),
		      void *context)
{
	const struct node *node;
	const struct node *entry;
	const char *ref;
	const char *access;
	size_t index = 0;
	int64_t implemented;
	int rc = GC_OK;

	osal_mutex_lock(map->lock);
	node = gc_node_find(map, name);
	for (; (entry = enum_entry(map, node, &index)); index++) {
		access = gc_node_property(entry, PROP_IMPOSED_ACCESS);
		if (access && !strcmp(access, "NI"))
			continue;
		ref = gc_node_property(entry, PROP_IMPLEMENTED);
		if (ref) {
			rc = read_int(map, gc_node_find(map, ref), 1, &implemented);
			if (rc)
				break;
			if (!implemented)
				continue;
		}
		rc = predicate(context, entry_symbol(entry));
		if (rc)
			break;
	}
	osal_mutex_unlock(map->lock);
	return rc;
}

int gc_genapi_match(struct gc_nodemap *map, const char *name,
		    int (*predicate)(void *context, const char *value),
		    void *context, int *matches)
{
	char value[STRING_LIMIT + 1];
	enum gc_feature_type type;
	int64_t integer;
	double real;
	int rc;

	*matches = 0;
	rc = gc_feature_get_type(map, name, &type);
	if (rc)
		return rc;
	switch (type) {
	case GC_FEATURE_ENUMERATION:
		rc = match_enum(map, name, predicate, context);
		break;
	case GC_FEATURE_STRING:
		rc = gc_feature_get_string(map, name, value, sizeof(value));
		break;
	case GC_FEATURE_FLOAT:
		rc = gc_feature_get_float(map, name, &real);
		if (!rc)
			format_float(gc_node_find(map, name), real, value, sizeof(value));
		break;
	case GC_FEATURE_BOOLEAN:
	case GC_FEATURE_INTEGER:
		rc = gc_feature_get_integer(map, name, &integer);
		if (!rc)
			format_int(gc_node_find(map, name), integer, value, sizeof(value));
		break;
	default:
		return GC_UNSUPPORTED;
	}
	if (!rc && type != GC_FEATURE_ENUMERATION)
		rc = predicate(context, value);
	if (rc < 0)
		return rc;
	*matches = rc;
	return GC_OK;
}
