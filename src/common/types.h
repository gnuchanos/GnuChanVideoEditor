#ifndef GCE_COMMON_TYPES_H
#define GCE_COMMON_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GCE_APP_NAME "GnuChanVideoEditor"

typedef enum {
    GCE_OK = 0,
    GCE_ERR_INVALID = -1,
    GCE_ERR_IO = -2,
    GCE_ERR_IPC = -3,
    GCE_ERR_UNSUPPORTED = -4,
    GCE_ERR_BACKEND = -5
} gce_status_t;

typedef struct {
    int64_t start_pts;
    int64_t duration_pts;
} gce_time_range_t;

#endif /* GCE_COMMON_TYPES_H */
