/* GenICam FWUpdate 1.0.1 update selection and procedure execution. */
#include "internal.h"
#include "common/log.h"
#include "host/genapi/nodemap.h"

#include <genicam/sfnc.h>

#include <stdlib.h>

struct fw_match {
	pcre2_code *regex;
	pcre2_match_data *data;
	pcre2_match_context *context;
};

struct fw_payload {
	void *data;
	size_t size;
};

static int regex_matches(void *arg, const char *value)
{
	struct fw_match *match = arg;
	int rc;

	rc = pcre2_match(match->regex, (PCRE2_SPTR)value, PCRE2_ZERO_TERMINATED, 0, 0,
			 match->data, match->context);
	if (rc == PCRE2_ERROR_NOMATCH)
		return 0;
	if (rc == PCRE2_ERROR_NOMEMORY)
		return GC_NOMEM;
	return rc < 0 ? GC_PROTOCOL : 1;
}

static int matches_feature(struct gc_nodemap *map, const char *feature,
			    pcre2_code *regex, int *matches)
{
	struct fw_match match = { .regex = regex };
	int rc = GC_NOMEM;

	match.data = pcre2_match_data_create_from_pattern(regex, NULL);
	match.context = pcre2_match_context_create(NULL);
	if (match.data && match.context) {
		pcre2_set_match_limit(match.context, 1000000);
		pcre2_set_depth_limit(match.context, 1000);
		rc = gc_genapi_match(map, feature, regex_matches, &match, matches);
	}
	pcre2_match_context_free(match.context);
	pcre2_match_data_free(match.data);
	return rc;
}

int gc_fwupdate_matches(const struct gc_fwupdate *update, size_t index,
			 struct gc_nodemap *map, int *matches)
{
	const struct fw_node *item = fw_update_at(update, index);
	const struct fw_node *node;
	size_t slot;
	int rc;

	if (!item || !map || !matches)
		return GC_INVALID;
	*matches = 0;
	for (slot = item->child; slot; slot = node->next) {
		node = &update->nodes[slot];
		if (node->tag != FW_CONDITION)
			continue;
		rc = matches_feature(map, node->key, node->regex, matches);
		if (rc == GC_NOT_FOUND || rc == GC_ACCESS) {
			*matches = 0;
			return GC_OK;
		}
		if (rc || !*matches)
			return rc;
	}
	*matches = 1;
	return GC_OK;
}

static int prepare(const struct gc_fwupdate *update, const struct fw_node *procedure,
		   const struct gc_fwupdate_options *options, struct fw_payload *payloads)
{
	const struct fw_node *node;
	const struct fw_node *file;
	struct gc_zip_entry entry;
	size_t available = FW_PACKAGE_LIMIT;
	size_t slot;
	int rc;

	for (slot = procedure->child; slot; slot = node->next) {
		node = &update->nodes[slot];
		if (node->tag == FW_RESET && (!options || !options->rediscover))
			return GC_UNSUPPORTED;
		if (node->tag != FW_UPLOAD)
			continue;
		file = fw_child(update, node, FW_FILENAME);
		rc = gc_zip_find(&update->archive, file->text, &entry);
		if (!rc)
			rc = gc_zip_unpack(&update->archive, &entry, available,
					   &payloads[slot].data, &payloads[slot].size);
		if (rc)
			return rc;
		available -= payloads[slot].size;
	}
	return GC_OK;
}

static int device_reset(struct gc_device **device, struct gc_nodemap **map,
			 const struct gc_fwupdate_options *options, unsigned int delay)
{
	unsigned int timeout = options->rediscover_timeout_ms;
	unsigned int remaining;
	struct gc_device *candidate;
	uint64_t deadline;
	int rc;

	rc = gc_feature_execute(*map, GC_SFNC_DEVICE_RESET);
	if (rc)
		return rc;
	gc_nodemap_close(*map);
	*map = NULL;
	gc_device_close(*device);
	*device = NULL;
	if (delay)
		osal_msleep(delay);
	deadline = osal_deadline(timeout ? timeout : FW_REDISCOVER_TIMEOUT_MS);
	while ((remaining = osal_remaining_ms(deadline))) {
		candidate = NULL;
		rc = options->rediscover(options->context, remaining, &candidate);
		if (!rc && !candidate)
			return GC_PROTOCOL;
		if (!rc)
			rc = gc_nodemap_open(candidate, map);
		if (!rc) {
			*device = candidate;
			return GC_OK;
		}
		gc_device_close(candidate);
		if (rc != GC_NOT_FOUND && rc != GC_TIMEOUT && rc != GC_BUSY &&
		    rc != GC_IO && rc != GC_ACCESS)
			return rc;
		remaining = osal_remaining_ms(deadline);
		if (remaining)
			osal_msleep(remaining > 50 ? 50 : remaining);
	}
	return GC_TIMEOUT;
}

static int run_step(const struct gc_fwupdate *update, const struct fw_node *step,
		    const struct fw_payload *payload, struct gc_device **device,
		    struct gc_nodemap **map, const struct gc_fwupdate_options *options,
		    struct gc_fwupdate_result *result)
{
	const struct fw_node *feature = fw_child(update, step, FW_FEATURE);
	const struct fw_node *argument;
	const struct fw_node *option;
	int matches;
	int rc;

	switch (step->tag) {
	case FW_WRITE:
		argument = fw_child(update, step, FW_VALUE);
		option = fw_child(update, step, FW_VERIFY);
		return gc_genapi_from_string(*map, feature->text, argument->text,
					      option ? option->number != 0 : 1);
	case FW_EXECUTE:
		option = fw_child(update, step, FW_TIMEOUT);
		return fw_execute(*map, feature->text, option ? option->number : FW_COMMAND_TIMEOUT_MS);
	case FW_UPLOAD:
		argument = fw_child(update, step, FW_DEVICE_FILENAME);
		return fw_upload(*map, argument->text, payload->data, payload->size);
	case FW_ASSERT:
		argument = fw_child(update, step, FW_PATTERN);
		rc = matches_feature(*map, feature->text, argument->regex, &matches);
		if (rc || matches)
			return rc;
		option = fw_child(update, step, FW_MESSAGE);
		if (result && option)
			result->message = option->text;
		return GC_PROTOCOL;
	case FW_RESET:
		option = fw_child(update, step, FW_DELAY);
		return device_reset(device, map, options, option ? option->number : 0);
	default:
		return GC_PROTOCOL;
	}
}

int gc_fwupdate_apply(const struct gc_fwupdate *update, size_t index,
		      struct gc_device **device, const struct gc_fwupdate_options *options,
		      struct gc_fwupdate_result *result)
{
	const struct fw_node *item = fw_update_at(update, index);
	const struct fw_node *procedure;
	const struct fw_node *step;
	struct gc_nodemap *map;
	struct fw_payload *payloads;
	int matches;
	size_t step_number = 0;
	size_t slot;
	int rc;

	if (result)
		*result = (struct gc_fwupdate_result){ 0 };
	if (!item || !device || !*device)
		return GC_INVALID;
	procedure = fw_procedure(update, item->key);
	rc = gc_nodemap_open(*device, &map);
	if (rc)
		return rc;
	rc = gc_fwupdate_matches(update, index, map, &matches);
	if (rc || !matches) {
		gc_nodemap_close(map);
		return rc ? rc : GC_NOT_FOUND;
	}
	payloads = calloc(update->count, sizeof(*payloads));
	if (!payloads) {
		gc_nodemap_close(map);
		return GC_NOMEM;
	}
	rc = prepare(update, procedure, options, payloads);
	if (rc) {
		gc_log_emit(GC_LOG_ERROR, "fwupdate", "Update %zu could not prepare: %s",
			    index, gc_status_string(rc));
	} else {
		gc_log_emit(GC_LOG_INFO, "fwupdate", "Starting update %zu", index);
		for (slot = procedure->child; slot; slot = step->next) {
			step = &update->nodes[slot];
			step_number++;
			gc_log_emit(GC_LOG_TRACE, "fwupdate", "Update %zu step %zu",
				    index, step_number);
			rc = run_step(update, step, &payloads[slot], device, &map, options, result);
			if (rc) {
				gc_log_emit(GC_LOG_ERROR, "fwupdate", "Update %zu step %zu failed: %s",
					    index, step_number, gc_status_string(rc));
				break;
			}
			if (result)
				result->completed_steps++;
		}
		if (!rc)
			gc_log_emit(GC_LOG_INFO, "fwupdate", "Completed update %zu", index);
	}
	gc_nodemap_close(map);
	for (slot = 0; slot < update->count; slot++)
		free(payloads[slot].data);
	free(payloads);
	return rc;
}
