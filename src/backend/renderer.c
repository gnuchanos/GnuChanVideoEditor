#include "backend/renderer.h"

#include "common/log.h"

gce_status_t gce_renderer_init(void) {
    gce_log(GCE_LOG_INFO, "render", "init (OpenGL+GLX, GPU compositing TODO)");
    return GCE_OK;
}

gce_status_t gce_renderer_render_preview(void) {
    /* TODO: decode edilen frame'leri GPU'da composite edip sunum buffer'ina yaz. */
    return GCE_OK;
}

void gce_renderer_shutdown(void) {
    gce_log(GCE_LOG_INFO, "render", "shutdown");
}
