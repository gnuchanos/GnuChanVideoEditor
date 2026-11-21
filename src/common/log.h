#ifndef GCE_COMMON_LOG_H
#define GCE_COMMON_LOG_H

typedef enum {
    GCE_LOG_DEBUG = 0,
    GCE_LOG_INFO,
    GCE_LOG_WARN,
    GCE_LOG_ERROR
} gce_log_level_t;

void gce_log(gce_log_level_t level, const char *component, const char *fmt, ...);

#endif /* GCE_COMMON_LOG_H */
