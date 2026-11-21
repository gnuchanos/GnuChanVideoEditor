#ifndef GCE_UI_EXPORT_H
#define GCE_UI_EXPORT_H

#include <stddef.h>
#include "ui/ui_project.h"
#include "ui/ui_timeline.h"

typedef void (*gce_export_progress_fn)(int percent, void *ud);

int gce_export_mp4(const gce_project_t *proj, const gce_ui_timeline_t *tl,
                   int out_w, int out_h, float master_volume, bool master_muted,
                   const char *out_path, char *err, size_t errsz,
                   gce_export_progress_fn progress, void *ud);
#endif
