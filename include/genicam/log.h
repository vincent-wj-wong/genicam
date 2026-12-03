#ifndef GENICAM_LOG_H
#define GENICAM_LOG_H

#include <genicam/status.h>

#ifdef __cplusplus
extern "C" {
#endif

enum gc_log_level {
	GC_LOG_OFF,
	GC_LOG_ERROR,
	GC_LOG_WARN,
	GC_LOG_INFO,
	GC_LOG_DEBUG,
	GC_LOG_TRACE,
};

/*
 * The handler may run concurrently on SDK threads. Strings are borrowed for
 * the duration of the call. Use thread-safe output and avoid starting SDK
 * operations from the handler.
 */
typedef void (*gc_log_handler)(void *context, enum gc_log_level level,
			       const char *module, const char *message);

/*
 * A NULL handler disables delivery. Keep the previous handler and its context
 * alive until SDK operations that could have captured them have finished.
 */
void gc_log_set_handler(gc_log_handler handler, void *context);

/* The initial level is OFF. Retain messages at this level or higher severity. */
int gc_log_set_level(enum gc_log_level level);
enum gc_log_level gc_log_get_level(void);

#ifdef __cplusplus
}
#endif

#endif /* GENICAM_LOG_H */
