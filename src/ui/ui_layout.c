#include "ui/ui_layout.h"

static int clampi(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

bool gce_rect_contains(const gce_rect_t *r, int px, int py) {
    if (!r || r->w <= 0 || r->h <= 0) return false;
    return px >= r->x && px < (r->x + r->w) && py >= r->y && py < (r->y + r->h);
}

void gce_ui_layout_compute(gce_ui_layout_t *layout, int win_w, int win_h) {
    if (!layout) return;
    layout->win_w = win_w;
    layout->win_h = win_h;

    int margin = 6;
    int header_h = 34;
    int gap = 6;
    int bar_h = 22;

    int header_y = margin;
    int top_y = header_y + header_h + gap;
    int bottom_h = clampi(win_h * 38 / 100, 240, 400);
    int top_h = win_h - top_y - bottom_h - gap - gap - bar_h - margin;
    if (top_h < 220) {
        bottom_h = clampi(win_h * 34 / 100, 220, 340);
        top_h = win_h - top_y - bottom_h - gap - gap - bar_h - margin;
        if (top_h < 180) top_h = 180;
    }

    layout->header = (gce_rect_t){margin, header_y, win_w - 2 * margin, header_h};

    int btn_h = 22;
    int btn_y = layout->header.y + 6;
    int settings_w = 100;
    layout->settings_btn = (gce_rect_t){layout->header.x + layout->header.w - settings_w - 8, btn_y, settings_w, btn_h};

    int panel_w = 320;
    int theme_rows = 10;
    int canvas_rows = 6; /* GCE_CANVAS_COUNT */
    int res_rows_max = 4; /* max resolution presets shown for any ratio */
    int panel_h = 36 + theme_rows * 28 + 16
                  + 18 + canvas_rows * 24
                  + 16 + 18 + res_rows_max * 22
                  + 12;
    int panel_x = layout->settings_btn.x + layout->settings_btn.w - panel_w;
    if (panel_x < layout->header.x + 8) panel_x = layout->header.x + 8;
    layout->settings_panel = (gce_rect_t){panel_x, layout->header.y + layout->header.h + 4, panel_w, panel_h};

    int left_w = clampi(win_w * 24 / 100, 260, 360);
    int right_w = clampi(win_w * 24 / 100, 280, 380);
    int center_w = win_w - (margin * 2) - left_w - right_w - (gap * 2);
    if (center_w < 360) {
        right_w = clampi(win_w * 22 / 100, 240, 320);
        center_w = win_w - (margin * 2) - left_w - right_w - (gap * 2);
    }
    if (center_w < 300) center_w = 300;

    layout->project = (gce_rect_t){margin, top_y, left_w, top_h};
    int pbw = (layout->project.w - 20 - 12) / 5;
    if (pbw < 34) pbw = 34;
    int pby = layout->project.y + 28;
    layout->project_new_btn = (gce_rect_t){layout->project.x + 8, pby, pbw, 22};
    layout->project_open_btn = (gce_rect_t){layout->project_new_btn.x + pbw + 3, pby, pbw, 22};
    layout->project_import_btn = (gce_rect_t){layout->project_open_btn.x + pbw + 3, pby, pbw, 22};
    layout->project_save_btn = (gce_rect_t){layout->project_import_btn.x + pbw + 3, pby, pbw, 22};
    layout->project_export_btn = (gce_rect_t){layout->project_save_btn.x + pbw + 3, pby, pbw, 22};

    layout->program = (gce_rect_t){margin + left_w + gap, top_y, center_w, top_h};
    layout->essential_sound = (gce_rect_t){layout->program.x + layout->program.w + gap, top_y, right_w, top_h};
    int rtx = layout->essential_sound.x + 8;
    int rty = layout->essential_sound.y + 28;
    int rtw = (layout->essential_sound.w - 20) / 2;
    if (rtw < 60) rtw = 60;
    layout->right_tab_inspector = (gce_rect_t){rtx, rty, rtw, 22};
    layout->right_tab_effect = (gce_rect_t){rtx + rtw + 4, rty, rtw, 22};

    int timeline_y = top_y + top_h + gap;
    int timeline_w = win_w - 2 * margin;
    layout->timeline_panel = (gce_rect_t){margin, timeline_y, timeline_w, bottom_h};

    layout->hint_bar = (gce_rect_t){margin, timeline_y + bottom_h + gap, timeline_w, bar_h};

    int meters_w = clampi(timeline_w * 14 / 100, 120, 180);
    layout->audio_meters = (gce_rect_t){layout->timeline_panel.x + layout->timeline_panel.w - meters_w - 6,
                                        layout->timeline_panel.y + 28,
                                        meters_w,
                                        layout->timeline_panel.h - 34};
    layout->timeline_tracks = (gce_rect_t){layout->timeline_panel.x + 6,
                                           layout->timeline_panel.y + 28,
                                           layout->timeline_panel.w - meters_w - 18,
                                           layout->timeline_panel.h - 34};

    layout->transport = (gce_rect_t){layout->program.x + 10, layout->program.y + layout->program.h - 34,
                                     layout->program.w - 20, 26};
    layout->play_btn = (gce_rect_t){layout->transport.x + 150, layout->transport.y + 2, 56, 22};
    layout->stop_btn = (gce_rect_t){layout->transport.x + 212, layout->transport.y + 2, 56, 22};

    int pw = clampi(win_w * 60 / 100, 420, 760);
    int ph = 110;
    layout->prompt_panel = (gce_rect_t){(win_w - pw) / 2, (win_h - ph) / 2, pw, ph};
}
