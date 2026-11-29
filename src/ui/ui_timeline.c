#include "ui/ui_timeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long tl_color(Display *dpy, const char *name, unsigned long fallback) {
    typedef struct { Display *dpy; const char *name; unsigned long pixel; bool ok; } cp_entry_t;
    static cp_entry_t cache[32];
    static int cache_init = 0;
    static int cache_next = 0;
    if (!cache_init) { memset(cache, 0, sizeof(cache)); cache_init = 1; }
    if (!dpy || !name) return fallback;
    for (int i = 0; i < 32; ++i) {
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
    cache_next = (cache_next + 1) % 32;
    return pix;
}

void gce_ui_timeline_get_geom(const gce_ui_timeline_t *tl, int *label_w, int *ruler_h, int *content_x, int *content_w, int *tracks_y, int *tracks_h) {
    int lw = 110;
    int rh = 22;
    if (!tl) {
        if (label_w) *label_w = lw;
        if (ruler_h) *ruler_h = rh;
        if (content_x) *content_x = 0;
        if (content_w) *content_w = 0;
        if (tracks_y) *tracks_y = 0;
        if (tracks_h) *tracks_h = 0;
        return;
    }
    if (label_w) *label_w = lw;
    if (ruler_h) *ruler_h = rh;
    if (content_x) *content_x = tl->x + lw;
    if (content_w) *content_w = tl->w - lw;
    if (tracks_y) *tracks_y = tl->y + rh;
    if (tracks_h) *tracks_h = tl->h - rh;
}

static void tl_geom(const gce_ui_timeline_t *tl, int *label_w, int *ruler_h, int *content_x, int *content_w, int *tracks_y, int *tracks_h) {
    gce_ui_timeline_get_geom(tl, label_w, ruler_h, content_x, content_w, tracks_y, tracks_h);
}

static int tl_layer_h_kind(gce_tl_layer_kind_t kind) {
    if (kind == GCE_TL_LAYER_AV) return 64;
    return 38; /* video-only or audio-only */
}

static int tl_layer_h(const gce_ui_timeline_t *tl, int layer_index) {
    if (!tl || layer_index < 0 || layer_index >= tl->layer_count) return 64;
    return tl_layer_h_kind(tl->layers[layer_index].kind);
}

static int tl_layer_y(const gce_ui_timeline_t *tl, int layer_index, int tracks_y) {
    int y = tracks_y - tl->scroll_y_px;
    for (int i = 0; i < layer_index && i < tl->layer_count; ++i) y += tl_layer_h(tl, i);
    return y;
}

void gce_ui_timeline_init(gce_ui_timeline_t *tl) {
    if (!tl) return;
    free(tl->layers);
    free(tl->clips);
    memset(tl, 0, sizeof(*tl));
    tl->fps = 30;
    tl->duration_ms = 60 * 1000;
    tl->playhead_ms = 0;
    tl->scroll_y_px = 0;
    tl->view_start_ms = 0;
    tl->view_span_ms = 60 * 1000;
    tl->selected_clip_id = -1;
    tl->selected_layer_index = -1;
    tl->next_layer_id = 1;
    tl->next_clip_id = 1;
    tl->next_link_group_id = 1;
    /* start with two default unified layers */
    gce_ui_timeline_add_layer(tl);
    gce_ui_timeline_add_layer(tl);
}

void gce_ui_timeline_free(gce_ui_timeline_t *tl) {
    if (!tl) return;
    free(tl->layers);
    free(tl->clips);
    tl->layers = NULL; tl->clips = NULL;
    tl->layer_count = tl->layer_cap = 0;
    tl->clip_count = tl->clip_cap = 0;
}

void gce_ui_timeline_set_bounds(gce_ui_timeline_t *tl, int x, int y, int w, int h) {
    if (!tl) return;
    tl->x = x; tl->y = y; tl->w = w; tl->h = h;
}

bool gce_ui_timeline_hit_test(const gce_ui_timeline_t *tl, int px, int py) {
    if (!tl || tl->w <= 0 || tl->h <= 0) return false;
    return px >= tl->x && px < (tl->x + tl->w) && py >= tl->y && py < (tl->y + tl->h);
}

int gce_ui_timeline_x_from_ms(const gce_ui_timeline_t *tl, int64_t ms) {
    int content_x, content_w;
    tl_geom(tl, NULL, NULL, &content_x, &content_w, NULL, NULL);
    if (!tl || tl->duration_ms <= 0 || content_w <= 1) return content_x;
    int64_t rel = ms - tl->view_start_ms;
    int64_t span = tl->view_span_ms;
    if (span < 100) span = 100;
    double r = (double)rel / (double)span;
    if (r < -10.0) r = -10.0;
    if (r > 10.0) r = 10.0;
    return content_x + (int)(r * (double)(content_w - 1));
}

int64_t gce_ui_timeline_ms_from_x(const gce_ui_timeline_t *tl, int x) {
    int content_x, content_w;
    tl_geom(tl, NULL, NULL, &content_x, &content_w, NULL, NULL);
    if (!tl || content_w <= 1) return tl ? tl->view_start_ms : 0;
    int64_t span = tl->view_span_ms;
    if (span < 100) span = 100;
    int local = x - content_x;
    double ratio = (double)local / (double)(content_w - 1);
    int64_t ms = tl->view_start_ms + (int64_t)(ratio * (double)span);
    if (ms < 0) ms = 0;
    return ms;
}

void gce_ui_timeline_set_playhead_from_x(gce_ui_timeline_t *tl, int x) {
    if (!tl) return;
    tl->playhead_ms = gce_ui_timeline_ms_from_x(tl, x);
}

int gce_ui_timeline_add_layer_ex(gce_ui_timeline_t *tl, gce_tl_layer_kind_t kind) {
    if (!tl) return -1;
    if (tl->layer_count >= tl->layer_cap) {
        int ncap = tl->layer_cap == 0 ? 4 : tl->layer_cap * 2;
        void *n = realloc(tl->layers, (size_t)ncap * sizeof(*tl->layers));
        if (!n) return -1;
        tl->layers = (gce_tl_layer_t *)n;
        tl->layer_cap = ncap;
    }
    int idx = tl->layer_count++;
    tl->layers[idx].id = tl->next_layer_id++;
    tl->layers[idx].kind = kind;
    if (kind == GCE_TL_LAYER_AV) snprintf(tl->layers[idx].name, sizeof(tl->layers[idx].name), "Track %d (Video & Audio)", idx + 1);
    else if (kind == GCE_TL_LAYER_VIDEO) snprintf(tl->layers[idx].name, sizeof(tl->layers[idx].name), "Track %d (Video)", idx + 1);
    else snprintf(tl->layers[idx].name, sizeof(tl->layers[idx].name), "Track %d (Audio)", idx + 1);
    return idx;
}

int gce_ui_timeline_add_layer(gce_ui_timeline_t *tl) {
    return gce_ui_timeline_add_layer_ex(tl, GCE_TL_LAYER_AV);
}

static int tl_alloc_clip(gce_ui_timeline_t *tl) {
    if (tl->clip_count >= tl->clip_cap) {
        int ncap = tl->clip_cap == 0 ? 16 : tl->clip_cap * 2;
        void *n = realloc(tl->clips, (size_t)ncap * sizeof(*tl->clips));
        if (!n) return -1;
        tl->clips = (gce_tl_clip_t *)n;
        tl->clip_cap = ncap;
    }
    int idx = tl->clip_count++;
    memset(&tl->clips[idx], 0, sizeof(tl->clips[idx]));
    tl->clips[idx].volume = 1.0f;
    tl->clips[idx].opacity = 1.0f;
    tl->clips[idx].speed = 1.0f;
    tl->clips[idx].scale_x = 1.0f;
    tl->clips[idx].scale_y = 1.0f;
    tl->clips[idx].zoom = 1.0f;
    tl->clips[idx].chroma_color = 0x00FF00u;
    tl->clips[idx].chroma_similarity = 0.40f;
    tl->clips[idx].chroma_blend = 0.10f;
    tl->clips[idx].fade_in_color = 0x000000u;
    tl->clips[idx].fade_out_color = 0x000000u;
    return idx;
}

int gce_ui_timeline_add_clip(gce_ui_timeline_t *tl, int layer_index, int asset_id, bool has_video, bool has_audio,
                             int64_t start_ms, int64_t duration_ms, const char *label) {
    if (!tl) return -1;
    if (tl->layer_count == 0) gce_ui_timeline_add_layer(tl);
    if (layer_index < 0 || layer_index >= tl->layer_count) layer_index = 0;
    /* respect layer kind */
    gce_tl_layer_kind_t lk = tl->layers[layer_index].kind;
    if (lk == GCE_TL_LAYER_VIDEO) has_audio = false;
    if (lk == GCE_TL_LAYER_AUDIO) has_video = false;
    if (!has_video && !has_audio) return -1;
    if (duration_ms <= 0) duration_ms = 5000;
    if (start_ms < 0) start_ms = 0;

    int link_group = 0;
    if (has_video && has_audio) link_group = tl->next_link_group_id++;
    int primary_id = -1;

    if (has_video) {
        int idx = tl_alloc_clip(tl);
        if (idx < 0) return -1;
        gce_tl_clip_t *c = &tl->clips[idx];
        c->id = tl->next_clip_id++;
        c->asset_id = asset_id;
        c->layer_index = layer_index;
        c->kind = GCE_TL_CLIP_VIDEO;
        c->start_ms = start_ms;
        c->duration_ms = duration_ms;
        c->source_in_ms = 0;
        c->link_group_id = link_group;
        c->selected = false;
        if (label && label[0]) snprintf(c->label, sizeof(c->label), "%s", label);
        else snprintf(c->label, sizeof(c->label), "Clip %d", c->id);
        primary_id = c->id;
    }
    if (has_audio) {
        int idx = tl_alloc_clip(tl);
        if (idx < 0) return primary_id;
        gce_tl_clip_t *c = &tl->clips[idx];
        c->id = tl->next_clip_id++;
        c->asset_id = asset_id;
        c->layer_index = layer_index;
        c->kind = GCE_TL_CLIP_AUDIO;
        c->start_ms = start_ms;
        c->duration_ms = duration_ms;
        c->source_in_ms = 0;
        c->link_group_id = link_group;
        c->selected = false;
        if (label && label[0]) snprintf(c->label, sizeof(c->label), "%s", label);
        else snprintf(c->label, sizeof(c->label), "Clip %d", c->id);
        if (primary_id < 0) primary_id = c->id;
    }

    int64_t end_ms = start_ms + duration_ms;
    if (end_ms > tl->duration_ms) {
        int64_t nd = end_ms + 5000;
        if (nd < 60 * 1000) nd = 60 * 1000;
        tl->duration_ms = nd;
    }
    return primary_id;
}

gce_tl_clip_t *gce_ui_timeline_find_clip(gce_ui_timeline_t *tl, int clip_id) {
    if (!tl || clip_id < 0) return NULL;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == clip_id) return &tl->clips[i];
    return NULL;
}

int gce_ui_timeline_layer_at_y(const gce_ui_timeline_t *tl, int py) {
    if (!tl) return -1;
    int tracks_y, tracks_h;
    tl_geom(tl, NULL, NULL, NULL, NULL, &tracks_y, &tracks_h);
    if (py < tracks_y || py >= tracks_y + tracks_h) return -1;
    int y = tracks_y - tl->scroll_y_px;
    for (int i = 0; i < tl->layer_count; ++i) {
        int lh = tl_layer_h(tl, i);
        if (py >= y && py < y + lh) return i;
        y += lh;
    }
    return -1;
}

void gce_ui_timeline_move_clip(gce_ui_timeline_t *tl, int clip_id, int64_t delta_ms, int delta_layer) {
    if (!tl) return;
    gce_tl_clip_t *c = gce_ui_timeline_find_clip(tl, clip_id);
    if (!c) return;
    int group = c->link_group_id;
    int base_layer = c->layer_index;
    int new_layer = base_layer + delta_layer;
    if (new_layer < 0) new_layer = 0;
    if (new_layer >= tl->layer_count) new_layer = tl->layer_count - 1;
    int actual_dl = new_layer - base_layer;

    /* keep grouped/linked components together: only apply vertical move if compatible for all */
    bool can_move_layers = true;
    for (int i = 0; i < tl->clip_count; ++i) {
        gce_tl_clip_t *cc = &tl->clips[i];
        bool move = (group > 0) ? (cc->link_group_id == group) : (cc->id == clip_id);
        if (!move) continue;
        int nl = cc->layer_index + actual_dl;
        if (nl < 0) nl = 0;
        if (nl >= tl->layer_count) nl = tl->layer_count - 1;
        if (cc->kind == GCE_TL_CLIP_VIDEO && tl->layers[nl].kind == GCE_TL_LAYER_AUDIO) { can_move_layers = false; break; }
        if (cc->kind == GCE_TL_CLIP_AUDIO && tl->layers[nl].kind == GCE_TL_LAYER_VIDEO) { can_move_layers = false; break; }
    }
    if (!can_move_layers) actual_dl = 0;

    for (int i = 0; i < tl->clip_count; ++i) {
        gce_tl_clip_t *cc = &tl->clips[i];
        bool move = (group > 0) ? (cc->link_group_id == group) : (cc->id == clip_id);
        if (!move) continue;
        int64_t ns = cc->start_ms + delta_ms;
        if (ns < 0) ns = 0;
        cc->start_ms = ns;
        int nl = cc->layer_index + actual_dl;
        if (nl < 0) nl = 0;
        if (nl >= tl->layer_count) nl = tl->layer_count - 1;
        cc->layer_index = nl;
        int64_t end_ms = cc->start_ms + cc->duration_ms;
        if (end_ms > tl->duration_ms) tl->duration_ms = end_ms + 2000;
    }
}

const gce_tl_clip_t *gce_ui_timeline_find_clip_const(const gce_ui_timeline_t *tl, int clip_id) {
    if (!tl || clip_id < 0) return NULL;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == clip_id) return &tl->clips[i];
    return NULL;
}

void gce_ui_timeline_clear_selection(gce_ui_timeline_t *tl) {
    if (!tl) return;
    for (int i = 0; i < tl->clip_count; ++i) tl->clips[i].selected = false;
    tl->selected_clip_id = -1;
}

void gce_ui_timeline_select_layer(gce_ui_timeline_t *tl, int layer_index) {
    if (!tl) return;
    if (layer_index < 0 || layer_index >= tl->layer_count) tl->selected_layer_index = -1;
    else tl->selected_layer_index = layer_index;
}

static void tl_renumber_layers(gce_ui_timeline_t *tl) {
    if (!tl) return;
    for (int i = 0; i < tl->layer_count; ++i) {
        gce_tl_layer_kind_t kind = tl->layers[i].kind;
        if (kind == GCE_TL_LAYER_AV) snprintf(tl->layers[i].name, sizeof(tl->layers[i].name), "Track %d (Video & Audio)", i + 1);
        else if (kind == GCE_TL_LAYER_VIDEO) snprintf(tl->layers[i].name, sizeof(tl->layers[i].name), "Track %d (Video)", i + 1);
        else snprintf(tl->layers[i].name, sizeof(tl->layers[i].name), "Track %d (Audio)", i + 1);
    }
}

void gce_ui_timeline_delete_clip(gce_ui_timeline_t *tl, int clip_id) {
    if (!tl || clip_id < 0) return;
    int group = 0;
    bool found = false;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == clip_id) { group = tl->clips[i].link_group_id; found = true; break; }
    if (!found) return;
    int w = 0;
    for (int i = 0; i < tl->clip_count; ++i) {
        bool del = false;
        if (group > 0) del = (tl->clips[i].link_group_id == group);
        else del = (tl->clips[i].id == clip_id);
        if (del) continue;
        if (w != i) tl->clips[w] = tl->clips[i];
        w++;
    }
    tl->clip_count = w;
    bool sel_ok = false;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == tl->selected_clip_id) { sel_ok = true; break; }
    if (!sel_ok) {
        for (int i = 0; i < tl->clip_count; ++i) tl->clips[i].selected = false;
        tl->selected_clip_id = -1;
    }
}

void gce_ui_timeline_delete_layer(gce_ui_timeline_t *tl, int layer_index) {
    if (!tl || layer_index < 0 || layer_index >= tl->layer_count) return;
    int w = 0;
    for (int i = 0; i < tl->clip_count; ++i) {
        if (tl->clips[i].layer_index == layer_index) continue;
        if (tl->clips[i].layer_index > layer_index) tl->clips[i].layer_index--;
        if (w != i) tl->clips[w] = tl->clips[i];
        w++;
    }
    tl->clip_count = w;
    for (int i = layer_index; i + 1 < tl->layer_count; ++i) tl->layers[i] = tl->layers[i + 1];
    tl->layer_count--;
    if (tl->selected_layer_index == layer_index) tl->selected_layer_index = -1;
    else if (tl->selected_layer_index > layer_index) tl->selected_layer_index--;
    bool sel_ok = false;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == tl->selected_clip_id) { sel_ok = true; break; }
    if (!sel_ok) { for (int i = 0; i < tl->clip_count; ++i) tl->clips[i].selected = false; tl->selected_clip_id = -1; }
    tl_renumber_layers(tl);
}

int gce_ui_timeline_delete_gap_at(gce_ui_timeline_t *tl, int layer_index, int64_t t_ms) {
    if (!tl || layer_index < 0 || layer_index >= tl->layer_count) return 0;
    if (t_ms < 0) t_ms = 0;
    /* If time is inside any clip on layer, no gap here */
    for (int i = 0; i < tl->clip_count; ++i) {
        const gce_tl_clip_t *c = &tl->clips[i];
        if (c->layer_index != layer_index) continue;
        int64_t s = c->start_ms, e = c->start_ms + c->duration_ms;
        if (t_ms >= s && t_ms < e) return 0;
    }
    int64_t gap_start = 0;
    int64_t gap_end = INT64_MAX / 4;
    bool has_right = false;
    for (int i = 0; i < tl->clip_count; ++i) {
        const gce_tl_clip_t *c = &tl->clips[i];
        if (c->layer_index != layer_index) continue;
        int64_t s = c->start_ms, e = c->start_ms + c->duration_ms;
        if (e <= t_ms && e > gap_start) gap_start = e;
        if (s > t_ms) { if (!has_right || s < gap_end) gap_end = s; has_right = true; }
    }
    if (!has_right) return 0;
    int64_t gap_len = gap_end - gap_start;
    if (gap_len <= 0) return 0;
    /* shift all clips on this layer that start at/after gap_end */
    int moved = 0;
    for (int i = 0; i < tl->clip_count; ++i) {
        gce_tl_clip_t *c = &tl->clips[i];
        if (c->layer_index != layer_index) continue;
        if (c->start_ms >= gap_end) {
            c->start_ms -= gap_len;
            if (c->start_ms < 0) c->start_ms = 0;
            moved++;
        }
    }
    return moved;
}

void gce_ui_timeline_remove_asset_refs(gce_ui_timeline_t *tl, int asset_id) {
    if (!tl || asset_id < 0) return;
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < tl->clip_count; ++i) {
            if (tl->clips[i].asset_id == asset_id) {
                gce_ui_timeline_delete_clip(tl, tl->clips[i].id);
                changed = true;
                break;
            }
        }
    }
}

int gce_ui_timeline_clip_at(const gce_ui_timeline_t *tl, int px, int py) {
    if (!tl) return -1;
    int label_w, ruler_h, content_x, content_w, tracks_y, tracks_h;
    tl_geom(tl, &label_w, &ruler_h, &content_x, &content_w, &tracks_y, &tracks_h);
    if (px < content_x || px >= tl->x + tl->w || py < tracks_y || py >= tracks_y + tracks_h) return -1;
    int li = gce_ui_timeline_layer_at_y(tl, py);
    if (li < 0 || li >= tl->layer_count) return -1;
    int ry = tl_layer_y(tl, li, tracks_y);
    int lh = tl_layer_h(tl, li);
    int in_layer_y = py - ry;
    gce_tl_layer_kind_t lk = tl->layers[li].kind;
    gce_tl_clip_kind_t want = GCE_TL_CLIP_VIDEO;
    if (lk == GCE_TL_LAYER_AUDIO) want = GCE_TL_CLIP_AUDIO;
    else if (lk == GCE_TL_LAYER_AV) want = (in_layer_y < lh / 2) ? GCE_TL_CLIP_VIDEO : GCE_TL_CLIP_AUDIO;

    int64_t ms = gce_ui_timeline_ms_from_x(tl, px);
    int found = -1;
    for (int i = tl->clip_count - 1; i >= 0; --i) {
        const gce_tl_clip_t *c = &tl->clips[i];
        if (c->layer_index != li) continue;
        if (c->kind != want) continue;
        if (ms >= c->start_ms && ms < c->start_ms + c->duration_ms) { found = c->id; break; }
    }
    if (found < 0 && lk == GCE_TL_LAYER_AV) {
        gce_tl_clip_kind_t alt = (want == GCE_TL_CLIP_VIDEO) ? GCE_TL_CLIP_AUDIO : GCE_TL_CLIP_VIDEO;
        for (int i = tl->clip_count - 1; i >= 0; --i) {
            const gce_tl_clip_t *c = &tl->clips[i];
            if (c->layer_index != li) continue;
            if (c->kind != alt) continue;
            if (ms >= c->start_ms && ms < c->start_ms + c->duration_ms) { found = c->id; break; }
        }
    }
    return found;
}

int gce_ui_timeline_select_at(gce_ui_timeline_t *tl, int px, int py, bool additive) {
    if (!tl) return -1;
    int li = gce_ui_timeline_layer_at_y(tl, py);
    int found = gce_ui_timeline_clip_at(tl, px, py);

    if (found < 0) {
        if (!additive) {
            for (int i = 0; i < tl->clip_count; ++i) tl->clips[i].selected = false;
            tl->selected_clip_id = -1;
            tl->selected_layer_index = -1;
        } else if (li >= 0 && li < tl->layer_count) {
            tl->selected_layer_index = li;
        }
        if (!additive && li >= 0 && li < tl->layer_count) tl->selected_layer_index = li;
        return -1;
    }

    int found_group = 0;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == found) { found_group = tl->clips[i].link_group_id; break; }

    if (additive) {
        bool target_selected = false;
        for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == found) { target_selected = tl->clips[i].selected; break; }
        bool new_sel = !target_selected;
        for (int i = 0; i < tl->clip_count; ++i) {
            bool member = (tl->clips[i].id == found) || (found_group > 0 && tl->clips[i].link_group_id == found_group);
            if (member) tl->clips[i].selected = new_sel;
        }
        if (new_sel) tl->selected_clip_id = found;
        else {
            tl->selected_clip_id = -1;
            for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].selected) { tl->selected_clip_id = tl->clips[i].id; break; }
        }
    } else {
        for (int i = 0; i < tl->clip_count; ++i) {
            bool sel = (tl->clips[i].id == found) || (found_group > 0 && tl->clips[i].link_group_id == found_group);
            tl->clips[i].selected = sel;
        }
        tl->selected_clip_id = found;
    }

    if (li >= 0 && li < tl->layer_count) tl->selected_layer_index = li;
    return found;
}

static void draw_text(Display *dpy, Drawable d, GC gc, int x, int y, const char *text) {
    if (!text) return;
    XDrawString(dpy, d, gc, x, y, text, (int)strlen(text));
}

void gce_ui_timeline_draw(Display *dpy, Drawable d, GC gc, const gce_ui_timeline_t *tl, const gce_theme_t *theme,
                          gce_tl_waveform_fn wave_fn, void *wave_ctx) {
    if (!dpy || !tl || tl->w <= 0 || tl->h <= 0) return;
    unsigned long black = BlackPixel(dpy, DefaultScreen(dpy));

    unsigned long border = tl_color(dpy, theme ? theme->border : "#444444", black);
    unsigned long textc = tl_color(dpy, theme ? theme->text : "#dddddd", WhitePixel(dpy, DefaultScreen(dpy)));
    unsigned long panel = tl_color(dpy, theme ? theme->panel : "#222222", black);
    unsigned long panel_alt = tl_color(dpy, theme ? theme->panel_alt : "#2a2a2a", black);
    unsigned long accent = tl_color(dpy, theme ? theme->accent : "#6688ff", WhitePixel(dpy, DefaultScreen(dpy)));
    unsigned long accent_soft = tl_color(dpy, theme ? theme->accent_soft : "#88aaff", accent);
    unsigned long muted = tl_color(dpy, theme ? theme->muted_text : "#888888", textc);
    unsigned long video_c = tl_color(dpy, theme ? theme->wave1 : "#5588cc", accent);
    unsigned long audio_c = tl_color(dpy, theme ? theme->wave3 : "#55aa88", accent_soft);
    unsigned long playhead_c = accent;

    int label_w, ruler_h, content_x, content_w, tracks_y, tracks_h;
    tl_geom(tl, &label_w, &ruler_h, &content_x, &content_w, &tracks_y, &tracks_h);
    if (content_w < 50 || tracks_h < 40) return;

    /* background */
    XSetForeground(dpy, gc, panel);
    XFillRectangle(dpy, d, gc, tl->x, tl->y, (unsigned)tl->w, (unsigned)tl->h);

    /* Ruler */
    XSetForeground(dpy, gc, panel_alt);
    XFillRectangle(dpy, d, gc, tl->x, tl->y, (unsigned)tl->w, (unsigned)ruler_h);
    XSetForeground(dpy, gc, border);
    XDrawLine(dpy, d, gc, tl->x, tracks_y, tl->x + tl->w, tracks_y);
    XDrawLine(dpy, d, gc, content_x, tl->y, content_x, tl->y + tl->h);

    int64_t span = tl->view_span_ms;
    if (span < 100) span = 100;
    int ticks = 10;
    XSetForeground(dpy, gc, muted);
    for (int i = 0; i <= ticks; ++i) {
        int64_t ms = tl->view_start_ms + (span * i) / ticks;
        int tx = gce_ui_timeline_x_from_ms(tl, ms);
        if (tx < content_x || tx > tl->x + tl->w) continue;
        XDrawLine(dpy, d, gc, tx, tracks_y - 6, tx, tracks_y);
        char tbuf[32];
        int sec = (int)(ms / 1000);
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", sec / 60, sec % 60);
        XSetForeground(dpy, gc, textc);
        draw_text(dpy, d, gc, tx + 3, tl->y + 14, tbuf);
        XSetForeground(dpy, gc, muted);
    }

    /* Layers: each layer has separated video (top) and audio (bottom) areas when AV, or single area when V/A only */
    XRectangle clip_rect = {(short)tl->x, (short)tracks_y, (unsigned short)tl->w, (unsigned short)tracks_h};
    XSetClipRectangles(dpy, gc, 0, 0, &clip_rect, 1, Unsorted);

    int n = tl->layer_count;
    int stack_y[64];
    int stack_h[64];
    int *layer_y = NULL;
    int *layer_h_arr = NULL;
    bool layer_heap = false;
    if (n > 0) {
        if (n <= 64) {
            layer_y = stack_y;
            layer_h_arr = stack_h;
        } else {
            layer_y = (int *)malloc((size_t)n * sizeof(int));
            layer_h_arr = (int *)malloc((size_t)n * sizeof(int));
            layer_heap = true;
        }
        if (layer_y && layer_h_arr) {
            int yy = tracks_y - tl->scroll_y_px;
            for (int i = 0; i < n; ++i) {
                layer_h_arr[i] = tl_layer_h(tl, i);
                layer_y[i] = yy;
                yy += layer_h_arr[i];
            }
        } else {
            if (layer_heap) { free(layer_y); free(layer_h_arr); }
            layer_y = NULL;
            layer_h_arr = NULL;
            layer_heap = false;
        }
    }
    for (int i = 0; i < n; ++i) {
        int lh = layer_h_arr ? layer_h_arr[i] : tl_layer_h(tl, i);
        int ry = layer_y ? layer_y[i] : tl_layer_y(tl, i, tracks_y);
        if (ry > tracks_y + tracks_h) break;
        if (ry + lh < tracks_y) continue;
        gce_tl_layer_kind_t lk = tl->layers[i].kind;
        int mid = (lk == GCE_TL_LAYER_AV) ? lh / 2 : 0;
        bool lsel = (i == tl->selected_layer_index);

        XSetForeground(dpy, gc, (i % 2 == 0) ? panel : panel_alt);
        XFillRectangle(dpy, d, gc, tl->x, ry, (unsigned)tl->w, (unsigned)lh);
        if (lsel) {
            XSetForeground(dpy, gc, accent_soft);
            XFillRectangle(dpy, d, gc, tl->x, ry, (unsigned)label_w, (unsigned)lh);
        }
        XSetForeground(dpy, gc, border);
        XDrawRectangle(dpy, d, gc, tl->x, ry, tl->w, lh);
        XDrawLine(dpy, d, gc, content_x, ry, content_x, ry + lh);
        if (lk == GCE_TL_LAYER_AV) {
            XDrawLine(dpy, d, gc, tl->x, ry + mid, tl->x + tl->w, ry + mid);
            XSetForeground(dpy, gc, muted);
            draw_text(dpy, d, gc, tl->x + 6, ry + mid - 4, "V");
            draw_text(dpy, d, gc, tl->x + 6, ry + lh - 6, "A");
        } else if (lk == GCE_TL_LAYER_VIDEO) {
            XSetForeground(dpy, gc, muted);
            draw_text(dpy, d, gc, tl->x + 6, ry + lh - 6, "V");
        } else {
            XSetForeground(dpy, gc, muted);
            draw_text(dpy, d, gc, tl->x + 6, ry + lh - 6, "A");
        }
        XSetForeground(dpy, gc, textc);
        /* clip label text to label column, intersected with visible tracks area */
        {
            int vis_top = tracks_y;
            int vis_bot = tracks_y + tracks_h;
            int ly0 = ry < vis_top ? vis_top : ry;
            int ly1 = (ry + lh) > vis_bot ? vis_bot : (ry + lh);
            int lwc = label_w - 2;
            if (ly1 > ly0 && lwc > 0) {
                XRectangle lclip = {(short)tl->x, (short)ly0, (unsigned short)lwc, (unsigned short)(ly1 - ly0)};
                XSetClipRectangles(dpy, gc, 0, 0, &lclip, 1, Unsorted);
                draw_text(dpy, d, gc, tl->x + 6, ry + 14, tl->layers[i].name);
                XSetClipRectangles(dpy, gc, 0, 0, &clip_rect, 1, Unsorted);
            }
        }
        if (lsel) {
            XSetForeground(dpy, gc, accent);
            XDrawRectangle(dpy, d, gc, tl->x + 1, ry + 1, label_w - 2, lh - 2);
        }
    }
    if (n == 0) {
        XSetForeground(dpy, gc, muted);
        draw_text(dpy, d, gc, content_x + 12, tracks_y + 24, "No layers");
    }

    /* Clip components */
    for (int i = 0; i < tl->clip_count; ++i) {
        const gce_tl_clip_t *c = &tl->clips[i];
        if (c->layer_index < 0 || c->layer_index >= tl->layer_count) continue;
        int lh = layer_h_arr ? layer_h_arr[c->layer_index] : tl_layer_h(tl, c->layer_index);
        int ry = layer_y ? layer_y[c->layer_index] : tl_layer_y(tl, c->layer_index, tracks_y);
        if (ry > tracks_y + tracks_h || ry + lh < tracks_y) continue;
        gce_tl_layer_kind_t lk = tl->layers[c->layer_index].kind;

        int real_x1 = gce_ui_timeline_x_from_ms(tl, c->start_ms);
        int real_x2 = gce_ui_timeline_x_from_ms(tl, c->start_ms + c->duration_ms);
        if (real_x2 <= content_x || real_x1 >= tl->x + tl->w) continue;
        int x1 = real_x1 < content_x ? content_x : real_x1;
        int x2 = real_x2 > tl->x + tl->w - 1 ? tl->x + tl->w - 1 : real_x2;
        int cw = x2 - x1;
        if (cw < 6) cw = 6;
        int full_cw = real_x2 - real_x1;
        if (full_cw < 1) full_cw = 1;

        int cy, ch;
        unsigned long fill;
        const char *klabel;
        if (lk == GCE_TL_LAYER_AV) {
            int mid = lh / 2;
            if (c->kind == GCE_TL_CLIP_VIDEO) { cy = ry + 2; ch = mid - 4; fill = video_c; klabel = "V"; }
            else { cy = ry + mid + 2; ch = (lh - mid) - 4; fill = audio_c; klabel = "A"; }
        } else if (lk == GCE_TL_LAYER_VIDEO) {
            cy = ry + 2; ch = lh - 4; fill = video_c; klabel = "V";
        } else {
            cy = ry + 2; ch = lh - 4; fill = audio_c; klabel = "A";
        }
        if (ch < 8) ch = 8;

        XSetForeground(dpy, gc, fill);
        XFillRectangle(dpy, d, gc, x1, cy, (unsigned)cw, (unsigned)ch);

        /* audio waveform */
        if (c->kind == GCE_TL_CLIP_AUDIO && wave_fn && cw > 6 && ch > 8) {
            int bins = (int)(c->duration_ms / 20); /* ~50 bins/sec, stable across cuts/zoom */
            if (bins < 8) bins = 8;
            if (bins > 2048) bins = 2048;
            float wmin[2048];
            float wmax[2048];
            if (wave_fn(wave_ctx, c->asset_id, c->source_in_ms, c->duration_ms, bins, wmin, wmax)) {
                int midy = cy + ch / 2;
                int amp = (ch / 2) - 2;
                if (amp < 1) amp = 1;
                {
                    int wx = x1 + 1, wy = cy + 1, ww = cw > 2 ? cw - 2 : 1, wh = ch > 2 ? ch - 2 : 1;
                    int bx = content_x, by = tracks_y, bw = content_w, bh = tracks_h;
                    int ix0 = wx > bx ? wx : bx;
                    int iy0 = wy > by ? wy : by;
                    int ix1 = (wx + ww) < (bx + bw) ? (wx + ww) : (bx + bw);
                    int iy1 = (wy + wh) < (by + bh) ? (wy + wh) : (by + bh);
                    if (ix0 < -32768) ix0 = -32768;
                    if (iy0 < -32768) iy0 = -32768;
                    if (ix1 > 32767) ix1 = 32767;
                    if (iy1 > 32767) iy1 = 32767;
                    int iww = ix1 - ix0;
                    int iwh = iy1 - iy0;
                    if (iww > 0 && iwh > 0) {
                        XRectangle wclip = {(short)ix0, (short)iy0, (unsigned short)iww, (unsigned short)iwh};
                        XSetClipRectangles(dpy, gc, 0, 0, &wclip, 1, Unsorted);
                    } else {
                        XSetClipRectangles(dpy, gc, 0, 0, &clip_rect, 1, Unsorted);
                    }
                }
                XSetForeground(dpy, gc, accent_soft);
                int full_draw_w = full_cw - 2;
                if (full_draw_w < 1) full_draw_w = 1;
                int vis_draw_w = cw - 2;
                if (vis_draw_w < 1) vis_draw_w = 1;
                int draw_off = (x1 + 1) - (real_x1 + 1);
                if (draw_off < 0) draw_off = 0;
                for (int px = 0; px < vis_draw_w; ++px) {
                    int src_px = draw_off + px;
                    int si = (src_px * bins) / full_draw_w;
                    int ei = ((src_px + 1) * bins) / full_draw_w;
                    if (ei <= si) ei = si + 1;
                    if (si < 0) si = 0;
                    if (ei > bins) ei = bins;
                    float mnv = 1.0f, mxv = -1.0f;
                    for (int k = si; k < ei; ++k) {
                        float v0 = wmin[k], v1 = wmax[k];
                        if (v0 < mnv) mnv = v0;
                        if (v1 > mxv) mxv = v1;
                    }
                    if (mnv > mxv) { mnv = 0.0f; mxv = 0.0f; }
                    if (mnv < -1.0f) mnv = -1.0f;
                    if (mnv > 1.0f) mnv = 1.0f;
                    if (mxv < -1.0f) mxv = -1.0f;
                    if (mxv > 1.0f) mxv = 1.0f;
                    int y1 = midy - (int)(mxv * (float)amp);
                    int y2 = midy - (int)(mnv * (float)amp);
                    if (y2 < y1) { int t = y1; y1 = y2; y2 = t; }
                    if (y1 < cy + 1) y1 = cy + 1;
                    if (y2 > cy + ch - 1) y2 = cy + ch - 1;
                    int xx = x1 + 1 + px;
                    XDrawLine(dpy, d, gc, xx, y1, xx, y2);
                }
                XSetClipRectangles(dpy, gc, 0, 0, &clip_rect, 1, Unsorted);
            }
        }

        XSetForeground(dpy, gc, c->selected ? textc : border);
        XDrawRectangle(dpy, d, gc, x1, cy, cw, ch);

        XSetForeground(dpy, gc, textc);
        char shortlbl[80];
        snprintf(shortlbl, sizeof(shortlbl), "%s: %.40s", klabel, c->label);
        {
            int vis_top = tracks_y;
            int vis_bot = tracks_y + tracks_h;
            int ccx = x1 + 2;
            int ccw = cw > 4 ? cw - 4 : 1;
            int ccy0 = cy < vis_top ? vis_top : cy;
            int ccy1 = (cy + ch) > vis_bot ? vis_bot : (cy + ch);
            if (ccy1 > ccy0 && ccw > 0) {
                int tx0 = ccx < -32768 ? -32768 : (ccx > 32767 ? 32767 : ccx);
                int ty0 = ccy0 < -32768 ? -32768 : (ccy0 > 32767 ? 32767 : ccy0);
                int tx1 = (ccx + ccw); if (tx1 > 32767) tx1 = 32767; if (tx1 < -32768) tx1 = -32768;
                int ty1c = ccy1; if (ty1c > 32767) ty1c = 32767; if (ty1c < -32768) ty1c = -32768;
                int tww = tx1 - tx0; int twh = ty1c - ty0;
                if (tww > 0 && twh > 0) {
                    XRectangle cclip = {(short)tx0, (short)ty0, (unsigned short)tww, (unsigned short)twh};
                    XSetClipRectangles(dpy, gc, 0, 0, &cclip, 1, Unsorted);
                    draw_text(dpy, d, gc, x1 + 4, cy + 12, shortlbl);
                    if (c->link_group_id > 0) {
                        XSetForeground(dpy, gc, accent_soft);
                        draw_text(dpy, d, gc, x1 + 4, cy + ch - 4, "linked");
                    }
                    XSetClipRectangles(dpy, gc, 0, 0, &clip_rect, 1, Unsorted);
                }
            }
        }

        if (c->selected) {
            XSetForeground(dpy, gc, accent);
            XDrawRectangle(dpy, d, gc, x1 - 1, cy - 1, cw + 2, ch + 2);
        }
    }

    /* Link connectors for AV layers */
    for (int li = 0; li < tl->layer_count; ++li) {
        if (tl->layers[li].kind != GCE_TL_LAYER_AV) continue;
        int lh = layer_h_arr ? layer_h_arr[li] : tl_layer_h(tl, li);
        int ry = layer_y ? layer_y[li] : tl_layer_y(tl, li, tracks_y);
        if (ry > tracks_y + tracks_h || ry + lh < tracks_y) continue;
        int mid = lh / 2;
        for (int i = 0; i < tl->clip_count; ++i) {
            const gce_tl_clip_t *a = &tl->clips[i];
            if (a->layer_index != li || a->kind != GCE_TL_CLIP_VIDEO || a->link_group_id <= 0) continue;
            for (int j = 0; j < tl->clip_count; ++j) {
                const gce_tl_clip_t *b = &tl->clips[j];
                if (b->layer_index != li || b->kind != GCE_TL_CLIP_AUDIO) continue;
                if (b->link_group_id != a->link_group_id) continue;
                int64_t s = a->start_ms > b->start_ms ? a->start_ms : b->start_ms;
                int64_t e = (a->start_ms + a->duration_ms) < (b->start_ms + b->duration_ms) ? (a->start_ms + a->duration_ms) : (b->start_ms + b->duration_ms);
                if (e <= s) break;
                int cx = gce_ui_timeline_x_from_ms(tl, s + (e - s) / 2);
                if (cx < content_x || cx >= tl->x + tl->w) break;
                XSetForeground(dpy, gc, (a->selected || b->selected) ? accent : muted);
                XDrawLine(dpy, d, gc, cx, ry + mid - 2, cx, ry + mid + 2);
                XDrawLine(dpy, d, gc, cx - 3, ry + mid, cx + 3, ry + mid);
                break;
            }
        }
    }
    if (layer_heap) {
        free(layer_y);
        free(layer_h_arr);
    }

    /* Playhead */
    XRectangle phclip = {(short)tl->x, (short)tl->y, (unsigned short)(tl->w > 0 ? tl->w : 1), (unsigned short)(tl->h > 0 ? tl->h : 1)};
    XSetClipRectangles(dpy, gc, 0, 0, &phclip, 1, Unsorted);
    int phx = gce_ui_timeline_x_from_ms(tl, tl->playhead_ms);
    if (phx >= content_x && phx < tl->x + tl->w) {
        XSetForeground(dpy, gc, playhead_c);
        XDrawLine(dpy, d, gc, phx, tl->y, phx, tl->y + tl->h);
        XPoint tri[3] = {{(short)phx, (short)tracks_y}, {(short)(phx - 5), (short)(tl->y + 2)}, {(short)(phx + 5), (short)(tl->y + 2)}};
        XFillPolygon(dpy, d, gc, tri, 3, Convex, CoordModeOrigin);
    }
    XSetClipMask(dpy, gc, None);
}

int gce_ui_timeline_add_component(gce_ui_timeline_t *tl, int layer_index, int asset_id, gce_tl_clip_kind_t kind,
                                  int64_t start_ms, int64_t duration_ms, int64_t source_in_ms, int link_group_id, const char *label) {
    if (!tl) return -1;
    if (tl->layer_count == 0) gce_ui_timeline_add_layer(tl);
    if (layer_index < 0) layer_index = 0;
    if (layer_index >= tl->layer_count) layer_index = tl->layer_count - 1;
    gce_tl_layer_kind_t lk = tl->layers[layer_index].kind;
    if (kind == GCE_TL_CLIP_VIDEO && lk == GCE_TL_LAYER_AUDIO) return -1;
    if (kind == GCE_TL_CLIP_AUDIO && lk == GCE_TL_LAYER_VIDEO) return -1;
    if (duration_ms <= 0) duration_ms = 1;
    if (start_ms < 0) start_ms = 0;
    if (source_in_ms < 0) source_in_ms = 0;
    int idx = tl_alloc_clip(tl);
    if (idx < 0) return -1;
    gce_tl_clip_t *c = &tl->clips[idx];
    c->id = tl->next_clip_id++;
    c->asset_id = asset_id;
    c->layer_index = layer_index;
    c->kind = kind;
    c->start_ms = start_ms;
    c->duration_ms = duration_ms;
    c->source_in_ms = source_in_ms;
    c->link_group_id = link_group_id;
    c->selected = false;
    if (label && label[0]) snprintf(c->label, sizeof(c->label), "%s", label);
    else snprintf(c->label, sizeof(c->label), "Clip %d", c->id);
    int64_t end_ms = start_ms + duration_ms;
    if (end_ms > tl->duration_ms) {
        int64_t nd = end_ms + 5000;
        if (nd < 60 * 1000) nd = 60 * 1000;
        tl->duration_ms = nd;
    }
    if (link_group_id >= tl->next_link_group_id) tl->next_link_group_id = link_group_id + 1;
    return c->id;
}

int gce_ui_timeline_split_at(gce_ui_timeline_t *tl, int clip_id, int64_t split_ms) {
    if (!tl || clip_id < 0) return 0;
    int group = 0;
    int found = -1;
    for (int i = 0; i < tl->clip_count; ++i) {
        if (tl->clips[i].id == clip_id) { group = tl->clips[i].link_group_id; found = i; break; }
    }
    if (found < 0) return 0;
    /* determine if split point is valid for the targeted clip */
    gce_tl_clip_t *tc = &tl->clips[found];
    if (!(split_ms > tc->start_ms && split_ms < tc->start_ms + tc->duration_ms)) return 0;

    /* collect ids to split: all in linked group that span split_ms, or just this clip */
    int ids[16]; int n = 0;
    if (group > 0) {
        for (int i = 0; i < tl->clip_count && n < 16; ++i) {
            if (tl->clips[i].link_group_id == group) {
                if (split_ms > tl->clips[i].start_ms && split_ms < tl->clips[i].start_ms + tl->clips[i].duration_ms)
                    ids[n++] = tl->clips[i].id;
            }
        }
    } else {
        ids[n++] = clip_id;
    }
    if (n == 0) return 0;

    /* right side becomes a separate piece: if original was linked, right components share a NEW group id */
    int right_group = 0;
    if (group > 0) right_group = tl->next_link_group_id++;

    int split_count = 0;
    for (int k = 0; k < n; ++k) {
        /* re-find index each time (array may grow) */
        int idx = -1;
        for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].id == ids[k]) { idx = i; break; }
        if (idx < 0) continue;
        gce_tl_clip_t *c = &tl->clips[idx];
        if (!(split_ms > c->start_ms && split_ms < c->start_ms + c->duration_ms)) continue;
        int64_t left_dur = split_ms - c->start_ms;
        int64_t right_dur = c->duration_ms - left_dur;
        if (left_dur <= 0 || right_dur <= 0) continue;
        int64_t right_start = split_ms;
        float spd = c->speed > 0.0f ? c->speed : 1.0f;
        int64_t right_src = c->source_in_ms + (int64_t)((double)left_dur * spd);
        /* save left properties before potential realloc */
        int left_asset_id = c->asset_id;
        int left_layer_index = c->layer_index;
        gce_tl_clip_kind_t left_kind = c->kind;
        bool left_flip_h = c->flip_h;
        bool left_flip_v = c->flip_v;
        float left_pos_x = c->pos_x;
        float left_pos_y = c->pos_y;
        float left_volume = c->volume;
        float left_opacity = c->opacity;
        float left_speed = spd;
        float left_scale_x = c->scale_x;
        float left_scale_y = c->scale_y;
        float left_zoom = c->zoom;
        float left_crop_l = c->crop_l, left_crop_r = c->crop_r, left_crop_t = c->crop_t, left_crop_b = c->crop_b;
        bool left_chroma_enabled = c->chroma_enabled;
        uint32_t left_chroma_color = c->chroma_color;
        float left_chroma_similarity = c->chroma_similarity;
        float left_chroma_blend = c->chroma_blend;
        int64_t left_fade_in = c->fade_in_ms;
        int64_t left_fade_out = c->fade_out_ms;
        uint32_t left_fade_in_color = c->fade_in_color;
        uint32_t left_fade_out_color = c->fade_out_color;
        char left_label[64]; snprintf(left_label, sizeof(left_label), "%s", c->label);

        /* create right component as a separate piece */
        int rid = tl_alloc_clip(tl);
        if (rid < 0) continue;
        /* re-fetch left after potential realloc */
        c = &tl->clips[idx];
        c->duration_ms = left_dur;

        gce_tl_clip_t *rc = &tl->clips[rid];
        rc->id = tl->next_clip_id++;
        rc->asset_id = left_asset_id;
        rc->layer_index = left_layer_index;
        rc->kind = left_kind;
        rc->start_ms = right_start;
        rc->duration_ms = right_dur;
        rc->source_in_ms = right_src;
        rc->link_group_id = right_group;
        rc->selected = false;
        rc->flip_h = left_flip_h;
        rc->flip_v = left_flip_v;
        rc->pos_x = left_pos_x;
        rc->pos_y = left_pos_y;
        rc->volume = left_volume;
        rc->opacity = left_opacity;
        rc->speed = left_speed;
        rc->scale_x = left_scale_x; rc->scale_y = left_scale_y; rc->zoom = left_zoom;
        rc->crop_l = left_crop_l; rc->crop_r = left_crop_r; rc->crop_t = left_crop_t; rc->crop_b = left_crop_b;
        rc->chroma_enabled = left_chroma_enabled;
        rc->chroma_color = left_chroma_color;
        rc->chroma_similarity = left_chroma_similarity;
        rc->chroma_blend = left_chroma_blend;
        rc->fade_in_ms = left_fade_in;
        rc->fade_out_ms = left_fade_out;
        rc->fade_in_color = left_fade_in_color;
        rc->fade_out_color = left_fade_out_color;
        snprintf(rc->label, sizeof(rc->label), "%s", left_label);
        split_count++;
    }
    return split_count;
}

void gce_ui_timeline_overwrite_range(gce_ui_timeline_t *tl, int layer_index, bool ov_video, bool ov_audio,
                                     int64_t start_ms, int64_t end_ms, int exclude_clip_id, int exclude_link_group_id,
                                     const int *exclude_ids, int exclude_n) {
    if (!tl || layer_index < 0 || layer_index >= tl->layer_count) return;
    if (!ov_video && !ov_audio) return;
    if (start_ms < 0) start_ms = 0;
    if (end_ms <= start_ms) return;

    /* Mapping for middle-split right remainders: components of the same original
       link group split in this overwrite should share a new right-side group id. */
    int map_orig[32];
    int map_right[32];
    int map_n = 0;

    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < tl->clip_count; ++i) {
            gce_tl_clip_t *c = &tl->clips[i];
            if (exclude_clip_id >= 0 && c->id == exclude_clip_id) continue;
            if (exclude_link_group_id > 0 && c->link_group_id == exclude_link_group_id) continue;
            if (exclude_ids && exclude_n > 0) {
                bool ex = false;
                for (int ei = 0; ei < exclude_n; ++ei) if (exclude_ids[ei] == c->id) { ex = true; break; }
                if (ex) continue;
            }
            if (c->layer_index != layer_index) continue;
            if (c->kind == GCE_TL_CLIP_VIDEO && !ov_video) continue;
            if (c->kind == GCE_TL_CLIP_AUDIO && !ov_audio) continue;

            int64_t c_start = c->start_ms;
            int64_t c_end = c->start_ms + c->duration_ms;
            if (c_end <= start_ms || c_start >= end_ms) continue; /* no overlap */

            if (c_start >= start_ms && c_end <= end_ms) {
                /* fully covered: remove this component only (preserve other group members) */
                int del_id = c->id;
                bool was_selected = c->selected;
                for (int j = i; j + 1 < tl->clip_count; ++j) tl->clips[j] = tl->clips[j + 1];
                tl->clip_count--;
                if (was_selected || tl->selected_clip_id == del_id) {
                    bool sel_ok = false;
                    for (int j = 0; j < tl->clip_count; ++j) if (tl->clips[j].id == tl->selected_clip_id) { sel_ok = true; break; }
                    if (!sel_ok) { for (int j = 0; j < tl->clip_count; ++j) tl->clips[j].selected = false; tl->selected_clip_id = -1; }
                }
                changed = true;
                break; /* array changed, restart scan */
            } else if (c_start < start_ms && c_end > start_ms && c_end <= end_ms) {
                /* overlap on right side of clip: trim tail */
                c->duration_ms = start_ms - c_start;
                if (c->duration_ms < 1) c->duration_ms = 1;
                changed = true;
            } else if (c_start >= start_ms && c_start < end_ms && c_end > end_ms) {
                /* overlap on left side of clip: trim head */
                int64_t delta = end_ms - c_start;
                c->start_ms = end_ms;
                c->duration_ms = c_end - end_ms;
                c->source_in_ms += delta;
                if (c->duration_ms < 1) c->duration_ms = 1;
                if (c->source_in_ms < 0) c->source_in_ms = 0;
                changed = true;
            } else if (c_start < start_ms && c_end > end_ms) {
                /* middle overlap: keep left, create right remainder, remove middle */
                int orig_group = c->link_group_id;
                int asset_id = c->asset_id;
                gce_tl_clip_kind_t kind = c->kind;
                int64_t orig_source_in = c->source_in_ms;
                bool orig_flip_h = c->flip_h;
                bool orig_flip_v = c->flip_v;
                float orig_pos_x = c->pos_x;
                float orig_pos_y = c->pos_y;
                float orig_volume = c->volume;
                float orig_opacity = c->opacity;
                float orig_speed = c->speed > 0.0f ? c->speed : 1.0f;
                float orig_scale_x = c->scale_x, orig_scale_y = c->scale_y, orig_zoom = c->zoom;
                float orig_crop_l = c->crop_l, orig_crop_r = c->crop_r, orig_crop_t = c->crop_t, orig_crop_b = c->crop_b;
                bool orig_chroma_enabled = c->chroma_enabled;
                uint32_t orig_chroma_color = c->chroma_color;
                float orig_chroma_similarity = c->chroma_similarity;
                float orig_chroma_blend = c->chroma_blend;
                int64_t orig_fade_in = c->fade_in_ms, orig_fade_out = c->fade_out_ms;
                uint32_t orig_fade_in_color = c->fade_in_color, orig_fade_out_color = c->fade_out_color;
                char label[64];
                snprintf(label, sizeof(label), "%s", c->label);

                int64_t left_dur_new = start_ms - c_start;
                if (left_dur_new < 1) left_dur_new = 1;

                /* determine right remainder group id */
                int right_group = 0;
                if (orig_group > 0) {
                    int found_rg = -1;
                    for (int m = 0; m < map_n; ++m) if (map_orig[m] == orig_group) { found_rg = m; break; }
                    if (found_rg >= 0) {
                        right_group = map_right[found_rg];
                    } else {
                        right_group = tl->next_link_group_id++;
                        if (map_n < 32) { map_orig[map_n] = orig_group; map_right[map_n] = right_group; map_n++; }
                    }
                }

                int64_t right_start = end_ms;
                int64_t right_dur = c_end - end_ms;
                int64_t right_src = orig_source_in + (end_ms - c_start);
                if (right_dur > 0) {
                    int ridx = tl_alloc_clip(tl);
                    if (ridx >= 0) {
                        /* re-fetch left after potential realloc */
                        c = &tl->clips[i];
                        c->duration_ms = left_dur_new;
                        gce_tl_clip_t *rc = &tl->clips[ridx];
                        rc->id = tl->next_clip_id++;
                        rc->asset_id = asset_id;
                        rc->layer_index = layer_index;
                        rc->kind = kind;
                        rc->start_ms = right_start;
                        rc->duration_ms = right_dur;
                        rc->source_in_ms = right_src;
                        rc->link_group_id = right_group;
                        rc->selected = false;
                        rc->flip_h = orig_flip_h;
                        rc->flip_v = orig_flip_v;
                        rc->pos_x = orig_pos_x;
                        rc->pos_y = orig_pos_y;
                        rc->volume = orig_volume;
                        rc->opacity = orig_opacity;
                        rc->speed = orig_speed;
                        rc->scale_x = orig_scale_x; rc->scale_y = orig_scale_y; rc->zoom = orig_zoom;
                        rc->crop_l = orig_crop_l; rc->crop_r = orig_crop_r; rc->crop_t = orig_crop_t; rc->crop_b = orig_crop_b;
                        rc->chroma_enabled = orig_chroma_enabled;
                        rc->chroma_color = orig_chroma_color;
                        rc->chroma_similarity = orig_chroma_similarity;
                        rc->chroma_blend = orig_chroma_blend;
                        rc->fade_in_ms = orig_fade_in; rc->fade_out_ms = orig_fade_out;
                        rc->fade_in_color = orig_fade_in_color; rc->fade_out_color = orig_fade_out_color;
                        snprintf(rc->label, sizeof(rc->label), "%s", label);
                    } else {
                        c = &tl->clips[i];
                        c->duration_ms = left_dur_new;
                    }
                } else {
                    c->duration_ms = left_dur_new;
                }
                changed = true;
                break; /* array may have grown; restart scan */
            }
        }
    }
}

int gce_ui_timeline_link_selected(gce_ui_timeline_t *tl) {
    if (!tl) return 0;
    int count = 0;
    for (int i = 0; i < tl->clip_count; ++i) if (tl->clips[i].selected) count++;
    if (count < 2) return 0;
    int gid = tl->next_link_group_id++;
    for (int i = 0; i < tl->clip_count; ++i) {
        if (tl->clips[i].selected) tl->clips[i].link_group_id = gid;
    }
    return count;
}

int gce_ui_timeline_unlink_selected(gce_ui_timeline_t *tl) {
    if (!tl) return 0;
    int count = 0;
    for (int i = 0; i < tl->clip_count; ++i) {
        if (tl->clips[i].selected && tl->clips[i].link_group_id > 0) {
            tl->clips[i].link_group_id = 0;
            count++;
        }
    }
    return count;
}

void gce_ui_timeline_zoom(gce_ui_timeline_t *tl, float factor, int anchor_x) {
    if (!tl) return;
    if (factor <= 0.01f) factor = 0.01f;
    int content_x, content_w;
    tl_geom(tl, NULL, NULL, &content_x, &content_w, NULL, NULL);
    if (content_w <= 1) return;
    int64_t old_span = tl->view_span_ms;
    if (old_span < 100) old_span = 100;
    int64_t anchor_ms = gce_ui_timeline_ms_from_x(tl, anchor_x);
    double new_span_d = (double)old_span / (double)factor; /* factor>1 => zoom in => smaller span */
    int64_t new_span = (int64_t)new_span_d;
    if (new_span < 200) new_span = 200;           /* ~0.2s min view */
    int64_t max_span = tl->duration_ms > 0 ? tl->duration_ms * 4 : 60 * 60 * 1000;
    if (max_span < 5000) max_span = 5000;
    if (new_span > max_span) new_span = max_span;

    /* keep anchor time under same x */
    double ratio = (double)(anchor_x - content_x) / (double)(content_w - 1);
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    int64_t new_start = anchor_ms - (int64_t)(ratio * (double)new_span);
    int64_t min_start = 0;
    int64_t max_start = tl->duration_ms - new_span;
    if (max_start < 0) max_start = 0;
    if (new_start < min_start) new_start = min_start;
    if (new_start > max_start) new_start = max_start;

    tl->view_span_ms = new_span;
    tl->view_start_ms = new_start;
}
