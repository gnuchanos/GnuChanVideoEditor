#ifndef GCE_UI_PREVIEW_H
#define GCE_UI_PREVIEW_H

#include <X11/Xlib.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "ui/ui_project.h"
#include "ui/ui_timeline.h"
#include "ui/ui_layout.h"

#define GCE_PREVIEW_CACHE_FRAMES 96
#define GCE_PREVIEW_SRC_CACHE 6
#define GCE_PREVIEW_REQ_PREFETCH 8

typedef struct {
    int asset_id;
    int64_t pts_ms; /* bucketed */
    int w, h;          /* output/scaled size */
    int src_w, src_h;  /* source frame size (for aspect ratio) */
    int bytes_per_line;
    uint8_t *data;
    size_t data_size;
    uint64_t last_use;
    bool valid;
} gce_preview_frame_t;

typedef struct {
    int asset_id;
    char path[GCE_MAX_PATH];
    /* opaque FFmpeg state stored in .c as separate struct pointers via handles is messy in C header;
       keep implementation-private in .c and expose only init/shutdown/request/draw API. */
} gce_preview_src_info_t;

typedef struct {
    bool valid;
    int asset_id;
    char path[GCE_MAX_PATH];
    gce_asset_type_t type;
    int64_t src_ms;
    int out_w;
    int out_h;
} gce_preview_req_t;

typedef struct gce_preview_t {
    Display *dpy;
    int screen;
    Visual *visual;
    int depth;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t thread;
    bool thread_running;
    bool shutdown;
    bool export_paused;

    /* prioritized request queue: current/high-priority slot + prefetch slots */
    gce_preview_req_t req_current;
    gce_preview_req_t req_prefetch[GCE_PREVIEW_REQ_PREFETCH];

    uint64_t use_counter;

    gce_preview_frame_t frames[GCE_PREVIEW_CACHE_FRAMES];

    /* source cache is private in .c; keep opaque pointer */
    void *src_cache;

    /* view state */
    float zoom; /* 1.0 = fit */

    /* last presented frame (to reduce flicker on cache misses) */
    bool has_last;
    int last_asset_id;
    int64_t last_pts_ms;
    int last_w, last_h;

    /* reusable buffer for XImage upload in draw (UI thread only) */
    uint8_t *draw_buf;
    size_t draw_buf_size;

    /* fps counter */
    int fps_frames;
    int64_t fps_window_start_ms;
    float fps_value;

    /* audio playback (private impl in .c) */
    void *audio;
    /* waveform cache (private impl in .c) */
    void *wave_cache;

    /* last composited canvas for color picking (UI thread) */
    uint8_t *pick_canvas;
    int pick_w, pick_h;
    int pick_view_x, pick_view_y; /* monitor view origin where canvas was drawn */
} gce_preview_t;

gce_status_t gce_preview_init(gce_preview_t *pv, Display *dpy, int screen);
void gce_preview_shutdown(gce_preview_t *pv);
/* Request a preview frame for an asset at source time (ms). Non-blocking; decoded asynchronously.
   High-priority request for the frame needed right now (not displaced by prefetch). */
void gce_preview_request(gce_preview_t *pv, int asset_id, const char *path, gce_asset_type_t type,
                         int64_t source_ms, int out_w, int out_h);
/* Low-priority prefetch request for upcoming frames. May be dropped if queue is full. */
void gce_preview_prefetch(gce_preview_t *pv, int asset_id, const char *path, gce_asset_type_t type,
                          int64_t source_ms, int out_w, int out_h);
/* Draw cached preview frame if available into dst rect on drawable d. Returns true if drawn. */
bool gce_preview_draw(gce_preview_t *pv, Drawable d, GC gc, int asset_id, int64_t source_ms,
                      int out_w, int out_h, int dst_x, int dst_y, int dst_w, int dst_h,
                      float off_x, float off_y, bool flip_h, bool flip_v);
/* Resolve which visual clip is active at playhead and draw preview into monitor view. */
bool gce_preview_render_timeline(gce_preview_t *pv, Display *dpy, Drawable d, GC gc,
                                 const gce_project_t *proj, const gce_ui_timeline_t *tl,
                                 int64_t playhead_ms, const gce_rect_t *view_rect, bool playing);
/* Update audio playback snapshot (call from UI thread). */
void gce_preview_audio_update(gce_preview_t *pv, bool playing, int64_t playhead_ms,
                              const gce_project_t *proj, const gce_ui_timeline_t *tl);
void gce_preview_set_master(gce_preview_t *pv, float volume, bool muted);
void gce_preview_set_export_paused(gce_preview_t *pv, bool paused);
/* Returns cached waveform min/max peaks for asset audio range. Bins clamped to <=512. Returns true if ready. */
bool gce_preview_get_waveform(gce_preview_t *pv, int asset_id, const char *path, int64_t src_ms, int64_t dur_ms, int bins, float *out_min, float *out_max);
void gce_preview_set_zoom(gce_preview_t *pv, float zoom);
float gce_preview_get_zoom(const gce_preview_t *pv);
float gce_preview_get_fps(const gce_preview_t *pv);
/* Sample color from last composited preview canvas. mx,my are window coords. Returns true if picked. */
bool gce_preview_pick_color(const gce_preview_t *pv, int mx, int my, uint32_t *out_rgb);

#endif /* GCE_UI_PREVIEW_H */
