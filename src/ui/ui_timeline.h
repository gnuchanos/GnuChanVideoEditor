#ifndef GCE_UI_TIMELINE_H
#define GCE_UI_TIMELINE_H

#include <X11/Xlib.h>
#include <stdbool.h>
#include <stdint.h>

#include "ui/ui_theme.h"

typedef enum {
    GCE_TL_CLIP_VIDEO = 0,
    GCE_TL_CLIP_AUDIO = 1
} gce_tl_clip_kind_t;

typedef enum {
    GCE_TL_LAYER_AV = 0,
    GCE_TL_LAYER_VIDEO = 1,
    GCE_TL_LAYER_AUDIO = 2
} gce_tl_layer_kind_t;

typedef struct {
    int id;
    int asset_id;            /* project asset id, -1 if none */
    int layer_index;         /* index into timeline layers array */
    gce_tl_clip_kind_t kind; /* VIDEO or AUDIO component within the layer */
    int64_t start_ms;
    int64_t duration_ms;
    int64_t source_in_ms;
    int link_group_id;       /* >0 => linked with other component(s) in same layer; 0 => not linked */
    bool selected;
    bool flip_h;
    bool flip_v;
    float pos_x;   /* visual offset in output pixels */
    float pos_y;   /* visual offset in output pixels */
    float volume;  /* 0.0 .. 2.0, default 1.0 (used for audio components) */
    float opacity; /* 0.0 .. 1.0, default 1.0 (video/image) */
    float speed;   /* 0.25 .. 4.0, default 1.0 */
    float scale_x; /* 0.1 .. 10.0, default 1.0 */
    float scale_y; /* 0.1 .. 10.0, default 1.0 */
    float zoom;    /* 0.1 .. 10.0, default 1.0 (uniform) */
    float crop_l;  /* 0.0 .. 0.99, fraction from left */
    float crop_r;  /* 0.0 .. 0.99, fraction from right */
    float crop_t;  /* 0.0 .. 0.99, fraction from top */
    float crop_b;  /* 0.0 .. 0.99, fraction from bottom */
    bool chroma_enabled;
    uint32_t chroma_color;   /* 0xRRGGBB */
    float chroma_similarity; /* 0.0 .. 1.0 */
    float chroma_blend;      /* 0.0 .. 1.0 */
    int64_t fade_in_ms;  /* 0..10000 */
    int64_t fade_out_ms; /* 0..10000 */
    uint32_t fade_in_color;  /* 0xRRGGBB, default 0x000000 */
    uint32_t fade_out_color; /* 0xRRGGBB, default 0x000000 */
    char label[64];
} gce_tl_clip_t;

typedef struct {
    int id;
    char name[48];
    gce_tl_layer_kind_t kind;
} gce_tl_layer_t;

typedef struct gce_ui_timeline_t {
    /* view/transport */
    int x, y, w, h;
    int64_t duration_ms;    /* sequence duration */
    int64_t playhead_ms;
    int fps;
    int scroll_y_px;
    int64_t view_start_ms;  /* horizontal pan offset */
    int64_t view_span_ms;   /* visible time range (horizontal zoom) */

    /* model: unified layers, each layer has separated video/audio components */
    gce_tl_layer_t *layers;
    int layer_count;
    int layer_cap;
    gce_tl_clip_t *clips;
    int clip_count;
    int clip_cap;
    int next_layer_id;
    int next_clip_id;
    int next_link_group_id;
    int selected_clip_id;     /* -1 none */
    int selected_layer_index; /* -1 none */
} gce_ui_timeline_t;

void gce_ui_timeline_init(gce_ui_timeline_t *tl);
void gce_ui_timeline_free(gce_ui_timeline_t *tl);
typedef bool (*gce_tl_waveform_fn)(void *ctx, int asset_id, int64_t src_ms, int64_t dur_ms, int bins, float *out_min, float *out_max);

void gce_ui_timeline_set_bounds(gce_ui_timeline_t *tl, int x, int y, int w, int h);
void gce_ui_timeline_get_geom(const gce_ui_timeline_t *tl, int *label_w, int *ruler_h, int *content_x, int *content_w, int *tracks_y, int *tracks_h);
void gce_ui_timeline_set_playhead_from_x(gce_ui_timeline_t *tl, int x);
int64_t gce_ui_timeline_ms_from_x(const gce_ui_timeline_t *tl, int x);
int gce_ui_timeline_x_from_ms(const gce_ui_timeline_t *tl, int64_t ms);
void gce_ui_timeline_draw(Display *dpy, Drawable d, GC gc, const gce_ui_timeline_t *tl, const gce_theme_t *theme,
                          gce_tl_waveform_fn wave_fn, void *wave_ctx);
bool gce_ui_timeline_hit_test(const gce_ui_timeline_t *tl, int px, int py);

/* Returns layer index, or -1 */
int gce_ui_timeline_add_layer(gce_ui_timeline_t *tl);
int gce_ui_timeline_add_layer_ex(gce_ui_timeline_t *tl, gce_tl_layer_kind_t kind);
/* Add media to a layer at start_ms. Creates separate video/audio components in the same layer as allowed.
   If both video and audio are added, they are linked (same link_group_id) by default.
   duration_ms <= 0 => default 5000ms. Returns primary clip id (video if present else audio) or -1. */
int gce_ui_timeline_add_clip(gce_ui_timeline_t *tl, int layer_index, int asset_id, bool has_video, bool has_audio,
                             int64_t start_ms, int64_t duration_ms, const char *label);
/* Select clip component at pixel position. Returns clip id or -1. If additive is true, toggles/adds without clearing others. */
int gce_ui_timeline_select_at(gce_ui_timeline_t *tl, int px, int py, bool additive);
/* Return clip component id at pixel position without changing selection, or -1. */
int gce_ui_timeline_clip_at(const gce_ui_timeline_t *tl, int px, int py);
void gce_ui_timeline_clear_selection(gce_ui_timeline_t *tl);
void gce_ui_timeline_select_layer(gce_ui_timeline_t *tl, int layer_index);
/* Get layer index from y position in timeline, or -1. */
int gce_ui_timeline_layer_at_y(const gce_ui_timeline_t *tl, int py);
/* Move clip (and linked group components) by delta ms/layers. Constrains to valid ranges. */
void gce_ui_timeline_move_clip(gce_ui_timeline_t *tl, int clip_id, int64_t delta_ms, int delta_layer);
/* Find clip by id, or NULL */
gce_tl_clip_t *gce_ui_timeline_find_clip(gce_ui_timeline_t *tl, int clip_id);
const gce_tl_clip_t *gce_ui_timeline_find_clip_const(const gce_ui_timeline_t *tl, int clip_id);
/* Delete clip; if linked, deletes all components in same link group. */
void gce_ui_timeline_delete_clip(gce_ui_timeline_t *tl, int clip_id);
/* Delete a layer/track and all clips on it; adjusts indices. */
void gce_ui_timeline_delete_layer(gce_ui_timeline_t *tl, int layer_index);
int  gce_ui_timeline_delete_gap_at(gce_ui_timeline_t *tl, int layer_index, int64_t t_ms);
/* Remove clips referencing given project asset id. */
void gce_ui_timeline_remove_asset_refs(gce_ui_timeline_t *tl, int asset_id);
/* Split clip (and linked group components that span split_ms) at split_ms. Returns number of components split (0 if none). */
int gce_ui_timeline_split_at(gce_ui_timeline_t *tl, int clip_id, int64_t split_ms);
/* Overwrite existing clip components on a layer in [start_ms, end_ms) for selected lanes (video/audio).
   Removes/trims/splits overlapped content so the range becomes free on those lanes.
   Components matching exclude_clip_id, exclude_link_group_id (>0), or any id in exclude_ids are not modified. */
void gce_ui_timeline_overwrite_range(gce_ui_timeline_t *tl, int layer_index, bool ov_video, bool ov_audio,
                                     int64_t start_ms, int64_t end_ms, int exclude_clip_id, int exclude_link_group_id,
                                     const int *exclude_ids, int exclude_n);
/* Add a single clip component. link_group_id 0 for none, or a valid group id. Returns clip id or -1. */
int gce_ui_timeline_add_component(gce_ui_timeline_t *tl, int layer_index, int asset_id, gce_tl_clip_kind_t kind,
                                  int64_t start_ms, int64_t duration_ms, int64_t source_in_ms, int link_group_id, const char *label);
/* Link all currently selected clips into one group. Returns number of clips linked, or 0. */
int gce_ui_timeline_link_selected(gce_ui_timeline_t *tl);
/* Unlink selected clips (remove from link groups). Returns number of clips unlinked. */
int gce_ui_timeline_unlink_selected(gce_ui_timeline_t *tl);
/* Horizontal zoom around anchor_x (pixels). factor > 1 zooms in, < 1 zooms out. */
void gce_ui_timeline_zoom(gce_ui_timeline_t *tl, float factor, int anchor_x);

#endif /* GCE_UI_TIMELINE_H */
