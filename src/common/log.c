#include "common/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static const char *level_name(gce_log_level_t level) {
    switch (level) {
        case GCE_LOG_DEBUG: return "DEBUG";
        case GCE_LOG_INFO:  return "INFO";
        case GCE_LOG_WARN:  return "WARN";
        case GCE_LOG_ERROR: return "ERROR";
        default:            return "LOG";
    }
}

void gce_log(gce_log_level_t level, const char *component, const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "[%s] (%s) ", level_name(level), component ? component : "app");
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
}
