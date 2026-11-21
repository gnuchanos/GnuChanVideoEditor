#include <unistd.h>

#include "backend/engine.h"
#include "common/log.h"

int main(void) {
    gce_engine_t engine;
    if (gce_engine_init(&engine) != GCE_OK) {
        gce_log(GCE_LOG_ERROR, "backend", "engine init failed");
        return 1;
    }

    gce_log(GCE_LOG_INFO, "backend", "backend process started (IPC loop TODO)");
    /* Skeleton: kisa omurlu calisma; gercek implementasyonda IPC/event loop olacak. */
    for (int i = 0; i < 1 && engine.running; ++i) {
        gce_engine_step(&engine);
        sleep(0);
    }

    gce_engine_shutdown(&engine);
    return 0;
}
