#ifndef GCE_UI_PROJECT_H
#define GCE_UI_PROJECT_H

#include <stdbool.h>
#include <stddef.h>
#include "common/types.h"

typedef struct gce_ui_timeline_t gce_ui_timeline_t;

#define GCE_MAX_BINS 64
#define GCE_MAX_ASSETS 256
#define GCE_MAX_NAME 128
#define GCE_MAX_PATH 1024

typedef enum {
    GCE_ASSET_UNKNOWN = 0,
    GCE_ASSET_VIDEO,
    GCE_ASSET_IMAGE,
    GCE_ASSET_AUDIO
} gce_asset_type_t;

typedef struct {
    bool used;
    int id;
    int bin_id; /* -1 = root */
    char name[GCE_MAX_NAME];
    char path[GCE_MAX_PATH];
    gce_asset_type_t type;
    int64_t duration_ms; /* 0 if unknown/probed unavailable */
    bool selected;
} gce_asset_t;

typedef struct {
    bool used;
    int id;
    int parent_id; /* -1 = root */
    bool expanded;
    char name[GCE_MAX_NAME];
} gce_bin_t;

typedef struct {
    char name[GCE_MAX_NAME];
    char file_path[GCE_MAX_PATH]; /* saved project file path */
    bool dirty;
    gce_bin_t bins[GCE_MAX_BINS];
    gce_asset_t assets[GCE_MAX_ASSETS];
    int next_bin_id;
    int next_asset_id;
} gce_project_t;

void gce_project_init(gce_project_t *proj);
void gce_project_new(gce_project_t *proj, const char *name);
int  gce_project_add_bin(gce_project_t *proj, int parent_id, const char *name);
int  gce_project_import_path(gce_project_t *proj, int bin_id, const char *path, char *err, size_t errsz);
gce_status_t gce_project_save(gce_project_t *proj, const gce_ui_timeline_t *tl,
                               int canvas_ratio, int canvas_res_index,
                               float master_volume, bool master_muted,
                               const char *path, char *err, size_t errsz);
gce_status_t gce_project_load(gce_project_t *proj, gce_ui_timeline_t *tl,
                               int *out_canvas_ratio, int *out_canvas_res_index,
                               float *out_master_volume, bool *out_master_muted,
                               const char *path, char *err, size_t errsz);
void gce_project_remove_asset(gce_project_t *proj, int asset_id);
const char *gce_asset_type_name(gce_asset_type_t t);
void gce_project_debug_log(const gce_project_t *proj, const char *fmt, ...);
void gce_project_install_crash_handlers(void);

#endif /* GCE_UI_PROJECT_H */
