#include "ui/ui_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "ui/ui_window.h"

gce_status_t gce_ui_app_init(gce_ui_app_t *app) {
    if (!app) return GCE_ERR_INVALID;
    memset(app, 0, sizeof(*app));
    app->backend_fd = -1;
    app->running = true;
    app->width = 1280;
    app->height = 720;
    app->playing = false;
    app->settings_open = false;
    app->theme_index = 0;
    app->canvas_ratio = GCE_CANVAS_16_9;
    app->canvas_res_index = 0;
    app->right_tab = GCE_RIGHT_TAB_INSPECTOR;
    app->inspector_scroll_y = 0;
    app->inspector_content_h = 0;

    gce_project_new(&app->project, "Untitled Project");
    app->selected_bin_id = -1;
    app->selected_asset_id = -1;
    app->project_scroll = 0;

    app->prompt_open = false;
    app->prompt_mode = GCE_PROMPT_NONE;
    app->prompt_label[0] = '\0';
    app->prompt_buf[0] = '\0';
    app->prompt_len = 0;
    app->prompt_cursor = 0;
    app->prompt_sel_anchor = -1;
    app->browser_dir[0] = '\0';
    app->browser_count = 0;
    app->browser_selected = 0;
    app->browser_scroll = 0;
    app->browser_show_hidden = false;
    app->fade_color_picker = 0;
    app->chroma_pick_mode = false;
    snprintf(app->status_msg, sizeof(app->status_msg), "Ready. Right-click timeline for track options, drag assets to timeline.");

    app->ctx_menu_type = GCE_CTX_NONE;
    app->ctx_menu_x = 0;
    app->ctx_menu_y = 0;
    app->ctx_target_layer = -1;
    app->ctx_target_clip_id = -1;
    app->ctx_target_asset_id = -1;

    app->clipboard_count = 0;
    app->clipboard_has = false;

    app->master_volume = 1.0f;
    app->master_muted = false;
    app->undo_count = 0;
    app->export_running = false;
    app->export_percent = 0;
    app->export_done = false;
    app->export_ok = false;
    app->export_err[0] = '\0';
    app->export_path[0] = '\0';
    pthread_mutex_init(&app->export_lock, NULL);

    gce_ui_timeline_init(&app->timeline);
    app->current_time_ms = app->timeline.playhead_ms;
    gce_log(GCE_LOG_INFO, "ui", "frontend init (project panel aktif, tema sistemi aktif)");
    return GCE_OK;
}

int gce_ui_app_run(gce_ui_app_t *app) {
    if (!app) return 1;
    return gce_ui_window_run(app);
}

void gce_ui_app_shutdown(gce_ui_app_t *app) {
    if (!app) return;
    app->running = false;
    for (int i = 0; i < app->undo_count && i < GCE_UNDO_MAX; ++i) {
        free(app->undo[i].layers);
        free(app->undo[i].clips);
        app->undo[i].layers = NULL;
        app->undo[i].clips = NULL;
    }
    app->undo_count = 0;
    pthread_mutex_destroy(&app->export_lock);
    gce_ui_timeline_free(&app->timeline);
    gce_log(GCE_LOG_INFO, "ui", "app shutdown");
}
