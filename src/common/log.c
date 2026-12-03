#include "log.h"
#include "osal/osal.h"

#include <stdarg.h>
#include <stdio.h>

struct log_config {
	gc_log_handler handler;
	void *context;
	enum gc_log_level level;
};

static struct log_config config;

void gc_log_set_handler(gc_log_handler handler, void *context)
{
	osal_global_lock();
	config.handler = handler;
	config.context = context;
	osal_global_unlock();
}

int gc_log_set_level(enum gc_log_level level)
{
	if (level < GC_LOG_OFF || level > GC_LOG_TRACE)
		return GC_INVALID;
	osal_global_lock();
	config.level = level;
	osal_global_unlock();
	return GC_OK;
}

enum gc_log_level gc_log_get_level(void)
{
	enum gc_log_level level;

	osal_global_lock();
	level = config.level;
	osal_global_unlock();
	return level;
}

void gc_log_emit(enum gc_log_level level, const char *module, const char *format, ...)
{
	struct log_config snapshot;
	char message[512];
	va_list args;
	int length;

	osal_global_lock();
	snapshot = config;
	osal_global_unlock();
	if (!snapshot.handler || level == GC_LOG_OFF || level > snapshot.level)
		return;

	va_start(args, format);
	length = vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	if (length < 0)
		return;
	snapshot.handler(snapshot.context, level, module, message);
}
