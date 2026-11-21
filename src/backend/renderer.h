#ifndef GCE_BACKEND_RENDERER_H
#define GCE_BACKEND_RENDERER_H

#include "common/types.h"

/* Render/compositing katmani: OpenGL+GLX hedefli (GPU agirlikli), CPU yuku dusuk. */

gce_status_t gce_renderer_init(void);
gce_status_t gce_renderer_render_preview(void);
void gce_renderer_shutdown(void);

#endif /* GCE_BACKEND_RENDERER_H */
