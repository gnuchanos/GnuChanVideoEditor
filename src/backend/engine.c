#include "backend/engine.h"

#include "backend/media.h"
#include "backend/renderer.h"
#include "common/log.h"

gce_status_t gce_engine_init(gce_engine_t *engine) {
    if (!engine) return GCE_ERR_INVALID;
    engine->running = true;
    gce_log(GCE_LOG_INFO, "backend", "engine init (HW accel hedefli iskelet)");
    gce_media_init();
    gce_renderer_init();
    return GCE_OK;
}

gce_status_t gce_engine_step(gce_engine_t *engine) {
    if (!engine || !engine->running) return GCE_ERR_INVALID;
    /* TODO: IPC komutlarini isle, timeline clock'a gore frame uret/gonder. */
    return GCE_OK;
}

void gce_engine_shutdown(gce_engine_t *engine) {
    if (!engine) return;
    gce_renderer_shutdown();
    gce_media_shutdown();
    engine->running = false;
    gce_log(GCE_LOG_INFO, "backend", "engine shutdown");
}
