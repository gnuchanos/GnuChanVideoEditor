#include "backend/media.h"

#include "common/log.h"

gce_status_t gce_media_init(void) {
    gce_log(GCE_LOG_INFO, "media", "init (FFmpeg + HW decode entegrasyonu TODO)");
    return GCE_OK;
}

gce_status_t gce_media_open(const char *path) {
    if (!path) return GCE_ERR_INVALID;
    gce_log(GCE_LOG_INFO, "media", "open requested: %s", path);
    /* TODO: avformat_open_input, stream probe, HW device (vaapi) init */
    return GCE_ERR_UNSUPPORTED;
}

void gce_media_shutdown(void) {
    gce_log(GCE_LOG_INFO, "media", "shutdown");
}
