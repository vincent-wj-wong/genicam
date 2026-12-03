#include "common/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do {						\
	if (!(expr)) {							\
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);	\
		exit(EXIT_FAILURE);					\
	}								\
} while (0)

struct capture {
	unsigned int count;
	enum gc_log_level level;
	enum gc_log_level threshold;
	char module[16];
	char message[512];
};

static void capture_message(void *arg, enum gc_log_level level, const char *module,
			     const char *message)
{
	struct capture *capture = arg;

	capture->count++;
	capture->level = level;
	capture->threshold = gc_log_get_level();
	snprintf(capture->module, sizeof(capture->module), "%s", module);
	snprintf(capture->message, sizeof(capture->message), "%s", message);
}

int main(void)
{
	struct capture first = { 0 };
	struct capture second = { 0 };

	CHECK(gc_log_get_level() == GC_LOG_OFF);
	gc_log_set_handler(capture_message, &first);
	gc_log_emit(GC_LOG_ERROR, "test", "disabled");
	CHECK(!first.count);
	CHECK(gc_log_set_level(GC_LOG_WARN) == GC_OK);
	gc_log_emit(GC_LOG_INFO, "test", "filtered");
	CHECK(!first.count);
	gc_log_emit(GC_LOG_WARN, "test", "value %d", 42);
	CHECK(first.count == 1 && first.level == GC_LOG_WARN &&
	      first.threshold == GC_LOG_WARN);
	CHECK(!strcmp(first.module, "test") && !strcmp(first.message, "value 42"));
	gc_log_emit(GC_LOG_ERROR, "test", "more severe");
	CHECK(first.count == 2 && first.level == GC_LOG_ERROR);
	CHECK(gc_log_set_level((enum gc_log_level)(GC_LOG_TRACE + 1)) == GC_INVALID);
	CHECK(gc_log_get_level() == GC_LOG_WARN);

	gc_log_set_handler(capture_message, &second);
	CHECK(gc_log_set_level(GC_LOG_TRACE) == GC_OK);
	gc_log_emit(GC_LOG_TRACE, "test", "now enabled");
	CHECK(first.count == 2 && second.count == 1 && second.level == GC_LOG_TRACE);
	gc_log_set_handler(NULL, NULL);
	gc_log_emit(GC_LOG_ERROR, "test", "no handler");
	CHECK(second.count == 1);
	CHECK(gc_log_set_level(GC_LOG_OFF) == GC_OK);
	return EXIT_SUCCESS;
}
