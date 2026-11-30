#define _POSIX_C_SOURCE 200809L
#include "ui/ui_window.h"
#include "gnuchan_lang.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#include <ctype.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "common/log.h"
#include "ui/ui_app.h"
#include "ui/ui_preview.h"
#include "ui/ui_export.h"
#include "ui/ui_layout.h"
#include "ui/ui_theme.h"
#include "ui/ui_timeline.h"
#include "ui/ui_project.h"

static int gce_x_error_handler(Display *dpy, XErrorEvent *ev) {
    char msg[256];
    char req[64] = "?", minor[64] = "?";
    XGetErrorText(dpy, ev->error_code, msg, sizeof(msg));
    snprintf(req, sizeof(req), "%d", ev->request_code);
    snprintf(minor, sizeof(minor), "%d", ev->minor_code);
    fprintf(stderr, "[XError] %s (req=%s minor=%s resource=0x%lx serial=%lu)\n",
            msg, req, minor, (unsigned long)ev->resourceid, (unsigned long)ev->serial);
    gce_project_debug_log(NULL, "XError: %s req=%d minor=%d res=0x%lx serial=%lu",
                          msg, ev->request_code, ev->minor_code,
                          (unsigned long)ev->resourceid, (unsigned long)ev->serial);
    return 0;
}

typedef enum { ROW_NONE, ROW_BIN, ROW_ASSET } row_kind_t;

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static unsigned long color_pixel(Display *dpy, const char *name, unsigned long fallback) {
    typedef struct { Display *dpy; const char *name; unsigned long pixel; bool ok; } cp_entry_t;
    static cp_entry_t cache[64];
    static int cache_init = 0;
    static int cache_next = 0;
    if (!cache_init) { memset(cache, 0, sizeof(cache)); cache_init = 1; }
    if (!dpy || !name) return fallback;
    for (int i = 0; i < 64; ++i) {
        if (cache[i].ok && cache[i].dpy == dpy && cache[i].name == name)
            return cache[i].pixel;
    }
    Colormap cmap = DefaultColormap(dpy, DefaultScreen(dpy));
    XColor c, dummy;
    unsigned long pix = fallback;
    if (XAllocNamedColor(dpy, cmap, name, &c, &dummy)) pix = c.pixel;
    cache[cache_next].dpy = dpy;
    cache[cache_next].name = name;
    cache[cache_next].pixel = pix;
    cache[cache_next].ok = true;
    cache_next = (cache_next + 1) % 64;
    return pix;
}

static void draw_text(Display *dpy, Drawable d, GC gc, int x, int y, const char *text) {
    if (!text) return;
    XDrawString(dpy, d, gc, x, y, text, (int)strlen(text));
}

static XFontStruct *g_ui_font = NULL;

static void ui_font_init(Display *dpy, GC gc) {
    if (g_ui_font || !dpy || !gc) return;
    g_ui_font = XQueryFont(dpy, XGContextFromGC(gc));
}

static void ui_font_shutdown(Display *dpy) {
    if (g_ui_font && dpy) { XFreeFont(dpy, g_ui_font); g_ui_font = NULL; }
}

static void ui_text_extents(Display *dpy, GC gc, const char *text, int *w, int *h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (!text) return;
    if (!g_ui_font) ui_font_init(dpy, gc);
    if (!g_ui_font) {
        if (w) *w = (int)strlen(text) * 8;
        if (h) *h = 12;
        return;
    }
    int dir, asc, desc; XCharStruct overall;
    XTextExtents(g_ui_font, text, (int)strlen(text), &dir, &asc, &desc, &overall);
    if (w) *w = overall.width;
    if (h) *h = asc + desc;
}

static void fill_rect(Display *dpy, Drawable d, GC gc, const gce_rect_t *r, const char *color, unsigned long fallback) {
    if (!r || r->w <= 0 || r->h <= 0) return;
    XSetForeground(dpy, gc, color_pixel(dpy, color, fallback));
    XFillRectangle(dpy, d, gc, r->x, r->y, (unsigned)r->w, (unsigned)r->h);
}

static void draw_panel(Display *dpy, Drawable d, GC gc, const gce_rect_t *r, const char *title, const gce_theme_t *theme, unsigned long fb) {
    if (!r || r->w <= 0 || r->h <= 0) return;
    fill_rect(dpy, d, gc, r, theme->panel, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, r->x, r->y, r->w, r->h);
    if (title) {
        XDrawLine(dpy, d, gc, r->x, r->y + 22, r->x + r->w, r->y + 22);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
        draw_text(dpy, d, gc, r->x + 8, r->y + 16, title);
    }
}

static void draw_button(Display *dpy, Drawable d, GC gc, const gce_rect_t *r, const char *label, const gce_theme_t *theme, bool active) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    const char *bg = active ? theme->accent : theme->panel_alt;
    const char *fg = active ? theme->bg : theme->text;
    fill_rect(dpy, d, gc, r, bg, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, r->x, r->y, r->w, r->h);
    XSetForeground(dpy, gc, color_pixel(dpy, fg, fb));
    draw_text(dpy, d, gc, r->x + 6, r->y + 15, label);
}

static void draw_header(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, const gce_ui_app_t *app, const gce_theme_t *theme) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    fill_rect(dpy, d, gc, &l->header, theme->header, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, l->header.x, l->header.y, l->header.w, l->header.h);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
    char title[256];
    snprintf(title, sizeof(title), "%.120s%s", app->project.name[0] ? app->project.name : "Untitled Project", app->project.dirty ? " *" : "");
    draw_text(dpy, d, gc, l->header.x + 10, l->header.y + 21, title);

    draw_button(dpy, d, gc, &l->settings_btn, gnuchan_lang_t("ve_settings"), theme, app->settings_open);
}

static void draw_bin_rows(Display *dpy, Drawable d, GC gc, const gce_rect_t *content, const gce_project_t *proj, const gce_ui_app_t *app,
                          const gce_theme_t *theme, int parent_bin_id, int depth, int *row, int start_row, int max_rows);

static void project_content_rect(const gce_rect_t *panel, gce_rect_t *out) {
    out->x = panel->x + 8;
    out->y = panel->y + 72;
    out->w = panel->w - 16;
    out->h = panel->h - 96;
    if (out->h < 20) out->h = 20;
}

static int project_count_rows(const gce_project_t *proj, int parent_bin_id);

static void draw_project_panel(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, const gce_ui_app_t *app, const gce_theme_t *theme) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    const gce_rect_t *r = &l->project;
    draw_panel(dpy, d, gc, r, "Project", theme, fb);

    draw_button(dpy, d, gc, &l->project_new_btn, gnuchan_lang_t("ve_new"), theme, false);
    draw_button(dpy, d, gc, &l->project_open_btn, gnuchan_lang_t("ve_open"), theme, false);
    draw_button(dpy, d, gc, &l->project_import_btn, gnuchan_lang_t("ve_import"), theme, false);
    draw_button(dpy, d, gc, &l->project_save_btn, gnuchan_lang_t("ve_save"), theme, false);
    draw_button(dpy, d, gc, &l->project_export_btn, gnuchan_lang_t("ve_export"), theme, false);

    gce_rect_t content;
    project_content_rect(r, &content);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, content.x - 2, content.y - 4, content.w + 4, content.h + 6);

    XRectangle clip = {(short)content.x, (short)(content.y - 2), (unsigned short)content.w, (unsigned short)(content.h + 4)};
    XSetClipRectangles(dpy, gc, 0, 0, &clip, 1, Unsorted);

    int row = 0;
    int max_rows = (content.h - 4) / 18;
    if (max_rows < 1) max_rows = 1;
    int total_rows = project_count_rows(&app->project, -1);
    int max_scroll = total_rows - max_rows; if (max_scroll < 0) max_scroll = 0;
    if (app->project_scroll < 0) ((gce_ui_app_t *)app)->project_scroll = 0;
    if (app->project_scroll > max_scroll) ((gce_ui_app_t *)app)->project_scroll = max_scroll;
    draw_bin_rows(dpy, d, gc, &content, &app->project, app, theme, -1, 0, &row, app->project_scroll, max_rows);
    XSetClipMask(dpy, gc, None);

    (void)fb;
}

/* Recursive drawing and hit-testing helpers */

/* simple sorted iteration helpers: collect indices of children of parent, sort by name */
static int collect_bins(const gce_project_t *proj, int parent_bin_id, int *out, int max) {
    int n = 0;
    for (int i = 0; i < GCE_MAX_BINS && n < max; ++i) {
        if (proj->bins[i].used && proj->bins[i].parent_id == parent_bin_id) out[n++] = i;
    }
    /* insertion sort by name */
    for (int i = 1; i < n; ++i) {
        int key = out[i], j = i - 1;
        while (j >= 0 && strcasecmp(proj->bins[out[j]].name, proj->bins[key].name) > 0) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return n;
}

static int collect_assets(const gce_project_t *proj, int parent_bin_id, int *out, int max) {
    int n = 0;
    for (int i = 0; i < GCE_MAX_ASSETS && n < max; ++i) {
        if (proj->assets[i].used && proj->assets[i].bin_id == parent_bin_id) out[n++] = i;
    }
    for (int i = 1; i < n; ++i) {
        int key = out[i], j = i - 1;
        while (j >= 0 && strcasecmp(proj->assets[out[j]].name, proj->assets[key].name) > 0) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return n;
}

static void draw_bin_rows(Display *dpy, Drawable d, GC gc, const gce_rect_t *content, const gce_project_t *proj, const gce_ui_app_t *app,
                          const gce_theme_t *theme, int parent_bin_id, int depth, int *row, int start_row, int max_rows) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    int line_h = 18;
    int top_pad = 14;
    int bins[GCE_MAX_BINS];
    int nb = collect_bins(proj, parent_bin_id, bins, GCE_MAX_BINS);
    for (int bi = 0; bi < nb; ++bi) {
        int i = bins[bi];
        if (*row >= start_row + max_rows) return;
        if (*row >= start_row) {
            int drawn = *row - start_row;
            int y = content->y + top_pad + drawn * line_h;
            bool selected = (app->selected_bin_id == proj->bins[i].id);
            if (selected) {
                gce_rect_t hl = {content->x, y - 12, content->w, 16};
                fill_rect(dpy, d, gc, &hl, theme->accent, fb);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->bg, fb));
            } else {
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
            }
            char line[160];
            snprintf(line, sizeof(line), "%*s%s %s", depth * 2, "", proj->bins[i].expanded ? "v" : ">", proj->bins[i].name);
            draw_text(dpy, d, gc, content->x + 4, y, line);
        }
        (*row)++;
        if (proj->bins[i].expanded) {
            draw_bin_rows(dpy, d, gc, content, proj, app, theme, proj->bins[i].id, depth + 1, row, start_row, max_rows);
            if (*row >= start_row + max_rows) return;
        }
    }
    int assets[GCE_MAX_ASSETS];
    int na = collect_assets(proj, parent_bin_id, assets, GCE_MAX_ASSETS);
    for (int ai = 0; ai < na; ++ai) {
        int i = assets[ai];
        if (*row >= start_row + max_rows) return;
        if (*row >= start_row) {
            int drawn = *row - start_row;
            int y = content->y + top_pad + drawn * line_h;
            bool selected = proj->assets[i].selected || (app->selected_asset_id == proj->assets[i].id);
            if (selected) {
                gce_rect_t hl = {content->x, y - 12, content->w, 16};
                fill_rect(dpy, d, gc, &hl, theme->accent_soft, fb);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->bg, fb));
            } else {
                XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            }
            char line[180];
            snprintf(line, sizeof(line), "%*s- [%s] %s", depth * 2, "", gce_asset_type_name(proj->assets[i].type), proj->assets[i].name);
            draw_text(dpy, d, gc, content->x + 4, y, line);
        }
        (*row)++;
    }
}

static void project_hit_test_row(const gce_project_t *proj, int parent_bin_id, int target, int *row, row_kind_t *kind, int *id_out) {
    int bins[GCE_MAX_BINS];
    int nb = collect_bins(proj, parent_bin_id, bins, GCE_MAX_BINS);
    for (int bi = 0; bi < nb; ++bi) {
        int i = bins[bi];
        if (*row == target) { *kind = ROW_BIN; *id_out = proj->bins[i].id; return; }
        (*row)++;
        if (proj->bins[i].expanded) {
            project_hit_test_row(proj, proj->bins[i].id, target, row, kind, id_out);
            if (*kind != ROW_NONE) return;
        }
    }
    int assets[GCE_MAX_ASSETS];
    int na = collect_assets(proj, parent_bin_id, assets, GCE_MAX_ASSETS);
    for (int ai = 0; ai < na; ++ai) {
        int i = assets[ai];
        if (*row == target) { *kind = ROW_ASSET; *id_out = proj->assets[i].id; return; }
        (*row)++;
    }
}

static int project_count_rows(const gce_project_t *proj, int parent_bin_id) {
    int count = 0;
    int bins[GCE_MAX_BINS];
    int nb = collect_bins(proj, parent_bin_id, bins, GCE_MAX_BINS);
    for (int bi = 0; bi < nb; ++bi) {
        int i = bins[bi];
        count++;
        if (proj->bins[i].expanded) count += project_count_rows(proj, proj->bins[i].id);
    }
    int assets[GCE_MAX_ASSETS];
    int na = collect_assets(proj, parent_bin_id, assets, GCE_MAX_ASSETS);
    count += na;
    return count;
}

static void project_clear_asset_selection(gce_project_t *proj) {
    if (!proj) return;
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) if (proj->assets[i].used) proj->assets[i].selected = false;
}

static int project_asset_row_index(gce_project_t *proj, int asset_id) {
    /* linear scan by walking visible rows */
    int total = project_count_rows(proj, -1);
    for (int r = 0; r < total; ++r) {
        int cur = 0; row_kind_t k = ROW_NONE; int id = -1;
        project_hit_test_row(proj, -1, r, &cur, &k, &id);
        if (k == ROW_ASSET && id == asset_id) return r;
    }
    return -1;
}

static bool project_click(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, gce_ui_app_t *app, const gce_theme_t *theme, int mx, int my, bool ctrl, bool shift) {
    (void)dpy; (void)d; (void)gc; (void)theme;
    gce_rect_t content;
    project_content_rect(&l->project, &content);
    if (!gce_rect_contains(&content, mx, my)) return false;
    int top_pad = 14;
    int line_h = 18;
    int local_y = my - content.y - top_pad + 12;
    if (local_y < 0) return false;
    int row_idx = local_y / line_h + app->project_scroll;
    if (row_idx < 0) return false;
    int cur = 0; row_kind_t kind = ROW_NONE; int id = -1;
    project_hit_test_row(&app->project, -1, row_idx, &cur, &kind, &id);
    if (kind == ROW_BIN) {
        if (!ctrl && !shift && app->selected_bin_id == id) {
            for (int i = 0; i < GCE_MAX_BINS; ++i) if (app->project.bins[i].used && app->project.bins[i].id == id) {
                app->project.bins[i].expanded = !app->project.bins[i].expanded;
                break;
            }
        }
        if (!ctrl) project_clear_asset_selection(&app->project);
        app->selected_bin_id = id;
        app->selected_asset_id = -1;
        snprintf(app->status_msg, sizeof(app->status_msg), "Bin selected");
        return true;
    } else if (kind == ROW_ASSET) {
        if (shift && app->selected_asset_id >= 0) {
            int arow = project_asset_row_index(&app->project, app->selected_asset_id);
            int brow = row_idx;
            if (arow >= 0) {
                int lo = arow < brow ? arow : brow;
                int hi = arow > brow ? arow : brow;
                if (!ctrl) project_clear_asset_selection(&app->project);
                for (int r = lo; r <= hi; ++r) {
                    int c2 = 0; row_kind_t k2 = ROW_NONE; int id2 = -1;
                    project_hit_test_row(&app->project, -1, r, &c2, &k2, &id2);
                    if (k2 == ROW_ASSET) {
                        for (int i = 0; i < GCE_MAX_ASSETS; ++i)
                            if (app->project.assets[i].used && app->project.assets[i].id == id2) { app->project.assets[i].selected = true; break; }
                    }
                }
            }
        } else if (ctrl) {
            for (int i = 0; i < GCE_MAX_ASSETS; ++i)
                if (app->project.assets[i].used && app->project.assets[i].id == id) { app->project.assets[i].selected = !app->project.assets[i].selected; break; }
        } else {
            bool was_selected = false;
            int selected_count = 0;
            for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
                if (!app->project.assets[i].used) continue;
                if (app->project.assets[i].selected) selected_count++;
                if (app->project.assets[i].id == id && app->project.assets[i].selected) was_selected = true;
            }
            if (!(was_selected && selected_count > 1)) {
                project_clear_asset_selection(&app->project);
                for (int i = 0; i < GCE_MAX_ASSETS; ++i)
                    if (app->project.assets[i].used && app->project.assets[i].id == id) { app->project.assets[i].selected = true; break; }
            }
        }
        app->selected_asset_id = id;
        for (int i = 0; i < GCE_MAX_ASSETS; ++i) if (app->project.assets[i].used && app->project.assets[i].id == id) {
            app->selected_bin_id = app->project.assets[i].bin_id;
            snprintf(app->status_msg, sizeof(app->status_msg), "Asset: %.180s", app->project.assets[i].path);
            break;
        }
        return true;
    }
    return false;
}

static void project_prune_missing_assets(gce_ui_app_t *app) {
    if (!app) return;
    int removed = 0;
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
        gce_asset_t *a = &app->project.assets[i];
        if (!a->used) continue;
        if (a->path[0] == '\0') continue;
        struct stat st;
        if (stat(a->path, &st) == 0) continue;
        int aid = a->id;
        gce_ui_timeline_remove_asset_refs(&app->timeline, aid);
        gce_project_remove_asset(&app->project, aid);
        if (app->selected_asset_id == aid) app->selected_asset_id = -1;
        removed++;
    }
    if (removed > 0) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Removed %d missing project asset(s)", removed);
    }
}

static void format_timecode(char *buf, size_t sz, int64_t ms) {
    if (ms < 0) ms = 0;
    int total_sec = (int)(ms / 1000);
    int h = total_sec / 3600;
    int m = (total_sec % 3600) / 60;
    int s = total_sec % 60;
    int f = (int)((ms % 1000) / (1000 / 30));
    snprintf(buf, sz, "%02d:%02d:%02d:%02d", h, m, s, f);
}

typedef struct { const char *label; float ar_w; float ar_h; } gce_canvas_opt_t;

static const gce_canvas_opt_t *gce_canvas_options(void) {
    static const gce_canvas_opt_t opts[GCE_CANVAS_COUNT] = {
        {"16:9  (Landscape)", 16.0f, 9.0f},
        {"9:16  (Portrait)",   9.0f, 16.0f},
        {"4:3   (Standard)",   4.0f,  3.0f},
        {"1:1   (Square)",     1.0f,  1.0f},
        {"21:9  (Ultrawide)", 21.0f,  9.0f},
        {"4:5   (Portrait)",   4.0f,  5.0f}
    };
    return opts;
}

static void settings_canvas_item_rect(const gce_rect_t *p, int i, gce_rect_t *out) {
    int y = p->y + 36 + 26 + i * 24;
    if (out) *out = (gce_rect_t){p->x + 8, y, p->w - 16, 22};
}

typedef struct { const char *label; int w, h; } gce_res_preset_t;

static const gce_res_preset_t *canvas_resolution_presets(gce_canvas_ratio_t ratio, int *out_count) {
    static const gce_res_preset_t r169[] = {
        {"1920 x 1080 (FHD)", 1920, 1080},
        {"2560 x 1440 (QHD)", 2560, 1440},
        {"3840 x 2160 (4K UHD)", 3840, 2160},
        {"1280 x 720 (HD)",   1280,  720}
    };
    static const gce_res_preset_t r916[] = {
        {"1080 x 1920 (FHD)", 1080, 1920},
        {"1440 x 2560 (QHD)", 1440, 2560},
        {"2160 x 3840 (4K UHD)", 2160, 3840},
        {"720 x 1280 (HD)",    720, 1280}
    };
    static const gce_res_preset_t r43[] = {
        {"1440 x 1080", 1440, 1080},
        {"1600 x 1200", 1600, 1200},
        {"1024 x 768",  1024,  768},
        {"800 x 600",    800,  600}
    };
    static const gce_res_preset_t r11[] = {
        {"1080 x 1080", 1080, 1080},
        {"1440 x 1440", 1440, 1440},
        {"2160 x 2160", 2160, 2160},
        {"720 x 720",    720,  720}
    };
    static const gce_res_preset_t r219[] = {
        {"2560 x 1080", 2560, 1080},
        {"3440 x 1440", 3440, 1440},
        {"3840 x 1600", 3840, 1600}
    };
    static const gce_res_preset_t r45[] = {
        {"1080 x 1350", 1080, 1350},
        {"1440 x 1800", 1440, 1800},
        {"720 x 900",    720,  900}
    };
    switch (ratio) {
        case GCE_CANVAS_16_9: if (out_count) *out_count = 4; return r169;
        case GCE_CANVAS_9_16: if (out_count) *out_count = 4; return r916;
        case GCE_CANVAS_4_3:  if (out_count) *out_count = 4; return r43;
        case GCE_CANVAS_1_1:  if (out_count) *out_count = 4; return r11;
        case GCE_CANVAS_21_9: if (out_count) *out_count = 3; return r219;
        case GCE_CANVAS_4_5:  if (out_count) *out_count = 3; return r45;
        default: if (out_count) *out_count = 4; return r169;
    }
}

static void settings_res_item_rect(const gce_rect_t *p, int i, gce_rect_t *out) {
    int canvas_bottom = p->y + 36 + 26 + GCE_CANVAS_COUNT * 24;
    int y = canvas_bottom + 26 + i * 22;
    if (out) *out = (gce_rect_t){p->x + 8, y, p->w - 16, 20};
}

static void draw_program_monitor(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, gce_ui_app_t *app, const gce_theme_t *theme, gce_preview_t *pv) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    const gce_rect_t *r = &l->program;
    draw_panel(dpy, d, gc, r, "Program Monitor", theme, fb);

    char tc[32], dur[32], line[80];
    format_timecode(tc, sizeof(tc), app->current_time_ms);
    format_timecode(dur, sizeof(dur), app->timeline.duration_ms);
    snprintf(line, sizeof(line), "Timecode: %s / %s", tc, dur);

    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    draw_text(dpy, d, gc, r->x + 10, r->y + 40, line);

    gce_rect_t view = {r->x + 12, r->y + 56, r->w - 24, r->h - 104};
    if (view.h < 80) view.h = 80;
    if (view.w < 80) view.w = 80;
    fill_rect(dpy, d, gc, &view, theme->panel_alt, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, view.x, view.y, view.w, view.h);

    /* fit output canvas (selected aspect ratio) inside monitor view */
    const gce_canvas_opt_t *copt = &gce_canvas_options()[(int)app->canvas_ratio];
    double car = (copt->ar_h > 0.0f) ? ((double)copt->ar_w / (double)copt->ar_h) : (16.0 / 9.0);
    int pad = 8;
    int avail_w = view.w - pad * 2;
    int avail_h = view.h - pad * 2;
    if (avail_w < 32) avail_w = 32;
    if (avail_h < 32) avail_h = 32;
    int cw = avail_w;
    int ch = (int)((double)cw / car);
    if (ch > avail_h) {
        ch = avail_h;
        cw = (int)((double)ch * car);
    }
    if (cw < 16) cw = 16;
    if (ch < 16) ch = 16;
    gce_rect_t canvas = {view.x + (view.w - cw) / 2, view.y + (view.h - ch) / 2, cw, ch};
    /* canvas background */
    fill_rect(dpy, d, gc, &canvas, "#000000", fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    XDrawRectangle(dpy, d, gc, canvas.x, canvas.y, canvas.w, canvas.h);

    bool drew = false;
    if (pv) {
        drew = gce_preview_render_timeline(pv, dpy, d, gc, &app->project, &app->timeline, app->current_time_ms, &canvas, app->playing);
    }
    if (!drew) {
        XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
        draw_text(dpy, d, gc, canvas.x + 8, canvas.y + 24, pv ? gnuchan_lang_t("ve_no_frame") : gnuchan_lang_t("ve_no_preview"));
    }
    if (pv) {
        int rcount = 0;
        const gce_res_preset_t *rpresets = canvas_resolution_presets(app->canvas_ratio, &rcount);
        int ridx = app->canvas_res_index;
        if (ridx < 0) ridx = 0;
        if (rcount > 0 && ridx >= rcount) ridx = rcount - 1;
        int rw = (rcount > 0) ? rpresets[ridx].w : 1920;
        int rh = (rcount > 0) ? rpresets[ridx].h : 1080;

        char pinfo[128];
        snprintf(pinfo, sizeof(pinfo), "FPS: %.1f  Zoom: %.0f%%  %dx%d", gce_preview_get_fps(pv), gce_preview_get_zoom(pv) * 100.0f, rw, rh);
        int bgw = (int)strlen(pinfo) * 7 + 12;
        if (bgw < 220) bgw = 220;
        int maxbg = view.w - 8;
        if (maxbg < 80) maxbg = 80;
        if (bgw > maxbg) bgw = maxbg;
        XSetForeground(dpy, gc, color_pixel(dpy, theme->accent_soft, fb));
        XFillRectangle(dpy, d, gc, view.x + 4, view.y + 4, (unsigned)bgw, 16);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
        draw_text(dpy, d, gc, view.x + 8, view.y + 16, pinfo);
    }

    draw_button(dpy, d, gc, &l->play_btn, app->playing ? gnuchan_lang_t("ve_pause") : gnuchan_lang_t("ve_play"), theme, app->playing);
    draw_button(dpy, d, gc, &l->stop_btn, gnuchan_lang_t("ve_stop"), theme, false);
}

typedef enum {
    GCE_INS_ACT_NONE = 0,
    GCE_INS_ACT_FLIP_H,
    GCE_INS_ACT_FLIP_V,
    GCE_INS_ACT_POS_X_DEC,
    GCE_INS_ACT_POS_X_INC,
    GCE_INS_ACT_POS_Y_DEC,
    GCE_INS_ACT_POS_Y_INC,
    GCE_INS_ACT_VOL_DEC,
    GCE_INS_ACT_VOL_INC,
    GCE_INS_ACT_FADE_IN_DEC,
    GCE_INS_ACT_FADE_IN_INC,
    GCE_INS_ACT_FADE_OUT_DEC,
    GCE_INS_ACT_FADE_OUT_INC,
    GCE_INS_ACT_OPACITY_DEC,
    GCE_INS_ACT_OPACITY_INC,
    GCE_INS_ACT_SPEED_DEC,
    GCE_INS_ACT_SPEED_INC,
    GCE_INS_ACT_ZOOM_DEC,
    GCE_INS_ACT_ZOOM_INC,
    GCE_INS_ACT_SCALE_X_DEC,
    GCE_INS_ACT_SCALE_X_INC,
    GCE_INS_ACT_SCALE_Y_DEC,
    GCE_INS_ACT_SCALE_Y_INC,
    GCE_INS_ACT_CROP_L_DEC,
    GCE_INS_ACT_CROP_L_INC,
    GCE_INS_ACT_CROP_R_DEC,
    GCE_INS_ACT_CROP_R_INC,
    GCE_INS_ACT_CROP_T_DEC,
    GCE_INS_ACT_CROP_T_INC,
    GCE_INS_ACT_CROP_B_DEC,
    GCE_INS_ACT_CROP_B_INC,
    GCE_INS_ACT_FADE_IN_COLOR,
    GCE_INS_ACT_FADE_OUT_COLOR
} gce_ins_action_t;

static void inspector_get_targets(gce_ui_app_t *app, gce_tl_clip_t **out_video, gce_tl_clip_t **out_audio) {
    if (out_video) *out_video = NULL;
    if (out_audio) *out_audio = NULL;
    if (!app) return;
    int sel = app->timeline.selected_clip_id;
    if (sel < 0) {
        /* fallback: any selected clip */
        for (int i = 0; i < app->timeline.clip_count; ++i) {
            if (app->timeline.clips[i].selected) { sel = app->timeline.clips[i].id; break; }
        }
    }
    if (sel < 0) return;
    gce_tl_clip_t *c = gce_ui_timeline_find_clip(&app->timeline, sel);
    if (!c) return;
    int gid = c->link_group_id;
    /* primary */
    if (c->kind == GCE_TL_CLIP_VIDEO) { if (out_video) *out_video = c; }
    else { if (out_audio) *out_audio = c; }
    /* linked counterpart */
    if (gid > 0) {
        for (int i = 0; i < app->timeline.clip_count; ++i) {
            gce_tl_clip_t *cc = &app->timeline.clips[i];
            if (cc->link_group_id != gid) continue;
            if (cc->kind == GCE_TL_CLIP_VIDEO && out_video && !*out_video) *out_video = cc;
            if (cc->kind == GCE_TL_CLIP_AUDIO && out_audio && !*out_audio) *out_audio = cc;
        }
    }
}

static void inspector_get_targets_const(const gce_ui_app_t *app, const gce_tl_clip_t **out_video, const gce_tl_clip_t **out_audio) {
    /* const-safe wrapper by casting through non-const lookup (read-only usage) */
    gce_tl_clip_t *v = NULL, *a = NULL;
    inspector_get_targets((gce_ui_app_t *)app, &v, &a);
    if (out_video) *out_video = v;
    if (out_audio) *out_audio = a;
}

typedef struct { uint32_t color; const char *name; } gce_color_opt_t;
static const gce_color_opt_t k_fade_colors[] = {
    {0x000000u,"Black"},{0xFFFFFFu,"White"},{0xFF0000u,"Red"},{0x00FF00u,"Green"},
    {0x0000FFu,"Blue"},{0xFFFF00u,"Yellow"},{0x00FFFFu,"Cyan"},{0xFF00FFu,"Magenta"},
    {0xFFA500u,"Orange"},{0x808080u,"Gray"}
};
#define K_FADE_COLOR_N ((int)(sizeof(k_fade_colors)/sizeof(k_fade_colors[0])))

static const char *fade_color_name(uint32_t c) {
    for (int i = 0; i < K_FADE_COLOR_N; ++i) if (k_fade_colors[i].color == c) return k_fade_colors[i].name;
    /* nearest named color for display */
    int best = 0; long best_d = 1L<<30;
    int cr=(c>>16)&0xFF, cg=(c>>8)&0xFF, cb=c&0xFF;
    for (int i=0;i<K_FADE_COLOR_N;++i){ int r=(k_fade_colors[i].color>>16)&0xFF,g=(k_fade_colors[i].color>>8)&0xFF,b=k_fade_colors[i].color&0xFF; long d=(long)(r-cr)*(r-cr)+(long)(g-cg)*(g-cg)+(long)(b-cb)*(b-cb); if(d<best_d){best_d=d;best=i;} }
    return k_fade_colors[best].name;
}

static gce_rect_t fade_color_popup_rect(const gce_rect_t *panel) {
    /* anchor near inspector fade controls */
    int w = 140, h = K_FADE_COLOR_N * 22 + 8;
    int x = panel->x + 12;
    int y = panel->y + 70 + 416;
    if (y + h > panel->y + panel->h - 8) y = panel->y + panel->h - h - 8;
    if (y < panel->y + 40) y = panel->y + 40;
    return (gce_rect_t){x, y, w, h};
}

static void inspector_layout_row(const gce_rect_t *panel, int row_y, gce_rect_t *minus, gce_rect_t *plus) {
    int btn_w = 28, btn_h = 22;
    int right = panel->x + panel->w - 10;
    if (plus) *plus = (gce_rect_t){right - btn_w, row_y - 16, btn_w, btn_h};
    if (minus) *minus = (gce_rect_t){right - btn_w * 2 - 6, row_y - 16, btn_w, btn_h};
}

static gce_ins_action_t inspector_action_at(const gce_rect_t *panel, bool has_video, bool has_audio, int mx, int my, int scroll_y) {
    int y = panel->y + 70 - scroll_y;
    y += 20; /* title */
    if (has_video) {
        y += 18; /* "Transform" label */
        /* Flip H */
        gce_rect_t flip_h = {panel->x + 12, y - 14, 90, 22};
        if (gce_rect_contains(&flip_h, mx, my)) return GCE_INS_ACT_FLIP_H;
        y += 28;
        /* Flip V */
        gce_rect_t flip_v = {panel->x + 12, y - 14, 90, 22};
        if (gce_rect_contains(&flip_v, mx, my)) return GCE_INS_ACT_FLIP_V;
        y += 28;
        /* Pos X */
        gce_rect_t mxm, mxp; inspector_layout_row(panel, y, &mxm, &mxp);
        if (gce_rect_contains(&mxm, mx, my)) return GCE_INS_ACT_POS_X_DEC;
        if (gce_rect_contains(&mxp, mx, my)) return GCE_INS_ACT_POS_X_INC;
        y += 28;
        /* Pos Y */
        gce_rect_t mym, myp; inspector_layout_row(panel, y, &mym, &myp);
        if (gce_rect_contains(&mym, mx, my)) return GCE_INS_ACT_POS_Y_DEC;
        if (gce_rect_contains(&myp, mx, my)) return GCE_INS_ACT_POS_Y_INC;
        y += 28;
        /* Opacity */
        gce_rect_t om, op; inspector_layout_row(panel, y, &om, &op);
        if (gce_rect_contains(&om, mx, my)) return GCE_INS_ACT_OPACITY_DEC;
        if (gce_rect_contains(&op, mx, my)) return GCE_INS_ACT_OPACITY_INC;
        y += 28;
        /* Speed */
        gce_rect_t sm, sp; inspector_layout_row(panel, y, &sm, &sp);
        if (gce_rect_contains(&sm, mx, my)) return GCE_INS_ACT_SPEED_DEC;
        if (gce_rect_contains(&sp, mx, my)) return GCE_INS_ACT_SPEED_INC;
        y += 28;
        /* Zoom */
        { gce_rect_t zm, zp; inspector_layout_row(panel, y, &zm, &zp);
          if (gce_rect_contains(&zm, mx, my)) return GCE_INS_ACT_ZOOM_DEC;
          if (gce_rect_contains(&zp, mx, my)) return GCE_INS_ACT_ZOOM_INC; }
        y += 28;
        /* Scale X */
        { gce_rect_t sxm, sxp; inspector_layout_row(panel, y, &sxm, &sxp);
          if (gce_rect_contains(&sxm, mx, my)) return GCE_INS_ACT_SCALE_X_DEC;
          if (gce_rect_contains(&sxp, mx, my)) return GCE_INS_ACT_SCALE_X_INC; }
        y += 28;
        /* Scale Y */
        { gce_rect_t sym, syp; inspector_layout_row(panel, y, &sym, &syp);
          if (gce_rect_contains(&sym, mx, my)) return GCE_INS_ACT_SCALE_Y_DEC;
          if (gce_rect_contains(&syp, mx, my)) return GCE_INS_ACT_SCALE_Y_INC; }
        y += 28;
        /* Crop L */
        { gce_rect_t a,b; inspector_layout_row(panel, y, &a, &b);
          if (gce_rect_contains(&a, mx, my)) return GCE_INS_ACT_CROP_L_DEC;
          if (gce_rect_contains(&b, mx, my)) return GCE_INS_ACT_CROP_L_INC; }
        y += 28;
        /* Crop R */
        { gce_rect_t a,b; inspector_layout_row(panel, y, &a, &b);
          if (gce_rect_contains(&a, mx, my)) return GCE_INS_ACT_CROP_R_DEC;
          if (gce_rect_contains(&b, mx, my)) return GCE_INS_ACT_CROP_R_INC; }
        y += 28;
        /* Crop T */
        { gce_rect_t a,b; inspector_layout_row(panel, y, &a, &b);
          if (gce_rect_contains(&a, mx, my)) return GCE_INS_ACT_CROP_T_DEC;
          if (gce_rect_contains(&b, mx, my)) return GCE_INS_ACT_CROP_T_INC; }
        y += 28;
        /* Crop B */
        { gce_rect_t a,b; inspector_layout_row(panel, y, &a, &b);
          if (gce_rect_contains(&a, mx, my)) return GCE_INS_ACT_CROP_B_DEC;
          if (gce_rect_contains(&b, mx, my)) return GCE_INS_ACT_CROP_B_INC; }
        y += 34;
    }
    if (has_audio) {
        y += 18; /* "Audio" label */
        gce_rect_t vm, vp; inspector_layout_row(panel, y, &vm, &vp);
        if (gce_rect_contains(&vm, mx, my)) return GCE_INS_ACT_VOL_DEC;
        if (gce_rect_contains(&vp, mx, my)) return GCE_INS_ACT_VOL_INC;
        y += 28;
    }
    if (has_video || has_audio) {
        y += 18; /* "Fade" label */
        gce_rect_t fim, fip; inspector_layout_row(panel, y, &fim, &fip);
        if (gce_rect_contains(&fim, mx, my)) return GCE_INS_ACT_FADE_IN_DEC;
        if (gce_rect_contains(&fip, mx, my)) return GCE_INS_ACT_FADE_IN_INC;
        /* color button to the left of minus */
        { gce_rect_t cb = {panel->x + 108, y - 14, 58, 18};
          if (gce_rect_contains(&cb, mx, my)) return GCE_INS_ACT_FADE_IN_COLOR; }
        y += 28;
        gce_rect_t fom, fop; inspector_layout_row(panel, y, &fom, &fop);
        if (gce_rect_contains(&fom, mx, my)) return GCE_INS_ACT_FADE_OUT_DEC;
        if (gce_rect_contains(&fop, mx, my)) return GCE_INS_ACT_FADE_OUT_INC;
        { gce_rect_t cb = {panel->x + 108, y - 14, 58, 18};
          if (gce_rect_contains(&cb, mx, my)) return GCE_INS_ACT_FADE_OUT_COLOR; }
        y += 28;
    }
    return GCE_INS_ACT_NONE;
}

static void undo_push(gce_ui_app_t *app);
static bool undo_pop(gce_ui_app_t *app);

static bool effect_handle_click(gce_ui_app_t *app, const gce_ui_layout_t *l, int mx, int my) {
    if (!app || !l) return false;
    const gce_rect_t *r = &l->essential_sound;
    if (!gce_rect_contains(r, mx, my)) return false;
    if (app->right_tab != GCE_RIGHT_TAB_EFFECT) return false;
    gce_tl_clip_t *ev=NULL,*ea=NULL; inspector_get_targets(app,&ev,&ea);
    if (!ev) { app->chroma_pick_mode = false; return false; }
    int y = r->y + 70 + 22; /* after title */
    /* Enable */
    { gce_rect_t b = {r->x + r->w - 72, y - 14, 60, 22};
      if (gce_rect_contains(&b, mx, my)) { undo_push(app); ev->chroma_enabled = !ev->chroma_enabled; snprintf(app->status_msg,sizeof(app->status_msg),"Chroma Key: %s", ev->chroma_enabled?"On":"Off"); return true; } }
    y += 30;
    /* Color pick */
    { gce_rect_t b = {r->x + r->w - 72, y - 14, 60, 22};
      if (gce_rect_contains(&b, mx, my)) { app->chroma_pick_mode = !app->chroma_pick_mode; snprintf(app->status_msg,sizeof(app->status_msg), app->chroma_pick_mode?"Chroma pick: click preview":"Chroma pick off"); return true; } }
    y += 30;
    /* Similarity */
    { gce_rect_t m,p; inspector_layout_row(r,y,&m,&p);
      if (gce_rect_contains(&m,mx,my)) { undo_push(app); ev->chroma_similarity -= 0.02f; if (ev->chroma_similarity < 0.0f) ev->chroma_similarity=0.0f; snprintf(app->status_msg,sizeof(app->status_msg),"Chroma similarity: %.0f%%", ev->chroma_similarity*100.0f); return true; }
      if (gce_rect_contains(&p,mx,my)) { undo_push(app); ev->chroma_similarity += 0.02f; if (ev->chroma_similarity > 1.0f) ev->chroma_similarity=1.0f; snprintf(app->status_msg,sizeof(app->status_msg),"Chroma similarity: %.0f%%", ev->chroma_similarity*100.0f); return true; } }
    y += 28;
    /* Blend */
    { gce_rect_t m,p; inspector_layout_row(r,y,&m,&p);
      if (gce_rect_contains(&m,mx,my)) { undo_push(app); ev->chroma_blend -= 0.02f; if (ev->chroma_blend < 0.0f) ev->chroma_blend=0.0f; snprintf(app->status_msg,sizeof(app->status_msg),"Chroma blend: %.0f%%", ev->chroma_blend*100.0f); return true; }
      if (gce_rect_contains(&p,mx,my)) { undo_push(app); ev->chroma_blend += 0.02f; if (ev->chroma_blend > 1.0f) ev->chroma_blend=1.0f; snprintf(app->status_msg,sizeof(app->status_msg),"Chroma blend: %.0f%%", ev->chroma_blend*100.0f); return true; } }
    return false;
}

static bool inspector_handle_click(gce_ui_app_t *app, const gce_ui_layout_t *l, int mx, int my) {
    if (!app || !l) return false;
    const gce_rect_t *panel = &l->essential_sound;
    if (!gce_rect_contains(panel, mx, my)) return false;
    if (app->right_tab != GCE_RIGHT_TAB_INSPECTOR) return false;
    gce_tl_clip_t *v = NULL, *a = NULL;
    inspector_get_targets(app, &v, &a);
    if (!v && !a) return false;
    gce_ins_action_t act = inspector_action_at(panel, v != NULL, a != NULL, mx, my, app->inspector_scroll_y);
    if (act == GCE_INS_ACT_NONE) return false;
    undo_push(app);
    if (act == GCE_INS_ACT_FLIP_H && v) { v->flip_h = !v->flip_h; snprintf(app->status_msg, sizeof(app->status_msg), "Flip H: %s", v->flip_h ? "On" : "Off"); }
    else if (act == GCE_INS_ACT_FLIP_V && v) { v->flip_v = !v->flip_v; snprintf(app->status_msg, sizeof(app->status_msg), "Flip V: %s", v->flip_v ? "On" : "Off"); }
    else if (act == GCE_INS_ACT_POS_X_DEC && v) { v->pos_x -= 10.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Pos X: %.0f", v->pos_x); }
    else if (act == GCE_INS_ACT_POS_X_INC && v) { v->pos_x += 10.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Pos X: %.0f", v->pos_x); }
    else if (act == GCE_INS_ACT_POS_Y_DEC && v) { v->pos_y -= 10.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Pos Y: %.0f", v->pos_y); }
    else if (act == GCE_INS_ACT_POS_Y_INC && v) { v->pos_y += 10.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Pos Y: %.0f", v->pos_y); }
    else if (act == GCE_INS_ACT_VOL_DEC && a) { a->volume -= 0.01f; if (a->volume < 0.0f) a->volume = 0.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Volume: %.0f%%", a->volume * 100.0f); }
    else if (act == GCE_INS_ACT_VOL_INC && a) { a->volume += 0.01f; if (a->volume > 2.0f) a->volume = 2.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Volume: %.0f%%", a->volume * 100.0f); }
    else if (act == GCE_INS_ACT_FADE_IN_DEC || act == GCE_INS_ACT_FADE_IN_INC) {
        int delta = (act == GCE_INS_ACT_FADE_IN_DEC) ? -100 : 100;
        gce_tl_clip_t *primary = gce_ui_timeline_find_clip(&app->timeline, app->timeline.selected_clip_id);
        gce_tl_clip_t *t = (primary && primary->kind == GCE_TL_CLIP_AUDIO) ? a : (v ? v : a);
        if (t) { t->fade_in_ms += delta; if (t->fade_in_ms < 0) t->fade_in_ms = 0; if (t->fade_in_ms > 10000) t->fade_in_ms = 10000; snprintf(app->status_msg, sizeof(app->status_msg), "Fade In: %.1fs", (double)t->fade_in_ms / 1000.0); }
    }
    else if (act == GCE_INS_ACT_FADE_OUT_DEC || act == GCE_INS_ACT_FADE_OUT_INC) {
        int delta = (act == GCE_INS_ACT_FADE_OUT_DEC) ? -100 : 100;
        gce_tl_clip_t *primary = gce_ui_timeline_find_clip(&app->timeline, app->timeline.selected_clip_id);
        gce_tl_clip_t *t = (primary && primary->kind == GCE_TL_CLIP_AUDIO) ? a : (v ? v : a);
        if (t) { t->fade_out_ms += delta; if (t->fade_out_ms < 0) t->fade_out_ms = 0; if (t->fade_out_ms > 10000) t->fade_out_ms = 10000; snprintf(app->status_msg, sizeof(app->status_msg), "Fade Out: %.1fs", (double)t->fade_out_ms / 1000.0); }
    }
    else if (act == GCE_INS_ACT_FADE_IN_COLOR || act == GCE_INS_ACT_FADE_OUT_COLOR) {
        app->fade_color_picker = (act == GCE_INS_ACT_FADE_IN_COLOR) ? 1 : 2;
        snprintf(app->status_msg, sizeof(app->status_msg), "Select %s color", act == GCE_INS_ACT_FADE_IN_COLOR ? "Fade In" : "Fade Out");
    }
    else if (act == GCE_INS_ACT_OPACITY_DEC && v) { v->opacity -= 0.05f; if (v->opacity < 0.0f) v->opacity = 0.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Opacity: %.0f%%", v->opacity * 100.0f); }
    else if (act == GCE_INS_ACT_OPACITY_INC && v) { v->opacity += 0.05f; if (v->opacity > 1.0f) v->opacity = 1.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Opacity: %.0f%%", v->opacity * 100.0f); }
    else if ((act == GCE_INS_ACT_SPEED_DEC || act == GCE_INS_ACT_SPEED_INC) && v) {
        float delta = (act == GCE_INS_ACT_SPEED_DEC) ? -0.25f : 0.25f;
        float old_speed = v->speed > 0.0f ? v->speed : 1.0f;
        float new_speed = old_speed + delta;
        if (new_speed < 0.25f) new_speed = 0.25f;
        if (new_speed > 4.0f) new_speed = 4.0f;
        if (new_speed != old_speed) {
            int ids[8]; int n = 0; ids[n++] = v->id;
            if (v->link_group_id > 0) {
                for (int i = 0; i < app->timeline.clip_count && n < 8; ++i) {
                    gce_tl_clip_t *cc = &app->timeline.clips[i];
                    if (cc->link_group_id == v->link_group_id && cc->id != v->id) ids[n++] = cc->id;
                }
            }
            for (int k = 0; k < n; ++k) {
                gce_tl_clip_t *cc = gce_ui_timeline_find_clip(&app->timeline, ids[k]);
                if (!cc) continue;
                float cc_old = cc->speed > 0.0f ? cc->speed : 1.0f;
                int64_t src_dur = (int64_t)((double)cc->duration_ms * (double)cc_old);
                int64_t nd = (int64_t)((double)src_dur / (double)new_speed);
                if (nd < 100) nd = 100;
                cc->duration_ms = nd;
                cc->speed = new_speed;
                gce_project_debug_log(&app->project, "SPEED clip=%d asset=%d %.2fx->%.2fx src_dur=%lld new_dur=%lld src_in=%lld", cc->id, cc->asset_id, cc_old, new_speed, (long long)src_dur, (long long)nd, (long long)cc->source_in_ms);
            }
            snprintf(app->status_msg, sizeof(app->status_msg), "Speed: %.2fx", new_speed);
        }
    }
    else if ((act == GCE_INS_ACT_ZOOM_DEC || act == GCE_INS_ACT_ZOOM_INC) && v) {
        float delta = (act == GCE_INS_ACT_ZOOM_DEC) ? -0.05f : 0.05f;
        float z = v->zoom > 0.0f ? v->zoom : 1.0f;
        z += delta; if (z < 0.1f) z = 0.1f; if (z > 10.0f) z = 10.0f;
        v->zoom = z;
        snprintf(app->status_msg, sizeof(app->status_msg), "Zoom: %.0f%%", v->zoom * 100.0f);
    }
    else if ((act == GCE_INS_ACT_SCALE_X_DEC || act == GCE_INS_ACT_SCALE_X_INC) && v) {
        float delta = (act == GCE_INS_ACT_SCALE_X_DEC) ? -0.05f : 0.05f;
        float sx = v->scale_x > 0.0f ? v->scale_x : 1.0f;
        sx += delta; if (sx < 0.1f) sx = 0.1f; if (sx > 10.0f) sx = 10.0f;
        v->scale_x = sx;
        snprintf(app->status_msg, sizeof(app->status_msg), "Scale X: %.2f", v->scale_x);
    }
    else if ((act == GCE_INS_ACT_SCALE_Y_DEC || act == GCE_INS_ACT_SCALE_Y_INC) && v) {
        float delta = (act == GCE_INS_ACT_SCALE_Y_DEC) ? -0.05f : 0.05f;
        float sy = v->scale_y > 0.0f ? v->scale_y : 1.0f;
        sy += delta; if (sy < 0.1f) sy = 0.1f; if (sy > 10.0f) sy = 10.0f;
        v->scale_y = sy;
        snprintf(app->status_msg, sizeof(app->status_msg), "Scale Y: %.2f", v->scale_y);
    }
    else if ((act >= GCE_INS_ACT_CROP_L_DEC && act <= GCE_INS_ACT_CROP_B_INC) && v) {
        float delta = 0.01f;
        if (act==GCE_INS_ACT_CROP_L_DEC || act==GCE_INS_ACT_CROP_R_DEC || act==GCE_INS_ACT_CROP_T_DEC || act==GCE_INS_ACT_CROP_B_DEC) delta = -0.01f;
        float *fp = NULL; const char *name = "";
        if (act==GCE_INS_ACT_CROP_L_DEC||act==GCE_INS_ACT_CROP_L_INC) { fp=&v->crop_l; name="Crop L"; }
        else if (act==GCE_INS_ACT_CROP_R_DEC||act==GCE_INS_ACT_CROP_R_INC) { fp=&v->crop_r; name="Crop R"; }
        else if (act==GCE_INS_ACT_CROP_T_DEC||act==GCE_INS_ACT_CROP_T_INC) { fp=&v->crop_t; name="Crop T"; }
        else { fp=&v->crop_b; name="Crop B"; }
        if (fp) {
            *fp += delta;
            if (*fp < 0.0f) *fp = 0.0f;
            if (*fp > 0.99f) *fp = 0.99f;
            if (v->crop_l + v->crop_r > 0.99f) { if (fp==&v->crop_l) v->crop_l = 0.99f - v->crop_r; else if (fp==&v->crop_r) v->crop_r = 0.99f - v->crop_l; }
            if (v->crop_t + v->crop_b > 0.99f) { if (fp==&v->crop_t) v->crop_t = 0.99f - v->crop_b; else if (fp==&v->crop_b) v->crop_b = 0.99f - v->crop_t; }
            snprintf(app->status_msg, sizeof(app->status_msg), "%s: %.0f%%", name, *fp * 100.0f);
        }
    }
    return true;
}

static void draw_right_panel(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, gce_ui_app_t *app, const gce_theme_t *theme) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    const gce_rect_t *r = &l->essential_sound;
    draw_panel(dpy, d, gc, r, "Inspector / Effects", theme, fb);

    draw_button(dpy, d, gc, &l->right_tab_inspector, gnuchan_lang_t("ve_inspector"), theme, app->right_tab == GCE_RIGHT_TAB_INSPECTOR);
    draw_button(dpy, d, gc, &l->right_tab_effect, gnuchan_lang_t("ve_effect"), theme, app->right_tab == GCE_RIGHT_TAB_EFFECT);

    if (app->right_tab == GCE_RIGHT_TAB_INSPECTOR) {
        const gce_tl_clip_t *v = NULL, *a = NULL;
        inspector_get_targets_const(app, &v, &a);
        int content_top = r->y + 70;
        int content_bottom = r->y + r->h - 8;
        int content_h = content_bottom - content_top;
        if (content_h < 20) content_h = 20;
        int y = content_top - app->inspector_scroll_y;
        XRectangle clip = {(short)(r->x + 1), (short)content_top, (unsigned short)(r->w - 2), (unsigned short)content_h};
        XSetClipRectangles(dpy, gc, 0, 0, &clip, 1, Unsorted);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
        draw_text(dpy, d, gc, r->x + 12, y, gnuchan_lang_t("ve_inspector"));
        y += 20;
        if (!v && !a) {
            XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            draw_text(dpy, d, gc, r->x + 12, y + 2, gnuchan_lang_t("ve_no_selection"));
            draw_text(dpy, d, gc, r->x + 12, y + 24, gnuchan_lang_t("ve_select_clip"));
            XSetClipMask(dpy, gc, None);
            return;
        }

        if (v) {
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            draw_text(dpy, d, gc, r->x + 12, y, gnuchan_lang_t("ve_transform"));
            y += 18;

            /* Flip H */
            {
                gce_rect_t btn = {r->x + 12, y - 14, 90, 22};
                draw_button(dpy, d, gc, &btn, v->flip_h ? "Flip H: On" : "Flip H: Off", theme, v->flip_h);
                y += 28;
            }
            /* Flip V */
            {
                gce_rect_t btn = {r->x + 12, y - 14, 90, 22};
                draw_button(dpy, d, gc, &btn, v->flip_v ? "Flip V: On" : "Flip V: Off", theme, v->flip_v);
                y += 28;
            }
            /* Pos X */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Pos X: %.0f", v->pos_x);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t mm, pp; inspector_layout_row(r, y, &mm, &pp);
                draw_button(dpy, d, gc, &mm, "-", theme, false);
                draw_button(dpy, d, gc, &pp, "+", theme, false);
                y += 28;
            }
            /* Pos Y */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Pos Y: %.0f", v->pos_y);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t mm, pp; inspector_layout_row(r, y, &mm, &pp);
                draw_button(dpy, d, gc, &mm, "-", theme, false);
                draw_button(dpy, d, gc, &pp, "+", theme, false);
                y += 28;
            }
            /* Opacity */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Opacity: %.0f%%", v->opacity * 100.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t om, op; inspector_layout_row(r, y, &om, &op);
                draw_button(dpy, d, gc, &om, "-", theme, false);
                draw_button(dpy, d, gc, &op, "+", theme, false);
                y += 28;
            }
            /* Speed */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Speed: %.2fx", v->speed > 0.0f ? v->speed : 1.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t sm, sp; inspector_layout_row(r, y, &sm, &sp);
                draw_button(dpy, d, gc, &sm, "-", theme, false);
                draw_button(dpy, d, gc, &sp, "+", theme, false);
                y += 28;
            }
            /* Zoom */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Zoom: %.0f%%", (v->zoom > 0.0f ? v->zoom : 1.0f) * 100.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t zm, zp; inspector_layout_row(r, y, &zm, &zp);
                draw_button(dpy, d, gc, &zm, "-", theme, false);
                draw_button(dpy, d, gc, &zp, "+", theme, false);
                y += 28;
            }
            /* Scale X */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Scale X: %.2f", v->scale_x > 0.0f ? v->scale_x : 1.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t sxm, sxp; inspector_layout_row(r, y, &sxm, &sxp);
                draw_button(dpy, d, gc, &sxm, "-", theme, false);
                draw_button(dpy, d, gc, &sxp, "+", theme, false);
                y += 28;
            }
            /* Scale Y */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Scale Y: %.2f", v->scale_y > 0.0f ? v->scale_y : 1.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t sym, syp; inspector_layout_row(r, y, &sym, &syp);
                draw_button(dpy, d, gc, &sym, "-", theme, false);
                draw_button(dpy, d, gc, &syp, "+", theme, false);
                y += 28;
            }
            /* Crop */
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Crop L: %.0f%%", v->crop_l * 100.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t a,b; inspector_layout_row(r, y, &a, &b); draw_button(dpy, d, gc, &a, "-", theme, false); draw_button(dpy, d, gc, &b, "+", theme, false); y += 28;
            }
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Crop R: %.0f%%", v->crop_r * 100.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t a,b; inspector_layout_row(r, y, &a, &b); draw_button(dpy, d, gc, &a, "-", theme, false); draw_button(dpy, d, gc, &b, "+", theme, false); y += 28;
            }
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Crop T: %.0f%%", v->crop_t * 100.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t a,b; inspector_layout_row(r, y, &a, &b); draw_button(dpy, d, gc, &a, "-", theme, false); draw_button(dpy, d, gc, &b, "+", theme, false); y += 28;
            }
            {
                char lbl[64]; snprintf(lbl, sizeof(lbl), "Crop B: %.0f%%", v->crop_b * 100.0f);
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
                gce_rect_t a,b; inspector_layout_row(r, y, &a, &b); draw_button(dpy, d, gc, &a, "-", theme, false); draw_button(dpy, d, gc, &b, "+", theme, false); y += 34;
            }
        }

        if (a) {
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            draw_text(dpy, d, gc, r->x + 12, y, "Audio");
            y += 18;
            char lbl[64]; snprintf(lbl, sizeof(lbl), "Volume: %.0f%%", a->volume * 100.0f);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
            draw_text(dpy, d, gc, r->x + 12, y, lbl);
            gce_rect_t mm, pp; inspector_layout_row(r, y, &mm, &pp);
            draw_button(dpy, d, gc, &mm, "-", theme, false);
            draw_button(dpy, d, gc, &pp, "+", theme, false);
            y += 28;
        }
        if (v || a) {
            const gce_tl_clip_t *primary = gce_ui_timeline_find_clip_const(&app->timeline, app->timeline.selected_clip_id);
            const gce_tl_clip_t *fc = (primary && primary->kind == GCE_TL_CLIP_AUDIO) ? (a ? a : v) : (v ? v : a);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            draw_text(dpy, d, gc, r->x + 12, y, "Fade");
            y += 18;
            char fl[64]; snprintf(fl, sizeof(fl), "Fade In: %.1fs", (double)fc->fade_in_ms / 1000.0);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
            draw_text(dpy, d, gc, r->x + 12, y, fl);
            { gce_rect_t cb = {r->x + 108, y - 14, 58, 18}; draw_button(dpy, d, gc, &cb, fade_color_name(fc->fade_in_color), theme, app->fade_color_picker == 1); }
            gce_rect_t fim, fip; inspector_layout_row(r, y, &fim, &fip);
            draw_button(dpy, d, gc, &fim, "-", theme, false);
            draw_button(dpy, d, gc, &fip, "+", theme, false);
            y += 28;
            char fo[64]; snprintf(fo, sizeof(fo), "Fade Out: %.1fs", (double)fc->fade_out_ms / 1000.0);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
            draw_text(dpy, d, gc, r->x + 12, y, fo);
            { gce_rect_t cb = {r->x + 108, y - 14, 58, 18}; draw_button(dpy, d, gc, &cb, fade_color_name(fc->fade_out_color), theme, app->fade_color_picker == 2); }
            gce_rect_t fom, fop; inspector_layout_row(r, y, &fom, &fop);
            draw_button(dpy, d, gc, &fom, "-", theme, false);
            draw_button(dpy, d, gc, &fop, "+", theme, false);
            y += 28;
        }

        int content_end = y + app->inspector_scroll_y;
        int total_content = content_end - content_top;
        app->inspector_content_h = total_content;
        if (app->inspector_scroll_y < 0) app->inspector_scroll_y = 0;
        if (total_content > content_h && app->inspector_scroll_y > total_content - content_h)
            app->inspector_scroll_y = total_content - content_h;
        if (total_content <= content_h) app->inspector_scroll_y = 0;
        XSetClipMask(dpy, gc, None);
        if (total_content > content_h) {
            int sb_x = r->x + r->w - 8;
            int sb_y = content_top;
            int sb_w = 4;
            int sb_h = content_h;
            XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
            XFillRectangle(dpy, d, gc, sb_x, sb_y, (unsigned)sb_w, (unsigned)sb_h);
            int thumb_h = sb_h * content_h / total_content;
            if (thumb_h < 20) thumb_h = 20;
            int max_scroll = total_content - content_h;
            int scroll = app->inspector_scroll_y;
            int thumb_y = sb_y + (sb_h - thumb_h) * scroll / (max_scroll > 0 ? max_scroll : 1);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            XFillRectangle(dpy, d, gc, sb_x, thumb_y, (unsigned)sb_w, (unsigned)thumb_h);
        }
    } else {
        int content_top = r->y + 70;
        int content_bottom = r->y + r->h - 8;
        int content_h = content_bottom - content_top;
        if (content_h < 20) content_h = 20;
        int y = content_top - app->inspector_scroll_y;
        XRectangle clip = {(short)(r->x + 1), (short)content_top, (unsigned short)(r->w - 2), (unsigned short)content_h};
        XSetClipRectangles(dpy, gc, 0, 0, &clip, 1, Unsorted);
        const gce_tl_clip_t *ev=NULL,*ea=NULL; inspector_get_targets_const(app,&ev,&ea);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
        draw_text(dpy, d, gc, r->x + 12, y, "Chroma Key"); y += 22;
        if (ev) {
            char lbl[96];
            snprintf(lbl, sizeof(lbl), "Enable: %s", ev->chroma_enabled ? "On" : "Off");
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
            { gce_rect_t b = {r->x + r->w - 72, y - 14, 60, 22}; draw_button(dpy, d, gc, &b, ev->chroma_enabled ? "Disable" : "Enable", theme, ev->chroma_enabled); }
            y += 30;
            snprintf(lbl, sizeof(lbl), "Color: #%06X", (unsigned)(ev->chroma_color & 0xFFFFFFu));
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
            { gce_rect_t sw = {r->x + 120, y - 14, 20, 20}; unsigned long sc = (unsigned long)(ev->chroma_color & 0xFFFFFFu); XSetForeground(dpy, gc, sc); XFillRectangle(dpy, d, gc, sw.x, sw.y, (unsigned)sw.w, (unsigned)sw.h); XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb)); XDrawRectangle(dpy, d, gc, sw.x, sw.y, (unsigned)sw.w, (unsigned)sw.h); }
            { gce_rect_t b = {r->x + r->w - 72, y - 14, 60, 22}; draw_button(dpy, d, gc, &b, app->chroma_pick_mode ? "Picking" : "Pick", theme, app->chroma_pick_mode); }
            y += 30;
            snprintf(lbl, sizeof(lbl), "Similarity: %.0f%%", ev->chroma_similarity * 100.0f);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
            { gce_rect_t m,p; inspector_layout_row(r, y, &m, &p); draw_button(dpy, d, gc, &m, "-", theme, false); draw_button(dpy, d, gc, &p, "+", theme, false); }
            y += 28;
            snprintf(lbl, sizeof(lbl), "Blend: %.0f%%", ev->chroma_blend * 100.0f);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, r->x + 12, y, lbl);
            { gce_rect_t m,p; inspector_layout_row(r, y, &m, &p); draw_button(dpy, d, gc, &m, "-", theme, false); draw_button(dpy, d, gc, &p, "+", theme, false); }
            y += 30;
            XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            draw_text(dpy, d, gc, r->x + 12, y, "Pick: click on preview");
        } else {
            XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            draw_text(dpy, d, gc, r->x + 12, y, "Select a video/image clip");
        }
        int content_end = y + app->inspector_scroll_y;
        int total_content = content_end - content_top;
        app->inspector_content_h = total_content;
        if (app->inspector_scroll_y < 0) app->inspector_scroll_y = 0;
        if (total_content > content_h && app->inspector_scroll_y > total_content - content_h)
            app->inspector_scroll_y = total_content - content_h;
        if (total_content <= content_h) app->inspector_scroll_y = 0;
        XSetClipMask(dpy, gc, None);
        if (total_content > content_h) {
            int sb_x = r->x + r->w - 8;
            int sb_y = content_top;
            int sb_w = 4;
            int sb_h = content_h;
            XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
            XFillRectangle(dpy, d, gc, sb_x, sb_y, (unsigned)sb_w, (unsigned)sb_h);
            int thumb_h = sb_h * content_h / total_content;
            if (thumb_h < 20) thumb_h = 20;
            int max_scroll = total_content - content_h;
            int scroll = app->inspector_scroll_y;
            int thumb_y = sb_y + (sb_h - thumb_h) * scroll / (max_scroll > 0 ? max_scroll : 1);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            XFillRectangle(dpy, d, gc, sb_x, thumb_y, (unsigned)sb_w, (unsigned)thumb_h);
        }
    }

    if (app->fade_color_picker != 0) {
        const gce_tl_clip_t *v2=NULL,*a2=NULL; inspector_get_targets_const(app,&v2,&a2);
        const gce_tl_clip_t *fc = v2 ? v2 : a2;
        uint32_t cur = 0;
        if (fc) cur = (app->fade_color_picker == 1) ? fc->fade_in_color : fc->fade_out_color;
        gce_rect_t pr = fade_color_popup_rect(r);
        fill_rect(dpy, d, gc, &pr, theme->panel_alt, fb);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
        XDrawRectangle(dpy, d, gc, pr.x, pr.y, (unsigned)pr.w, (unsigned)pr.h);
        for (int i = 0; i < K_FADE_COLOR_N; ++i) {
            gce_rect_t ir = {pr.x + 4, pr.y + 4 + i * 22, pr.w - 8, 20};
            bool sel = (k_fade_colors[i].color == cur);
            if (sel) { fill_rect(dpy, d, gc, &ir, theme->accent_soft, fb); }
            gce_rect_t sw = {ir.x + 4, ir.y + 3, 14, 14};
            unsigned long sc = (unsigned long)(k_fade_colors[i].color & 0xFFFFFFu);
            XSetForeground(dpy, gc, sc);
            XFillRectangle(dpy, d, gc, sw.x, sw.y, (unsigned)sw.w, (unsigned)sw.h);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
            XDrawRectangle(dpy, d, gc, sw.x, sw.y, (unsigned)sw.w, (unsigned)sw.h);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
            draw_text(dpy, d, gc, ir.x + 24, ir.y + 14, k_fade_colors[i].name);
        }
    }
}

static void draw_audio_meters(Display *dpy, Drawable d, GC gc, const gce_rect_t *r, const gce_ui_app_t *app, const gce_theme_t *theme) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    draw_panel(dpy, d, gc, r, "Audio Meters", theme, fb);

    float mv = app ? app->master_volume : 1.0f;
    bool muted = app ? app->master_muted : false;
    char lbl[64];
    snprintf(lbl, sizeof(lbl), "Master: %s%.0f%%", muted ? "MUTE " : "", mv * 100.0f);
    XSetForeground(dpy, gc, color_pixel(dpy, muted ? "#d35f5f" : theme->text, fb));
    draw_text(dpy, d, gc, r->x + 8, r->y + 38, lbl);

    /* controls */
    gce_rect_t btn_m = {r->x + 8, r->y + 46, 36, 20};
    gce_rect_t btn_d = {r->x + 48, r->y + 46, 24, 20};
    gce_rect_t btn_u = {r->x + 76, r->y + 46, 24, 20};
    draw_button(dpy, d, gc, &btn_m, muted ? "Unmute" : "Mute", theme, muted);
    draw_button(dpy, d, gc, &btn_d, "-", theme, false);
    draw_button(dpy, d, gc, &btn_u, "+", theme, false);

    int meter_x = r->x + 18, meter_y = r->y + 74, meter_w = r->w - 50, meter_h = r->h - 94;
    if (meter_h < 40) return;
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, meter_x, meter_y, meter_w, meter_h);
    const char *dbs[] = {"0", "-6", "-12", "-18", "-24", "-30", "-40"};
    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    for (int i = 0; i < 7; ++i) {
        int yy = meter_y + (meter_h * i) / 6;
        XDrawLine(dpy, d, gc, meter_x, yy, meter_x + meter_w, yy);
        draw_text(dpy, d, gc, meter_x + meter_w + 4, yy + 4, dbs[i]);
    }
    float norm = mv / 2.0f; if (norm < 0.0f) norm = 0.0f; if (norm > 1.0f) norm = 1.0f;
    int fill_h = (int)((float)(meter_h - 2) * norm);
    int lvl_y = meter_y + meter_h - 1 - fill_h;
    if (fill_h > 0) {
        XSetForeground(dpy, gc, color_pixel(dpy, muted ? theme->muted_text : theme->accent, fb));
        XFillRectangle(dpy, d, gc, meter_x + 2, lvl_y, (unsigned)(meter_w - 3), (unsigned)fill_h);
    }
}

typedef struct {
    gce_preview_t *pv;
    const gce_project_t *proj;
} gce_wave_ctx_t;

static bool timeline_wave_cb(void *ctx, int asset_id, int64_t src_ms, int64_t dur_ms, int bins, float *out_min, float *out_max) {
    gce_wave_ctx_t *w = (gce_wave_ctx_t *)ctx;
    if (!w || !w->pv || !w->proj) return false;
    const gce_asset_t *as = NULL;
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
        if (w->proj->assets[i].used && w->proj->assets[i].id == asset_id) { as = &w->proj->assets[i]; break; }
    }
    if (!as || !as->path[0]) return false;
    return gce_preview_get_waveform(w->pv, asset_id, as->path, src_ms, dur_ms, bins, out_min, out_max);
}

static void draw_timeline_panel(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, gce_ui_app_t *app, gce_preview_t *pv, const gce_theme_t *theme) {
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    draw_panel(dpy, d, gc, &l->timeline_panel, "Timeline", theme, fb);
    app->timeline.playhead_ms = app->current_time_ms;
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    gce_wave_ctx_t wctx = {pv, &app->project};
    gce_ui_timeline_draw(dpy, d, gc, &app->timeline, theme, timeline_wave_cb, &wctx);
    draw_audio_meters(dpy, d, gc, &l->audio_meters, app, theme);
}

static void draw_settings_panel(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, const gce_ui_app_t *app, const gce_theme_t *theme) {
    if (!app->settings_open) return;
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    const gce_rect_t *p = &l->settings_panel;
    fill_rect(dpy, d, gc, p, theme->panel_alt, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
    XDrawRectangle(dpy, d, gc, p->x, p->y, p->w, p->h);
    XDrawLine(dpy, d, gc, p->x, p->y + 30, p->x + p->w, p->y + 30);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
    draw_text(dpy, d, gc, p->x + 10, p->y + 20, gnuchan_lang_t("ve_settings"));
    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    draw_text(dpy, d, gc, p->x + 10, p->y + 46, "Theme is controlled by GnuChanSettings (ThemeColor).");

    /* Canvas/output aspect ratio */
    int section_top = p->y + 56;
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawLine(dpy, d, gc, p->x + 8, section_top + 4, p->x + p->w - 8, section_top + 4);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    draw_text(dpy, d, gc, p->x + 10, section_top + 18, "Output Canvas (Aspect Ratio)");
    const gce_canvas_opt_t *copts = gce_canvas_options();
    for (int i = 0; i < GCE_CANVAS_COUNT; ++i) {
        gce_rect_t item; settings_canvas_item_rect(p, i, &item);
        bool selected = (i == (int)app->canvas_ratio);
        fill_rect(dpy, d, gc, &item, selected ? theme->accent : theme->panel, fb);
        XSetForeground(dpy, gc, color_pixel(dpy, selected ? theme->accent : theme->border, fb));
        XDrawRectangle(dpy, d, gc, item.x, item.y, item.w, item.h);
        XSetForeground(dpy, gc, color_pixel(dpy, selected ? theme->bg : theme->text, fb));
        draw_text(dpy, d, gc, item.x + 8, item.y + 15, copts[i].label);
    }

    /* Resolution presets for selected aspect ratio */
    int canvas_bottom = p->y + 36 + 26 + GCE_CANVAS_COUNT * 24;
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawLine(dpy, d, gc, p->x + 8, canvas_bottom + 4, p->x + p->w - 8, canvas_bottom + 4);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    draw_text(dpy, d, gc, p->x + 10, canvas_bottom + 18, "Output Resolution");
    int rcount = 0;
    const gce_res_preset_t *rpresets = canvas_resolution_presets(app->canvas_ratio, &rcount);
    int res_sel = app->canvas_res_index;
    if (res_sel < 0) res_sel = 0;
    if (rcount > 0 && res_sel >= rcount) res_sel = rcount - 1;
    for (int i = 0; i < rcount; ++i) {
        gce_rect_t item; settings_res_item_rect(p, i, &item);
        bool selected = (i == res_sel);
        fill_rect(dpy, d, gc, &item, selected ? theme->accent : theme->panel, fb);
        XSetForeground(dpy, gc, color_pixel(dpy, selected ? theme->accent : theme->border, fb));
        XDrawRectangle(dpy, d, gc, item.x, item.y, item.w, item.h);
        XSetForeground(dpy, gc, color_pixel(dpy, selected ? theme->bg : theme->text, fb));
        draw_text(dpy, d, gc, item.x + 8, item.y + 14, rpresets[i].label);
    }
}

static bool has_suffix_nocase(const char *name, const char *suf) {
    if (!name || !suf) return false;
    size_t n = strlen(name), e = strlen(suf);
    if (e > n) return false;
    const char *p = name + (n - e);
    for (size_t j = 0; j < e; ++j) {
        char a = (char)tolower((unsigned char)p[j]);
        char b = (char)tolower((unsigned char)suf[j]);
        if (a != b) return false;
    }
    return true;
}

static bool browser_ext_media(const char *name) {
    const char *exts[] = {".mp4",".mov",".mkv",".avi",".webm",".mxf",".png",".jpg",".jpeg",".bmp",".gif",".tif",".tiff",".webp",".wav",".mp3",".aac",".flac",".ogg",".m4a",NULL};
    for (int i = 0; exts[i]; ++i) {
        if (has_suffix_nocase(name, exts[i])) return true;
    }
    return false;
}

static bool browser_ext_gceproj(const char *name) {
    return has_suffix_nocase(name, ".gceproj");
}

static bool prompt_is_browser(gce_prompt_mode_t m) {
    return m == GCE_PROMPT_IMPORT_MEDIA || m == GCE_PROMPT_NEW_PROJECT ||
           m == GCE_PROMPT_SAVE_PROJECT || m == GCE_PROMPT_EXPORT_PROJECT || m == GCE_PROMPT_LOAD_PROJECT;
}

static bool prompt_is_project_picker(gce_prompt_mode_t m) {
    return m == GCE_PROMPT_NEW_PROJECT || m == GCE_PROMPT_SAVE_PROJECT ||
           m == GCE_PROMPT_LOAD_PROJECT;
}

static bool prompt_is_save_picker(gce_prompt_mode_t m) {
    return m == GCE_PROMPT_NEW_PROJECT || m == GCE_PROMPT_SAVE_PROJECT || m == GCE_PROMPT_EXPORT_PROJECT;
}

static int browser_cmp(const void *a, const void *b) {
    const gce_browser_entry_t *ea = (const gce_browser_entry_t *)a;
    const gce_browser_entry_t *eb = (const gce_browser_entry_t *)b;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    return strcasecmp(ea->name, eb->name);
}

static void browser_clear_selection(gce_ui_app_t *app) {
    for (int i = 0; i < app->browser_count; ++i) app->browser_entries[i].selected = false;
}

static void browser_load_dir(gce_ui_app_t *app, const char *dir) {
    if (!app) return;
    if (!dir || !dir[0]) dir = ".";
    char ndir[GCE_MAX_PATH];
    snprintf(ndir, sizeof(ndir), "%s", dir);
    DIR *d = opendir(ndir);
    if (!d) return;

    app->browser_count = 0;
    app->browser_selected = 0;
    app->browser_scroll = 0;
    snprintf(app->browser_dir, sizeof(app->browser_dir), "%s", ndir);

    if (strcmp(app->browser_dir, "/") != 0 && app->browser_count < GCE_MAX_BROWSER_ENTRIES) {
        gce_browser_entry_t *up = &app->browser_entries[app->browser_count++];
        snprintf(up->name, sizeof(up->name), "..");
        up->is_dir = true;
        up->is_media = false;
        up->selected = false;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL && app->browser_count < GCE_MAX_BROWSER_ENTRIES) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!app->browser_show_hidden && de->d_name[0] == '.') continue;
        char full[GCE_MAX_PATH];
        snprintf(full, sizeof(full), "%.800s/%.200s", app->browser_dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        bool is_file = false;
        if (!is_dir && S_ISREG(st.st_mode)) {
            if (prompt_is_project_picker(app->prompt_mode)) is_file = browser_ext_gceproj(de->d_name);
            else is_file = browser_ext_media(de->d_name);
        }
        if (!is_dir && !is_file) continue;
        gce_browser_entry_t *e = &app->browser_entries[app->browser_count++];
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        e->is_dir = is_dir;
        e->is_media = is_file; /* selectable file in this browser mode */
        e->selected = false;
    }
    closedir(d);
    if (app->browser_count > 1) {
        /* keep ".." at top if present */
        int start = (app->browser_count > 0 && strcmp(app->browser_entries[0].name, "..") == 0) ? 1 : 0;
        if (app->browser_count - start > 1)
            qsort(app->browser_entries + start, (size_t)(app->browser_count - start), sizeof(app->browser_entries[0]), browser_cmp);
    }
}

static void browser_get_geom(const gce_ui_layout_t *l, gce_rect_t *panel, gce_rect_t *list) {
    gce_rect_t p = {l->header.x, l->header.y + l->header.h + 8, l->win_w - 12, l->win_h - (l->header.y + l->header.h + 16)};
    if (p.w < 400) p.w = 400;
    if (p.h < 240) p.h = 240;
    if (panel) *panel = p;
    if (list) {
        *list = (gce_rect_t){p.x + 12, p.y + 70, p.w - 24, p.h - 110};
        if (list->h < 20) list->h = 20;
    }
}

static void path_display(const char *path, char *out, size_t outsz) {
    const char *home = getenv("HOME");
    if (home && home[0]) {
        size_t hl = strlen(home);
        if (strncmp(path, home, hl) == 0 && (path[hl] == '\0' || path[hl] == '/')) {
            if (path[hl] == '\0') snprintf(out, outsz, "~");
            else snprintf(out, outsz, "~%s", path + hl);
            return;
        }
    }
    snprintf(out, outsz, "%s", path ? path : "");
}

static void default_project_path(const gce_ui_app_t *app, char *out, size_t outsz) {
    const char *home = getenv("HOME");
    const char *name = (app && app->project.name[0]) ? app->project.name : "Untitled Project";
    char safe[GCE_MAX_NAME];
    size_t j = 0;
    for (size_t i = 0; name[i] && j + 1 < sizeof(safe); ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c == '/' || c == '\\' || c < 32) safe[j++] = '_';
        else safe[j++] = (char)c;
    }
    safe[j] = '\0';
    if (!safe[0]) snprintf(safe, sizeof(safe), "Untitled Project");
    if (home && home[0]) snprintf(out, outsz, "%s/%s.gceproj", home, safe);
    else snprintf(out, outsz, "%s.gceproj", safe);
}

static void browser_path_join(char *out, size_t outsz, const char *dir, const char *name) {
    if (strcmp(dir, "/") == 0) snprintf(out, outsz, "/%.255s", name);
    else snprintf(out, outsz, "%.800s/%.200s", dir, name);
}

static void path_split_dir_base(const char *path, char *dir, size_t dirsz, char *base, size_t basesz) {
    if (dir && dirsz) dir[0] = '\0';
    if (base && basesz) base[0] = '\0';
    if (!path || !path[0]) return;
    const char *slash = strrchr(path, '/');
    if (!slash) {
        if (base && basesz) snprintf(base, basesz, "%s", path);
        return;
    }
    if (dir && dirsz) {
        size_t len = (size_t)(slash - path);
        if (len == 0) { dir[0] = '/'; dir[1] = '\0'; }
        else {
            if (len >= dirsz) len = dirsz - 1;
            memcpy(dir, path, len);
            dir[len] = '\0';
        }
    }
    if (base && basesz) snprintf(base, basesz, "%s", slash + 1);
}

static void ensure_gceproj_ext(char *name, size_t sz) {
    if (!name || !name[0] || sz == 0) return;
    if (browser_ext_gceproj(name)) return;
    size_t len = strlen(name);
    const char *ext = ".gceproj";
    size_t el = strlen(ext);
    if (len + el + 1 > sz) return;
    memcpy(name + len, ext, el + 1);
}

static void draw_prompt(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, const gce_ui_app_t *app, const gce_theme_t *theme) {
    if (!app->prompt_open) return;
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));

    if (prompt_is_browser(app->prompt_mode)) {
        gce_rect_t p, list;
        browser_get_geom(l, &p, &list);

        bool is_save = prompt_is_save_picker(app->prompt_mode);
        bool is_import = (app->prompt_mode == GCE_PROMPT_IMPORT_MEDIA);
        bool is_load = (app->prompt_mode == GCE_PROMPT_LOAD_PROJECT);

        if (is_save) {
            /* reserve space for filename input + help */
            list.h -= 44;
            if (list.h < 40) list.h = 40;
        }

        fill_rect(dpy, d, gc, &p, theme->panel_alt, fb);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
        XDrawRectangle(dpy, d, gc, p.x, p.y, p.w, p.h);
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));

        const char *title = "Browse";
        if (is_import) title = "Import Media";
        else if (app->prompt_mode == GCE_PROMPT_NEW_PROJECT) title = "New Project - Choose Folder & File Name";
        else if (app->prompt_mode == GCE_PROMPT_SAVE_PROJECT) title = "Save Project (.gceproj)";
        else if (app->prompt_mode == GCE_PROMPT_EXPORT_PROJECT) title = "Export MP4";
        else if (is_load) title = "Open Project (.gceproj)";
        draw_text(dpy, d, gc, p.x + 12, p.y + 20, title);

        XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
        char dispdir[GCE_MAX_PATH];
        char dline[GCE_MAX_PATH + 40];
        path_display(app->browser_dir, dispdir, sizeof(dispdir));
        snprintf(dline, sizeof(dline), "Folder: %.140s", dispdir);
        draw_text(dpy, d, gc, p.x + 12, p.y + 40, dline);

        char instr[512];
        const char *hstate = app->browser_show_hidden ? "on" : "off";
        if (is_import)
            snprintf(instr, sizeof(instr), "Click: open/select  Ctrl+Click: multi  Enter: import  Backspace: up  F: folder  Ctrl+H: hidden %s  Esc: cancel", hstate);
        else if (is_load)
            snprintf(instr, sizeof(instr), "Click/Enter: open or load .gceproj  Backspace/Left: up  Ctrl+H: hidden %s  Esc: cancel", hstate);
        else if (app->prompt_mode == GCE_PROMPT_NEW_PROJECT)
            snprintf(instr, sizeof(instr), "Choose folder, type name  Enter: create .gceproj  Left: up  Ctrl+H: hidden %s  Esc: cancel", hstate);
        else
            if (app->prompt_mode == GCE_PROMPT_EXPORT_PROJECT)
                snprintf(instr, sizeof(instr), "Choose folder, type name  Enter: export .mp4  Left: up  Ctrl+H: hidden %s  Esc: cancel", hstate);
            else
                snprintf(instr, sizeof(instr), "Choose folder, type name  Enter: save .gceproj  Left: up  Ctrl+H: hidden %s  Esc: cancel", hstate);
        draw_text(dpy, d, gc, p.x + 12, p.y + 58, instr);

        XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
        XDrawRectangle(dpy, d, gc, list.x, list.y, list.w, list.h);

        int line_h = 18;
        int visible = list.h / line_h;
        if (visible < 1) visible = 1;
        int start = app->browser_scroll;
        if (start < 0) start = 0;
        int max_start = app->browser_count - visible;
        if (max_start < 0) max_start = 0;
        if (start > max_start) start = max_start;
        ((gce_ui_app_t *)app)->browser_scroll = start;

        XRectangle clip = {(short)list.x, (short)list.y, (unsigned short)list.w, (unsigned short)list.h};
        XSetClipRectangles(dpy, gc, 0, 0, &clip, 1, Unsorted);

        for (int i = 0; i < visible && (start + i) < app->browser_count; ++i) {
            int idx = start + i;
            const gce_browser_entry_t *e = &app->browser_entries[idx];
            int y = list.y + 14 + i * line_h;
            bool cursor = (idx == app->browser_selected);
            bool multi = e->selected;
            if (cursor || multi) {
                gce_rect_t hl = {list.x + 2, y - 12, list.w - 4, 16};
                fill_rect(dpy, d, gc, &hl, cursor ? theme->accent : theme->accent_soft, fb);
                XSetForeground(dpy, gc, color_pixel(dpy, cursor ? theme->bg : theme->text, fb));
            } else {
                XSetForeground(dpy, gc, color_pixel(dpy, e->is_dir ? theme->text : theme->muted_text, fb));
            }
            char mark[4] = "   ";
            if (e->selected) { mark[0] = '['; mark[1] = 'x'; mark[2] = ']'; }
            const char *ftag = e->is_dir ? "[DIR]" : (is_import ? "[MED]" : "[PRJ]");
            char line[GCE_BROWSER_NAME + 16];
            snprintf(line, sizeof(line), "%s %s %s", mark, ftag, e->name);
            draw_text(dpy, d, gc, list.x + 6, y, line);
        }
        XSetClipMask(dpy, gc, None);

        if (is_save) {
            gce_rect_t input = {p.x + 12, list.y + list.h + 24, p.w - 24, 26};
            XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            draw_text(dpy, d, gc, input.x, input.y - 6, "File name:");
            fill_rect(dpy, d, gc, &input, theme->panel, fb);
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            XDrawRectangle(dpy, d, gc, input.x, input.y, input.w, input.h);
            /* text with caret + selection */
            int cursor = app->prompt_cursor; if (cursor < 0) cursor = 0; if (cursor > app->prompt_len) cursor = app->prompt_len;
            int anch = app->prompt_sel_anchor;
            int sel_a = (anch >= 0) ? (anch < cursor ? anch : cursor) : cursor;
            int sel_b = (anch >= 0) ? (anch > cursor ? anch : cursor) : cursor;
            bool has_sel = (anch >= 0 && sel_a != sel_b);
            if (app->prompt_len == 0) {
                XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
                draw_text(dpy, d, gc, input.x + 8, input.y + 17, "Type file name...");
            } else {
                char s1[GCE_MAX_PATH+1], s2[GCE_MAX_PATH+1], s3[GCE_MAX_PATH+1];
                snprintf(s1,sizeof(s1),"%.*s", sel_a, app->prompt_buf);
                snprintf(s2,sizeof(s2),"%.*s", has_sel ? (sel_b-sel_a) : 0, app->prompt_buf + sel_a);
                snprintf(s3,sizeof(s3),"%s", app->prompt_buf + sel_b);
                int w1=0,h1=0,w2=0,h2=0; ui_text_extents(dpy,gc,s1,&w1,&h1); ui_text_extents(dpy,gc,s2,&w2,&h2);
                if (has_sel) {
                    gce_rect_t hl = {input.x + 8 + w1, input.y + 4, w2, input.h - 8};
                    fill_rect(dpy, d, gc, &hl, theme->accent_soft, fb);
                }
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, input.x + 8, input.y + 17, s1);
                if (has_sel) { XSetForeground(dpy, gc, color_pixel(dpy, theme->bg, fb)); draw_text(dpy, d, gc, input.x + 8 + w1, input.y + 17, s2); }
                XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
                draw_text(dpy, d, gc, input.x + 8 + w1 + w2, input.y + 17, s3);
            }
            int tw = 0, th = 0;
            { char before[GCE_MAX_PATH+1]; snprintf(before,sizeof(before),"%.*s", cursor, app->prompt_buf); ui_text_extents(dpy, gc, before, &tw, &th); }
            bool blink = ((now_ms() / 500) % 2) == 0;
            if (blink) { XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb)); XDrawLine(dpy, d, gc, input.x + 8 + tw, input.y + 4, input.x + 8 + tw, input.y + input.h - 4); }
            XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            if (app->prompt_mode == GCE_PROMPT_NEW_PROJECT)
                draw_text(dpy, d, gc, p.x + 12, p.y + p.h - 10, "Enter: create | Up: parent dir | Left/Right/Home/End | Esc: cancel");
            else if (app->prompt_mode == GCE_PROMPT_SAVE_PROJECT)
                draw_text(dpy, d, gc, p.x + 12, p.y + p.h - 10, "Enter: save | Up: parent dir | Left/Right/Home/End | Esc: cancel");
            else
                draw_text(dpy, d, gc, p.x + 12, p.y + p.h - 10, "Enter: export | Up: parent dir | Left/Right/Home/End | Esc: cancel");
        } else {
            XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
            if (is_import)
                draw_text(dpy, d, gc, p.x + 12, p.y + p.h - 16, "Tip: Ctrl+Click to select multiple files, then Enter to import. F imports current folder.");
            else
                draw_text(dpy, d, gc, p.x + 12, p.y + p.h - 16, "Select a .gceproj file and press Enter to open it.");
        }
        return;
    }

    const gce_rect_t *p = &l->prompt_panel;
    fill_rect(dpy, d, gc, p, theme->panel_alt, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
    XDrawRectangle(dpy, d, gc, p->x, p->y, p->w, p->h);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
    draw_text(dpy, d, gc, p->x + 12, p->y + 24, app->prompt_label);
    gce_rect_t input = {p->x + 12, p->y + 38, p->w - 24, 26};
    fill_rect(dpy, d, gc, &input, theme->panel, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
    XDrawRectangle(dpy, d, gc, input.x, input.y, input.w, input.h);
    int cursor = app->prompt_cursor; if (cursor < 0) cursor = 0; if (cursor > app->prompt_len) cursor = app->prompt_len;
    int anch = app->prompt_sel_anchor;
    int sel_a = (anch >= 0) ? (anch < cursor ? anch : cursor) : cursor;
    int sel_b = (anch >= 0) ? (anch > cursor ? anch : cursor) : cursor;
    bool has_sel = (anch >= 0 && sel_a != sel_b);
    if (app->prompt_len == 0) {
        XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
        draw_text(dpy, d, gc, input.x + 8, input.y + 17, "Type here...");
    } else {
        char s1[GCE_MAX_PATH+1], s2[GCE_MAX_PATH+1], s3[GCE_MAX_PATH+1];
        snprintf(s1,sizeof(s1),"%.*s", sel_a, app->prompt_buf);
        snprintf(s2,sizeof(s2),"%.*s", has_sel ? (sel_b-sel_a) : 0, app->prompt_buf + sel_a);
        snprintf(s3,sizeof(s3),"%s", app->prompt_buf + sel_b);
        int w1=0,h1=0,w2=0,h2=0; ui_text_extents(dpy,gc,s1,&w1,&h1); ui_text_extents(dpy,gc,s2,&w2,&h2);
        if (has_sel) { gce_rect_t hl = {input.x + 8 + w1, input.y + 4, w2, input.h - 8}; fill_rect(dpy, d, gc, &hl, theme->accent_soft, fb); }
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, input.x + 8, input.y + 17, s1);
        if (has_sel) { XSetForeground(dpy, gc, color_pixel(dpy, theme->bg, fb)); draw_text(dpy, d, gc, input.x + 8 + w1, input.y + 17, s2); }
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb)); draw_text(dpy, d, gc, input.x + 8 + w1 + w2, input.y + 17, s3);
    }
    int tw = 0, th = 0; { char before[GCE_MAX_PATH+1]; snprintf(before,sizeof(before),"%.*s", cursor, app->prompt_buf); ui_text_extents(dpy, gc, before, &tw, &th); }
    bool blink = ((now_ms() / 500) % 2) == 0;
    if (blink) { XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb)); XDrawLine(dpy, d, gc, input.x + 8 + tw, input.y + 4, input.x + 8 + tw, input.y + input.h - 4); }
    XSetForeground(dpy, gc, color_pixel(dpy, theme->muted_text, fb));
    draw_text(dpy, d, gc, p->x + 12, p->y + 86, "Enter: Confirm | Left/Right/Home/End | Esc: Cancel");
}

static int settings_canvas_item_at(const gce_ui_layout_t *l, const gce_ui_app_t *app, int mx, int my) {
    if (!app->settings_open) return -1;
    const gce_rect_t *p = &l->settings_panel;
    if (!gce_rect_contains(p, mx, my)) return -1;
    for (int i = 0; i < GCE_CANVAS_COUNT; ++i) {
        gce_rect_t item; settings_canvas_item_rect(p, i, &item);
        if (gce_rect_contains(&item, mx, my)) return i;
    }
    return -1;
}

static int settings_res_item_at(const gce_ui_layout_t *l, const gce_ui_app_t *app, int mx, int my) {
    if (!app->settings_open) return -1;
    const gce_rect_t *p = &l->settings_panel;
    if (!gce_rect_contains(p, mx, my)) return -1;
    int count = 0;
    canvas_resolution_presets(app->canvas_ratio, &count);
    for (int i = 0; i < count; ++i) {
        gce_rect_t item; settings_res_item_rect(p, i, &item);
        if (gce_rect_contains(&item, mx, my)) return i;
    }
    return -1;
}

static void draw_drag_overlay(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, const gce_ui_app_t *app, const gce_theme_t *theme,
                               bool drag_active, int drag_asset_id, int mx, int my) {
    if (!drag_active || drag_asset_id < 0) return;
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    const gce_asset_t *asset = NULL;
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
        if (app->project.assets[i].used && app->project.assets[i].id == drag_asset_id) { asset = &app->project.assets[i]; break; }
    }
    /* timeline drop preview */
    if (gce_rect_contains(&l->timeline_tracks, mx, my)) {
        int li = gce_ui_timeline_layer_at_y(&app->timeline, my);
        if (li >= 0) {
            int tracks_y = app->timeline.y + 22;
            int lh = (app->timeline.layers[li].kind == GCE_TL_LAYER_AV) ? 64 : 38;
            /* compute y by walking layers */
            int ry = tracks_y - app->timeline.scroll_y_px;
            for (int i = 0; i < li; ++i) ry += (app->timeline.layers[i].kind == GCE_TL_LAYER_AV) ? 64 : 38;
            gce_rect_t hl = {l->timeline_tracks.x, ry, l->timeline_tracks.w, lh};
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent_soft, fb));
            /* outline highlight */
            XDrawRectangle(dpy, d, gc, hl.x, hl.y, hl.w, hl.h);
            XDrawRectangle(dpy, d, gc, hl.x + 1, hl.y + 1, hl.w - 2, hl.h - 2);
            int64_t drop_ms = gce_ui_timeline_ms_from_x(&app->timeline, mx);
            int64_t ghost_dur = (asset && asset->duration_ms > 0) ? asset->duration_ms : 60000;
            int dx = gce_ui_timeline_x_from_ms(&app->timeline, drop_ms);
            int dx2 = gce_ui_timeline_x_from_ms(&app->timeline, drop_ms + ghost_dur);
            if (dx2 <= dx) dx2 = dx + 40;
            if (dx < l->timeline_tracks.x) dx = l->timeline_tracks.x;
            if (dx2 > l->timeline_tracks.x + l->timeline_tracks.w) dx2 = l->timeline_tracks.x + l->timeline_tracks.w;
            XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
            XDrawRectangle(dpy, d, gc, dx, ry + 4, dx2 - dx, lh - 8);
        }
    }
    /* floating label */
    const char *name = asset ? asset->name : "asset";
    char label[220];
    snprintf(label, sizeof(label), "Drop: %.120s", name);
    int tw = (int)strlen(label) * 6 + 16;
    if (tw < 120) tw = 120;
    gce_rect_t tip = {mx + 14, my + 14, tw, 22};
    if (tip.x + tip.w > l->win_w - 4) tip.x = mx - tip.w - 8;
    if (tip.y + tip.h > l->win_h - 4) tip.y = my - tip.h - 8;
    fill_rect(dpy, d, gc, &tip, theme->panel_alt, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
    XDrawRectangle(dpy, d, gc, tip.x, tip.y, tip.w, tip.h);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
    draw_text(dpy, d, gc, tip.x + 6, tip.y + 15, label);
}

typedef struct { const char *label; int action; } ctx_item_t;
/* actions: 1 add av track, 2 add v, 3 add a, 4 delete track, 10 delete clip, 20 delete asset */

static int ctx_menu_items(const gce_ui_app_t *app, ctx_item_t *out, int max) {
    int n = 0;
    if (!app || !out || max <= 0) return 0;
    if (app->ctx_menu_type == GCE_CTX_TIMELINE_TRACK) {
        if (n < max) out[n++] = (ctx_item_t){"Add Video & Audio Track", 1};
        if (n < max) out[n++] = (ctx_item_t){"Add Video Track", 2};
        if (n < max) out[n++] = (ctx_item_t){"Add Audio Track", 3};
        if (app->ctx_target_layer >= 0 && n < max) out[n++] = (ctx_item_t){"Delete Gap at Playhead", 6};
        if (app->ctx_target_layer >= 0 && n < max) out[n++] = (ctx_item_t){"Delete Selected Track", 4};
    } else if (app->ctx_menu_type == GCE_CTX_TIMELINE_CLIP) {
        int sel_count = 0, linked_sel = 0;
        for (int i = 0; i < app->timeline.clip_count; ++i) {
            if (app->timeline.clips[i].selected) {
                sel_count++;
                if (app->timeline.clips[i].link_group_id > 0) linked_sel++;
            }
        }
        if (sel_count >= 2 && n < max) out[n++] = (ctx_item_t){"Link", 12};
        if (linked_sel > 0 && n < max) out[n++] = (ctx_item_t){"Unlink", 11};
        if (n < max) out[n++] = (ctx_item_t){"Delete Clip", 10};
    } else if (app->ctx_menu_type == GCE_CTX_PROJECT_ASSET) {
        if (n < max) out[n++] = (ctx_item_t){"Delete Media", 20};
    }
    return n;
}

static void ctx_menu_rects(const gce_ui_app_t *app, int *out_x, int *out_y, int *out_w, int *out_h, int *item_h_out) {
    ctx_item_t items[8];
    int n = ctx_menu_items(app, items, 8);
    int item_h = 24;
    int pad = 6;
    int w = 220;
    for (int i = 0; i < n; ++i) {
        int tw = (int)strlen(items[i].label) * 7 + 20;
        if (tw > w) w = tw;
    }
    if (n <= 0) { w = 0; }
    int h = n > 0 ? (pad * 2 + n * item_h) : 0;
    int x = app ? app->ctx_menu_x : 0;
    int y = app ? app->ctx_menu_y : 0;
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (item_h_out) *item_h_out = item_h;
}

static int ctx_menu_item_at(const gce_ui_app_t *app, int mx, int my) {
    if (!app || app->ctx_menu_type == GCE_CTX_NONE) return -1;
    int x,y,w,h,item_h; ctx_menu_rects(app,&x,&y,&w,&h,&item_h);
    if (w <= 0 || h <= 0) return -1;
    if (mx < x || mx >= x + w || my < y || my >= y + h) return -1;
    int pad = 6;
    int rel = my - y - pad;
    if (rel < 0) return -1;
    int idx = rel / item_h;
    ctx_item_t items[8]; int n = ctx_menu_items(app, items, 8);
    if (idx < 0 || idx >= n) return -1;
    return idx;
}

static void draw_ctx_menu(Display *dpy, Drawable d, GC gc, const gce_ui_layout_t *l, const gce_ui_app_t *app, const gce_theme_t *theme) {
    (void)l;
    if (!app || app->ctx_menu_type == GCE_CTX_NONE) return;
    unsigned long fb = WhitePixel(dpy, DefaultScreen(dpy));
    ctx_item_t items[8];
    int n = ctx_menu_items(app, items, 8);
    if (n <= 0) return;
    int x,y,w,h,item_h; ctx_menu_rects(app,&x,&y,&w,&h,&item_h);
    int pad = 6;
    gce_rect_t panel = {x, y, w, h};
    fill_rect(dpy, d, gc, &panel, theme->panel_alt, fb);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->border, fb));
    XDrawRectangle(dpy, d, gc, x, y, w, h);
    XSetForeground(dpy, gc, color_pixel(dpy, theme->accent, fb));
    XDrawRectangle(dpy, d, gc, x + 1, y + 1, w - 2, h - 2);
    for (int i = 0; i < n; ++i) {
        int iy = y + pad + i * item_h;
        gce_rect_t ir = {x + 3, iy, w - 6, item_h - 2};
        /* simple static menu (no hover state tracked) */
        XSetForeground(dpy, gc, color_pixel(dpy, theme->text, fb));
        draw_text(dpy, d, gc, ir.x + 8, ir.y + 16, items[i].label);
    }
}

static void ctx_menu_execute(gce_ui_app_t *app, int item_idx) {
    if (!app || app->ctx_menu_type == GCE_CTX_NONE) return;
    ctx_item_t items[8];
    int n = ctx_menu_items(app, items, 8);
    if (item_idx < 0 || item_idx >= n) return;
    int action = items[item_idx].action;
    if (action == 1) {
        undo_push(app);
        int idx = gce_ui_timeline_add_layer_ex(&app->timeline, GCE_TL_LAYER_AV);
        if (idx >= 0) { app->timeline.selected_layer_index = idx; snprintf(app->status_msg, sizeof(app->status_msg), "Added track: %s", app->timeline.layers[idx].name); }
    } else if (action == 2) {
        undo_push(app);
        int idx = gce_ui_timeline_add_layer_ex(&app->timeline, GCE_TL_LAYER_VIDEO);
        if (idx >= 0) { app->timeline.selected_layer_index = idx; snprintf(app->status_msg, sizeof(app->status_msg), "Added track: %s", app->timeline.layers[idx].name); }
    } else if (action == 3) {
        undo_push(app);
        int idx = gce_ui_timeline_add_layer_ex(&app->timeline, GCE_TL_LAYER_AUDIO);
        if (idx >= 0) { app->timeline.selected_layer_index = idx; snprintf(app->status_msg, sizeof(app->status_msg), "Added track: %s", app->timeline.layers[idx].name); }
    } else if (action == 4) {
        if (app->ctx_target_layer >= 0 && app->ctx_target_layer < app->timeline.layer_count) {
            undo_push(app);
            gce_ui_timeline_delete_layer(&app->timeline, app->ctx_target_layer);
            snprintf(app->status_msg, sizeof(app->status_msg), "Track deleted");
        }
    } else if (action == 6) {
        int li = app->ctx_target_layer;
        if (li < 0) li = app->timeline.selected_layer_index;
        if (li >= 0 && li < app->timeline.layer_count) {
            undo_push(app);
            int moved = gce_ui_timeline_delete_gap_at(&app->timeline, li, app->current_time_ms);
            if (moved > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Gap closed on track %d (%d clip(s) shifted)", li + 1, moved);
            else snprintf(app->status_msg, sizeof(app->status_msg), "No gap at playhead on this track");
        } else {
            snprintf(app->status_msg, sizeof(app->status_msg), "Select a track first");
        }
    } else if (action == 10) {
        if (app->ctx_target_clip_id >= 0) {
            int sel_ids[128]; int sel_n = 0;
            bool target_selected = false;
            for (int i = 0; i < app->timeline.clip_count && sel_n < 128; ++i) {
                if (app->timeline.clips[i].selected) {
                    sel_ids[sel_n++] = app->timeline.clips[i].id;
                    if (app->timeline.clips[i].id == app->ctx_target_clip_id) target_selected = true;
                }
            }
            if (!target_selected || sel_n == 0) { sel_n = 0; sel_ids[sel_n++] = app->ctx_target_clip_id; }
            undo_push(app);
            int removed = 0;
            for (int i = 0; i < sel_n; ++i) {
                if (gce_ui_timeline_find_clip(&app->timeline, sel_ids[i])) {
                    gce_ui_timeline_delete_clip(&app->timeline, sel_ids[i]);
                    removed++;
                }
            }
            if (removed > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Deleted %d clip component(s)", removed);
            else { undo_pop(app); snprintf(app->status_msg, sizeof(app->status_msg), "Nothing to delete"); }
        }
    } else if (action == 11) {
        undo_push(app);
        int unlinked = gce_ui_timeline_unlink_selected(&app->timeline);
        if (unlinked > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Unlinked %d clip component(s)", unlinked);
        else snprintf(app->status_msg, sizeof(app->status_msg), "Nothing to unlink");
    } else if (action == 12) {
        undo_push(app);
        int linked = gce_ui_timeline_link_selected(&app->timeline);
        if (linked > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Linked %d clip component(s)", linked);
        else snprintf(app->status_msg, sizeof(app->status_msg), "Select at least 2 clips to link (Ctrl+Click)");
    } else if (action == 20) {
        if (app->ctx_target_asset_id >= 0) {
            int sel_ids[GCE_MAX_ASSETS]; int sel_n = 0;
            bool target_selected = false;
            for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
                if (!app->project.assets[i].used || !app->project.assets[i].selected) continue;
                sel_ids[sel_n++] = app->project.assets[i].id;
                if (app->project.assets[i].id == app->ctx_target_asset_id) target_selected = true;
            }
            if (!target_selected || sel_n == 0) { sel_n = 0; sel_ids[sel_n++] = app->ctx_target_asset_id; }
            undo_push(app);
            for (int i = 0; i < sel_n; ++i) {
                gce_ui_timeline_remove_asset_refs(&app->timeline, sel_ids[i]);
                gce_project_remove_asset(&app->project, sel_ids[i]);
                if (app->selected_asset_id == sel_ids[i]) app->selected_asset_id = -1;
            }
            snprintf(app->status_msg, sizeof(app->status_msg), sel_n > 1 ? "Media deleted from project" : "Media deleted from project");
        }
    }
    app->ctx_menu_type = GCE_CTX_NONE;
}

static void render_frame(Display *display, Window win, Pixmap back, GC gc, gce_ui_layout_t *layout, gce_ui_app_t *app, unsigned long black_fb,
                         bool drag_active, int drag_asset_id, int drag_mx, int drag_my, gce_preview_t *pv) {
    const gce_theme_t *theme = gce_theme_get(app->theme_index);
    XSetForeground(display, gc, color_pixel(display, theme->bg, black_fb));
    XFillRectangle(display, back, gc, 0, 0, (unsigned)app->width, (unsigned)app->height);

    draw_header(display, back, gc, layout, app, theme);
    draw_project_panel(display, back, gc, layout, app, theme);
    draw_program_monitor(display, back, gc, layout, app, theme, pv);
    draw_right_panel(display, back, gc, layout, app, theme);
    draw_timeline_panel(display, back, gc, layout, app, pv, theme);
    draw_settings_panel(display, back, gc, layout, app, theme);
    draw_drag_overlay(display, back, gc, layout, app, theme, drag_active, drag_asset_id, drag_mx, drag_my);
    /* bottom status bar */
    {
        const gce_theme_t *theme2 = theme;
        unsigned long fb2 = black_fb;
        const gce_rect_t *r = &layout->hint_bar;
        if (r->w > 0 && r->h > 0) {
            fill_rect(display, back, gc, r, theme2->panel, fb2);
            XSetForeground(display, gc, color_pixel(display, theme2->border, fb2));
            XDrawRectangle(display, back, gc, r->x, r->y, r->w, r->h);
            XSetForeground(display, gc, color_pixel(display, theme2->text, fb2));
            const char *msg = (app && app->status_msg[0]) ? app->status_msg : "Ready";
            draw_text(display, back, gc, r->x + 8, r->y + 15, msg);
        }
    }
    /* export progress overlay */
    {
        bool exporting = false; int epct = 0; char epath[GCE_MAX_PATH];
        pthread_mutex_lock(&app->export_lock);
        exporting = app->export_running; epct = app->export_percent;
        snprintf(epath, sizeof(epath), "%s", app->export_path);
        pthread_mutex_unlock(&app->export_lock);
        if (exporting) {
            if (epct < 0) epct = 0;
            if (epct > 100) epct = 100;
            int pw = 520, ph = 110;
            if (pw > app->width - 40) pw = app->width - 40;
            if (pw < 280) pw = 280;
            int px = (app->width - pw) / 2;
            int py = (app->height - ph) / 2;
            gce_rect_t box = {px, py, pw, ph};
            fill_rect(display, back, gc, &box, theme->panel, black_fb);
            XSetForeground(display, gc, color_pixel(display, theme->border, black_fb));
            XDrawRectangle(display, back, gc, px, py, pw, ph);
            XSetForeground(display, gc, color_pixel(display, theme->text, black_fb));
            draw_text(display, back, gc, px + 12, py + 22, "Exporting MP4");
            char pctbuf[64]; snprintf(pctbuf, sizeof(pctbuf), "%d%%", epct);
            draw_text(display, back, gc, px + pw - 44, py + 22, pctbuf);
            XSetForeground(display, gc, color_pixel(display, theme->muted_text, black_fb));
            char shortp[96]; snprintf(shortp, sizeof(shortp), "%.80s", epath);
            draw_text(display, back, gc, px + 12, py + 44, shortp);
            int bx = px + 12, by = py + 66, bw = pw - 24, bh = 16;
            if (bw < 10) bw = 10;
            XSetForeground(display, gc, color_pixel(display, theme->panel_alt, black_fb));
            XFillRectangle(display, back, gc, bx, by, (unsigned)bw, (unsigned)bh);
            XSetForeground(display, gc, color_pixel(display, theme->accent, black_fb));
            XFillRectangle(display, back, gc, bx, by, (unsigned)((bw * epct) / 100), (unsigned)bh);
            XSetForeground(display, gc, color_pixel(display, theme->border, black_fb));
            XDrawRectangle(display, back, gc, bx, by, (unsigned)bw, (unsigned)bh);
        }
    }
    draw_ctx_menu(display, back, gc, layout, app, theme);
    draw_prompt(display, back, gc, layout, app, theme);

    XCopyArea(display, back, win, gc, 0, 0, (unsigned)app->width, (unsigned)app->height, 0, 0);
}

static void prompt_open(gce_ui_app_t *app, gce_prompt_mode_t mode, const char *label, const char *initial) {
    if (!app) return;
    app->ctx_menu_type = GCE_CTX_NONE;
    app->prompt_open = true;
    app->prompt_mode = mode;
    snprintf(app->prompt_label, sizeof(app->prompt_label), "%s", label ? label : "");
    app->prompt_buf[0] = '\0';
    app->prompt_len = 0;
    app->prompt_cursor = 0;
    app->prompt_sel_anchor = -1;
    browser_clear_selection(app);

    if (mode == GCE_PROMPT_IMPORT_MEDIA) {
        const char *home = getenv("HOME");
        if (home && home[0]) browser_load_dir(app, home);
        else {
            char cwd[GCE_MAX_PATH];
            if (getcwd(cwd, sizeof(cwd))) browser_load_dir(app, cwd);
            else browser_load_dir(app, "/");
        }
        return;
    }

    if (mode == GCE_PROMPT_NEW_PROJECT || mode == GCE_PROMPT_SAVE_PROJECT || mode == GCE_PROMPT_EXPORT_PROJECT) {
        char dir[GCE_MAX_PATH] = "";
        char base[GCE_MAX_PATH] = "";
        if (initial && initial[0]) {
            if (strchr(initial, '/')) path_split_dir_base(initial, dir, sizeof(dir), base, sizeof(base));
            else snprintf(base, sizeof(base), "%s", initial);
        }
        if (!dir[0]) {
            const char *home = getenv("HOME");
            if (home && home[0]) snprintf(dir, sizeof(dir), "%s", home);
            else if (!getcwd(dir, sizeof(dir))) snprintf(dir, sizeof(dir), "/");
        }
        browser_load_dir(app, dir);
        if (app->browser_count == 0) {
            const char *home = getenv("HOME");
            if (home && home[0]) browser_load_dir(app, home);
            else browser_load_dir(app, "/");
        }
        if (!base[0]) {
            char defp[GCE_MAX_PATH]; default_project_path(app, defp, sizeof(defp));
            path_split_dir_base(defp, NULL, 0, base, sizeof(base));
        }
        if (!base[0]) snprintf(base, sizeof(base), "Untitled Project.gceproj");
        snprintf(app->prompt_buf, sizeof(app->prompt_buf), "%s", base);
        app->prompt_len = (int)strlen(app->prompt_buf);
        app->prompt_cursor = app->prompt_len;
        app->prompt_sel_anchor = -1;
        return;
    }

    if (mode == GCE_PROMPT_LOAD_PROJECT) {
        char dir[GCE_MAX_PATH] = "";
        if (initial && initial[0] && strchr(initial, '/')) path_split_dir_base(initial, dir, sizeof(dir), NULL, 0);
        if (!dir[0]) {
            const char *home = getenv("HOME");
            if (home && home[0]) snprintf(dir, sizeof(dir), "%s", home);
            else if (!getcwd(dir, sizeof(dir))) snprintf(dir, sizeof(dir), "/");
        }
        browser_load_dir(app, dir);
        if (app->browser_count == 0) {
            const char *home = getenv("HOME");
            if (home && home[0]) browser_load_dir(app, home);
            else browser_load_dir(app, "/");
        }
        app->prompt_buf[0] = '\0';
        app->prompt_len = 0;
        return;
    }

    /* text prompts */
    snprintf(app->prompt_buf, sizeof(app->prompt_buf), "%s", initial ? initial : "");
    app->prompt_len = (int)strlen(app->prompt_buf);
    app->prompt_cursor = app->prompt_len;
        app->prompt_sel_anchor = -1;
}

static void prompt_close(gce_ui_app_t *app) {
    app->prompt_open = false;
    app->prompt_mode = GCE_PROMPT_NONE;
    app->prompt_label[0] = '\0';
    app->prompt_buf[0] = '\0';
    app->prompt_len = 0;
    app->prompt_cursor = 0;
    app->prompt_sel_anchor = -1;
}

static bool start_export_job(gce_ui_app_t *app, const char *path, int out_w, int out_h);
static void prompt_submit(gce_ui_app_t *app) {
    char err[256] = "";
    if (app->prompt_mode == GCE_PROMPT_NEW_PROJECT) {
        if (!app->prompt_buf[0]) {
            snprintf(app->status_msg, sizeof(app->status_msg), "New project cancelled: no file name specified");
        } else {
            char path[GCE_MAX_PATH];
            char fname[GCE_MAX_PATH];
            snprintf(fname, sizeof(fname), "%s", app->prompt_buf);
            if (strchr(fname, '/')) snprintf(path, sizeof(path), "%s", fname);
            else browser_path_join(path, sizeof(path), app->browser_dir, fname);
            ensure_gceproj_ext(path, sizeof(path));
            char base[GCE_MAX_PATH];
            path_split_dir_base(path, NULL, 0, base, sizeof(base));
            size_t bl = strlen(base);
            if (bl > 8 && has_suffix_nocase(base, ".gceproj")) base[bl - 8] = '\0';
            if (!base[0]) snprintf(base, sizeof(base), "Untitled Project");
            gce_project_new(&app->project, base);
            gce_ui_timeline_init(&app->timeline);
            for (int i = 0; i < app->undo_count && i < GCE_UNDO_MAX; ++i) { free(app->undo[i].layers); free(app->undo[i].clips); app->undo[i].layers = NULL; app->undo[i].clips = NULL; }
            app->undo_count = 0;
            app->current_time_ms = 0;
            app->timeline.playhead_ms = 0;
            if (gce_project_save(&app->project, &app->timeline, (int)app->canvas_ratio, app->canvas_res_index, app->master_volume, app->master_muted, path, err, sizeof(err)) != GCE_OK) {
                snprintf(app->status_msg, sizeof(app->status_msg), "New project: created in memory, but save failed: %.180s", err[0] ? err : "could not write file");
            } else {
                snprintf(app->status_msg, sizeof(app->status_msg), "New project created: %.80s (%.120s)", app->project.name, app->project.file_path);
            }
            app->selected_bin_id = -1; app->selected_asset_id = -1; app->project_scroll = 0;
        }
    } else if (app->prompt_mode == GCE_PROMPT_IMPORT_MEDIA) {
        int r = gce_project_import_path(&app->project, app->selected_bin_id, app->prompt_buf, err, sizeof(err));
        if (r < 0) snprintf(app->status_msg, sizeof(app->status_msg), "Import failed: %.180s", err[0] ? err : "invalid path");
        else snprintf(app->status_msg, sizeof(app->status_msg), "Imported %d item(s)", r);
    } else if (app->prompt_mode == GCE_PROMPT_SAVE_PROJECT) {
        if (!app->prompt_buf[0]) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Save cancelled: no file name specified");
        } else {
            char path[GCE_MAX_PATH];
            if (strchr(app->prompt_buf, '/')) snprintf(path, sizeof(path), "%s", app->prompt_buf);
            else browser_path_join(path, sizeof(path), app->browser_dir, app->prompt_buf);
            ensure_gceproj_ext(path, sizeof(path));
            if (gce_project_save(&app->project, &app->timeline, (int)app->canvas_ratio, app->canvas_res_index, app->master_volume, app->master_muted, path, err, sizeof(err)) != GCE_OK) {
                snprintf(app->status_msg, sizeof(app->status_msg), "Save failed: %.180s", err[0] ? err : "could not write file");
            } else {
                snprintf(app->status_msg, sizeof(app->status_msg), "Project saved (.gceproj): %.200s", app->project.file_path);
            }
        }
    } else if (app->prompt_mode == GCE_PROMPT_EXPORT_PROJECT) {
        if (!app->prompt_buf[0]) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Export cancelled: no file name specified");
        } else {
            pthread_mutex_lock(&app->export_lock);
            bool already = app->export_running;
            pthread_mutex_unlock(&app->export_lock);
            if (already) {
                snprintf(app->status_msg, sizeof(app->status_msg), "Export already running...");
            } else {
                char path[GCE_MAX_PATH];
                if (strchr(app->prompt_buf, '/')) snprintf(path, sizeof(path), "%s", app->prompt_buf);
                else browser_path_join(path, sizeof(path), app->browser_dir, app->prompt_buf);
                size_t n = strlen(path);
                if (n < 4 || strcasecmp(path + n - 4, ".mp4") != 0) {
                    if (n + 4 < sizeof(path)) { path[n]='.'; path[n+1]='m'; path[n+2]='p'; path[n+3]='4'; path[n+4]='\0'; }
                }
                int rcnt = 0;
                const gce_res_preset_t *rp = canvas_resolution_presets(app->canvas_ratio, &rcnt);
                int ridx = app->canvas_res_index; if (ridx < 0) ridx = 0; if (ridx >= rcnt) ridx = rcnt-1;
                int out_w = rp[ridx].w, out_h = rp[ridx].h;
                if (start_export_job(app, path, out_w, out_h))
                    snprintf(app->status_msg, sizeof(app->status_msg), "Export started: %.180s", path);
                else
                    snprintf(app->status_msg, sizeof(app->status_msg), "Export failed to start");
            }
        }
    } else if (app->prompt_mode == GCE_PROMPT_LOAD_PROJECT) {
        char path[GCE_MAX_PATH];
        path[0] = '\0';
        if (app->prompt_buf[0]) {
            if (strchr(app->prompt_buf, '/')) snprintf(path, sizeof(path), "%s", app->prompt_buf);
            else browser_path_join(path, sizeof(path), app->browser_dir, app->prompt_buf);
        }
        if (!path[0]) {
            snprintf(app->status_msg, sizeof(app->status_msg), "Open cancelled: no .gceproj selected");
        } else {
            int cr = (int)app->canvas_ratio, cri = app->canvas_res_index;
            float mv = app->master_volume; bool mm = app->master_muted;
            if (gce_project_load(&app->project, &app->timeline, &cr, &cri, &mv, &mm, path, err, sizeof(err)) != GCE_OK) {
                snprintf(app->status_msg, sizeof(app->status_msg), "Open failed: %.180s", err[0] ? err : "could not read file");
            } else {
                app->canvas_ratio = (gce_canvas_ratio_t)cr;
                app->canvas_res_index = cri;
                app->master_volume = mv;
                app->master_muted = mm;
                app->selected_bin_id = -1; app->selected_asset_id = -1; app->project_scroll = 0;
                for (int i = 0; i < app->undo_count && i < GCE_UNDO_MAX; ++i) { free(app->undo[i].layers); free(app->undo[i].clips); app->undo[i].layers = NULL; app->undo[i].clips = NULL; }
                app->undo_count = 0;
                app->current_time_ms = app->timeline.playhead_ms;
                snprintf(app->status_msg, sizeof(app->status_msg), "Project loaded: %.80s (%.140s)", app->project.name, app->project.file_path);
            }
        }
    }
    prompt_close(app);
}

static void browser_go_up(gce_ui_app_t *app) {
    char *slash = strrchr(app->browser_dir, '/');
    if (!slash) return;
    if (slash == app->browser_dir) {
        browser_load_dir(app, "/");
    } else {
        char parent[GCE_MAX_PATH];
        size_t len = (size_t)(slash - app->browser_dir);
        if (len >= sizeof(parent)) len = sizeof(parent) - 1;
        memcpy(parent, app->browser_dir, len);
        parent[len] = '\0';
        browser_load_dir(app, parent[0] ? parent : "/");
    }
}

static void browser_import_selected(gce_ui_app_t *app) {
    char err[256] = "";
    int marked = 0;
    for (int i = 0; i < app->browser_count; ++i) if (app->browser_entries[i].selected) marked++;

    if (marked > 0) {
        int imported = 0;
        int failed = 0;
        for (int i = 0; i < app->browser_count; ++i) {
            if (!app->browser_entries[i].selected) continue;
            const gce_browser_entry_t *e = &app->browser_entries[i];
            if (strcmp(e->name, "..") == 0) continue;
            char path[GCE_MAX_PATH];
            browser_path_join(path, sizeof(path), app->browser_dir, e->name);
            int r = gce_project_import_path(&app->project, app->selected_bin_id, path, err, sizeof(err));
            if (r > 0) imported += r; else failed++;
        }
        if (imported > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Imported %d item(s) into project%s", imported, failed ? " (some failed)" : "");
        else if (failed > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Import failed: %.180s", err[0] ? err : "no supported media");
        else snprintf(app->status_msg, sizeof(app->status_msg), "Nothing to import");
        prompt_close(app);
        return;
    }

    if (app->browser_count <= 0 || app->browser_selected < 0 || app->browser_selected >= app->browser_count) return;
    const gce_browser_entry_t *e = &app->browser_entries[app->browser_selected];
    if (e->is_dir) {
        if (strcmp(e->name, "..") == 0) {
            browser_go_up(app);
        } else {
            char path[GCE_MAX_PATH];
            browser_path_join(path, sizeof(path), app->browser_dir, e->name);
            browser_load_dir(app, path);
        }
        return;
    }
    if (e->is_media) {
        char path[GCE_MAX_PATH];
        browser_path_join(path, sizeof(path), app->browser_dir, e->name);
        int r = gce_project_import_path(&app->project, app->selected_bin_id, path, err, sizeof(err));
        if (r < 0) snprintf(app->status_msg, sizeof(app->status_msg), "Import error: %.180s", err[0] ? err : "failed");
        else snprintf(app->status_msg, sizeof(app->status_msg), "Imported: %.180s", e->name);
        prompt_close(app);
    }
}

static void browser_import_current_folder(gce_ui_app_t *app) {
    char err[256] = "";
    int r = gce_project_import_path(&app->project, app->selected_bin_id, app->browser_dir, err, sizeof(err));
    if (r < 0) snprintf(app->status_msg, sizeof(app->status_msg), "Import error: %.180s", err);
    else snprintf(app->status_msg, sizeof(app->status_msg), "Imported %d media file(s) from folder", r);
    prompt_close(app);
}

static void prompt_handle_key(gce_ui_app_t *app, XEvent *ev) {
    KeySym keysym = 0;
    char buf[32];
    int n = XLookupString(&ev->xkey, buf, sizeof(buf), &keysym, NULL);
    bool ctrl = (ev->xkey.state & ControlMask) != 0;
    bool shift = (ev->xkey.state & ShiftMask) != 0;

    if (keysym == XK_Escape) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Cancelled");
        prompt_close(app);
        return;
    }

    if (prompt_is_browser(app->prompt_mode)) {
        bool is_import = (app->prompt_mode == GCE_PROMPT_IMPORT_MEDIA);
        bool is_load = (app->prompt_mode == GCE_PROMPT_LOAD_PROJECT);
        bool is_save = prompt_is_save_picker(app->prompt_mode);

        if (ctrl && (keysym == XK_h || keysym == XK_H)) {
            app->browser_show_hidden = !app->browser_show_hidden;
            char cur[GCE_MAX_PATH];
            snprintf(cur, sizeof(cur), "%s", app->browser_dir);
            browser_load_dir(app, cur);
            snprintf(app->status_msg, sizeof(app->status_msg), "Hidden files: %s", app->browser_show_hidden ? "shown" : "hidden");
            return;
        }

        if (keysym == XK_Up) {
            if (app->browser_selected > 0) {
                app->browser_selected--;
                if (app->browser_selected < app->browser_scroll) app->browser_scroll = app->browser_selected;
            }
            return;
        }
        if (keysym == XK_Down) {
            if (app->browser_selected < app->browser_count - 1) {
                app->browser_selected++;
                gce_ui_layout_t tl; gce_ui_layout_compute(&tl, app->width, app->height);
                gce_rect_t bp, bl; browser_get_geom(&tl, &bp, &bl);
                if (is_save) { bl.h -= 44; if (bl.h < 40) bl.h = 40; }
                int visible = bl.h / 18; if (visible < 1) visible = 1;
                if (app->browser_selected >= app->browser_scroll + visible)
                    app->browser_scroll = app->browser_selected - visible + 1;
            }
            return;
        }

        if (is_import) {
            if (keysym == XK_BackSpace) { browser_go_up(app); return; }
            if (keysym == XK_Return || keysym == XK_KP_Enter) { browser_import_selected(app); return; }
            if (keysym == XK_f || keysym == XK_F) { browser_import_current_folder(app); return; }
            return;
        }

        if (is_load) {
            if (keysym == XK_BackSpace || keysym == XK_Left) { browser_go_up(app); return; }
            if (keysym == XK_Return || keysym == XK_KP_Enter) {
                if (app->browser_count > 0 && app->browser_selected >= 0 && app->browser_selected < app->browser_count) {
                    const gce_browser_entry_t *e = &app->browser_entries[app->browser_selected];
                    if (e->is_dir) {
                        if (strcmp(e->name, "..") == 0) browser_go_up(app);
                        else {
                            char path[GCE_MAX_PATH];
                            browser_path_join(path, sizeof(path), app->browser_dir, e->name);
                            browser_load_dir(app, path);
                        }
                        return;
                    } else {
                        char path[GCE_MAX_PATH];
                        browser_path_join(path, sizeof(path), app->browser_dir, e->name);
                        snprintf(app->prompt_buf, sizeof(app->prompt_buf), "%s", path);
                        app->prompt_len = (int)strlen(app->prompt_buf);
                        app->prompt_cursor = app->prompt_len;
        app->prompt_sel_anchor = -1;
                        prompt_submit(app);
                        return;
                    }
                }
                /* fallback: if a path/name already set */
                if (app->prompt_buf[0]) prompt_submit(app);
                return;
            }
            return;
        }

        if (is_save) {
            int *cur = &app->prompt_cursor; int *len = &app->prompt_len; int *anch = &app->prompt_sel_anchor;
            int sel_a = (*anch >= 0) ? ((*anch < *cur) ? *anch : *cur) : *cur;
            int sel_b = (*anch >= 0) ? ((*anch > *cur) ? *anch : *cur) : *cur;
            bool has_sel = (*anch >= 0 && sel_a != sel_b);
            if (ctrl && (keysym == XK_a || keysym == XK_A)) { *anch = 0; *cur = *len; return; }
            if (keysym == XK_Up) { *anch = -1; browser_go_up(app); return; }
            if (keysym == XK_Return || keysym == XK_KP_Enter) { prompt_submit(app); return; }
            if (keysym == XK_Left || keysym == XK_Right || keysym == XK_Home || keysym == XK_End) {
                int new_cur = *cur;
                if (keysym == XK_Left) new_cur = *cur > 0 ? *cur - 1 : 0;
                if (keysym == XK_Right) new_cur = *cur < *len ? *cur + 1 : *len;
                if (keysym == XK_Home) new_cur = 0;
                if (keysym == XK_End) new_cur = *len;
                if (shift) { if (*anch < 0) *anch = *cur; *cur = new_cur; if (*anch == *cur) *anch = -1; }
                else { *anch = -1; *cur = new_cur; }
                return;
            }
            if (keysym == XK_Delete || keysym == XK_BackSpace) {
                if (has_sel) {
                    memmove(app->prompt_buf + sel_a, app->prompt_buf + sel_b, (size_t)(*len - sel_b + 1));
                    *len -= (sel_b - sel_a); *cur = sel_a; *anch = -1;
                } else if (keysym == XK_BackSpace && *cur > 0) {
                    memmove(app->prompt_buf + *cur - 1, app->prompt_buf + *cur, (size_t)(*len - *cur + 1));
                    (*cur)--; (*len)--;
                } else if (keysym == XK_Delete && *cur < *len) {
                    memmove(app->prompt_buf + *cur, app->prompt_buf + *cur + 1, (size_t)(*len - *cur));
                    (*len)--;
                }
                return;
            }
            if (n > 0) {
                for (int i = 0; i < n; ++i) {
                    unsigned char c = (unsigned char)buf[i];
                    if (c >= 32 && c < 127 && c != '/' && *len < (int)sizeof(app->prompt_buf) - 1) {
                        if (has_sel) { memmove(app->prompt_buf + sel_a, app->prompt_buf + sel_b, (size_t)(*len - sel_b + 1)); *len -= (sel_b - sel_a); *cur = sel_a; *anch = -1; has_sel = false; sel_a = sel_b = *cur; }
                        memmove(app->prompt_buf + *cur + 1, app->prompt_buf + *cur, (size_t)(*len - *cur + 1));
                        app->prompt_buf[*cur] = (char)c; (*cur)++; (*len)++;
                    }
                }
            }
            return;
        }

        return;
    }

    {
        int *cur = &app->prompt_cursor; int *len = &app->prompt_len; int *anch = &app->prompt_sel_anchor;
        int sel_a = (*anch >= 0) ? ((*anch < *cur) ? *anch : *cur) : *cur;
        int sel_b = (*anch >= 0) ? ((*anch > *cur) ? *anch : *cur) : *cur;
        bool has_sel = (*anch >= 0 && sel_a != sel_b);
        if (ctrl && (keysym == XK_a || keysym == XK_A)) { *anch = 0; *cur = *len; return; }
        if (keysym == XK_Return || keysym == XK_KP_Enter) { prompt_submit(app); return; }
        if (keysym == XK_Left || keysym == XK_Right || keysym == XK_Home || keysym == XK_End) {
            int new_cur = *cur;
            if (keysym == XK_Left) new_cur = *cur > 0 ? *cur - 1 : 0;
            if (keysym == XK_Right) new_cur = *cur < *len ? *cur + 1 : *len;
            if (keysym == XK_Home) new_cur = 0;
            if (keysym == XK_End) new_cur = *len;
            if (shift) { if (*anch < 0) *anch = *cur; *cur = new_cur; if (*anch == *cur) *anch = -1; }
            else { *anch = -1; *cur = new_cur; }
            return;
        }
        if (keysym == XK_Delete || keysym == XK_BackSpace) {
            if (has_sel) {
                memmove(app->prompt_buf + sel_a, app->prompt_buf + sel_b, (size_t)(*len - sel_b + 1));
                *len -= (sel_b - sel_a); *cur = sel_a; *anch = -1;
            } else if (keysym == XK_BackSpace && *cur > 0) {
                memmove(app->prompt_buf + *cur - 1, app->prompt_buf + *cur, (size_t)(*len - *cur + 1));
                (*cur)--; (*len)--;
            } else if (keysym == XK_Delete && *cur < *len) {
                memmove(app->prompt_buf + *cur, app->prompt_buf + *cur + 1, (size_t)(*len - *cur));
                (*len)--;
            }
            return;
        }
        if (n > 0) {
            for (int i = 0; i < n; ++i) {
                unsigned char c = (unsigned char)buf[i];
                if (c >= 32 && c < 127 && *len < (int)sizeof(app->prompt_buf) - 1) {
                    if (has_sel) { memmove(app->prompt_buf + sel_a, app->prompt_buf + sel_b, (size_t)(*len - sel_b + 1)); *len -= (sel_b - sel_a); *cur = sel_a; *anch = -1; has_sel = false; sel_a = sel_b = *cur; }
                    memmove(app->prompt_buf + *cur + 1, app->prompt_buf + *cur, (size_t)(*len - *cur + 1));
                    app->prompt_buf[*cur] = (char)c; (*cur)++; (*len)++;
                }
            }
        }
    }
}

static void undo_snapshot_free(gce_ui_app_t *app, int idx) {
    if (!app || idx < 0 || idx >= GCE_UNDO_MAX) return;
    free(app->undo[idx].layers); app->undo[idx].layers = NULL;
    free(app->undo[idx].clips);  app->undo[idx].clips = NULL;
    app->undo[idx].layer_count = 0; app->undo[idx].layer_cap = 0;
    app->undo[idx].clip_count = 0; app->undo[idx].clip_cap = 0;
}

static void undo_push(gce_ui_app_t *app) {
    if (!app) return;
    if (app->undo_count >= GCE_UNDO_MAX) {
        undo_snapshot_free(app, 0);
        for (int i = 1; i < GCE_UNDO_MAX; ++i) app->undo[i - 1] = app->undo[i];
        app->undo[GCE_UNDO_MAX - 1].layers = NULL;
        app->undo[GCE_UNDO_MAX - 1].clips = NULL;
        app->undo_count = GCE_UNDO_MAX - 1;
    }
    int idx = app->undo_count++;
    undo_snapshot_free(app, idx);
    gce_ui_timeline_t *tl = &app->timeline;
    app->undo[idx].layer_count = tl->layer_count;
    app->undo[idx].layer_cap = tl->layer_count;
    app->undo[idx].next_layer_id = tl->next_layer_id;
    app->undo[idx].clip_count = tl->clip_count;
    app->undo[idx].clip_cap = tl->clip_count;
    app->undo[idx].next_clip_id = tl->next_clip_id;
    app->undo[idx].next_link_group_id = tl->next_link_group_id;
    app->undo[idx].selected_layer_index = tl->selected_layer_index;
    app->undo[idx].selected_clip_id = tl->selected_clip_id;
    app->undo[idx].duration_ms = tl->duration_ms;
    app->undo[idx].playhead_ms = tl->playhead_ms;
    app->undo[idx].view_start_ms = tl->view_start_ms;
    app->undo[idx].view_span_ms = tl->view_span_ms;
    app->undo[idx].scroll_y_px = tl->scroll_y_px;
    if (tl->layer_count > 0 && tl->layers) {
        app->undo[idx].layers = (gce_tl_layer_t *)malloc((size_t)tl->layer_count * sizeof(gce_tl_layer_t));
        if (app->undo[idx].layers) memcpy(app->undo[idx].layers, tl->layers, (size_t)tl->layer_count * sizeof(gce_tl_layer_t));
    }
    if (tl->clip_count > 0 && tl->clips) {
        app->undo[idx].clips = (gce_tl_clip_t *)malloc((size_t)tl->clip_count * sizeof(gce_tl_clip_t));
        if (app->undo[idx].clips) memcpy(app->undo[idx].clips, tl->clips, (size_t)tl->clip_count * sizeof(gce_tl_clip_t));
    }
}

static bool undo_pop(gce_ui_app_t *app) {
    if (!app || app->undo_count <= 0) return false;
    int idx = app->undo_count - 1;
    gce_ui_timeline_t *tl = &app->timeline;

    /* replace timeline arrays */
    if (app->undo[idx].layer_count > 0 && app->undo[idx].layers) {
        gce_tl_layer_t *nl = (gce_tl_layer_t *)realloc(tl->layers, (size_t)app->undo[idx].layer_count * sizeof(gce_tl_layer_t));
        if (nl) { tl->layers = nl; tl->layer_cap = app->undo[idx].layer_count; memcpy(tl->layers, app->undo[idx].layers, (size_t)app->undo[idx].layer_count * sizeof(gce_tl_layer_t)); }
    } else {
        free(tl->layers); tl->layers = NULL; tl->layer_cap = 0;
    }
    tl->layer_count = app->undo[idx].layer_count;
    tl->next_layer_id = app->undo[idx].next_layer_id;

    if (app->undo[idx].clip_count > 0 && app->undo[idx].clips) {
        gce_tl_clip_t *nc = (gce_tl_clip_t *)realloc(tl->clips, (size_t)app->undo[idx].clip_count * sizeof(gce_tl_clip_t));
        if (nc) { tl->clips = nc; tl->clip_cap = app->undo[idx].clip_count; memcpy(tl->clips, app->undo[idx].clips, (size_t)app->undo[idx].clip_count * sizeof(gce_tl_clip_t)); }
    } else {
        free(tl->clips); tl->clips = NULL; tl->clip_cap = 0;
    }
    tl->clip_count = app->undo[idx].clip_count;
    tl->next_clip_id = app->undo[idx].next_clip_id;
    tl->next_link_group_id = app->undo[idx].next_link_group_id;
    tl->selected_layer_index = app->undo[idx].selected_layer_index;
    tl->selected_clip_id = app->undo[idx].selected_clip_id;
    tl->duration_ms = app->undo[idx].duration_ms;
    tl->playhead_ms = app->undo[idx].playhead_ms;
    tl->view_start_ms = app->undo[idx].view_start_ms;
    tl->view_span_ms = app->undo[idx].view_span_ms;
    tl->scroll_y_px = app->undo[idx].scroll_y_px;

    undo_snapshot_free(app, idx);
    app->undo_count = idx;
    return true;
}

static void timeline_copy_selected(gce_ui_app_t *app) {
    if (!app) return;
    int idxs[GCE_CLIPBOARD_MAX];
    int n = 0;
    for (int i = 0; i < app->timeline.clip_count && n < GCE_CLIPBOARD_MAX; ++i) {
        if (app->timeline.clips[i].selected) idxs[n++] = i;
    }
    if (n == 0 && app->timeline.selected_clip_id >= 0) {
        int group = 0;
        for (int i = 0; i < app->timeline.clip_count; ++i)
            if (app->timeline.clips[i].id == app->timeline.selected_clip_id) { group = app->timeline.clips[i].link_group_id; break; }
        for (int i = 0; i < app->timeline.clip_count && n < GCE_CLIPBOARD_MAX; ++i) {
            bool take = (app->timeline.clips[i].id == app->timeline.selected_clip_id) ||
                        (group > 0 && app->timeline.clips[i].link_group_id == group);
            if (take) idxs[n++] = i;
        }
    }
    if (n == 0) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Copy: no clip selected");
        app->clipboard_has = false;
        app->clipboard_count = 0;
        return;
    }
    int64_t base_start = app->timeline.clips[idxs[0]].start_ms;
    int base_layer = app->timeline.clips[idxs[0]].layer_index;
    for (int i = 1; i < n; ++i) {
        if (app->timeline.clips[idxs[i]].start_ms < base_start) base_start = app->timeline.clips[idxs[i]].start_ms;
        if (app->timeline.clips[idxs[i]].layer_index < base_layer) base_layer = app->timeline.clips[idxs[i]].layer_index;
    }
    /* map link group ids to local ids */
    int group_map_orig[16]; int group_map_local[16]; int gm = 0; int next_local = 1;
    app->clipboard_count = 0;
    for (int i = 0; i < n && app->clipboard_count < GCE_CLIPBOARD_MAX; ++i) {
        const gce_tl_clip_t *c = &app->timeline.clips[idxs[i]];
        gce_clipboard_item_t *it = &app->clipboard[app->clipboard_count++];
        it->asset_id = c->asset_id;
        it->layer_offset = c->layer_index - base_layer;
        it->kind = c->kind;
        it->offset_ms = c->start_ms - base_start;
        it->duration_ms = c->duration_ms;
        it->source_in_ms = c->source_in_ms;
        it->flip_h = c->flip_h;
        it->flip_v = c->flip_v;
        it->pos_x = c->pos_x;
        it->pos_y = c->pos_y;
        it->volume = c->volume;
        it->opacity = c->opacity;
        it->speed = c->speed;
        it->scale_x = c->scale_x; it->scale_y = c->scale_y; it->zoom = c->zoom;
        it->crop_l = c->crop_l; it->crop_r = c->crop_r; it->crop_t = c->crop_t; it->crop_b = c->crop_b;
        it->chroma_enabled = c->chroma_enabled;
        it->chroma_color = c->chroma_color;
        it->chroma_similarity = c->chroma_similarity;
        it->chroma_blend = c->chroma_blend;
        it->fade_in_ms = c->fade_in_ms;
        it->fade_out_ms = c->fade_out_ms;
        it->fade_in_color = c->fade_in_color;
        it->fade_out_color = c->fade_out_color;
        snprintf(it->label, sizeof(it->label), "%s", c->label);
        it->local_link_id = 0;
        if (c->link_group_id > 0) {
            int local = 0;
            for (int j = 0; j < gm; ++j) if (group_map_orig[j] == c->link_group_id) { local = group_map_local[j]; break; }
            if (local == 0 && gm < 16) {
                local = next_local++;
                group_map_orig[gm] = c->link_group_id;
                group_map_local[gm] = local;
                gm++;
            }
            it->local_link_id = local;
        }
    }
    app->clipboard_has = (app->clipboard_count > 0);
    snprintf(app->status_msg, sizeof(app->status_msg), "Copied %d clip component(s)", app->clipboard_count);
}

static bool paste_items_fit(const gce_ui_timeline_t *tl, int base_layer, const gce_clipboard_item_t *items, int count) {
    if (!tl) return false;
    for (int i = 0; i < count; ++i) {
        int li = base_layer + items[i].layer_offset;
        if (li < 0 || li >= tl->layer_count) return false;
        gce_tl_layer_kind_t lk = tl->layers[li].kind;
        if (items[i].kind == GCE_TL_CLIP_VIDEO && lk == GCE_TL_LAYER_AUDIO) return false;
        if (items[i].kind == GCE_TL_CLIP_AUDIO && lk == GCE_TL_LAYER_VIDEO) return false;
    }
    return true;
}

static void timeline_paste(gce_ui_app_t *app) {
    if (!app) return;
    if (!app->clipboard_has || app->clipboard_count <= 0) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Paste: clipboard empty (Ctrl+C to copy)");
        return;
    }
    if (app->timeline.layer_count == 0) gce_ui_timeline_add_layer_ex(&app->timeline, GCE_TL_LAYER_AV);
    int target_base = 0;
    if (app->timeline.selected_layer_index >= 0 && app->timeline.selected_layer_index < app->timeline.layer_count)
        target_base = app->timeline.selected_layer_index;
    else if (app->timeline.selected_clip_id >= 0) {
        for (int i = 0; i < app->timeline.clip_count; ++i)
            if (app->timeline.clips[i].id == app->timeline.selected_clip_id) { target_base = app->timeline.clips[i].layer_index; break; }
    }
    /* find suitable base layer offset */
    int chosen_base = target_base;
    bool found_fit = false;
    /* try around target */
    int max_off = app->timeline.layer_count + 2;
    for (int d = 0; d <= max_off && !found_fit; ++d) {
        int try1 = target_base + d;
        if (try1 >= 0 && try1 < app->timeline.layer_count && paste_items_fit(&app->timeline, try1, app->clipboard, app->clipboard_count)) { chosen_base = try1; found_fit = true; break; }
        if (d == 0) continue;
        int try2 = target_base - d;
        if (try2 >= 0 && try2 < app->timeline.layer_count && paste_items_fit(&app->timeline, try2, app->clipboard, app->clipboard_count)) { chosen_base = try2; found_fit = true; break; }
    }
    if (!found_fit) {
        /* try to add a compatible layer (AV is most flexible) */
        bool needs_av = false;
        for (int i = 0; i < app->clipboard_count; ++i) {
            for (int j = i + 1; j < app->clipboard_count; ++j) {
                if (app->clipboard[i].local_link_id > 0 && app->clipboard[i].local_link_id == app->clipboard[j].local_link_id &&
                    app->clipboard[i].kind != app->clipboard[j].kind && app->clipboard[i].layer_offset == app->clipboard[j].layer_offset)
                    needs_av = true;
            }
        }
        int idx = gce_ui_timeline_add_layer_ex(&app->timeline, needs_av ? GCE_TL_LAYER_AV : GCE_TL_LAYER_AV);
        if (idx >= 0) { chosen_base = idx; found_fit = true; }
    }
    if (!found_fit) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Paste: no compatible track found");
        return;
    }

    /* map local link ids to new group ids */
    int local_ids[16]; int new_ids[16]; int lm = 0;
    for (int i = 0; i < app->clipboard_count; ++i) {
        int lid = app->clipboard[i].local_link_id;
        if (lid <= 0) continue;
        bool seen = false;
        for (int j = 0; j < lm; ++j) if (local_ids[j] == lid) { seen = true; break; }
        if (!seen && lm < 16) { local_ids[lm] = lid; new_ids[lm] = app->timeline.next_link_group_id++; lm++; }
    }

    int64_t paste_ms = app->current_time_ms;
    /* overwrite existing content at target positions before inserting pasted components */
    for (int i = 0; i < app->clipboard_count; ++i) {
        const gce_clipboard_item_t *it = &app->clipboard[i];
        int li = chosen_base + it->layer_offset;
        if (li < 0) li = 0;
        if (li >= app->timeline.layer_count) li = app->timeline.layer_count - 1;
        int64_t s = paste_ms + it->offset_ms;
        int64_t e = s + it->duration_ms;
        bool ov_v = (it->kind == GCE_TL_CLIP_VIDEO);
        bool ov_a = (it->kind == GCE_TL_CLIP_AUDIO);
        /* ensure kind is compatible with layer (same checks as add_component) */
        gce_tl_layer_kind_t lk = app->timeline.layers[li].kind;
        if (ov_v && lk == GCE_TL_LAYER_AUDIO) continue;
        if (ov_a && lk == GCE_TL_LAYER_VIDEO) continue;
        /* visual-only media (image/unknown) should clear audio in the same region on AV tracks */
        if (ov_v && !ov_a && lk == GCE_TL_LAYER_AV) {
            const gce_asset_t *as = NULL;
            for (int ai = 0; ai < GCE_MAX_ASSETS; ++ai) {
                if (app->project.assets[ai].used && app->project.assets[ai].id == it->asset_id) { as = &app->project.assets[ai]; break; }
            }
            if (as && (as->type == GCE_ASSET_IMAGE || as->type == GCE_ASSET_UNKNOWN)) ov_a = true;
        }
        if (e > s) gce_ui_timeline_overwrite_range(&app->timeline, li, ov_v, ov_a, s, e, -1, 0, NULL, 0);
    }

    int pasted = 0;
    int first_new_id = -1;
    for (int i = 0; i < app->clipboard_count; ++i) {
        const gce_clipboard_item_t *it = &app->clipboard[i];
        int li = chosen_base + it->layer_offset;
        if (li < 0) li = 0;
        if (li >= app->timeline.layer_count) li = app->timeline.layer_count - 1;
        int gid = 0;
        if (it->local_link_id > 0) {
            for (int j = 0; j < lm; ++j) if (local_ids[j] == it->local_link_id) { gid = new_ids[j]; break; }
        }
        int nid = gce_ui_timeline_add_component(&app->timeline, li, it->asset_id, it->kind,
                                                paste_ms + it->offset_ms, it->duration_ms, it->source_in_ms, gid, it->label);
        if (nid >= 0) {
            gce_tl_clip_t *nc = gce_ui_timeline_find_clip(&app->timeline, nid);
            if (nc) {
                nc->flip_h = it->flip_h;
                nc->flip_v = it->flip_v;
                nc->pos_x = it->pos_x;
                nc->pos_y = it->pos_y;
                nc->volume = it->volume;
                nc->opacity = it->opacity;
                nc->speed = it->speed;
                nc->scale_x = it->scale_x; nc->scale_y = it->scale_y; nc->zoom = it->zoom;
                nc->crop_l = it->crop_l; nc->crop_r = it->crop_r; nc->crop_t = it->crop_t; nc->crop_b = it->crop_b;
                nc->chroma_enabled = it->chroma_enabled;
                nc->chroma_color = it->chroma_color;
                nc->chroma_similarity = it->chroma_similarity;
                nc->chroma_blend = it->chroma_blend;
                nc->fade_in_ms = it->fade_in_ms;
                nc->fade_out_ms = it->fade_out_ms;
                nc->fade_in_color = it->fade_in_color;
                nc->fade_out_color = it->fade_out_color;
            }
            pasted++;
            if (first_new_id < 0) first_new_id = nid;
        }
    }
    if (pasted > 0) {
        /* select pasted items */
        gce_ui_timeline_clear_selection(&app->timeline);
        if (first_new_id >= 0) gce_ui_timeline_select_at(&app->timeline, gce_ui_timeline_x_from_ms(&app->timeline, paste_ms + 1), 0, false);
        /* better: select by finding pasted group/id; simple approach: mark last-added range not tracked, so select by id via helper */
        if (first_new_id >= 0) {
            /* select first pasted and its linked group */
            for (int i = 0; i < app->timeline.clip_count; ++i) {
                if (app->timeline.clips[i].id == first_new_id) {
                    int g = app->timeline.clips[i].link_group_id;
                    app->timeline.selected_clip_id = first_new_id;
                    for (int j = 0; j < app->timeline.clip_count; ++j) {
                        app->timeline.clips[j].selected = (app->timeline.clips[j].id == first_new_id) || (g > 0 && app->timeline.clips[j].link_group_id == g);
                    }
                    break;
                }
            }
        }
        snprintf(app->status_msg, sizeof(app->status_msg), "Pasted %d clip component(s) at playhead", pasted);
    } else {
        snprintf(app->status_msg, sizeof(app->status_msg), "Paste failed (incompatible track/type)");
    }
}

static void timeline_cut_at_playhead(gce_ui_app_t *app) {
    if (!app) return;
    int64_t t = app->current_time_ms;

    /* collect all clips spanning playhead across all layers to avoid desync */
    int ids[128]; int n = 0;
    for (int i = 0; i < app->timeline.clip_count && n < 128; ++i) {
        gce_tl_clip_t *c = &app->timeline.clips[i];
        if (t > c->start_ms && t < c->start_ms + c->duration_ms) ids[n++] = c->id;
    }
    if (n == 0) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Cut: playhead not inside any clip");
        return;
    }
    undo_push(app);
    int total = 0;
    for (int i = 0; i < n; ++i)
        total += gce_ui_timeline_split_at(&app->timeline, ids[i], t);
    if (total > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Cut: split %d component(s) at playhead", total);
    else { undo_pop(app); snprintf(app->status_msg, sizeof(app->status_msg), "Cut: playhead not inside any clip"); }
}


static void timeline_bring_to_front(gce_ui_timeline_t *tl, const int *ids, int n) {
    if (!tl || !ids || n <= 0) return;
    for (int k = 0; k < n; ++k) {
        int idx = -1;
        for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == ids[k]) { idx = i; break; }
        if (idx < 0 || idx == tl->clip_count - 1) continue;
        gce_tl_clip_t tmp = tl->clips[idx];
        for (int i = idx; i + 1 < tl->clip_count; ++i) tl->clips[i] = tl->clips[i + 1];
        tl->clips[tl->clip_count - 1] = tmp;
    }
}

typedef struct {
    gce_ui_app_t *app;
    gce_project_t proj;
    gce_ui_timeline_t tl;
    int out_w, out_h;
    float master_volume;
    bool master_muted;
    char out_path[GCE_MAX_PATH];
    gce_preview_t *preview;
} export_job_t;

static void export_progress_cb(int percent, void *ud) {
    gce_ui_app_t *app = (gce_ui_app_t*)ud;
    if (!app) return;
    pthread_mutex_lock(&app->export_lock);
    app->export_percent = percent;
    pthread_mutex_unlock(&app->export_lock);
}

static void *export_thread_main(void *arg) {
    export_job_t *job = (export_job_t*)arg;
    char err[256] = {0};
    gce_log(GCE_LOG_INFO, "ui", "export job begin %dx%d -> %s", job->out_w, job->out_h, job->out_path);
    if (job->preview) { gce_preview_set_export_paused(job->preview, true); struct timespec ts={0,300000000}; nanosleep(&ts,NULL); }
    int r = gce_export_mp4(&job->proj, &job->tl, job->out_w, job->out_h, job->master_volume, job->master_muted, job->out_path, err, sizeof(err), export_progress_cb, job->app);
    if (job->preview) gce_preview_set_export_paused(job->preview, false);
    gce_log(r==0?GCE_LOG_INFO:GCE_LOG_ERROR, "ui", "export job %s: %s", r==0?"ok":"failed", r==0?job->out_path:(err[0]?err:"unknown"));
    pthread_mutex_lock(&job->app->export_lock);
    job->app->export_running = false;
    job->app->export_done = true;
    job->app->export_ok = (r == 0);
    job->app->export_percent = (r == 0) ? 100 : job->app->export_percent;
    snprintf(job->app->export_err, sizeof(job->app->export_err), "%s", err);
    snprintf(job->app->export_path, sizeof(job->app->export_path), "%s", job->out_path);
    pthread_mutex_unlock(&job->app->export_lock);
    /* free copied timeline arrays */
    free(job->tl.layers);
    free(job->tl.clips);
    free(job);
    return NULL;
}

static bool start_export_job(gce_ui_app_t *app, const char *path, int out_w, int out_h) {
    if (!app || !path) return false;
    pthread_mutex_lock(&app->export_lock);
    if (app->export_running) { pthread_mutex_unlock(&app->export_lock); return false; }
    app->export_running = true;
    app->export_done = false;
    app->export_ok = false;
    app->export_percent = 0;
    app->export_err[0] = '\0';
    snprintf(app->export_path, sizeof(app->export_path), "%s", path);
    pthread_mutex_unlock(&app->export_lock);

    export_job_t *job = (export_job_t*)calloc(1, sizeof(*job));
    if (!job) return false;
    job->app = app; job->preview = app->preview; job->out_w = out_w; job->out_h = out_h;
    job->master_volume = app->master_volume; job->master_muted = app->master_muted;
    snprintf(job->out_path, sizeof(job->out_path), "%s", path);
    job->proj = app->project; /* struct copy */
    /* deep copy timeline */
    job->tl = app->timeline;
    job->tl.layers = NULL; job->tl.clips = NULL; job->tl.layer_cap = 0; job->tl.clip_cap = 0;
    if (app->timeline.layer_count > 0 && app->timeline.layers) {
        job->tl.layers = (gce_tl_layer_t*)malloc((size_t)app->timeline.layer_count * sizeof(gce_tl_layer_t));
        if (job->tl.layers) { memcpy(job->tl.layers, app->timeline.layers, (size_t)app->timeline.layer_count*sizeof(gce_tl_layer_t)); job->tl.layer_cap = app->timeline.layer_count; }
    }
    if (app->timeline.clip_count > 0 && app->timeline.clips) {
        job->tl.clips = (gce_tl_clip_t*)malloc((size_t)app->timeline.clip_count * sizeof(gce_tl_clip_t));
        if (job->tl.clips) { memcpy(job->tl.clips, app->timeline.clips, (size_t)app->timeline.clip_count*sizeof(gce_tl_clip_t)); job->tl.clip_cap = app->timeline.clip_count; }
    }

    pthread_t th;
    if (pthread_create(&th, NULL, export_thread_main, job) != 0) {
        free(job->tl.layers); free(job->tl.clips); free(job);
        pthread_mutex_lock(&app->export_lock); app->export_running=false; pthread_mutex_unlock(&app->export_lock);
        return false;
    }
    pthread_detach(th);
    return true;
}

static void save_project_now(gce_ui_app_t *app) {
    if (!app) return;
    if (!app->project.file_path[0]) return;
    char err[256] = {0};
    if (gce_project_save(&app->project, &app->timeline, (int)app->canvas_ratio, app->canvas_res_index,
                         app->master_volume, app->master_muted, app->project.file_path, err, sizeof(err)) != GCE_OK) {
        snprintf(app->status_msg, sizeof(app->status_msg), "Save failed: %.180s", err[0] ? err : "could not write file");
    } else {
        snprintf(app->status_msg, sizeof(app->status_msg), "Project saved (.gceproj): %.200s", app->project.file_path);
    }
}

static int64_t snap_timeline_ms(gce_ui_app_t *app, int layer_index, int64_t proposed_ms, int64_t dur_ms,
                                const int *exclude_ids, int exclude_n) {
    if (!app) return proposed_ms;
    int content_w = app->timeline.w - 110;
    if (content_w < 1) content_w = 1;
    int64_t span = app->timeline.view_span_ms;
    if (span < 100) span = 100;
    int64_t thresh = (span * 14) / content_w;
    if (thresh < 80) thresh = 80;
    if (thresh > 1000) thresh = 1000;

    int64_t best = proposed_ms;
    int64_t best_dist = thresh + 1;

    int64_t targets[512];
    int tn = 0;
    targets[tn++] = 0;
    targets[tn++] = app->timeline.playhead_ms;
    for (int i = 0; i < app->timeline.clip_count && tn < 510; ++i) {
        const gce_tl_clip_t *c = &app->timeline.clips[i];
        if (c->layer_index != layer_index) continue;
        bool ex = false;
        for (int j = 0; j < exclude_n; ++j) if (exclude_ids && exclude_ids[j] == c->id) { ex = true; break; }
        if (ex) continue;
        targets[tn++] = c->start_ms;
        targets[tn++] = c->start_ms + c->duration_ms;
    }

    for (int i = 0; i < tn; ++i) {
        int64_t t = targets[i];
        int64_t d1 = proposed_ms - t; if (d1 < 0) d1 = -d1;
        if (d1 < best_dist) { best_dist = d1; best = t; }
        int64_t end_ms = proposed_ms + dur_ms;
        int64_t d2 = end_ms - t; if (d2 < 0) d2 = -d2;
        if (d2 < best_dist) { best_dist = d2; best = proposed_ms + (t - end_ms); }
    }

    if (best_dist <= thresh) {
        if (best < 0) best = 0;
        return best;
    }
    return proposed_ms;
}

int gce_ui_window_run(gce_ui_app_t *app) {
    Display *display = XOpenDisplay(NULL);
    if (!display) {
        gce_log(GCE_LOG_ERROR, "ui", "X11 display acilamadi");
        return 1;
    }
    XSetErrorHandler(gce_x_error_handler);

    int screen = DefaultScreen(display);
    Window root = RootWindow(display, screen);
    unsigned long white = WhitePixel(display, screen);
    unsigned long black = BlackPixel(display, screen);

    if (app->width < 1) app->width = 1;
    if (app->height < 1) app->height = 1;
    Window win = XCreateSimpleWindow(display, root, 40, 40, (unsigned)app->width, (unsigned)app->height, 1, white, black);
    XStoreName(display, win, GCE_APP_NAME);
    XSetWindowBackgroundPixmap(display, win, None);

    long event_mask = ExposureMask | KeyPressMask | StructureNotifyMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask;
    XSelectInput(display, win, event_mask);

    Atom wm_delete = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, win, &wm_delete, 1);

    /* XDND drop target */
    Atom xdnd_aware    = XInternAtom(display, "XdndAware", False);
    Atom xdnd_enter    = XInternAtom(display, "XdndEnter", False);
    Atom xdnd_position = XInternAtom(display, "XdndPosition", False);
    Atom xdnd_status   = XInternAtom(display, "XdndStatus", False);
    Atom xdnd_action_copy = XInternAtom(display, "XdndActionCopy", False);
    Atom xdnd_drop     = XInternAtom(display, "XdndDrop", False);
    Atom xdnd_leave    = XInternAtom(display, "XdndLeave", False);
    Atom xdnd_finished = XInternAtom(display, "XdndFinished", False);
    Atom xdnd_selection = XInternAtom(display, "XdndSelection", False);
    Atom xdnd_type_list = XInternAtom(display, "XdndTypeList", False);
    Atom atom_uri_list = XInternAtom(display, "text/uri-list", False);
    Atom atom_text_plain = XInternAtom(display, "text/plain", False);
    long xdnd_ver = 5;
    XChangeProperty(display, win, xdnd_aware, XA_ATOM, 32, PropModeReplace, (unsigned char *)&xdnd_ver, 1);
    Window xdnd_source = None;
    int xdnd_accept = 0;

    XMapWindow(display, win);
    gce_log(GCE_LOG_INFO, "ui", "Frontend baslatildi (project panel, settings, double buffer)");

    GC gc = XCreateGC(display, win, 0, NULL);
    XSetGraphicsExposures(display, gc, False);

    Cursor cur_default = XCreateFontCursor(display, XC_left_ptr);
    Cursor cur_resize_h = XCreateFontCursor(display, XC_sb_h_double_arrow);
    int cursor_mode = 0; /* 0 default, 1 resize-h */
    XDefineCursor(display, win, cur_default);

    gce_ui_layout_t layout;
    gce_ui_layout_compute(&layout, app->width, app->height);
    gce_ui_timeline_set_bounds(&app->timeline, layout.timeline_tracks.x, layout.timeline_tracks.y, layout.timeline_tracks.w, layout.timeline_tracks.h);

    Pixmap back = XCreatePixmap(display, win, (unsigned)app->width, (unsigned)app->height, (unsigned)DefaultDepth(display, screen));

    gce_preview_t preview;
    gce_preview_init(&preview, display, screen);
    app->preview = &preview;

    bool dragging_playhead = false;
    bool panning_timeline = false;
    int pan_last_mx = 0, pan_last_my = 0;
    int drag_asset_id = -1;
    bool drag_asset_active = false;
    int drag_start_mx = 0, drag_start_my = 0;
    int drag_mouse_x = 0, drag_mouse_y = 0;
    /* timeline clip move drag */
    int drag_tl_clip_id = -1;
    bool drag_tl_active = false;
    int64_t drag_tl_press_ms = 0;
    int drag_tl_press_layer = 0;
    int drag_tl_ids[64];
    int64_t drag_tl_orig_start[64];
    int drag_tl_orig_layer_arr[64];
    int drag_tl_count = 0;
    bool drag_tl_trim = false;
    int64_t drag_tl_trim_orig_dur[64];
    int vol_hold = 0; /* 0 none, 1 master-,2 master+,3 vol-,4 vol+,5 fadein-,6 fadein+,7 fadeout-,8 fadeout+,9 op-,10 op+,11 spd-,12 spd+,13 zoom-,14 zoom+,15 sx-,16 sx+,17 sy-,18 sy+,19 cl-,20 cl+,21 cr-,22 cr+,23 ct-,24 ct+,25 cb-,26 cb+ */
    int64_t vol_hold_next = 0;
    /* browser double-click */
    Time browser_last_click_time = 0;
    int browser_last_click_idx = -1;
    int64_t last_tick = now_ms();
    int xfd = ConnectionNumber(display);
    bool dirty = true;
    int64_t last_ui_render = 0;
    int64_t last_prune = 0;
    int last_export_pct = -1;

    while (app && app->running) {
        int64_t now = now_ms();
        int64_t dt = now - last_tick;
        last_tick = now;
        if (now - last_prune > 3000) {
            last_prune = now;
            project_prune_missing_assets(app);
        }
        if (vol_hold != 0 && now >= vol_hold_next) {
            if (vol_hold == 1) { app->master_volume -= 0.01f; if (app->master_volume < 0.0f) app->master_volume = 0.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Master volume: %.0f%%", app->master_volume * 100.0f); }
            else if (vol_hold == 2) { app->master_volume += 0.01f; if (app->master_volume > 2.0f) app->master_volume = 2.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Master volume: %.0f%%", app->master_volume * 100.0f); }
            else if (vol_hold == 3 || vol_hold == 4) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (a) {
                    float delta = (vol_hold == 3) ? -0.01f : 0.01f;
                    a->volume += delta; if (a->volume < 0.0f) a->volume = 0.0f; if (a->volume > 2.0f) a->volume = 2.0f;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Volume: %.0f%%", a->volume * 100.0f);
                }
            } else if (vol_hold >= 5 && vol_hold <= 8) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v || a) {
                    int delta = (vol_hold == 5 || vol_hold == 7) ? -100 : 100;
                    gce_tl_clip_t *primary = gce_ui_timeline_find_clip(&app->timeline, app->timeline.selected_clip_id);
                    gce_tl_clip_t *t = (primary && primary->kind == GCE_TL_CLIP_AUDIO) ? a : (v ? v : a);
                    if (t) {
                        int64_t *fv = (vol_hold == 5 || vol_hold == 6) ? &t->fade_in_ms : &t->fade_out_ms;
                        *fv += delta; if (*fv < 0) *fv = 0; if (*fv > 10000) *fv = 10000;
                        snprintf(app->status_msg, sizeof(app->status_msg), "%s: %.1fs",
                                 (vol_hold == 5 || vol_hold == 6) ? "Fade In" : "Fade Out", (double)*fv / 1000.0);
                    }
                }
            } else if (vol_hold == 9 || vol_hold == 10) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v) {
                    float delta = (vol_hold == 9) ? -0.05f : 0.05f;
                    v->opacity += delta; if (v->opacity < 0.0f) v->opacity = 0.0f; if (v->opacity > 1.0f) v->opacity = 1.0f;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Opacity: %.0f%%", v->opacity * 100.0f);
                }
            } else if (vol_hold == 11 || vol_hold == 12) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v) {
                    float delta = (vol_hold == 11) ? -0.25f : 0.25f;
                    float old_speed = v->speed > 0.0f ? v->speed : 1.0f;
                    float new_speed = old_speed + delta; if (new_speed < 0.25f) new_speed = 0.25f; if (new_speed > 4.0f) new_speed = 4.0f;
                    if (new_speed != old_speed) {
                        int ids[8]; int n=0; ids[n++]=v->id;
                        if (v->link_group_id > 0) for (int i=0;i<app->timeline.clip_count && n<8;++i){ gce_tl_clip_t *cc=&app->timeline.clips[i]; if(cc->link_group_id==v->link_group_id && cc->id!=v->id) ids[n++]=cc->id; }
                        for(int k=0;k<n;++k){ gce_tl_clip_t *cc=gce_ui_timeline_find_clip(&app->timeline,ids[k]); if(!cc) continue; float cc_old=cc->speed>0?cc->speed:1.0f; int64_t src_dur=(int64_t)((double)cc->duration_ms*(double)cc_old); int64_t nd=(int64_t)((double)src_dur/(double)new_speed); if(nd<100) nd=100; cc->duration_ms=nd; cc->speed=new_speed;
                        }
                        snprintf(app->status_msg, sizeof(app->status_msg), "Speed: %.2fx", new_speed);
                    }
                }
            } else if (vol_hold >= 13 && vol_hold <= 18) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v) {
                    float delta = (vol_hold==13||vol_hold==15||vol_hold==17) ? -0.05f : 0.05f;
                    if (vol_hold==13||vol_hold==14) { float z=v->zoom>0.0f?v->zoom:1.0f; z+=delta; if(z<0.1f)z=0.1f; if(z>10.0f)z=10.0f; v->zoom=z; snprintf(app->status_msg,sizeof(app->status_msg),"Zoom: %.0f%%",v->zoom*100.0f); }
                    else if (vol_hold==15||vol_hold==16) { float sx=v->scale_x>0.0f?v->scale_x:1.0f; sx+=delta; if(sx<0.1f)sx=0.1f; if(sx>10.0f)sx=10.0f; v->scale_x=sx; snprintf(app->status_msg,sizeof(app->status_msg),"Scale X: %.2f",v->scale_x); }
                    else { float sy=v->scale_y>0.0f?v->scale_y:1.0f; sy+=delta; if(sy<0.1f)sy=0.1f; if(sy>10.0f)sy=10.0f; v->scale_y=sy; snprintf(app->status_msg,sizeof(app->status_msg),"Scale Y: %.2f",v->scale_y); }
                }
            } else if (vol_hold >= 19 && vol_hold <= 26) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v) {
                    float delta = (vol_hold%2==1) ? -0.01f : 0.01f;
                    float *fp=NULL; const char *nm="";
                    if (vol_hold==19||vol_hold==20){fp=&v->crop_l;nm="Crop L";}
                    else if (vol_hold==21||vol_hold==22){fp=&v->crop_r;nm="Crop R";}
                    else if (vol_hold==23||vol_hold==24){fp=&v->crop_t;nm="Crop T";}
                    else {fp=&v->crop_b;nm="Crop B";}
                    if (fp) {
                        *fp += delta; if (*fp < 0.0f) *fp = 0.0f; if (*fp > 0.99f) *fp = 0.99f;
                        if (v->crop_l + v->crop_r > 0.99f) { if (fp==&v->crop_l) v->crop_l = 0.99f - v->crop_r; else if (fp==&v->crop_r) v->crop_r = 0.99f - v->crop_l; }
                        if (v->crop_t + v->crop_b > 0.99f) { if (fp==&v->crop_t) v->crop_t = 0.99f - v->crop_b; else if (fp==&v->crop_b) v->crop_b = 0.99f - v->crop_t; }
                        snprintf(app->status_msg,sizeof(app->status_msg),"%s: %.0f%%", nm, *fp*100.0f);
                    }
                }
            }
            vol_hold_next = now + 60;
        }
        if (vol_hold != 0 && now >= vol_hold_next) {
            if (vol_hold == 1) { app->master_volume -= 0.01f; if (app->master_volume < 0.0f) app->master_volume = 0.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Master volume: %.0f%%", app->master_volume * 100.0f); }
            else if (vol_hold == 2) { app->master_volume += 0.01f; if (app->master_volume > 2.0f) app->master_volume = 2.0f; snprintf(app->status_msg, sizeof(app->status_msg), "Master volume: %.0f%%", app->master_volume * 100.0f); }
            else if (vol_hold == 3 || vol_hold == 4) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (a) {
                    float delta = (vol_hold == 3) ? -0.01f : 0.01f;
                    a->volume += delta;
                    if (a->volume < 0.0f) a->volume = 0.0f;
                    if (a->volume > 2.0f) a->volume = 2.0f;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Volume: %.0f%%", a->volume * 100.0f);
                }
            } else if (vol_hold >= 5 && vol_hold <= 8) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v || a) {
                    int delta = (vol_hold == 5 || vol_hold == 7) ? -100 : 100;
                    gce_tl_clip_t *primary = gce_ui_timeline_find_clip(&app->timeline, app->timeline.selected_clip_id);
                    gce_tl_clip_t *t = (primary && primary->kind == GCE_TL_CLIP_AUDIO) ? a : (v ? v : a);
                    if (t) {
                        int64_t *fv = (vol_hold == 5 || vol_hold == 6) ? &t->fade_in_ms : &t->fade_out_ms;
                        *fv += delta; if (*fv < 0) *fv = 0; if (*fv > 10000) *fv = 10000;
                        snprintf(app->status_msg, sizeof(app->status_msg), "%s: %.1fs",
                                 (vol_hold == 5 || vol_hold == 6) ? "Fade In" : "Fade Out", (double)*fv / 1000.0);
                    }
                }
            } else if (vol_hold == 9 || vol_hold == 10) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v) {
                    float delta = (vol_hold == 9) ? -0.05f : 0.05f;
                    v->opacity += delta;
                    if (v->opacity < 0.0f) v->opacity = 0.0f;
                    if (v->opacity > 1.0f) v->opacity = 1.0f;
                    snprintf(app->status_msg, sizeof(app->status_msg), "Opacity: %.0f%%", v->opacity * 100.0f);
                }
            } else if (vol_hold == 11 || vol_hold == 12) {
                gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                if (v) {
                    float delta = (vol_hold == 11) ? -0.25f : 0.25f;
                    float old_speed = v->speed > 0.0f ? v->speed : 1.0f;
                    float new_speed = old_speed + delta;
                    if (new_speed < 0.25f) new_speed = 0.25f;
                    if (new_speed > 4.0f) new_speed = 4.0f;
                    if (new_speed != old_speed) {
                        int ids[8]; int n=0; ids[n++]=v->id;
                        if (v->link_group_id > 0) for (int i=0;i<app->timeline.clip_count && n<8;++i){gce_tl_clip_t *cc=&app->timeline.clips[i]; if(cc->link_group_id==v->link_group_id && cc->id!=v->id) ids[n++]=cc->id;}
                        for (int k=0;k<n;++k){ gce_tl_clip_t *cc=gce_ui_timeline_find_clip(&app->timeline, ids[k]); if(!cc) continue;
                            float cc_old = cc->speed > 0.0f ? cc->speed : 1.0f;
                            int64_t src_dur=(int64_t)((double)cc->duration_ms*(double)cc_old);
                            int64_t nd=(int64_t)((double)src_dur/(double)new_speed); if(nd<100) nd=100;
                            cc->duration_ms=nd; cc->speed=new_speed;
                            gce_project_debug_log(&app->project, "SPEED hold clip=%d %.2fx->%.2fx src_dur=%lld new_dur=%lld", cc->id, cc_old, new_speed, (long long)src_dur, (long long)nd);
                        }
                        snprintf(app->status_msg, sizeof(app->status_msg), "Speed: %.2fx", new_speed);
                    }
                }
            }
            vol_hold_next = now + 60;
            dirty = true;
        }
        if (app->playing && dt > 0) {
            app->current_time_ms += dt;
            if (app->current_time_ms > app->timeline.duration_ms) {
                app->current_time_ms = app->timeline.duration_ms;
                app->playing = false;
            }
            /* keep playhead visible, smooth follow */
            int64_t vsp = app->timeline.view_span_ms;
            if (vsp < 100) vsp = 100;
            int64_t follow = app->timeline.view_start_ms + vsp * 60 / 100;
            if (app->current_time_ms > follow || app->current_time_ms < app->timeline.view_start_ms) {
                int64_t nvs = app->current_time_ms - vsp * 60 / 100;
                int64_t max_vs = app->timeline.duration_ms - vsp / 2;
                if (max_vs < 0) max_vs = 0;
                if (nvs < 0) nvs = 0;
                if (nvs > max_vs) nvs = max_vs;
                app->timeline.view_start_ms = nvs;
            }
            dirty = true;
        }
        gce_preview_audio_update(&preview, app->playing, app->current_time_ms, &app->project, &app->timeline);
        gce_preview_set_master(&preview, app->master_volume, app->master_muted);

        /* export progress / completion */
        {
            bool done=false, ok=false; int pct=0; char epath[GCE_MAX_PATH]; char eerr[256];
            pthread_mutex_lock(&app->export_lock);
            if (app->export_done) { done=true; ok=app->export_ok; pct=app->export_percent; snprintf(epath,sizeof(epath),"%s",app->export_path); snprintf(eerr,sizeof(eerr),"%s",app->export_err); app->export_done=false; }
            else if (app->export_running) { pct = app->export_percent; }
            bool running = app->export_running;
            pthread_mutex_unlock(&app->export_lock);
            if (done) {
                if (ok) snprintf(app->status_msg, sizeof(app->status_msg), "Exported MP4: %.200s", epath);
                else snprintf(app->status_msg, sizeof(app->status_msg), "Export failed: %.180s", eerr[0]?eerr:"unknown error");
                last_export_pct = -1;
                dirty = true;
            } else if (running) {
                if (pct != last_export_pct) {
                    snprintf(app->status_msg, sizeof(app->status_msg), "Exporting MP4... %d%%", pct);
                    last_export_pct = pct;
                    dirty = true;
                }
            } else if (last_export_pct != -1) {
                last_export_pct = -1;
            }
        }

        while (XPending(display) > 0) {
            XEvent ev;
            XNextEvent(display, &ev);

            if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wm_delete) {
                app->running = false;
            } else if (ev.type == ClientMessage) {
                Atom msg = (Atom)ev.xclient.message_type;
                if (msg == xdnd_enter) {
                    xdnd_source = (Window)ev.xclient.data.l[0];
                    xdnd_accept = 0;
                    int version = (int)((ev.xclient.data.l[1] >> 24) & 0xff);
                    bool use_list = (ev.xclient.data.l[1] & 1L) != 0;
                    if (version <= 5) {
                        if (use_list) {
                            Atom actual; int fmt; unsigned long n, after; unsigned char *data = NULL;
                            if (XGetWindowProperty(display, xdnd_source, xdnd_type_list, 0, 64, False, XA_ATOM,
                                                   &actual, &fmt, &n, &after, &data) == Success && data) {
                                Atom *types = (Atom *)data;
                                for (unsigned long i = 0; i < n; i++) {
                                    if (types[i] == atom_uri_list || types[i] == atom_text_plain) { xdnd_accept = 1; break; }
                                }
                                XFree(data);
                            }
                        } else {
                            for (int i = 2; i < 5; i++) {
                                Atom t = (Atom)ev.xclient.data.l[i];
                                if (t == atom_uri_list || t == atom_text_plain) { xdnd_accept = 1; break; }
                            }
                        }
                    }
                } else if (msg == xdnd_position) {
                    Window src = (Window)ev.xclient.data.l[0];
                    XClientMessageEvent reply = {0};
                    reply.type = ClientMessage;
                    reply.window = src;
                    reply.message_type = xdnd_status;
                    reply.format = 32;
                    reply.data.l[0] = (long)win;
                    reply.data.l[1] = xdnd_accept ? 1L : 0L; /* accept */
                    reply.data.l[2] = 0; /* empty rectangle */
                    reply.data.l[3] = 0;
                    reply.data.l[4] = xdnd_accept ? (long)xdnd_action_copy : 0L;
                    XSendEvent(display, src, False, NoEventMask, (XEvent *)&reply);
                } else if (msg == xdnd_leave) {
                    xdnd_source = None;
                    xdnd_accept = 0;
                } else if (msg == xdnd_drop) {
                    Window src = (Window)ev.xclient.data.l[0];
                    Time ts = (Time)ev.xclient.data.l[2];
                    if (xdnd_accept) {
                        xdnd_source = src;
                        XConvertSelection(display, xdnd_selection, atom_uri_list, xdnd_selection, win, ts ? ts : CurrentTime);
                    } else {
                        XClientMessageEvent fin = {0};
                        fin.type = ClientMessage; fin.window = src; fin.message_type = xdnd_finished; fin.format = 32;
                        fin.data.l[0] = (long)win; fin.data.l[1] = 0L; fin.data.l[2] = 0L;
                        XSendEvent(display, src, False, NoEventMask, (XEvent *)&fin);
                    }
                }
            } else if (ev.type == SelectionNotify) {
                if (ev.xselection.selection == xdnd_selection && ev.xselection.property != None) {
                    Atom actual; int fmt; unsigned long n, after; unsigned char *data = NULL;
                    if (XGetWindowProperty(display, win, xdnd_selection, 0, 65536, False, AnyPropertyType,
                                           &actual, &fmt, &n, &after, &data) == Success && data) {
                        int imported = 0, failed = 0;
                        char *buf = (char *)malloc(n + 1);
                        if (buf) {
                            memcpy(buf, data, n); buf[n] = '\0';
                            char *save = NULL;
                            for (char *line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
                                char path[2048];
                                if (strncmp(line, "file://", 7) == 0) {
                                    const char *p = line + 7;
                                    size_t j = 0;
                                    for (size_t i = 0; p[i] && j + 1 < sizeof(path); i++) {
                                        if (p[i] == '%' && p[i+1] && p[i+2]) {
                                            char hex[3] = {p[i+1], p[i+2], 0};
                                            path[j++] = (char)strtol(hex, NULL, 16);
                                            i += 2;
                                        } else path[j++] = p[i];
                                    }
                                    path[j] = '\0';
                                } else {
                                    snprintf(path, sizeof(path), "%s", line);
                                }
                                if (!path[0]) continue;
                                char err[256] = {0};
                                int r = gce_project_import_path(&app->project, app->selected_bin_id, path, err, sizeof(err));
                                if (r > 0) imported += r; else failed++;
                            }
                            free(buf);
                        }
                        XFree(data);
                        XDeleteProperty(display, win, xdnd_selection);
                        if (imported > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Imported %d item(s) via drop%s", imported, failed ? " (some failed)" : "");
                        else if (failed > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Drop import failed");
                        dirty = true;
                    }
                    if (xdnd_source != None) {
                        XClientMessageEvent fin = {0};
                        fin.type = ClientMessage; fin.window = xdnd_source; fin.message_type = xdnd_finished; fin.format = 32;
                        fin.data.l[0] = (long)win; fin.data.l[1] = 1L; fin.data.l[2] = (long)xdnd_action_copy;
                        XSendEvent(display, xdnd_source, False, NoEventMask, (XEvent *)&fin);
                    }
                    xdnd_source = None;
                    xdnd_accept = 0;
                }
            } else if (ev.type == Expose) {
                if (back) { XCopyArea(display, back, win, gc, 0, 0, (unsigned)app->width, (unsigned)app->height, 0, 0); XFlush(display); }
            } else if (ev.type == ConfigureNotify) {
                while (XCheckTypedWindowEvent(display, win, ConfigureNotify, &ev)) {}
                int nw = ev.xconfigure.width < 1 ? 1 : ev.xconfigure.width;
                int nh = ev.xconfigure.height < 1 ? 1 : ev.xconfigure.height;
                if (nw != app->width || nh != app->height || !back) {
                    app->width = nw; app->height = nh;
                    if (back) XFreePixmap(display, back);
                    back = XCreatePixmap(display, win, (unsigned)app->width, (unsigned)app->height, (unsigned)DefaultDepth(display, screen));
                }
                gce_ui_layout_compute(&layout, app->width, app->height);
                gce_ui_timeline_set_bounds(&app->timeline, layout.timeline_tracks.x, layout.timeline_tracks.y, layout.timeline_tracks.w, layout.timeline_tracks.h);
                if (back) { render_frame(display, win, back, gc, &layout, app, black, drag_asset_active, drag_asset_id, drag_mouse_x, drag_mouse_y, &preview); XFlush(display); dirty = false; } else { dirty = true; }
            } else if (ev.type == KeyPress) {
                if (app->prompt_open) {
                    prompt_handle_key(app, &ev);
                    dirty = true;
                } else {
                    KeySym key = XLookupKeysym(&ev.xkey, 0);
                    bool ctrl = (ev.xkey.state & ControlMask) != 0;
                    bool shift = (ev.xkey.state & ShiftMask) != 0;
                    if (ctrl && (key == XK_z || key == XK_Z)) {
                        if (undo_pop(app)) {
                            app->current_time_ms = app->timeline.playhead_ms;
                            snprintf(app->status_msg, sizeof(app->status_msg), "Undo");
                        } else {
                            snprintf(app->status_msg, sizeof(app->status_msg), "Nothing to undo");
                        }
                    } else if (ctrl && (key == XK_a || key == XK_A)) {
                        for (int i = 0; i < app->timeline.clip_count; ++i)
                            app->timeline.clips[i].selected = true;
                        if (app->timeline.clip_count > 0)
                            app->timeline.selected_clip_id = app->timeline.clips[app->timeline.clip_count - 1].id;
                        for (int i = 0; i < GCE_MAX_ASSETS; ++i)
                            if (app->project.assets[i].used) app->project.assets[i].selected = true;
                        snprintf(app->status_msg, sizeof(app->status_msg), "Select all");
                    } else if (ctrl && (key == XK_c || key == XK_C)) {
                        timeline_copy_selected(app);
                    } else if (ctrl && (key == XK_v || key == XK_V)) {
                        undo_push(app);
                        timeline_paste(app);
                    } else if (ctrl && shift && (key == XK_s || key == XK_S)) {
                        char defp[GCE_MAX_PATH];
                        if (app->project.file_path[0]) snprintf(defp, sizeof(defp), "%s", app->project.file_path);
                        else default_project_path(app, defp, sizeof(defp));
                        prompt_open(app, GCE_PROMPT_SAVE_PROJECT, "Save project file (.gceproj). Path:", defp);
                    } else if (ctrl && (key == XK_s || key == XK_S)) {
                        if (!app->project.file_path[0]) default_project_path(app, app->project.file_path, sizeof(app->project.file_path));
                        save_project_now(app);
                    } else if (ctrl && (key == XK_o || key == XK_O)) {
                        prompt_open(app, GCE_PROMPT_LOAD_PROJECT, "Open project file (.gceproj). Path:", app->project.file_path);
                    } else if (ctrl && (key == XK_i || key == XK_I)) {
                        prompt_open(app, GCE_PROMPT_IMPORT_MEDIA, "Import media", "");
                    } else if (!ctrl && (key == XK_x || key == XK_X)) {
                        timeline_cut_at_playhead(app);
                    } else if (key == XK_Delete || key == XK_BackSpace) {
                        int sel_ids[128]; int sel_n = 0;
                        for (int i = 0; i < app->timeline.clip_count && sel_n < 128; ++i)
                            if (app->timeline.clips[i].selected) sel_ids[sel_n++] = app->timeline.clips[i].id;
                        if (sel_n == 0 && app->timeline.selected_clip_id >= 0) sel_ids[sel_n++] = app->timeline.selected_clip_id;
                        if (sel_n > 0) {
                            undo_push(app);
                            int removed = 0;
                            for (int i = 0; i < sel_n; ++i) {
                                if (gce_ui_timeline_find_clip(&app->timeline, sel_ids[i])) {
                                    gce_ui_timeline_delete_clip(&app->timeline, sel_ids[i]);
                                    removed++;
                                }
                            }
                            if (removed > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Deleted %d clip component(s)", removed);
                            else { undo_pop(app); snprintf(app->status_msg, sizeof(app->status_msg), "Nothing to delete"); }
                        } else {
                            int li = app->timeline.selected_layer_index;
                            if (li >= 0 && li < app->timeline.layer_count) {
                                undo_push(app);
                                int moved = gce_ui_timeline_delete_gap_at(&app->timeline, li, app->current_time_ms);
                                if (moved > 0) snprintf(app->status_msg, sizeof(app->status_msg), "Gap closed on track %d (%d clip(s) shifted)", li + 1, moved);
                                else { undo_pop(app); snprintf(app->status_msg, sizeof(app->status_msg), "No gap at playhead on selected track"); }
                            } else {
                                snprintf(app->status_msg, sizeof(app->status_msg), "Select a clip or track to delete");
                            }
                        }
                    } else if (key == XK_Escape) {
                        if (app->ctx_menu_type != GCE_CTX_NONE) app->ctx_menu_type = GCE_CTX_NONE;
                        else if (app->settings_open) app->settings_open = false;
                    } else if (key == XK_space) app->playing = !app->playing;
                    else if (key == XK_Left) { app->current_time_ms -= 1000; if (app->current_time_ms < 0) app->current_time_ms = 0; }
                    else if (key == XK_Right) { app->current_time_ms += 1000; if (app->current_time_ms > app->timeline.duration_ms) app->current_time_ms = app->timeline.duration_ms; int64_t vs=app->timeline.view_start_ms, vsp=app->timeline.view_span_ms; if(vsp<100)vsp=100; if(app->current_time_ms < vs || app->current_time_ms > vs+vsp*95/100){ app->timeline.view_start_ms=app->current_time_ms-vsp/5; if(app->timeline.view_start_ms<0) app->timeline.view_start_ms=0; } }
                    else if (key == XK_Home) app->current_time_ms = 0;
                    else if (key == XK_End) app->current_time_ms = app->timeline.duration_ms;
                    else if (!ctrl && (key == XK_n || key == XK_N)) prompt_open(app, GCE_PROMPT_NEW_PROJECT, "New project (choose folder & file name):", "Untitled Project.gceproj");
                    else if (!ctrl && (key == XK_i || key == XK_I)) prompt_open(app, GCE_PROMPT_IMPORT_MEDIA, "Import media", "");
                    else if (!ctrl && (key == XK_s || key == XK_S)) {
                        if (app->project.file_path[0]) save_project_now(app);
                        else {
                            char defp[GCE_MAX_PATH];
                            default_project_path(app, defp, sizeof(defp));
                            prompt_open(app, GCE_PROMPT_SAVE_PROJECT, "Save project file (.gceproj). Path:", defp);
                        }
                    } else if (!ctrl && (key == XK_e || key == XK_E)) {
                        char defp[GCE_MAX_PATH];
                        const char *home = getenv("HOME");
                        const char *name = app->project.name[0] ? app->project.name : "Untitled Project";
                        char safe[GCE_MAX_NAME]; size_t j = 0;
                        for (size_t i = 0; name[i] && j + 1 < sizeof(safe); ++i) {
                            unsigned char c = (unsigned char)name[i];
                            safe[j++] = (c == '/' || c == '\\' || c < 32) ? '_' : (char)c;
                        }
                        safe[j] = '\0'; if (!safe[0]) snprintf(safe, sizeof(safe), "Untitled Project");
                        if (home && home[0]) snprintf(defp, sizeof(defp), "%s/%s.mp4", home, safe);
                        else snprintf(defp, sizeof(defp), "%s.mp4", safe);
                        prompt_open(app, GCE_PROMPT_EXPORT_PROJECT, "Export MP4 video. Path:", defp);
                    } else if (!ctrl && (key == XK_o || key == XK_O)) prompt_open(app, GCE_PROMPT_LOAD_PROJECT, "Open project file (.gceproj). Path:", app->project.file_path);
                    else if (key == XK_Insert || key == XK_KP_Insert) {
                        if (app->selected_asset_id < 0) {
                            snprintf(app->status_msg, sizeof(app->status_msg), "Select a project asset first, then press Insert to add to timeline");
                        } else {
                            const gce_asset_t *asset = NULL;
                            for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
                                if (app->project.assets[i].used && app->project.assets[i].id == app->selected_asset_id) { asset = &app->project.assets[i]; break; }
                            }
                            if (!asset) {
                                snprintf(app->status_msg, sizeof(app->status_msg), "Selected asset not found");
                            } else {
                                if (app->timeline.layer_count == 0) gce_ui_timeline_add_layer(&app->timeline);
                                int layer_idx = 0;
                                if (app->timeline.selected_clip_id >= 0) {
                                    for (int i = 0; i < app->timeline.clip_count; ++i) {
                                        if (app->timeline.clips[i].id == app->timeline.selected_clip_id) { layer_idx = app->timeline.clips[i].layer_index; break; }
                                    }
                                }
                                if (layer_idx < 0 || layer_idx >= app->timeline.layer_count) layer_idx = 0;
                                bool hv = false, ha = false;
                                if (asset->type == GCE_ASSET_VIDEO) { hv = true; ha = true; }
                                else if (asset->type == GCE_ASSET_AUDIO) { hv = false; ha = true; }
                                else if (asset->type == GCE_ASSET_IMAGE) { hv = true; ha = false; }
                                else { hv = true; ha = false; }
                                /* respect layer kind for overwrite/insert */
                                gce_tl_layer_kind_t lk = app->timeline.layers[layer_idx].kind;
                                if (lk == GCE_TL_LAYER_VIDEO) ha = false;
                                if (lk == GCE_TL_LAYER_AUDIO) hv = false;
                                bool ov_v = hv, ov_a = ha;
                                /* visual-only media (image/unknown) should clear audio in the same region on AV tracks */
                                if (hv && !ha && lk == GCE_TL_LAYER_AV &&
                                    (asset->type == GCE_ASSET_IMAGE || asset->type == GCE_ASSET_UNKNOWN)) {
                                    ov_a = true;
                                }
                                int64_t clip_dur = (asset->duration_ms > 0) ? asset->duration_ms : 60000;
                                if (ov_v || ov_a) {
                                    gce_ui_timeline_overwrite_range(&app->timeline, layer_idx, ov_v, ov_a,
                                                                    app->current_time_ms, app->current_time_ms + clip_dur, -1, 0, NULL, 0);
                                }
                                int cid = gce_ui_timeline_add_clip(&app->timeline, layer_idx, asset->id, hv, ha,
                                                                   app->current_time_ms, clip_dur, asset->name);
                                if (cid >= 0) {
                                    snprintf(app->status_msg, sizeof(app->status_msg), "Added to timeline (Layer %d): %s", layer_idx + 1, asset->name);
                                } else {
                                    snprintf(app->status_msg, sizeof(app->status_msg), "Failed to add clip to timeline");
                                }
                            }
                        }
                    }
                    dirty = true;
                }
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button1 && !(ev.xbutton.state & Mod1Mask)) {
                int mx = ev.xbutton.x, my = ev.xbutton.y;
                if (app->fade_color_picker != 0) {
                    gce_rect_t pr = fade_color_popup_rect(&layout.essential_sound);
                    if (gce_rect_contains(&pr, mx, my)) {
                        int idx = (my - (pr.y + 4)) / 22;
                        if (idx >= 0 && idx < K_FADE_COLOR_N) {
                            undo_push(app);
                            gce_tl_clip_t *v2=NULL,*a2=NULL; inspector_get_targets(app,&v2,&a2);
                            gce_tl_clip_t *primary = gce_ui_timeline_find_clip(&app->timeline, app->timeline.selected_clip_id);
                            gce_tl_clip_t *t = (primary && primary->kind == GCE_TL_CLIP_AUDIO) ? a2 : (v2 ? v2 : a2);
                            uint32_t col = k_fade_colors[idx].color;
                            if (t) { if (app->fade_color_picker == 1) t->fade_in_color = col; else t->fade_out_color = col; }
                            snprintf(app->status_msg, sizeof(app->status_msg), "%s: %s", app->fade_color_picker==1?"Fade In":"Fade Out", k_fade_colors[idx].name);
                        }
                    }
                    app->fade_color_picker = 0;
                    dirty = true;
                } else if (app->ctx_menu_type != GCE_CTX_NONE) {
                    int mi = ctx_menu_item_at(app, mx, my);
                    if (mi >= 0) {
                        ctx_menu_execute(app, mi);
                    } else {
                        app->ctx_menu_type = GCE_CTX_NONE;
                    }
                    dirty = true;
                } else if (app->prompt_open) {
                    if (prompt_is_browser(app->prompt_mode)) {
                        gce_rect_t p, list;
                        browser_get_geom(&layout, &p, &list);
                        bool is_save = prompt_is_save_picker(app->prompt_mode);
                        bool is_import = (app->prompt_mode == GCE_PROMPT_IMPORT_MEDIA);
                        bool is_load = (app->prompt_mode == GCE_PROMPT_LOAD_PROJECT);
                        if (is_save) { list.h -= 44; if (list.h < 40) list.h = 40; }
                        if (gce_rect_contains(&list, mx, my)) {
                            int line_h = 18;
                            int visible = list.h / line_h;
                            if (visible < 1) visible = 1;
                            int start = app->browser_scroll;
                            if (start < 0) start = 0;
                            int max_start = app->browser_count - visible;
                            if (max_start < 0) max_start = 0;
                            if (start > max_start) start = max_start;
                            app->browser_scroll = start;
                            int idx = start + (my - list.y) / line_h;
                            if (idx >= 0 && idx < app->browser_count) {
                                gce_browser_entry_t *e = &app->browser_entries[idx];
                                bool ctrl = (ev.xbutton.state & ControlMask) != 0;
                                if (strcmp(e->name, "..") == 0) {
                                    browser_go_up(app);
                                    browser_last_click_idx = -1;
                                } else if (e->is_dir) {
                                    browser_last_click_time = ev.xbutton.time;
                                    browser_last_click_idx = idx;
                                    browser_clear_selection(app);
                                    app->browser_selected = idx;
                                    char path[GCE_MAX_PATH];
                                    browser_path_join(path, sizeof(path), app->browser_dir, e->name);
                                    browser_load_dir(app, path);
                                    browser_last_click_idx = -1;
                                } else if (is_import) {
                                    bool shift = (ev.xbutton.state & ShiftMask) != 0;
                                    if (ctrl) {
                                        e->selected = !e->selected;
                                        app->browser_selected = idx;
                                        browser_last_click_idx = -1;
                                    } else if (shift && app->browser_selected >= 0 && app->browser_selected < app->browser_count) {
                                        int lo = app->browser_selected < idx ? app->browser_selected : idx;
                                        int hi = app->browser_selected > idx ? app->browser_selected : idx;
                                        browser_clear_selection(app);
                                        for (int si = lo; si <= hi; ++si) {
                                            if (si >= 0 && si < app->browser_count && !app->browser_entries[si].is_dir && strcmp(app->browser_entries[si].name, "..") != 0)
                                                app->browser_entries[si].selected = true;
                                        }
                                        browser_last_click_idx = -1;
                                    } else {
                                        bool dbl = (idx == browser_last_click_idx &&
                                                    (ev.xbutton.time - browser_last_click_time) <= 400);
                                        browser_last_click_time = ev.xbutton.time;
                                        browser_last_click_idx = idx;
                                        browser_clear_selection(app);
                                        app->browser_selected = idx;
                                        e->selected = true;
                                        if (dbl) {
                                            char path[GCE_MAX_PATH];
                                            browser_path_join(path, sizeof(path), app->browser_dir, e->name);
                                            char err[256] = "";
                                            int r = gce_project_import_path(&app->project, app->selected_bin_id, path, err, sizeof(err));
                                            if (r < 0) snprintf(app->status_msg, sizeof(app->status_msg), "Import error: %.180s", err[0] ? err : "failed");
                                            else snprintf(app->status_msg, sizeof(app->status_msg), "Imported: %.180s", e->name);
                                            prompt_close(app);
                                            browser_last_click_idx = -1;
                                        }
                                    }
                                } else if (is_load) {
                                    bool dbl = (idx == browser_last_click_idx &&
                                                (ev.xbutton.time - browser_last_click_time) <= 400);
                                    browser_last_click_time = ev.xbutton.time;
                                    browser_last_click_idx = idx;
                                    browser_clear_selection(app);
                                    app->browser_selected = idx;
                                    e->selected = true;
                                    char path[GCE_MAX_PATH];
                                    browser_path_join(path, sizeof(path), app->browser_dir, e->name);
                                    snprintf(app->prompt_buf, sizeof(app->prompt_buf), "%s", path);
                                    app->prompt_len = (int)strlen(app->prompt_buf);
                                    if (dbl) {
                                        prompt_submit(app);
                                        browser_last_click_idx = -1;
                                    }
                                } else if (is_save) {
                                    browser_last_click_time = ev.xbutton.time;
                                    browser_last_click_idx = idx;
                                    browser_clear_selection(app);
                                    app->browser_selected = idx;
                                    e->selected = true;
                                    snprintf(app->prompt_buf, sizeof(app->prompt_buf), "%s", e->name);
                                    app->prompt_len = (int)strlen(app->prompt_buf);
                                }
                            }
                        }
                    }
                } else {
                    drag_asset_id = -1;
                    drag_asset_active = false;
                    int canvas_item = settings_canvas_item_at(&layout, app, mx, my);
                    int res_item = settings_res_item_at(&layout, app, mx, my);
                    if (app->chroma_pick_mode && gce_rect_contains(&layout.program, mx, my)) {
                        uint32_t picked = 0;
                        if (gce_preview_pick_color(&preview, mx, my, &picked)) {
                            gce_tl_clip_t *ev=NULL,*ea=NULL; inspector_get_targets(app,&ev,&ea);
                            if (ev) { undo_push(app); ev->chroma_color = picked; ev->chroma_enabled = true; snprintf(app->status_msg,sizeof(app->status_msg),"Chroma color: #%06X", (unsigned)picked); }
                        } else {
                            snprintf(app->status_msg,sizeof(app->status_msg),"Chroma pick: click on video");
                        }
                    } else if (gce_rect_contains(&layout.settings_btn, mx, my)) {
                        app->settings_open = !app->settings_open;
                    } else if (canvas_item >= 0) {
                        app->canvas_ratio = (gce_canvas_ratio_t)canvas_item;
                        app->canvas_res_index = 0;
                        {
                            int rc = 0;
                            const gce_res_preset_t *rp = canvas_resolution_presets(app->canvas_ratio, &rc);
                            snprintf(app->status_msg, sizeof(app->status_msg), "Output canvas: %s  |  Resolution: %s",
                                     gce_canvas_options()[canvas_item].label, (rc > 0 ? rp[0].label : ""));
                        }
                        /* keep settings open */
                    } else if (res_item >= 0) {
                        int rc = 0;
                        const gce_res_preset_t *rp = canvas_resolution_presets(app->canvas_ratio, &rc);
                        if (res_item < rc) {
                            app->canvas_res_index = res_item;
                            snprintf(app->status_msg, sizeof(app->status_msg), "Output resolution: %s", rp[res_item].label);
                        }
                        /* keep settings open */
                    } else if (app->settings_open && !gce_rect_contains(&layout.settings_panel, mx, my)) {
                        app->settings_open = false;
                    } else if (gce_rect_contains(&layout.project_new_btn, mx, my)) {
                        prompt_open(app, GCE_PROMPT_NEW_PROJECT, "New project (choose folder & file name):", "Untitled Project.gceproj");
                    } else if (gce_rect_contains(&layout.project_open_btn, mx, my)) {
                        prompt_open(app, GCE_PROMPT_LOAD_PROJECT, "Open project file (.gceproj). Path:", app->project.file_path);
                    } else if (gce_rect_contains(&layout.project_import_btn, mx, my)) {
                        prompt_open(app, GCE_PROMPT_IMPORT_MEDIA, "Import media", "");
                    } else if (gce_rect_contains(&layout.project_save_btn, mx, my)) {
                        if (app->project.file_path[0]) save_project_now(app);
                        else {
                            char defp[GCE_MAX_PATH];
                            default_project_path(app, defp, sizeof(defp));
                            prompt_open(app, GCE_PROMPT_SAVE_PROJECT, "Save project file (.gceproj). Path:", defp);
                        }
                    } else if (gce_rect_contains(&layout.project_export_btn, mx, my)) {
                        char defp[GCE_MAX_PATH];
                        const char *home = getenv("HOME");
                        const char *name = app->project.name[0] ? app->project.name : "Untitled Project";
                        char safe[GCE_MAX_NAME]; size_t j = 0;
                        for (size_t i = 0; name[i] && j + 1 < sizeof(safe); ++i) {
                            unsigned char c = (unsigned char)name[i];
                            safe[j++] = (c == '/' || c == '\\' || c < 32) ? '_' : (char)c;
                        }
                        safe[j] = '\0'; if (!safe[0]) snprintf(safe, sizeof(safe), "Untitled Project");
                        if (home && home[0]) snprintf(defp, sizeof(defp), "%s/%s.mp4", home, safe);
                        else snprintf(defp, sizeof(defp), "%s.mp4", safe);
                        prompt_open(app, GCE_PROMPT_EXPORT_PROJECT, "Export MP4 video. Path:", defp);
                    } else if (gce_rect_contains(&layout.right_tab_inspector, mx, my)) {
                        app->right_tab = GCE_RIGHT_TAB_INSPECTOR;
                    } else if (gce_rect_contains(&layout.right_tab_effect, mx, my)) {
                        app->right_tab = GCE_RIGHT_TAB_EFFECT;
                    } else if (app->right_tab == GCE_RIGHT_TAB_INSPECTOR && inspector_handle_click(app, &layout, mx, my)) {
                        /* handled by inspector control */
                        gce_tl_clip_t *v=NULL,*a=NULL; inspector_get_targets(app,&v,&a);
                        gce_ins_action_t act = inspector_action_at(&layout.essential_sound, v!=NULL, a!=NULL, mx, my, app->inspector_scroll_y);
                        if (act == GCE_INS_ACT_VOL_DEC) { vol_hold = 3; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_VOL_INC) { vol_hold = 4; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_FADE_IN_DEC) { vol_hold = 5; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_FADE_IN_INC) { vol_hold = 6; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_FADE_OUT_DEC) { vol_hold = 7; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_FADE_OUT_INC) { vol_hold = 8; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_OPACITY_DEC) { vol_hold = 9; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_OPACITY_INC) { vol_hold = 10; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_SPEED_DEC) { vol_hold = 11; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_SPEED_INC) { vol_hold = 12; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_ZOOM_DEC) { vol_hold = 13; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_ZOOM_INC) { vol_hold = 14; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_SCALE_X_DEC) { vol_hold = 15; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_SCALE_X_INC) { vol_hold = 16; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_SCALE_Y_DEC) { vol_hold = 17; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_SCALE_Y_INC) { vol_hold = 18; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_L_DEC) { vol_hold = 19; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_L_INC) { vol_hold = 20; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_R_DEC) { vol_hold = 21; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_R_INC) { vol_hold = 22; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_T_DEC) { vol_hold = 23; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_T_INC) { vol_hold = 24; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_B_DEC) { vol_hold = 25; vol_hold_next = now_ms() + 350; }
                        else if (act == GCE_INS_ACT_CROP_B_INC) { vol_hold = 26; vol_hold_next = now_ms() + 350; }
                    } else if (app->right_tab == GCE_RIGHT_TAB_EFFECT && effect_handle_click(app, &layout, mx, my)) {
                        /* handled */
                    } else if (gce_rect_contains(&layout.audio_meters, mx, my)) {
                        const gce_rect_t *r = &layout.audio_meters;
                        gce_rect_t btn_m = {r->x + 8, r->y + 46, 36, 20};
                        gce_rect_t btn_d = {r->x + 48, r->y + 46, 24, 20};
                        gce_rect_t btn_u = {r->x + 76, r->y + 46, 24, 20};
                        if (gce_rect_contains(&btn_m, mx, my)) {
                            app->master_muted = !app->master_muted;
                            snprintf(app->status_msg, sizeof(app->status_msg), "Master: %s", app->master_muted ? "Muted" : "Unmuted");
                        } else if (gce_rect_contains(&btn_d, mx, my)) {
                            app->master_volume -= 0.01f; if (app->master_volume < 0.0f) app->master_volume = 0.0f;
                            snprintf(app->status_msg, sizeof(app->status_msg), "Master volume: %.0f%%", app->master_volume * 100.0f);
                            vol_hold = 1; vol_hold_next = now_ms() + 350;
                        } else if (gce_rect_contains(&btn_u, mx, my)) {
                            app->master_volume += 0.01f; if (app->master_volume > 2.0f) app->master_volume = 2.0f;
                            snprintf(app->status_msg, sizeof(app->status_msg), "Master volume: %.0f%%", app->master_volume * 100.0f);
                            vol_hold = 2; vol_hold_next = now_ms() + 350;
                        }
                    } else if (gce_rect_contains(&layout.play_btn, mx, my)) {
                        app->playing = !app->playing;
                    } else if (gce_rect_contains(&layout.stop_btn, mx, my)) {
                        app->playing = false; app->current_time_ms = 0;
                    } else if (project_click(display, back, gc, &layout, app, NULL, mx, my, (ev.xbutton.state & ControlMask)!=0, (ev.xbutton.state & ShiftMask)!=0)) {
                        if (app->selected_asset_id >= 0) {
                            drag_asset_id = app->selected_asset_id;
                            drag_asset_active = false;
                            drag_start_mx = mx; drag_start_my = my;
                        } else {
                            drag_asset_id = -1;
                            drag_asset_active = false;
                        }
                    } else if (gce_ui_timeline_hit_test(&app->timeline, mx, my) || gce_rect_contains(&layout.timeline_tracks, mx, my)) {
                        drag_asset_id = -1; drag_asset_active = false;
                        int label_w, ruler_h, content_x, content_w, tracks_y, tracks_h;
                        gce_ui_timeline_get_geom(&app->timeline, &label_w, &ruler_h, &content_x, &content_w, &tracks_y, &tracks_h);
                        if (my < tracks_y) {
                            dragging_playhead = true;
                            gce_ui_timeline_set_playhead_from_x(&app->timeline, mx);
                            app->current_time_ms = app->timeline.playhead_ms;
                        } else if (mx < content_x) {
                            /* track label/header area: select track */
                            int li = gce_ui_timeline_layer_at_y(&app->timeline, my);
                            gce_ui_timeline_clear_selection(&app->timeline);
                            gce_ui_timeline_select_layer(&app->timeline, li);
                            drag_tl_clip_id = -1; drag_tl_active = false; drag_tl_count = 0;
                            if (li >= 0) snprintf(app->status_msg, sizeof(app->status_msg), "Track selected: %s", app->timeline.layers[li].name);
                            else snprintf(app->status_msg, sizeof(app->status_msg), "No track selected");
                        } else {
                            bool ctrl = (ev.xbutton.state & ControlMask) != 0;
                            int hit_before = gce_ui_timeline_clip_at(&app->timeline, mx, my);
                            bool hit_was_selected = false;
                            int sel_count_before = 0;
                            for (int i = 0; i < app->timeline.clip_count; ++i) {
                                if (app->timeline.clips[i].selected) {
                                    sel_count_before++;
                                    if (app->timeline.clips[i].id == hit_before) hit_was_selected = true;
                                }
                            }
                            bool preserve_multi_drag = (!ctrl && hit_before >= 0 && hit_was_selected && sel_count_before > 1);

                            int cid = -1;
                            if (preserve_multi_drag) {
                                cid = hit_before;
                                app->timeline.selected_layer_index = gce_ui_timeline_layer_at_y(&app->timeline, my);
                                if (app->timeline.selected_clip_id < 0) app->timeline.selected_clip_id = cid;
                            } else {
                                cid = gce_ui_timeline_select_at(&app->timeline, mx, my, ctrl);
                            }

                            if (cid >= 0) {
                                drag_tl_clip_id = -1; drag_tl_active = false; drag_tl_count = 0; drag_tl_trim = false;
                                if (!ctrl) {
                                    /* right edge trim? */
                                    gce_tl_clip_t *hitc = gce_ui_timeline_find_clip(&app->timeline, cid);
                                    int right_x = hitc ? gce_ui_timeline_x_from_ms(&app->timeline, hitc->start_ms + hitc->duration_ms) : -9999;
                                    if (hitc && mx >= right_x - 6 && mx <= right_x + 6) {
                                        drag_tl_trim = true;
                                        drag_tl_clip_id = cid;
                                        drag_tl_press_ms = gce_ui_timeline_ms_from_x(&app->timeline, mx);
                                        drag_tl_press_layer = gce_ui_timeline_layer_at_y(&app->timeline, my);
                                        /* build trim set: clicked + linked group */
                                        int include_ids[64]; int include_n = 0;
                                        include_ids[include_n++] = cid;
                                        int group = hitc->link_group_id;
                                        if (group > 0) {
                                            for (int i = 0; i < app->timeline.clip_count && include_n < 64; ++i) {
                                                if (app->timeline.clips[i].link_group_id == group) {
                                                    bool exists=false; for(int k=0;k<include_n;k++) if(include_ids[k]==app->timeline.clips[i].id){exists=true;break;}
                                                    if (!exists) include_ids[include_n++] = app->timeline.clips[i].id;
                                                }
                                            }
                                        }
                                        drag_tl_count = 0;
                                        for (int i = 0; i < include_n && drag_tl_count < 64; ++i) {
                                            gce_tl_clip_t *cc = gce_ui_timeline_find_clip(&app->timeline, include_ids[i]);
                                            if (!cc) continue;
                                            drag_tl_ids[drag_tl_count] = cc->id;
                                            drag_tl_orig_start[drag_tl_count] = cc->start_ms;
                                            drag_tl_orig_layer_arr[drag_tl_count] = cc->layer_index;
                                            drag_tl_trim_orig_dur[drag_tl_count] = cc->duration_ms;
                                            drag_tl_count++;
                                        }
                                    } else {
                                    /* arm clip move drag */
                                    drag_tl_clip_id = cid;
                                    drag_tl_press_ms = gce_ui_timeline_ms_from_x(&app->timeline, mx);
                                    drag_tl_press_layer = gce_ui_timeline_layer_at_y(&app->timeline, my);

                                    /* Build drag set: selected clips (+ linked groups) when multi-dragging, else clicked+linked group */
                                    int include_ids[64]; int include_n = 0;
                                    if (preserve_multi_drag) {
                                        for (int i = 0; i < app->timeline.clip_count && include_n < 64; ++i) {
                                            if (app->timeline.clips[i].selected) include_ids[include_n++] = app->timeline.clips[i].id;
                                        }
                                    } else {
                                        include_ids[include_n++] = cid;
                                        int group = 0;
                                        for (int i = 0; i < app->timeline.clip_count; ++i) if (app->timeline.clips[i].id == cid) { group = app->timeline.clips[i].link_group_id; break; }
                                        if (group > 0) {
                                            for (int i = 0; i < app->timeline.clip_count && include_n < 64; ++i) {
                                                if (app->timeline.clips[i].link_group_id == group) {
                                                    bool exists = false;
                                                    for (int k = 0; k < include_n; ++k) if (include_ids[k] == app->timeline.clips[i].id) { exists = true; break; }
                                                    if (!exists) include_ids[include_n++] = app->timeline.clips[i].id;
                                                }
                                            }
                                        }
                                    }
                                    /* also include linked counterparts of any selected clip */
                                    for (int k = 0; k < include_n && include_n < 64; ++k) {
                                        int gid = 0;
                                        for (int i = 0; i < app->timeline.clip_count; ++i) if (app->timeline.clips[i].id == include_ids[k]) { gid = app->timeline.clips[i].link_group_id; break; }
                                        if (gid <= 0) continue;
                                        for (int i = 0; i < app->timeline.clip_count && include_n < 64; ++i) {
                                            if (app->timeline.clips[i].link_group_id != gid) continue;
                                            bool exists = false;
                                            for (int j = 0; j < include_n; ++j) if (include_ids[j] == app->timeline.clips[i].id) { exists = true; break; }
                                            if (!exists) include_ids[include_n++] = app->timeline.clips[i].id;
                                        }
                                    }

                                    for (int k = 0; k < include_n && drag_tl_count < 64; ++k) {
                                        gce_tl_clip_t *c = gce_ui_timeline_find_clip(&app->timeline, include_ids[k]);
                                        if (!c) continue;
                                        drag_tl_ids[drag_tl_count] = c->id;
                                        drag_tl_orig_start[drag_tl_count] = c->start_ms;
                                        drag_tl_orig_layer_arr[drag_tl_count] = c->layer_index;
                                        drag_tl_count++;
                                    }
                                    snprintf(app->status_msg, sizeof(app->status_msg), "Clip selected (drag to move%s)", drag_tl_count > 1 ? ", multiple" : "");
                                    }
                                } else {
                                    int sel_count = 0;
                                    for (int i = 0; i < app->timeline.clip_count; ++i) if (app->timeline.clips[i].selected) sel_count++;
                                    snprintf(app->status_msg, sizeof(app->status_msg), "Selection updated (%d clip component(s))", sel_count);
                                }
                            } else {
                                /* empty track area: keep track selected (select_at sets it), move playhead */
                                drag_tl_clip_id = -1; drag_tl_active = false; drag_tl_count = 0;
                                gce_ui_timeline_set_playhead_from_x(&app->timeline, mx);
                                app->current_time_ms = app->timeline.playhead_ms;
                                int li = app->timeline.selected_layer_index;
                                if (li >= 0) snprintf(app->status_msg, sizeof(app->status_msg), "Track selected: %s", app->timeline.layers[li].name);
                                else snprintf(app->status_msg, sizeof(app->status_msg), "Timeline position: %lld ms", (long long)app->current_time_ms);
                            }
                        }
                    } else {
                        drag_asset_id = -1; drag_asset_active = false;
                    }
                }
                dirty = true;
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button2 && !(ev.xbutton.state & Mod1Mask)) {
                int mx = ev.xbutton.x, my = ev.xbutton.y;
                if (app->ctx_menu_type != GCE_CTX_NONE) { app->ctx_menu_type = GCE_CTX_NONE; dirty = true; }
                if (!app->prompt_open && (gce_ui_timeline_hit_test(&app->timeline, mx, my) || gce_rect_contains(&layout.timeline_tracks, mx, my))) {
                    panning_timeline = true;
                    pan_last_mx = mx; pan_last_my = my;
                }
                dirty = true;
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button3 && !(ev.xbutton.state & Mod1Mask)) {
                int mx = ev.xbutton.x, my = ev.xbutton.y;
                if (app->prompt_open) {
                    app->ctx_menu_type = GCE_CTX_NONE;
                } else {
                    app->ctx_menu_type = GCE_CTX_NONE;
                    /* timeline context menu */
                    if (gce_ui_timeline_hit_test(&app->timeline, mx, my) || gce_rect_contains(&layout.timeline_tracks, mx, my)) {
                        int label_w, ruler_h, content_x, content_w, tracks_y, tracks_h;
                        gce_ui_timeline_get_geom(&app->timeline, &label_w, &ruler_h, &content_x, &content_w, &tracks_y, &tracks_h);
                        if (my >= tracks_y) {
                            int li = gce_ui_timeline_layer_at_y(&app->timeline, my);
                            /* try to select clip under cursor if in content area */
                            if (mx >= content_x && li >= 0) {
                                int hit = gce_ui_timeline_clip_at(&app->timeline, mx, my);
                                if (hit >= 0) {
                                    bool was_selected = false;
                                    for (int i = 0; i < app->timeline.clip_count; ++i)
                                        if (app->timeline.clips[i].id == hit && app->timeline.clips[i].selected) { was_selected = true; break; }
                                    int cid = hit;
                                    if (!was_selected) {
                                        cid = gce_ui_timeline_select_at(&app->timeline, mx, my, false);
                                    } else {
                                        /* keep multi-selection; ensure primary is sensible */
                                        app->timeline.selected_layer_index = li;
                                        if (app->timeline.selected_clip_id < 0) app->timeline.selected_clip_id = cid;
                                    }
                                    app->ctx_menu_type = GCE_CTX_TIMELINE_CLIP;
                                    app->ctx_target_clip_id = (cid >= 0 ? cid : hit);
                                    app->ctx_target_layer = li;
                                    app->ctx_menu_x = mx; app->ctx_menu_y = my;
                                } else {
                                    gce_ui_timeline_select_layer(&app->timeline, li);
                                    app->ctx_menu_type = GCE_CTX_TIMELINE_TRACK;
                                    app->ctx_target_layer = li;
                                    app->ctx_menu_x = mx; app->ctx_menu_y = my;
                                }
                            } else {
                                if (li >= 0) {
                                    gce_ui_timeline_clear_selection(&app->timeline);
                                    gce_ui_timeline_select_layer(&app->timeline, li);
                                }
                                app->ctx_menu_type = GCE_CTX_TIMELINE_TRACK;
                                app->ctx_target_layer = li; /* -1 if below tracks */
                                app->ctx_menu_x = mx; app->ctx_menu_y = my;
                            }
                        } else {
                            /* ruler/header area: general track add menu */
                            app->ctx_menu_type = GCE_CTX_TIMELINE_TRACK;
                            app->ctx_target_layer = app->timeline.selected_layer_index;
                            app->ctx_menu_x = mx; app->ctx_menu_y = my;
                        }
                    } else if (gce_rect_contains(&layout.project, mx, my)) {
                        /* select row under cursor if asset */
                        int old_sel = app->selected_asset_id;
                        bool hit = project_click(display, back, gc, &layout, app, NULL, mx, my, (ev.xbutton.state & ControlMask)!=0, (ev.xbutton.state & ShiftMask)!=0);
                        (void)hit;
                        if (app->selected_asset_id >= 0) {
                            app->ctx_menu_type = GCE_CTX_PROJECT_ASSET;
                            app->ctx_target_asset_id = app->selected_asset_id;
                            app->ctx_menu_x = mx; app->ctx_menu_y = my;
                        } else {
                            app->selected_asset_id = old_sel; /* keep old if none */
                            app->ctx_menu_type = GCE_CTX_NONE;
                        }
                    } else {
                        app->ctx_menu_type = GCE_CTX_NONE;
                    }
                }
                dirty = true;
            } else if (ev.type == ButtonPress && (ev.xbutton.button == Button4 || ev.xbutton.button == Button5)) {
                int mx = ev.xbutton.x, my = ev.xbutton.y;
                if (app->ctx_menu_type != GCE_CTX_NONE) app->ctx_menu_type = GCE_CTX_NONE;
                int dir = (ev.xbutton.button == Button4) ? -1 : 1;
                int step = 3;
                bool ctrl = (ev.xbutton.state & ControlMask) != 0;
                gce_rect_t pview = {layout.program.x + 12, layout.program.y + 56, layout.program.w - 24, layout.program.h - 104};
                if (pview.h < 80) pview.h = 80;
                if (pview.w < 80) pview.w = 80;
                if (!app->prompt_open && ctrl && gce_rect_contains(&pview, mx, my)) {
                    float z = gce_preview_get_zoom(&preview);
                    if (ev.xbutton.button == Button4) z *= 1.1f; else z /= 1.1f;
                    gce_preview_set_zoom(&preview, z);
                    snprintf(app->status_msg, sizeof(app->status_msg), "Preview zoom: %.0f%%", gce_preview_get_zoom(&preview) * 100.0f);
                } else if (app->prompt_open && prompt_is_browser(app->prompt_mode)) {
                    gce_rect_t p, list;
                    browser_get_geom(&layout, &p, &list);
                    if (prompt_is_save_picker(app->prompt_mode)) { list.h -= 44; if (list.h < 40) list.h = 40; }
                    if (gce_rect_contains(&list, mx, my) || gce_rect_contains(&p, mx, my)) {
                        int line_h = 18;
                        int visible = list.h / line_h; if (visible < 1) visible = 1;
                        int max_start = app->browser_count - visible; if (max_start < 0) max_start = 0;
                        app->browser_scroll += dir * step;
                        if (app->browser_scroll < 0) app->browser_scroll = 0;
                        if (app->browser_scroll > max_start) app->browser_scroll = max_start;
                    }
                } else if (!app->prompt_open && gce_rect_contains(&layout.project, mx, my)) {
                    gce_rect_t content; project_content_rect(&layout.project, &content);
                    int visible = (content.h - 4) / 18; if (visible < 1) visible = 1;
                    int total = project_count_rows(&app->project, -1);
                    int max_start = total - visible; if (max_start < 0) max_start = 0;
                    app->project_scroll += dir * step;
                    if (app->project_scroll < 0) app->project_scroll = 0;
                    if (app->project_scroll > max_start) app->project_scroll = max_start;
                } else if (!app->prompt_open && gce_rect_contains(&layout.essential_sound, mx, my)) {
                    int content_h = layout.essential_sound.h - 78;
                    if (content_h < 20) content_h = 20;
                    int max_scroll = app->inspector_content_h - content_h;
                    if (max_scroll < 0) max_scroll = 0;
                    app->inspector_scroll_y += dir * 24;
                    if (app->inspector_scroll_y < 0) app->inspector_scroll_y = 0;
                    if (app->inspector_scroll_y > max_scroll) app->inspector_scroll_y = max_scroll;
                } else if (!app->prompt_open && (gce_ui_timeline_hit_test(&app->timeline, mx, my) || gce_rect_contains(&layout.timeline_tracks, mx, my))) {
                    if (ctrl) {
                        float factor = (ev.xbutton.button == Button4) ? 1.15f : (1.0f / 1.15f);
                        gce_ui_timeline_zoom(&app->timeline, factor, mx);
                    } else {
                        int tracks_h = app->timeline.h - 22;
                        int total_h = 0;
                        for (int i = 0; i < app->timeline.layer_count; ++i)
                            total_h += (app->timeline.layers[i].kind == GCE_TL_LAYER_AV) ? 64 : 38;
                        int max_scroll = total_h - tracks_h;
                        if (max_scroll < 0) max_scroll = 0;
                        app->timeline.scroll_y_px += dir * 20;
                        if (app->timeline.scroll_y_px < 0) app->timeline.scroll_y_px = 0;
                        if (app->timeline.scroll_y_px > max_scroll) app->timeline.scroll_y_px = max_scroll;
                    }
                }
                dirty = true;
            } else if (ev.type == ButtonRelease && ev.xbutton.button == Button1) {
                vol_hold = 0;
                if (drag_asset_active && drag_asset_id >= 0 && (gce_ui_timeline_hit_test(&app->timeline, ev.xbutton.x, ev.xbutton.y) || gce_rect_contains(&layout.timeline_tracks, ev.xbutton.x, ev.xbutton.y))) {
                    const gce_asset_t *asset = NULL;
                    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
                        if (app->project.assets[i].used && app->project.assets[i].id == drag_asset_id) { asset = &app->project.assets[i]; break; }
                    }
                    if (asset) {
                        if (app->timeline.layer_count == 0) gce_ui_timeline_add_layer(&app->timeline);
                        int li = gce_ui_timeline_layer_at_y(&app->timeline, ev.xbutton.y);
                        if (li < 0) li = 0;
                        if (li >= app->timeline.layer_count) li = app->timeline.layer_count - 1;
                        bool hv = false, ha = false;
                        if (asset->type == GCE_ASSET_VIDEO) { hv = true; ha = true; }
                        else if (asset->type == GCE_ASSET_AUDIO) { hv = false; ha = true; }
                        else if (asset->type == GCE_ASSET_IMAGE) { hv = true; ha = false; }
                        else { hv = true; ha = false; }
                        /* respect layer kind for overwrite/insert */
                        gce_tl_layer_kind_t lk = app->timeline.layers[li].kind;
                        if (lk == GCE_TL_LAYER_VIDEO) ha = false;
                        if (lk == GCE_TL_LAYER_AUDIO) hv = false;
                        int64_t drop_ms = gce_ui_timeline_ms_from_x(&app->timeline, ev.xbutton.x);
                        bool ov_v = hv, ov_a = ha;
                        /* visual-only media (image/unknown) should clear audio in the same region on AV tracks */
                        if (hv && !ha && lk == GCE_TL_LAYER_AV &&
                            (asset->type == GCE_ASSET_IMAGE || asset->type == GCE_ASSET_UNKNOWN)) {
                            ov_a = true;
                        }
                        int64_t clip_dur = (asset->duration_ms > 0) ? asset->duration_ms : 60000;
                        drop_ms = snap_timeline_ms(app, li, drop_ms, clip_dur, NULL, 0);
                        undo_push(app);
                        if (ov_v || ov_a) {
                            gce_ui_timeline_overwrite_range(&app->timeline, li, ov_v, ov_a, drop_ms, drop_ms + clip_dur, -1, 0, NULL, 0);
                        }
                        int cid = gce_ui_timeline_add_clip(&app->timeline, li, asset->id, hv, ha, drop_ms, clip_dur, asset->name);
                        if (cid >= 0) snprintf(app->status_msg, sizeof(app->status_msg), "Dropped to timeline (Layer %d): %s", li + 1, asset->name);
                        else snprintf(app->status_msg, sizeof(app->status_msg), "Failed to drop clip");
                    }
                }
                if (drag_tl_active && !drag_tl_trim) {
                    int excl_groups[64]; int excl_group_n = 0;
                    for (int di = 0; di < drag_tl_count; ++di) {
                        const gce_tl_clip_t *dc = gce_ui_timeline_find_clip_const(&app->timeline, drag_tl_ids[di]);
                        if (!dc || dc->link_group_id <= 0) continue;
                        bool seen = false;
                        for (int gi = 0; gi < excl_group_n; ++gi) if (excl_groups[gi] == dc->link_group_id) { seen = true; break; }
                        if (!seen && excl_group_n < 64) excl_groups[excl_group_n++] = dc->link_group_id;
                    }

                    typedef struct { int layer; gce_tl_clip_kind_t kind; int64_t s, e; int clip_id; } mv_range_t;
                    mv_range_t mvs[64];
                    int mvn = 0;
                    for (int i = 0; i < app->timeline.clip_count && mvn < 64; ++i) {
                        const gce_tl_clip_t *c = &app->timeline.clips[i];
                        bool moved = false;
                        for (int di = 0; di < drag_tl_count; ++di) if (c->id == drag_tl_ids[di]) { moved = true; break; }
                        if (!moved && c->link_group_id > 0) {
                            for (int gi = 0; gi < excl_group_n; ++gi) if (c->link_group_id == excl_groups[gi]) { moved = true; break; }
                        }
                        if (!moved) continue;
                        mvs[mvn].layer = c->layer_index;
                        mvs[mvn].kind = c->kind;
                        mvs[mvn].s = c->start_ms;
                        mvs[mvn].e = c->start_ms + c->duration_ms;
                        mvs[mvn].clip_id = c->id;
                        mvn++;
                    }
                    for (int i = 0; i < mvn; ++i) {
                        bool ov_v = (mvs[i].kind == GCE_TL_CLIP_VIDEO);
                        bool ov_a = (mvs[i].kind == GCE_TL_CLIP_AUDIO);
                        if (ov_v && !ov_a && mvs[i].layer >= 0 && mvs[i].layer < app->timeline.layer_count &&
                            app->timeline.layers[mvs[i].layer].kind == GCE_TL_LAYER_AV) {
                            const gce_tl_clip_t *mc = gce_ui_timeline_find_clip_const(&app->timeline, mvs[i].clip_id);
                            if (mc) {
                                const gce_asset_t *as = NULL;
                                for (int ai = 0; ai < GCE_MAX_ASSETS; ++ai) {
                                    if (app->project.assets[ai].used && app->project.assets[ai].id == mc->asset_id) { as = &app->project.assets[ai]; break; }
                                }
                                if (as && (as->type == GCE_ASSET_IMAGE || as->type == GCE_ASSET_UNKNOWN)) ov_a = true;
                            }
                        }
                        gce_ui_timeline_overwrite_range(&app->timeline, mvs[i].layer, ov_v, ov_a,
                                                        mvs[i].s, mvs[i].e, -1, 0, drag_tl_ids, drag_tl_count);
                    }
                    {
                        int front_ids[64]; int fn = 0;
                        for (int i = 0; i < mvn && fn < 64; ++i) front_ids[fn++] = mvs[i].clip_id;
                        timeline_bring_to_front(&app->timeline, front_ids, fn);
                    }
                    snprintf(app->status_msg, sizeof(app->status_msg), "Clip(s) moved (%d)", mvn);
                }
                if (drag_tl_trim && drag_tl_active) snprintf(app->status_msg, sizeof(app->status_msg), "Clip(s) trimmed");
                dragging_playhead = false;
                drag_asset_id = -1;
                drag_asset_active = false;
                drag_tl_clip_id = -1;
                drag_tl_active = false;
                drag_tl_trim = false;
                drag_tl_count = 0;
                dirty = true;
            } else if (ev.type == ButtonRelease && ev.xbutton.button == Button2) {
                panning_timeline = false;
                dirty = true;
            } else if (ev.type == MotionNotify) {
                int mx = ev.xmotion.x, my = ev.xmotion.y;
                drag_mouse_x = mx; drag_mouse_y = my;
                {
                    int want_cursor = 0;
                    if (drag_tl_trim && (ev.xmotion.state & Button1Mask)) want_cursor = 1;
                    else if (!app->prompt_open && !dragging_playhead && !panning_timeline && drag_tl_clip_id < 0 &&
                             (gce_ui_timeline_hit_test(&app->timeline, mx, my) || gce_rect_contains(&layout.timeline_tracks, mx, my))) {
                        int cid = gce_ui_timeline_clip_at(&app->timeline, mx, my);
                        if (cid >= 0) {
                            gce_tl_clip_t *hc = gce_ui_timeline_find_clip(&app->timeline, cid);
                            if (hc) {
                                int rx = gce_ui_timeline_x_from_ms(&app->timeline, hc->start_ms + hc->duration_ms);
                                if (mx >= rx - 6 && mx <= rx + 6) want_cursor = 1;
                            }
                        }
                    }
                    if (want_cursor != cursor_mode) {
                        XDefineCursor(display, win, want_cursor ? cur_resize_h : cur_default);
                        cursor_mode = want_cursor;
                    }
                }
                if (panning_timeline && (ev.xmotion.state & Button2Mask)) {
                    int dx = mx - pan_last_mx;
                    int dy = my - pan_last_my;
                    pan_last_mx = mx; pan_last_my = my;
                    /* vertical pan (layers) */
                    int tracks_h = app->timeline.h - 22;
                    int total_h = 0;
                    for (int i = 0; i < app->timeline.layer_count; ++i)
                        total_h += (app->timeline.layers[i].kind == GCE_TL_LAYER_AV) ? 64 : 38;
                    int max_scroll_y = total_h - tracks_h;
                    if (max_scroll_y < 0) max_scroll_y = 0;
                    /* allow some overscroll so panning always feels responsive */
                    int over_y = tracks_h > 0 ? tracks_h / 3 : 80;
                    int min_scroll_y = -over_y;
                    int max_scroll_y2 = max_scroll_y + over_y;
                    app->timeline.scroll_y_px -= dy;
                    if (app->timeline.scroll_y_px < min_scroll_y) app->timeline.scroll_y_px = min_scroll_y;
                    if (app->timeline.scroll_y_px > max_scroll_y2) app->timeline.scroll_y_px = max_scroll_y2;
                    /* horizontal pan (time) */
                    int content_w = app->timeline.w - 110;
                    if (content_w > 1) {
                        int64_t span = app->timeline.view_span_ms;
                        if (span < 100) span = 100;
                        int64_t dms = (int64_t)(-(double)dx * (double)span / (double)content_w);
                        int64_t nvs = app->timeline.view_start_ms + dms;
                        int64_t min_vs = -span / 2;
                        int64_t max_vs = app->timeline.duration_ms - span / 2;
                        if (max_vs < min_vs) max_vs = min_vs;
                        if (nvs < min_vs) nvs = min_vs;
                        if (nvs > max_vs) nvs = max_vs;
                        app->timeline.view_start_ms = nvs;
                    }
                    dirty = true;
                } else if (dragging_playhead && (ev.xmotion.state & Button1Mask)) {
                    gce_ui_timeline_set_playhead_from_x(&app->timeline, mx);
                    app->current_time_ms = app->timeline.playhead_ms;
                    dirty = true;
                } else if (drag_tl_clip_id >= 0 && (ev.xmotion.state & Button1Mask)) {
                    int64_t cur_ms = gce_ui_timeline_ms_from_x(&app->timeline, mx);
                    int64_t dms = cur_ms - drag_tl_press_ms;
                    if (drag_tl_trim) {
                        if (!drag_tl_active && (dms > 30 || dms < -30)) {
                            undo_push(app);
                            drag_tl_active = true;
                        }
                        if (drag_tl_active && drag_tl_count > 0) {
                            /* snap trimmed end to playhead and other clip edges (incl. above layers) */
                            int64_t best_delta = dms;
                            int64_t best_dist = 1200000000LL;
                            /* build snap targets */
                            int64_t targets[512]; int tn = 0;
                            targets[tn++] = app->timeline.playhead_ms;
                            for (int i = 0; i < app->timeline.clip_count && tn < 510; ++i) {
                                const gce_tl_clip_t *oc = &app->timeline.clips[i];
                                bool in_trim = false;
                                for (int k = 0; k < drag_tl_count; ++k) if (drag_tl_ids[k] == oc->id) { in_trim = true; break; }
                                if (in_trim) continue;
                                targets[tn++] = oc->start_ms;
                                targets[tn++] = oc->start_ms + oc->duration_ms;
                            }
                            for (int t = 0; t < tn; ++t) {
                                int64_t d = dms;
                                int64_t new_end = drag_tl_orig_start[0] + drag_tl_trim_orig_dur[0] + d;
                                int64_t dist = new_end - targets[t]; if (dist < 0) dist = -dist;
                                if (dist < best_dist) { best_dist = dist; best_delta = d + (targets[t] - new_end); }
                            }
                            int64_t thresh_ms = app->timeline.view_span_ms / 40;
                            if (thresh_ms < 40) thresh_ms = 40;
                            if (thresh_ms > 250) thresh_ms = 250;
                            /* only snap if close enough */
                            {
                                int64_t snapped_end = drag_tl_orig_start[0] + drag_tl_trim_orig_dur[0] + best_delta;
                                int64_t raw_end = drag_tl_orig_start[0] + drag_tl_trim_orig_dur[0] + dms;
                                int64_t sdist = snapped_end - raw_end; if (sdist < 0) sdist = -sdist;
                                if (sdist > thresh_ms) best_delta = dms;
                            }
                            for (int i = 0; i < drag_tl_count; ++i) {
                                gce_tl_clip_t *c = gce_ui_timeline_find_clip(&app->timeline, drag_tl_ids[i]);
                                if (!c) continue;
                                int64_t nd = drag_tl_trim_orig_dur[i] + best_delta;
                                if (nd < 100) nd = 100;
                                /* clamp to asset duration when known */
                                const gce_asset_t *as = NULL;
                                for (int ai = 0; ai < GCE_MAX_ASSETS; ++ai) {
                                    if (app->project.assets[ai].used && app->project.assets[ai].id == c->asset_id) { as = &app->project.assets[ai]; break; }
                                }
                                (void)as; /* don't clamp to probed duration; it can be wrong */
                                /* prevent extending into the next clip on the same layer */
                                if (nd > drag_tl_trim_orig_dur[i]) {
                                    int64_t limit_end = INT64_MAX;
                                    for (int j = 0; j < app->timeline.clip_count; ++j) {
                                        const gce_tl_clip_t *oc = &app->timeline.clips[j];
                                        if (oc->id == c->id || oc->layer_index != c->layer_index) continue;
                                        bool in_trim = false;
                                        for (int k = 0; k < drag_tl_count; ++k) if (drag_tl_ids[k] == oc->id) { in_trim = true; break; }
                                        if (in_trim) continue;
                                        if (oc->start_ms >= c->start_ms + drag_tl_trim_orig_dur[i] && oc->start_ms < limit_end)
                                            limit_end = oc->start_ms;
                                    }
                                    if (limit_end != INT64_MAX) {
                                        int64_t max_nd = limit_end - c->start_ms;
                                        if (max_nd < 100) max_nd = 100;
                                        if (nd > max_nd) nd = max_nd;
                                    }
                                }
                                c->duration_ms = nd;
                                int64_t end_ms = c->start_ms + c->duration_ms;
                                if (end_ms > app->timeline.duration_ms) app->timeline.duration_ms = end_ms + 2000;
                            }
                            snprintf(app->status_msg, sizeof(app->status_msg), "Trimming clip(s)%s", (drag_tl_count > 1 ? " (linked)" : ""));
                        }
                        dirty = true;
                    } else {
                    int cur_layer = gce_ui_timeline_layer_at_y(&app->timeline, my);
                    int dl = 0;
                    if (drag_tl_press_layer >= 0 && cur_layer >= 0) dl = cur_layer - drag_tl_press_layer;
                    if (!drag_tl_active && (dms > 80 || dms < -80 || dl != 0)) {
                        undo_push(app);
                        drag_tl_active = true;
                    }
                    if (drag_tl_active && drag_tl_count > 0) {
                        /* keep linked/grouped components together: only apply vertical move if compatible for all */
                        int dl_apply = dl;
                        bool group_vertical_ok = true;
                        for (int i = 0; i < drag_tl_count; ++i) {
                            gce_tl_clip_t *c = gce_ui_timeline_find_clip(&app->timeline, drag_tl_ids[i]);
                            if (!c) continue;
                            int nl = drag_tl_orig_layer_arr[i] + dl_apply;
                            if (nl < 0) nl = 0;
                            if (nl >= app->timeline.layer_count) nl = app->timeline.layer_count - 1;
                            if (c->kind == GCE_TL_CLIP_VIDEO && app->timeline.layers[nl].kind == GCE_TL_LAYER_AUDIO) { group_vertical_ok = false; break; }
                            if (c->kind == GCE_TL_CLIP_AUDIO && app->timeline.layers[nl].kind == GCE_TL_LAYER_VIDEO) { group_vertical_ok = false; break; }
                        }
                        if (!group_vertical_ok) dl_apply = 0;

                        int64_t snap_delta = 0;
                        if (drag_tl_count > 0) {
                            gce_tl_clip_t *pc = gce_ui_timeline_find_clip(&app->timeline, drag_tl_ids[0]);
                            if (pc) {
                                int64_t pns = drag_tl_orig_start[0] + dms;
                                if (pns < 0) pns = 0;
                                int snap_layer = drag_tl_orig_layer_arr[0] + dl_apply;
                                if (snap_layer < 0) snap_layer = 0;
                                if (snap_layer >= app->timeline.layer_count) snap_layer = app->timeline.layer_count - 1;
                                int64_t snapped = snap_timeline_ms(app, snap_layer, pns, pc->duration_ms, drag_tl_ids, drag_tl_count);
                                snap_delta = snapped - pns;
                            }
                        }
                        int64_t group_shift = 0;
                        for (int i = 0; i < drag_tl_count; ++i) {
                            int64_t ns = drag_tl_orig_start[i] + dms + snap_delta;
                            if (ns < -group_shift) group_shift = -ns;
                        }
                        for (int i = 0; i < drag_tl_count; ++i) {
                            gce_tl_clip_t *c = gce_ui_timeline_find_clip(&app->timeline, drag_tl_ids[i]);
                            if (!c) continue;
                            int64_t ns = drag_tl_orig_start[i] + dms + snap_delta + group_shift;
                            if (ns < 0) ns = 0;
                            c->start_ms = ns;
                            int nl = drag_tl_orig_layer_arr[i] + dl_apply;
                            if (nl < 0) nl = 0;
                            if (nl >= app->timeline.layer_count) nl = app->timeline.layer_count - 1;
                            c->layer_index = nl;
                            int64_t end_ms = c->start_ms + c->duration_ms;
                            if (end_ms > app->timeline.duration_ms) app->timeline.duration_ms = end_ms + 2000;
                        }
                        snprintf(app->status_msg, sizeof(app->status_msg), "Moving clip(s)%s", (drag_tl_count > 1 ? " (linked)" : ""));
                    }
                    dirty = true;
                    }
                } else if (drag_asset_id >= 0 && (ev.xmotion.state & Button1Mask)) {
                    int dx = mx - drag_start_mx;
                    int dy = my - drag_start_my;
                    if (!drag_asset_active && (dx*dx + dy*dy) > 25) {
                        drag_asset_active = true;
                        snprintf(app->status_msg, sizeof(app->status_msg), "Dragging asset to timeline... release on timeline to drop");
                    }
                    if (drag_asset_active) dirty = true;
                }
            }
        }

        if (dirty && back) {
            render_frame(display, win, back, gc, &layout, app, black, drag_asset_active, drag_asset_id, drag_mouse_x, drag_mouse_y, &preview);
            XFlush(display);
            last_ui_render = now_ms();
            dirty = app->playing || drag_asset_active || drag_tl_active || panning_timeline || dragging_playhead;
        }
        if (!dirty && back) {
            int64_t nnow = now_ms();
            if (last_ui_render == 0 || nnow - last_ui_render >= 1000) dirty = true;
        }

        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds);
        int64_t elapsed_loop = now_ms() - now;
        int interval_ms = app->playing ? 16 : 33;
        int64_t wait_ms = (int64_t)interval_ms - elapsed_loop;
        if (wait_ms < 0) wait_ms = 0;
        if (wait_ms > interval_ms) wait_ms = interval_ms;
        struct timeval tv; tv.tv_sec = 0; tv.tv_usec = (suseconds_t)(wait_ms * 1000);
        select(xfd + 1, &fds, NULL, NULL, &tv);
    }

    app->preview = NULL;
    gce_preview_shutdown(&preview);
    if (back) XFreePixmap(display, back);
    XFreeCursor(display, cur_default);
    XFreeCursor(display, cur_resize_h);
    XFreeGC(display, gc);
    ui_font_shutdown(display);
    XDestroyWindow(display, win);
    XCloseDisplay(display);
    return 0;
}
