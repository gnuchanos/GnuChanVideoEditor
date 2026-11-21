#ifndef GCE_BACKEND_ENGINE_H
#define GCE_BACKEND_ENGINE_H

#include <stdbool.h>
#include "common/types.h"

typedef struct {
    bool running;
} gce_engine_t;

gce_status_t gce_engine_init(gce_engine_t *engine);
gce_status_t gce_engine_step(gce_engine_t *engine);
void gce_engine_shutdown(gce_engine_t *engine);

#endif /* GCE_BACKEND_ENGINE_H */
