#ifndef GC_LOG_INTERNAL_H
#define GC_LOG_INTERNAL_H

#include <genicam/log.h>

#ifdef __MINGW32__
#include <stdio.h>
#endif

#if defined(__MINGW_PRINTF_FORMAT)
__attribute__((format(__MINGW_PRINTF_FORMAT, 3, 4)))
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
void gc_log_emit(enum gc_log_level level, const char *module, const char *format, ...);

#endif /* GC_LOG_INTERNAL_H */
