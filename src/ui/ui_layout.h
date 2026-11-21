#ifndef GCE_UI_LAYOUT_H
#define GCE_UI_LAYOUT_H

#include <stdbool.h>

typedef struct {
    int x, y, w, h;
} gce_rect_t;

typedef struct {
    int win_w;
    int win_h;
    gce_rect_t header;
    gce_rect_t settings_btn;
    gce_rect_t project;
    gce_rect_t project_new_btn;
    gce_rect_t project_open_btn;
    gce_rect_t project_import_btn;
    gce_rect_t project_save_btn;
    gce_rect_t project_export_btn;
    gce_rect_t program;
    gce_rect_t essential_sound;
    gce_rect_t right_tab_inspector;
    gce_rect_t right_tab_effect;
    gce_rect_t timeline_panel;
    gce_rect_t timeline_tracks;
    gce_rect_t audio_meters;
    gce_rect_t transport;
    gce_rect_t play_btn;
    gce_rect_t stop_btn;
    gce_rect_t hint_bar;
    gce_rect_t settings_panel;
    gce_rect_t prompt_panel;
} gce_ui_layout_t;

void gce_ui_layout_compute(gce_ui_layout_t *layout, int win_w, int win_h);
bool gce_rect_contains(const gce_rect_t *r, int px, int py);

#endif /* GCE_UI_LAYOUT_H */
