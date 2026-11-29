#ifndef GCE_UI_APP_H
#define GCE_UI_APP_H

#include <stdbool.h>
#include <pthread.h>
#include "common/types.h"
#include "ui/ui_project.h"
#include "ui/ui_timeline.h"

#define GCE_MAX_BROWSER_ENTRIES 256
#define GCE_BROWSER_NAME 256
#define GCE_CLIPBOARD_MAX 32
#define GCE_UNDO_MAX 32

typedef enum {
    GCE_PROMPT_NONE = 0,
    GCE_PROMPT_NEW_PROJECT,
    GCE_PROMPT_IMPORT_MEDIA,
    GCE_PROMPT_SAVE_PROJECT,
    GCE_PROMPT_EXPORT_PROJECT,
    GCE_PROMPT_LOAD_PROJECT
} gce_prompt_mode_t;

typedef enum {
    GCE_RIGHT_TAB_INSPECTOR = 0,
    GCE_RIGHT_TAB_EFFECT = 1
} gce_right_tab_t;

typedef enum {
    GCE_CTX_NONE = 0,
    GCE_CTX_TIMELINE_TRACK,
    GCE_CTX_TIMELINE_CLIP,
    GCE_CTX_PROJECT_ASSET
} gce_ctx_menu_type_t;

typedef enum {
    GCE_CANVAS_16_9 = 0,
    GCE_CANVAS_9_16,
    GCE_CANVAS_4_3,
    GCE_CANVAS_1_1,
    GCE_CANVAS_21_9,
    GCE_CANVAS_4_5,
    GCE_CANVAS_COUNT
} gce_canvas_ratio_t;

typedef struct {
    char name[GCE_BROWSER_NAME];
    bool is_dir;
    bool is_media;
    bool selected;
} gce_browser_entry_t;

typedef struct {
    int asset_id;
    int layer_offset;
    gce_tl_clip_kind_t kind;
    int64_t offset_ms;
    int64_t duration_ms;
    int64_t source_in_ms;
    int local_link_id; /* 0 = none, >0 groups within clipboard */
    bool flip_h;
    bool flip_v;
    float pos_x;
    float pos_y;
    float volume;
    float opacity;
    float speed;
    float scale_x, scale_y, zoom;
    float crop_l, crop_r, crop_t, crop_b;
    bool chroma_enabled;
    uint32_t chroma_color;
    float chroma_similarity;
    float chroma_blend;
    int64_t fade_in_ms;
    int64_t fade_out_ms;
    uint32_t fade_in_color;
    uint32_t fade_out_color;
    char label[64];
} gce_clipboard_item_t;

typedef struct gce_ui_app_t {
    int backend_fd;
    bool running;
    int width;
    int height;
    bool playing;
    int64_t current_time_ms;
    bool settings_open;
    int theme_index;
    gce_canvas_ratio_t canvas_ratio;
    int canvas_res_index; /* resolution preset index for current canvas_ratio */
    gce_right_tab_t right_tab;
    int inspector_scroll_y;
    int inspector_content_h;

    gce_project_t project;
    int selected_bin_id;   /* -1 root */
    int selected_asset_id; /* -1 none */
    int project_scroll;

    bool prompt_open;
    gce_prompt_mode_t prompt_mode;
    char prompt_label[128];
    char prompt_buf[GCE_MAX_PATH];
    int prompt_len;
    int prompt_cursor;
    int prompt_sel_anchor; /* -1 none */

    char browser_dir[GCE_MAX_PATH];
    gce_browser_entry_t browser_entries[GCE_MAX_BROWSER_ENTRIES];
    int browser_count;
    int browser_selected;
    int browser_scroll;
    bool browser_show_hidden; /* Ctrl+H toggle: show dotfiles/hidden entries */

    char status_msg[256];

    gce_ctx_menu_type_t ctx_menu_type;
    int ctx_menu_x;
    int ctx_menu_y;
    int ctx_target_layer;
    int ctx_target_clip_id;
    int ctx_target_asset_id;

    gce_clipboard_item_t clipboard[GCE_CLIPBOARD_MAX];
    int clipboard_count;
    bool clipboard_has;

    float master_volume; /* 0.0 .. 2.0 */
    bool master_muted;

    int fade_color_picker; /* 0 none, 1 fade_in, 2 fade_out */
    bool chroma_pick_mode;

    /* simple undo stack (timeline snapshots) */
    struct {
        gce_tl_layer_t *layers;
        int layer_count, layer_cap;
        int next_layer_id;
        gce_tl_clip_t *clips;
        int clip_count, clip_cap;
        int next_clip_id, next_link_group_id;
        int selected_layer_index, selected_clip_id;
        int64_t duration_ms, playhead_ms, view_start_ms, view_span_ms;
        int scroll_y_px;
    } undo[GCE_UNDO_MAX];
    int undo_count;

    /* export job */
    bool export_running;
    int export_percent;
    bool export_done;
    bool export_ok;
    char export_err[256];
    char export_path[GCE_MAX_PATH];
    pthread_mutex_t export_lock;
    struct gce_preview_t *preview;

    gce_ui_timeline_t timeline;
} gce_ui_app_t;

gce_status_t gce_ui_app_init(gce_ui_app_t *app);
int gce_ui_app_run(gce_ui_app_t *app);
void gce_ui_app_shutdown(gce_ui_app_t *app);

#endif /* GCE_UI_APP_H */
