#define _POSIX_C_SOURCE 200809L
#include "ui/ui_preview.h"

#include <X11/Xutil.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <pulse/simple.h>
#include <pulse/error.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "common/log.h"

typedef struct {
    bool used;
    int asset_id;
    char path[GCE_MAX_PATH];
    AVFormatContext *fmt;
    AVCodecContext *dec;
    int vstream;
    AVRational tb;
    AVFrame *frame;
    AVPacket *pkt;
    int64_t duration_ms;
    int64_t last_decoded_ms;
    double fps_est;
    bool eof;
    uint64_t last_use;
    /* cached scaler to reduce per-frame overhead */
    struct SwsContext *sws;
    int sws_sw, sws_sh, sws_sf, sws_dw, sws_dh;
} pv_source_t;

typedef struct {
    pv_source_t src[GCE_PREVIEW_SRC_CACHE];
} pv_src_cache_t;

static int64_t pv_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + (int64_t)tv.tv_usec / 1000;
}

static int64_t bucket_ms(int64_t ms) {
    if (ms < 0) ms = 0;
    return (ms / 40) * 40; /* ~25fps buckets for cache efficiency */
}

static void norm_out_size(int *w, int *h) {
    if (!w || !h) return;
    if (*w < 32) *w = 32;
    if (*h < 32) *h = 32;
    if (*w > 1920) *w = 1920;
    if (*h > 1920) *h = 1920;
    /* Cap total pixels to keep preview cache memory reasonable while allowing
       full-quality portrait/landscape HD canvases (e.g. 1080x1920). */
    const int max_area = 1920 * 1080;
    if (*w * *h > max_area) {
        float scale = sqrtf((float)max_area / (float)(*w * *h));
        *w = (int)((float)*w * scale);
        *h = (int)((float)*h * scale);
        if (*w < 32) *w = 32;
        if (*h < 32) *h = 32;
    }
    /* quantize a bit to improve cache reuse across small zoom/layout changes */
    *w = (*w + 7) & ~7;
    *h = (*h + 7) & ~7;
    if (*w < 16) *w = 16;
    if (*h < 16) *h = 16;
}

static void pv_source_close(pv_source_t *s) {
    if (!s) return;
    if (s->sws) sws_freeContext(s->sws);
    if (s->pkt) av_packet_free(&s->pkt);
    if (s->frame) av_frame_free(&s->frame);
    if (s->dec) avcodec_free_context(&s->dec);
    if (s->fmt) avformat_close_input(&s->fmt);
    memset(s, 0, sizeof(*s));
    s->vstream = -1;
    s->asset_id = -1;
}

static pv_source_t *pv_src_cache_get(gce_preview_t *pv, int asset_id, const char *path) {
    pv_src_cache_t *sc = (pv_src_cache_t *)pv->src_cache;
    if (!sc || !path) return NULL;
    /* find existing */
    for (int i = 0; i < GCE_PREVIEW_SRC_CACHE; ++i) {
        if (sc->src[i].used && sc->src[i].asset_id == asset_id && strcmp(sc->src[i].path, path) == 0) {
            sc->src[i].last_use = ++pv->use_counter;
            return &sc->src[i];
        }
    }
    /* find free or LRU */
    int victim = -1;
    for (int i = 0; i < GCE_PREVIEW_SRC_CACHE; ++i) {
        if (!sc->src[i].used) { victim = i; break; }
    }
    if (victim < 0) {
        victim = 0;
        for (int i = 1; i < GCE_PREVIEW_SRC_CACHE; ++i) {
            if (sc->src[i].last_use < sc->src[victim].last_use) victim = i;
        }
        pv_source_close(&sc->src[victim]);
    }
    pv_source_t *s = &sc->src[victim];
    memset(s, 0, sizeof(*s));
    s->used = true;
    s->asset_id = asset_id;
    snprintf(s->path, sizeof(s->path), "%s", path);
    s->vstream = -1;
    s->last_decoded_ms = -1;
    s->last_use = ++pv->use_counter;

    if (avformat_open_input(&s->fmt, path, NULL, NULL) < 0) {
        pv_source_close(s);
        return NULL;
    }
    if (avformat_find_stream_info(s->fmt, NULL) < 0) {
        pv_source_close(s);
        return NULL;
    }
    int vs = av_find_best_stream(s->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vs < 0) {
        pv_source_close(s);
        return NULL;
    }
    AVStream *st = s->fmt->streams[vs];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) { pv_source_close(s); return NULL; }
    s->dec = avcodec_alloc_context3(codec);
    if (!s->dec) { pv_source_close(s); return NULL; }
    if (avcodec_parameters_to_context(s->dec, st->codecpar) < 0) { pv_source_close(s); return NULL; }
    /* performance: low delay, limited threads for old systems */
    s->dec->thread_count = 1;
    s->dec->thread_type = 0;
    if (avcodec_open2(s->dec, codec, NULL) < 0) { pv_source_close(s); return NULL; }
    s->vstream = vs;
    s->tb = st->time_base;
    AVRational fr = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
    s->fps_est = (fr.num > 0 && fr.den > 0) ? ((double)fr.num / (double)fr.den) : 25.0;
    if (s->fps_est < 1.0 || s->fps_est > 240.0) s->fps_est = 25.0;
    if (s->fmt->duration > 0) s->duration_ms = s->fmt->duration / (AV_TIME_BASE / 1000);
    else if (st->duration > 0 && s->tb.den) s->duration_ms = av_rescale_q(st->duration, s->tb, (AVRational){1,1000});
    else s->duration_ms = 0;
    s->frame = av_frame_alloc();
    s->pkt = av_packet_alloc();
    if (!s->frame || !s->pkt) { pv_source_close(s); return NULL; }
    s->eof = false;
    s->last_decoded_ms = -1;
    return s;
}

static bool pv_frame_cache_lookup_locked(gce_preview_t *pv, int asset_id, int64_t pts_ms, int w, int h, gce_preview_frame_t **out) {
    for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
        gce_preview_frame_t *f = &pv->frames[i];
        if (f->valid && f->asset_id == asset_id && f->pts_ms == pts_ms && f->w == w && f->h == h) {
            f->last_use = ++pv->use_counter;
            if (out) *out = f;
            return true;
        }
    }
    return false;
}

static gce_preview_frame_t *pv_frame_cache_alloc_locked(gce_preview_t *pv, int asset_id, int64_t pts_ms, int w, int h) {
    int slot = -1;
    for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
        if (!pv->frames[i].valid) { slot = i; break; }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
            if (pv->frames[i].last_use < pv->frames[slot].last_use) slot = i;
        }
    }
    gce_preview_frame_t *f = &pv->frames[slot];
    size_t need = (size_t)w * (size_t)h * 4;
    if (!f->data || f->data_size < need) {
        uint8_t *nd = (uint8_t *)realloc(f->data, need);
        if (!nd) return NULL;
        f->data = nd;
        f->data_size = need;
    }
    f->asset_id = asset_id;
    f->pts_ms = pts_ms;
    f->w = w;
    f->h = h;
    f->bytes_per_line = w * 4;
    f->last_use = ++pv->use_counter;
    f->valid = false;
    return f;
}

static bool pv_store_scaled_locked(gce_preview_t *pv, int asset_id, int64_t pts_ms, int w, int h,
                                   int src_w, int src_h, const uint8_t *src_data, size_t src_size) {
    if (!pv || !src_data) return false;
    if (pv_frame_cache_lookup_locked(pv, asset_id, pts_ms, w, h, NULL)) return true;
    gce_preview_frame_t *slot = pv_frame_cache_alloc_locked(pv, asset_id, pts_ms, w, h);
    if (!slot) return false;
    if (slot->data_size < src_size) {
        uint8_t *nd = (uint8_t *)realloc(slot->data, src_size);
        if (!nd) return false;
        slot->data = nd;
        slot->data_size = src_size;
    }
    memcpy(slot->data, src_data, src_size);
    slot->bytes_per_line = w * 4;
    slot->src_w = src_w;
    slot->src_h = src_h;
    slot->valid = true;
    slot->last_use = ++pv->use_counter;
    return true;
}

static int64_t frame_pts_ms(const pv_source_t *s, AVFrame *fr) {
    int64_t pts = fr->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) pts = fr->pts;
    if (pts == AV_NOPTS_VALUE) {
        double fps = (s->fps_est > 0.0) ? s->fps_est : 25.0;
        int64_t step = (int64_t)(1000.0 / fps);
        if (step < 1) step = 1;
        return s->last_decoded_ms >= 0 ? s->last_decoded_ms + step : 0;
    }
    if (s->tb.den == 0) return 0;
    int64_t ms = av_rescale_q(pts, s->tb, (AVRational){1,1000});
    return ms;
}

static struct SwsContext *pv_get_sws(pv_source_t *s, int sw, int sh, int sf, int dw, int dh) {
    if (!s) return NULL;
    if (s->sws && s->sws_sw == sw && s->sws_sh == sh && s->sws_sf == sf && s->sws_dw == dw && s->sws_dh == dh)
        return s->sws;
    if (s->sws) sws_freeContext(s->sws);
    s->sws = sws_getContext(sw, sh, (enum AVPixelFormat)sf, dw, dh, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
    s->sws_sw = sw; s->sws_sh = sh; s->sws_sf = sf; s->sws_dw = dw; s->sws_dh = dh;
    return s->sws;
}

static int pv_frame_rotation_deg(AVFrame *fr) {
    if (!fr) return 0;
    AVFrameSideData *sd = av_frame_get_side_data(fr, AV_FRAME_DATA_DISPLAYMATRIX);
    if (!sd || !sd->data || sd->size < (int)sizeof(int32_t) * 9) return 0;
    double rot = av_display_rotation_get((const int32_t *)sd->data);
    /* normalize to nearest 0/90/180/270 */
    int r = (int)(rot + (rot >= 0 ? 0.5 : -0.5));
    r %= 360;
    if (r < 0) r += 360;
    if (r == 90 || r == 180 || r == 270) return r;
    /* also handle common -90 reported as 270 etc already normalized */
    return 0;
}

static void pv_rotate_bgra90(const uint8_t *src, int sw, int sh, uint8_t *dst) {
    /* dst becomes sh x sw */
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            const uint8_t *sp = src + ((size_t)y * (size_t)sw + (size_t)x) * 4;
            int dx = sh - 1 - y;
            int dy = x;
            uint8_t *dp = dst + ((size_t)dy * (size_t)sh + (size_t)dx) * 4;
            memcpy(dp, sp, 4);
        }
    }
}

static void pv_rotate_bgra180(const uint8_t *src, int sw, int sh, uint8_t *dst) {
    int n = sw * sh;
    for (int i = 0; i < n; ++i) {
        const uint8_t *sp = src + (size_t)i * 4;
        uint8_t *dp = dst + (size_t)(n - 1 - i) * 4;
        memcpy(dp, sp, 4);
    }
}

static void pv_rotate_bgra270(const uint8_t *src, int sw, int sh, uint8_t *dst) {
    /* dst becomes sh x sw */
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            const uint8_t *sp = src + ((size_t)y * (size_t)sw + (size_t)x) * 4;
            int dx = y;
            int dy = sw - 1 - x;
            uint8_t *dp = dst + ((size_t)dy * (size_t)sh + (size_t)dx) * 4;
            memcpy(dp, sp, 4);
        }
    }
}

static bool pv_scale_frame(pv_source_t *s, AVFrame *fr, int out_w, int out_h, int rot_deg,
                           uint8_t *dst, int dst_stride, uint8_t *tmp, size_t tmp_sz) {
    if (!s || !fr || !dst || fr->width <= 0 || fr->height <= 0) return false;
    int sw = out_w, sh = out_h;
    bool swap = (rot_deg == 90 || rot_deg == 270);
    if (swap) { sw = out_h; sh = out_w; }
    struct SwsContext *sws = pv_get_sws(s, fr->width, fr->height, fr->format, sw, sh);
    if (!sws) return false;

    uint8_t *scale_dst = dst;
    int scale_stride = sw * 4;
    if (swap || rot_deg == 180) {
        size_t need = (size_t)sw * (size_t)sh * 4;
        if (!tmp || tmp_sz < need) return false;
        scale_dst = tmp;
        scale_stride = sw * 4;
    } else {
        scale_stride = dst_stride;
    }

    uint8_t *dst_data[4] = {scale_dst, NULL, NULL, NULL};
    int dst_lines[4] = {scale_stride, 0, 0, 0};
    sws_scale(sws, (const uint8_t *const *)fr->data, fr->linesize, 0, fr->height, dst_data, dst_lines);

    if (rot_deg == 90) pv_rotate_bgra90(scale_dst, sw, sh, dst);
    else if (rot_deg == 180) pv_rotate_bgra180(scale_dst, sw, sh, dst);
    else if (rot_deg == 270) pv_rotate_bgra270(scale_dst, sw, sh, dst);
    /* rot 0: already in dst */
    return true;
}

static bool pv_requests_match(const gce_preview_req_t *a, const gce_preview_req_t *b) {
    if (!a || !b || !a->valid || !b->valid) return false;
    if (a->asset_id != b->asset_id || a->out_w != b->out_w || a->out_h != b->out_h) return false;
    if (bucket_ms(a->src_ms) != bucket_ms(b->src_ms)) return false;
    return strcmp(a->path, b->path) == 0;
}

/* ---------------- Audio playback (simple, best-effort sync) ---------------- */
#define PV_AUDIO_SLOTS 8

typedef struct {
    /* request fields (written by UI thread under lock, read by audio thread under lock) */
    bool req_active;
    int req_asset_id;
    char req_path[GCE_MAX_PATH];
    int64_t req_src_ms;
    int64_t req_source_in_ms;
    int64_t req_clip_dur_ms;
    int64_t req_fade_in_ms;
    int64_t req_fade_out_ms;
    float req_volume;
    /* decoder state (audio thread only) */
    int dec_asset_id;
    char dec_path[GCE_MAX_PATH];
    AVFormatContext *fmt;
    AVCodecContext *dec;
    SwrContext *swr;
    int astream;
    AVRational tb;
    AVFrame *frame;
    AVPacket *pkt;
    int64_t decoded_ms;
    bool eof;
    bool need_seek;
    int64_t seek_target_ms;
} pv_audio_slot_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_t thread;
    bool running;
    bool shutdown;
    bool export_paused;
    bool playing;
    int64_t playhead_ms;
    float master_volume;
    bool master_muted;

    pv_audio_slot_t slots[PV_AUDIO_SLOTS];
    pa_simple *pa;
    int pa_err;
} pv_audio_t;

static void pv_audio_slot_close(pv_audio_slot_t *s) {
    if (!s) return;
    if (s->swr) { swr_free(&s->swr); s->swr = NULL; }
    if (s->pkt) { av_packet_free(&s->pkt); s->pkt = NULL; }
    if (s->frame) { av_frame_free(&s->frame); s->frame = NULL; }
    if (s->dec) { avcodec_free_context(&s->dec); s->dec = NULL; }
    if (s->fmt) { avformat_close_input(&s->fmt); s->fmt = NULL; }
    s->astream = -1; s->decoded_ms = -1; s->eof = false; s->need_seek = false;
    s->dec_asset_id = -1; s->dec_path[0] = '\0';
}

static bool pv_audio_slot_open(pv_audio_slot_t *s, const char *path) {
    pv_audio_slot_close(s);
    if (!s || !path || !path[0]) return false;
    if (avformat_open_input(&s->fmt, path, NULL, NULL) < 0) return false;
    if (avformat_find_stream_info(s->fmt, NULL) < 0) { pv_audio_slot_close(s); return false; }
    int as = av_find_best_stream(s->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (as < 0) { pv_audio_slot_close(s); return false; }
    AVStream *st = s->fmt->streams[as];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) { pv_audio_slot_close(s); return false; }
    s->dec = avcodec_alloc_context3(codec);
    if (!s->dec) { pv_audio_slot_close(s); return false; }
    if (avcodec_parameters_to_context(s->dec, st->codecpar) < 0) { pv_audio_slot_close(s); return false; }
    s->dec->thread_count = 1;
    if (avcodec_open2(s->dec, codec, NULL) < 0) { pv_audio_slot_close(s); return false; }
    s->astream = as; s->tb = st->time_base;
    s->frame = av_frame_alloc(); s->pkt = av_packet_alloc();
    if (!s->frame || !s->pkt) { pv_audio_slot_close(s); return false; }
    s->swr = swr_alloc();
    if (!s->swr) { pv_audio_slot_close(s); return false; }
    AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_STEREO;
    AVChannelLayout in_ch = s->dec->ch_layout;
    if (in_ch.nb_channels <= 0) in_ch = (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
    av_opt_set_chlayout(s->swr, "in_chlayout", &in_ch, 0);
    av_opt_set_int(s->swr, "in_sample_rate", s->dec->sample_rate > 0 ? s->dec->sample_rate : 44100, 0);
    av_opt_set_sample_fmt(s->swr, "in_sample_fmt", s->dec->sample_fmt, 0);
    av_opt_set_chlayout(s->swr, "out_chlayout", &out_ch, 0);
    av_opt_set_int(s->swr, "out_sample_rate", 44100, 0);
    av_opt_set_sample_fmt(s->swr, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);
    if (swr_init(s->swr) < 0) { pv_audio_slot_close(s); return false; }
    s->decoded_ms = -1; s->eof = false; s->need_seek = true; s->seek_target_ms = 0;
    return true;
}

static bool pv_audio_ensure_pa(pv_audio_t *a) {
    if (!a) return false;
    if (a->pa) return true;
    pa_sample_spec ss; ss.format = PA_SAMPLE_S16LE; ss.rate = 44100; ss.channels = 2;
    pa_buffer_attr ba;
    ba.maxlength = (uint32_t)-1; ba.tlength = 44100 * 2 * 2 / 10; ba.prebuf = (uint32_t)-1; ba.minreq = (uint32_t)-1; ba.fragsize = (uint32_t)-1;
    int err = 0;
    a->pa = pa_simple_new(NULL, "GnuChanVideoEditor", PA_STREAM_PLAYBACK, NULL, "preview", &ss, NULL, &ba, &err);
    a->pa_err = err;
    return a->pa != NULL;
}

static void pv_audio_close_pa(pv_audio_t *a) {
    if (!a) return;
    if (a->pa) { pa_simple_drain(a->pa, NULL); pa_simple_free(a->pa); a->pa = NULL; }
}

static void pv_audio_close_decoder(pv_audio_t *a) {
    if (!a) return;
    for (int i = 0; i < PV_AUDIO_SLOTS; ++i) pv_audio_slot_close(&a->slots[i]);
}

static int pv_audio_slot_decode(pv_audio_slot_t *s, int16_t *out, int max_samples) {
    /* decode up to max_samples stereo samples into out (interleaved s16). returns samples written */
    if (!s || !s->fmt || !s->dec || !s->swr || s->eof) return 0;
    const int out_rate = 44100;
    if (s->need_seek) {
        int64_t ts = av_rescale_q(s->seek_target_ms, (AVRational){1,1000}, s->tb);
        av_seek_frame(s->fmt, s->astream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(s->dec);
        if (s->swr) { swr_close(s->swr); swr_init(s->swr); }
        s->decoded_ms = -1;
        s->eof = false;
        s->need_seek = false;
    }
    int written = 0;
    int guard = 0;
    while (written < max_samples && guard++ < 400) {
        int ret = avcodec_receive_frame(s->dec, s->frame);
        if (ret == 0) {
            int64_t pts = s->frame->best_effort_timestamp;
            if (pts == AV_NOPTS_VALUE) pts = s->frame->pts;
            int64_t frame_ms = s->decoded_ms;
            if (pts != AV_NOPTS_VALUE)
                frame_ms = av_rescale_q(pts, s->tb, (AVRational){1,1000});
            else if (s->decoded_ms < 0)
                frame_ms = s->seek_target_ms;

            uint8_t *outs[1] = { (uint8_t*)(out + written * 2) };
            int ns = swr_convert(s->swr, outs, max_samples - written, (const uint8_t**)s->frame->extended_data, s->frame->nb_samples);
            if (ns <= 0) continue;

            if (s->decoded_ms < 0) s->decoded_ms = frame_ms;
            /* Prefer PTS for sync to avoid drift/restart artifacts. */
            s->decoded_ms = frame_ms;

            int skip = 0;
            if (s->decoded_ms < s->seek_target_ms) {
                int64_t delta_ms = s->seek_target_ms - s->decoded_ms;
                skip = (int)((delta_ms * out_rate + 999) / 1000);
                if (skip < 0) skip = 0;
                if (skip > ns) skip = ns;
            }
            int use = ns - skip;
            if (use > 0) {
                if (skip > 0) {
                    memmove(out + written * 2, out + (written + skip) * 2, (size_t)use * 2 * sizeof(int16_t));
                }
                written += use;
            }
            s->decoded_ms = frame_ms + (int64_t)ns * 1000 / out_rate;
            continue;
        } else if (ret == AVERROR(EAGAIN)) {
            /* need packet */
        } else if (ret == AVERROR_EOF) { s->eof = true; break; }
        else break;
        ret = av_read_frame(s->fmt, s->pkt);
        if (ret < 0) { avcodec_send_packet(s->dec, NULL); s->eof = true; continue; }
        if (s->pkt->stream_index == s->astream) avcodec_send_packet(s->dec, s->pkt);
        av_packet_unref(s->pkt);
    }
    return written;
}

static void *pv_audio_thread_main(void *arg) {
    pv_audio_t *a = (pv_audio_t*)arg;
    const int chunk = 1024; /* samples per channel */
    int16_t mixbuf[1024 * 2];
    int16_t tmpbuf[1024 * 2];

    while (1) {
        pthread_mutex_lock(&a->lock);
        bool shutdown = a->shutdown;
        bool playing = a->playing;
        bool export_paused = a->export_paused;
        float master_vol = a->master_muted ? 0.0f : a->master_volume;
        /* snapshot slot requests */
        bool slot_active[PV_AUDIO_SLOTS]; int slot_aid[PV_AUDIO_SLOTS]; char slot_path[PV_AUDIO_SLOTS][GCE_MAX_PATH];
        int64_t slot_src[PV_AUDIO_SLOTS], slot_src_in[PV_AUDIO_SLOTS], slot_dur[PV_AUDIO_SLOTS], slot_fin[PV_AUDIO_SLOTS], slot_fout[PV_AUDIO_SLOTS];
        float slot_vol[PV_AUDIO_SLOTS];
        for (int i=0;i<PV_AUDIO_SLOTS;i++){
            slot_active[i]=a->slots[i].req_active; slot_aid[i]=a->slots[i].req_asset_id;
            snprintf(slot_path[i],sizeof(slot_path[i]),"%s",a->slots[i].req_path);
            slot_src[i]=a->slots[i].req_src_ms; slot_vol[i]=a->slots[i].req_volume;
            slot_src_in[i]=a->slots[i].req_source_in_ms; slot_dur[i]=a->slots[i].req_clip_dur_ms;
            slot_fin[i]=a->slots[i].req_fade_in_ms; slot_fout[i]=a->slots[i].req_fade_out_ms;
        }
        pthread_mutex_unlock(&a->lock);
        if (shutdown) break;
        if (export_paused || !playing || master_vol <= 0.0001f) {
            pv_audio_close_decoder(a);
            pv_audio_close_pa(a);
            struct timespec ts={0,30000000}; nanosleep(&ts,NULL);
            continue;
        }
        if (!pv_audio_ensure_pa(a)) { struct timespec ts={0,50000000}; nanosleep(&ts,NULL); continue; }

        /* ensure decoders match active slots */
        for (int i=0;i<PV_AUDIO_SLOTS;i++) {
            pv_audio_slot_t *s = &a->slots[i];
            if (!slot_active[i]) { pv_audio_slot_close(s); continue; }
            bool same = (s->fmt && s->dec && s->dec_asset_id == slot_aid[i] && strcmp(s->dec_path, slot_path[i]) == 0);
            if (!same) {
                pv_audio_slot_close(s);
                if (pv_audio_slot_open(s, slot_path[i])) {
                    s->dec_asset_id = slot_aid[i];
                    snprintf(s->dec_path, sizeof(s->dec_path), "%s", slot_path[i]);
                    s->need_seek = true;
                    s->seek_target_ms = slot_src[i];
                } else {
                    continue;
                }
            }
            /* seek if drift large */
            if (s->decoded_ms >= 0) {
                int64_t drift = slot_src[i] - s->decoded_ms;
                if (drift < -250 || drift > 450) { s->need_seek = true; s->seek_target_ms = slot_src[i]; }
            } else if (!s->need_seek) { s->need_seek = true; s->seek_target_ms = slot_src[i]; }
            if (s->need_seek) s->seek_target_ms = slot_src[i];
        }

        memset(mixbuf, 0, sizeof(mixbuf));
        bool any = false;
        for (int i=0;i<PV_AUDIO_SLOTS;i++) {
            pv_audio_slot_t *s = &a->slots[i];
            if (!slot_active[i] || !s->fmt || !s->dec) continue;
            int ns = pv_audio_slot_decode(s, tmpbuf, chunk);
            if (ns <= 0) continue;
            any = true;
            float base_vol = slot_vol[i] * master_vol;
            if (base_vol < 0.0f) base_vol = 0.0f;
            if (base_vol > 2.0f) base_vol = 2.0f;
            int64_t decoded_start_ms = s->decoded_ms - (int64_t)ns * 1000 / 44100;
            for (int si = 0; si < ns; ++si) {
                int64_t src_ms_s = decoded_start_ms + (int64_t)si * 1000 / 44100;
                int64_t local_ms = src_ms_s - slot_src_in[i];
                float fg = 1.0f;
                if (slot_fin[i] > 0 && local_ms < slot_fin[i]) {
                    fg *= (local_ms <= 0) ? 0.0f : (float)local_ms / (float)slot_fin[i];
                }
                if (slot_fout[i] > 0 && slot_dur[i] > 0) {
                    int64_t rem = slot_dur[i] - local_ms;
                    if (rem < slot_fout[i]) fg *= (rem <= 0) ? 0.0f : (float)rem / (float)slot_fout[i];
                }
                if (fg < 0.0f) fg = 0.0f;
                if (fg > 1.0f) fg = 1.0f;
                float vol = base_vol * fg;
                int j0 = si * 2;
                int vl = (int)mixbuf[j0] + (int)((float)tmpbuf[j0] * vol);
                int vr = (int)mixbuf[j0 + 1] + (int)((float)tmpbuf[j0 + 1] * vol);
                if (vl > 32767) vl = 32767;
                if (vl < -32768) vl = -32768;
                if (vr > 32767) vr = 32767;
                if (vr < -32768) vr = -32768;
                mixbuf[j0] = (int16_t)vl;
                mixbuf[j0 + 1] = (int16_t)vr;
            }
            /* if this slot produced fewer samples, rest stays 0 (ok) */
        }

        if (any) {
            int perr = 0;
            pa_simple_write(a->pa, mixbuf, sizeof(mixbuf), &perr);
            a->pa_err = perr;
        } else {
            struct timespec ts={0,20000000}; nanosleep(&ts,NULL);
        }
    }
    for (int i=0;i<PV_AUDIO_SLOTS;i++) pv_audio_slot_close(&a->slots[i]);
    pv_audio_close_pa(a);
    return NULL;
}

static pv_audio_t *pv_audio_get(gce_preview_t *pv) {
    return pv ? (pv_audio_t *)pv->audio : NULL;
}

void gce_preview_audio_update(gce_preview_t *pv, bool playing, int64_t playhead_ms,
                              const gce_project_t *proj, const gce_ui_timeline_t *tl) {
    pv_audio_t *a = pv_audio_get(pv);
    if (!a) return;

    /* collect all active audio clips */
    typedef struct {
        int id, asset_id, layer;
        int64_t start, src_ms, source_in_ms, clip_dur_ms, fade_in_ms, fade_out_ms;
        float vol;
        char path[GCE_MAX_PATH];
    } act_t;
    act_t acts[PV_AUDIO_SLOTS]; int an = 0;
    if (proj && tl) {
        for (int i = 0; i < tl->clip_count && an < PV_AUDIO_SLOTS; ++i) {
            const gce_tl_clip_t *c = &tl->clips[i];
            if (c->kind != GCE_TL_CLIP_AUDIO) continue;
            if (c->asset_id < 0) continue;
            int64_t end_ms = c->start_ms + c->duration_ms;
            if (playhead_ms < c->start_ms || playhead_ms >= end_ms) continue;
            const gce_asset_t *as = NULL;
            for (int j = 0; j < GCE_MAX_ASSETS; ++j) {
                if (proj->assets[j].used && proj->assets[j].id == c->asset_id) { as = &proj->assets[j]; break; }
            }
            if (!as || !as->path[0]) continue;
            if (as->type == GCE_ASSET_IMAGE) continue;
            acts[an].id = c->id; acts[an].asset_id = as->id; acts[an].layer = c->layer_index; acts[an].start = c->start_ms;
            acts[an].source_in_ms = c->source_in_ms;
            acts[an].clip_dur_ms = c->duration_ms;
            acts[an].fade_in_ms = c->fade_in_ms;
            acts[an].fade_out_ms = c->fade_out_ms;
            float spd = c->speed > 0.0f ? c->speed : 1.0f;
            acts[an].src_ms = c->source_in_ms + (int64_t)((double)(playhead_ms - c->start_ms) * spd); if (acts[an].src_ms < 0) acts[an].src_ms = 0;
            acts[an].vol = c->volume;
            snprintf(acts[an].path, sizeof(acts[an].path), "%s", as->path);
            an++;
        }
    }

    pthread_mutex_lock(&a->lock);
    a->playing = playing && (an > 0);
    a->playhead_ms = playhead_ms;
    for (int i=0;i<PV_AUDIO_SLOTS;i++) {
        if (i < an) {
            a->slots[i].req_active = true; a->slots[i].req_asset_id = acts[i].asset_id;
            snprintf(a->slots[i].req_path, sizeof(a->slots[i].req_path), "%s", acts[i].path);
            a->slots[i].req_src_ms = acts[i].src_ms; a->slots[i].req_volume = acts[i].vol;
            a->slots[i].req_source_in_ms = acts[i].source_in_ms;
            a->slots[i].req_clip_dur_ms = acts[i].clip_dur_ms;
            a->slots[i].req_fade_in_ms = acts[i].fade_in_ms;
            a->slots[i].req_fade_out_ms = acts[i].fade_out_ms;
        } else {
            a->slots[i].req_active = false;
        }
    }
    pthread_mutex_unlock(&a->lock);
}

void gce_preview_set_master(gce_preview_t *pv, float volume, bool muted) {
    pv_audio_t *a = pv_audio_get(pv);
    if (!a) return;
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 2.0f) volume = 2.0f;
    pthread_mutex_lock(&a->lock);
    a->master_volume = volume;
    a->master_muted = muted;
    pthread_mutex_unlock(&a->lock);
}

#define GCE_WAVE_BINS 2048
#define GCE_WAVE_CACHE 8

typedef struct {
    bool used;
    bool ready;
    bool in_progress;
    int asset_id;
    char path[GCE_MAX_PATH];
    int64_t duration_ms;
    float mn[GCE_WAVE_BINS];
    float mx[GCE_WAVE_BINS];
} gce_wave_entry_t;

typedef struct {
    pthread_mutex_t lock;
    bool shutdown;
    bool export_paused;
    gce_wave_entry_t e[GCE_WAVE_CACHE];
} gce_wave_cache_t;

void gce_preview_set_export_paused(gce_preview_t *pv, bool paused) {
    if (!pv) return;
    pthread_mutex_lock(&pv->lock);
    pv->export_paused = paused;
    pthread_cond_broadcast(&pv->cond);
    pthread_mutex_unlock(&pv->lock);
    pv_audio_t *a = pv_audio_get(pv);
    if (a) {
        pthread_mutex_lock(&a->lock);
        a->export_paused = paused;
        pthread_mutex_unlock(&a->lock);
    }
    if (pv->wave_cache) {
        gce_wave_cache_t *wc = (gce_wave_cache_t *)pv->wave_cache;
        pthread_mutex_lock(&wc->lock);
        wc->export_paused = paused;
        pthread_mutex_unlock(&wc->lock);
    }
}

static bool pv_has_any_request_locked(const gce_preview_t *pv) {
    if (!pv) return false;
    if (pv->req_current.valid) return true;
    for (int i = 0; i < GCE_PREVIEW_REQ_PREFETCH; ++i) if (pv->req_prefetch[i].valid) return true;
    return false;
}

static void pv_enqueue_locked(gce_preview_t *pv, bool high, int asset_id, const char *path, gce_asset_type_t type,
                              int64_t source_ms, int out_w, int out_h) {
    if (!pv || !path || asset_id < 0) return;
    gce_preview_req_t req;
    memset(&req, 0, sizeof(req));
    req.valid = true;
    req.asset_id = asset_id;
    snprintf(req.path, sizeof(req.path), "%s", path);
    req.type = type;
    req.src_ms = source_ms;
    req.out_w = out_w;
    req.out_h = out_h;

    if (high) {
        pv->req_current = req;
        /* drop stale/redundant prefetch for same target to reduce churn */
        for (int i = 0; i < GCE_PREVIEW_REQ_PREFETCH; ++i) {
            if (pv->req_prefetch[i].valid && pv_requests_match(&pv->req_prefetch[i], &req))
                pv->req_prefetch[i].valid = false;
        }
        return;
    }

    if (pv->req_current.valid && pv_requests_match(&pv->req_current, &req)) return;
    for (int i = 0; i < GCE_PREVIEW_REQ_PREFETCH; ++i) {
        if (pv->req_prefetch[i].valid && pv_requests_match(&pv->req_prefetch[i], &req)) {
            pv->req_prefetch[i] = req; /* refresh */
            return;
        }
    }
    int slot = -1;
    for (int i = 0; i < GCE_PREVIEW_REQ_PREFETCH; ++i) {
        if (!pv->req_prefetch[i].valid) { slot = i; break; }
    }
    if (slot < 0) {
        /* replace the farthest-ahead prefetch to keep nearer frames more relevant */
        slot = 0;
        for (int i = 1; i < GCE_PREVIEW_REQ_PREFETCH; ++i) {
            if (pv->req_prefetch[i].src_ms > pv->req_prefetch[slot].src_ms) slot = i;
        }
    }
    pv->req_prefetch[slot] = req;
}

static bool pv_dequeue_locked(gce_preview_t *pv, gce_preview_req_t *out) {
    if (!pv || !out) return false;
    if (pv->req_current.valid) {
        *out = pv->req_current;
        pv->req_current.valid = false;
        return true;
    }
    int best = -1;
    for (int i = 0; i < GCE_PREVIEW_REQ_PREFETCH; ++i) {
        if (!pv->req_prefetch[i].valid) continue;
        if (best < 0 || pv->req_prefetch[i].src_ms < pv->req_prefetch[best].src_ms) best = i;
    }
    if (best >= 0) {
        *out = pv->req_prefetch[best];
        pv->req_prefetch[best].valid = false;
        return true;
    }
    return false;
}

static void pv_do_decode_request(gce_preview_t *pv, const gce_preview_req_t *req) {
    if (!pv || !req || !req->valid) return;
    int asset_id = req->asset_id;
    char path[GCE_MAX_PATH];
    snprintf(path, sizeof(path), "%s", req->path);
    gce_asset_type_t type = req->type;
    int64_t src_ms = req->src_ms;
    int out_w = req->out_w, out_h = req->out_h;
    norm_out_size(&out_w, &out_h);
    int64_t target_bms = bucket_ms(src_ms);

    pthread_mutex_lock(&pv->lock);
    bool target_cached = pv_frame_cache_lookup_locked(pv, asset_id, target_bms, out_w, out_h, NULL);
    pthread_mutex_unlock(&pv->lock);
    if (target_cached || type == GCE_ASSET_AUDIO) return;

    pv_source_t *s = pv_src_cache_get(pv, asset_id, path);
    if (!s) {
        if (type == GCE_ASSET_IMAGE) gce_log(GCE_LOG_WARN, "preview", "image open failed: %s", path);
        return;
    }

    size_t sz = (size_t)out_w * (size_t)out_h * 4;
    uint8_t *tmp = (uint8_t *)malloc(sz);
    uint8_t *rot_tmp = (uint8_t *)malloc(sz);
    if (!tmp || !rot_tmp) { free(tmp); free(rot_tmp); return; }

    bool is_image = (type == GCE_ASSET_IMAGE);

    /* seek if needed: if target far behind or too far ahead of last decoded, or first time */
    bool need_seek = true;
    if (is_image) {
        need_seek = (s->last_decoded_ms >= 0 || s->eof);
    } else if (s->last_decoded_ms >= 0) {
        if (src_ms >= s->last_decoded_ms - 120 && src_ms <= s->last_decoded_ms + 2000) {
            need_seek = false; /* sequential-ish */
        }
    }
    if (need_seek) {
        if (is_image) {
            /* Rewind image sources safely: seeking can break some image demuxers (e.g. jpeg). */
            if (s->fmt && s->fmt->pb) avio_seek(s->fmt->pb, 0, SEEK_SET);
            if (s->fmt) avformat_seek_file(s->fmt, s->vstream, INT64_MIN, 0, INT64_MAX, 0);
            if (s->dec) avcodec_flush_buffers(s->dec);
            s->eof = false;
            s->last_decoded_ms = -1;
        } else {
            int64_t ts = av_rescale_q(src_ms > 0 ? src_ms : 0, (AVRational){1,1000}, s->tb);
            if (ts < 0) ts = 0;
            av_seek_frame(s->fmt, s->vstream, ts, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(s->dec);
            s->eof = false;
            s->last_decoded_ms = -1;
        }
    }

    int stored = 0;
    const int max_store = 14;
    bool target_done = false;
    int guard = 0;

    while (guard++ < 1200 && !target_done) {
        int ret = avcodec_receive_frame(s->dec, s->frame);
        if (ret == 0) {
            int64_t pts = frame_pts_ms(s, s->frame);
            s->last_decoded_ms = pts;
            int64_t bms = is_image ? target_bms : bucket_ms(pts);
            bool want_store = is_image ? true : (bms >= target_bms - 80 && bms <= target_bms + 600);
            if (want_store) {
                pthread_mutex_lock(&pv->lock);
                bool cached = pv_frame_cache_lookup_locked(pv, asset_id, bms, out_w, out_h, NULL);
                pthread_mutex_unlock(&pv->lock);
                int rot_deg = pv_frame_rotation_deg(s->frame);
                int eff_sw = (rot_deg == 90 || rot_deg == 270) ? s->frame->height : s->frame->width;
                int eff_sh = (rot_deg == 90 || rot_deg == 270) ? s->frame->width : s->frame->height;
                if (!cached && (is_image || stored < max_store || bms == target_bms)) {
                    if (pv_scale_frame(s, s->frame, out_w, out_h, rot_deg, tmp, out_w * 4, rot_tmp, sz)) {
                        pthread_mutex_lock(&pv->lock);
                        pv_store_scaled_locked(pv, asset_id, bms, out_w, out_h, eff_sw, eff_sh, tmp, sz);
                        pthread_mutex_unlock(&pv->lock);
                        stored++;
                    } else if (is_image) {
                        gce_log(GCE_LOG_WARN, "preview", "image scale failed: %s fmt=%d %dx%d -> %dx%d", path, (int)s->frame->format, s->frame->width, s->frame->height, out_w, out_h);
                    }
                } else if (is_image && cached) {
                    gce_log(GCE_LOG_INFO, "preview", "image already cached: %s %dx%d bms=%lld", path, out_w, out_h, (long long)bms);
                }
            }
            if (is_image) { target_done = true; break; }
            if (bms >= target_bms) target_done = true;
            /* if we've produced enough ahead of target, stop to let scheduler run */
            if (bms >= target_bms + 320 && stored >= 4) break;
            continue;
        } else if (ret == AVERROR(EAGAIN)) {
            /* need more packets */
        } else if (ret == AVERROR_EOF) {
            s->eof = true;
            break;
        } else {
            break;
        }

        if (s->eof) break;
        ret = av_read_frame(s->fmt, s->pkt);
        if (ret < 0) {
            /* flush decoder */
            avcodec_send_packet(s->dec, NULL);
            s->eof = true;
            continue;
        }
        if (s->pkt->stream_index == s->vstream) {
            avcodec_send_packet(s->dec, s->pkt);
        }
        av_packet_unref(s->pkt);
    }

    if (is_image && stored == 0) {
        gce_log(GCE_LOG_WARN, "preview", "image decode produced no frame: %s", path);
    }
    free(rot_tmp);
    free(tmp);
}

static void *pv_thread_main(void *arg) {
    gce_preview_t *pv = (gce_preview_t *)arg;
    for (;;) {
        gce_preview_req_t req;
        bool has = false;
        pthread_mutex_lock(&pv->lock);
        while (!pv->shutdown && (pv->export_paused || !pv_has_any_request_locked(pv))) {
            pthread_cond_wait(&pv->cond, &pv->lock);
        }
        bool quit = pv->shutdown;
        if (!quit && !pv->export_paused) has = pv_dequeue_locked(pv, &req);
        pthread_mutex_unlock(&pv->lock);
        if (quit) break;
        if (pv->export_paused) { struct timespec ts={0,20000000}; nanosleep(&ts,NULL); continue; }
        if (has) {
            pv_do_decode_request(pv, &req);
            /* process next request soon; avoid long sleep for smooth prefetch */
            pthread_mutex_lock(&pv->lock);
            bool more = pv_has_any_request_locked(pv);
            pthread_mutex_unlock(&pv->lock);
            if (!more) {
                struct timespec ts = {0, 1000000};
                nanosleep(&ts, NULL);
            }
            continue;
        }
    }
    return NULL;
}


typedef struct {
    gce_wave_cache_t *cache;
    int asset_id;
    char path[GCE_MAX_PATH];
} gce_wave_job_t;

static void *gce_wave_job_main(void *arg) {
    gce_wave_job_t *job = (gce_wave_job_t *)arg;
    if (!job || !job->cache) { free(job); return NULL; }
    float mn[GCE_WAVE_BINS];
    float mx[GCE_WAVE_BINS];
    for (int i = 0; i < GCE_WAVE_BINS; ++i) { mn[i] = 1.0f; mx[i] = -1.0f; }
    int64_t file_dur_ms = 1;
    int64_t dbg_pass2_samples = 0;

    AVFormatContext *fmt = NULL;
    AVCodecContext *dec = NULL;
    SwrContext *swr = NULL;
    AVFrame *frame = NULL;
    AVPacket *pkt = NULL;
    int astream = -1;
    bool ok = false;
    bool aborted = false;

    if (avformat_open_input(&fmt, job->path, NULL, NULL) >= 0 &&
        avformat_find_stream_info(fmt, NULL) >= 0) {
        astream = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    }
    if (astream >= 0) {
        AVStream *st = fmt->streams[astream];
        const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
        if (codec) {
            dec = avcodec_alloc_context3(codec);
            if (dec && avcodec_parameters_to_context(dec, st->codecpar) >= 0) {
                dec->thread_count = 1;
                if (avcodec_open2(dec, codec, NULL) >= 0) {
                    frame = av_frame_alloc();
                    pkt = av_packet_alloc();
                    swr = swr_alloc();
                }
            }
        }
        if (swr && dec) {
            AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_MONO;
            AVChannelLayout in_ch = dec->ch_layout;
            if (in_ch.nb_channels <= 0) in_ch = (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
            av_opt_set_chlayout(swr, "in_chlayout", &in_ch, 0);
            av_opt_set_int(swr, "in_sample_rate", dec->sample_rate > 0 ? dec->sample_rate : 44100, 0);
            av_opt_set_sample_fmt(swr, "in_sample_fmt", dec->sample_fmt, 0);
            av_opt_set_chlayout(swr, "out_chlayout", &out_ch, 0);
            av_opt_set_int(swr, "out_sample_rate", 44100, 0);
            av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_FLT, 0);
            if (swr_init(swr) >= 0) ok = true;
        }
        if (ok) {
            float outbuf[4096];

            /* pass 1: count total decoded samples for stable bin mapping */
            int64_t total_samples = 0;
            int guard_packets = 0;
            while (guard_packets++ < 400000) {
                if ((guard_packets & 63) == 0) { pthread_mutex_lock(&job->cache->lock); aborted = job->cache->shutdown || job->cache->export_paused; pthread_mutex_unlock(&job->cache->lock); if (aborted) break; }
                int ret = av_read_frame(fmt, pkt);
                if (ret < 0) break;
                if (pkt->stream_index != astream) { av_packet_unref(pkt); continue; }
                avcodec_send_packet(dec, pkt);
                av_packet_unref(pkt);
                while (1) {
                    ret = avcodec_receive_frame(dec, frame);
                    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                    if (ret < 0) break;
                    uint8_t *outs[1] = { (uint8_t*)outbuf };
                    int out_samples = swr_convert(swr, outs, 4096, (const uint8_t **)frame->extended_data, frame->nb_samples);
                    if (out_samples > 0) total_samples += out_samples;
                }
            }
            avcodec_send_packet(dec, NULL);
            while (1) {
                int ret = avcodec_receive_frame(dec, frame);
                if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                if (ret < 0) break;
                uint8_t *outs[1] = { (uint8_t*)outbuf };
                int out_samples = swr_convert(swr, outs, 4096, (const uint8_t **)frame->extended_data, frame->nb_samples);
                if (out_samples > 0) total_samples += out_samples;
            }
            while (1) {
                uint8_t *outs[1] = { (uint8_t*)outbuf };
                int out_samples = swr_convert(swr, outs, 4096, NULL, 0);
                if (out_samples <= 0) break;
                total_samples += out_samples;
            }
            /* derive duration from actual decoded samples; fallback to container only when decode failed */
            int64_t fmt_dur_ms = 0;
            if (fmt->duration > 0) fmt_dur_ms = fmt->duration / (AV_TIME_BASE / 1000);
            if (fmt_dur_ms <= 0 && st->duration > 0 && st->time_base.den)
                fmt_dur_ms = av_rescale_q(st->duration, st->time_base, (AVRational){1,1000});
            if (total_samples < 4410 && fmt_dur_ms > 0) {
                /* decode produced almost nothing - use container duration to avoid flat mapping */
                total_samples = (fmt_dur_ms * 44100) / 1000;
            }
            if (total_samples < 1) total_samples = 1;
            file_dur_ms = (total_samples * 1000) / 44100;
            if (file_dur_ms < 1) file_dur_ms = 1;

            /* pass 2: fill bins with known total */
            av_seek_frame(fmt, astream, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(dec);
            swr_free(&swr);
            swr = swr_alloc();
            bool swr_ok = false;
            if (swr) {
                AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_MONO;
                AVChannelLayout in_ch = dec->ch_layout;
                if (in_ch.nb_channels <= 0) in_ch = (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
                av_opt_set_chlayout(swr, "in_chlayout", &in_ch, 0);
                av_opt_set_int(swr, "in_sample_rate", dec->sample_rate > 0 ? dec->sample_rate : 44100, 0);
                av_opt_set_sample_fmt(swr, "in_sample_fmt", dec->sample_fmt, 0);
                av_opt_set_chlayout(swr, "out_chlayout", &out_ch, 0);
                av_opt_set_int(swr, "out_sample_rate", 44100, 0);
                av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_FLT, 0);
                swr_ok = (swr_init(swr) >= 0);
            }
            int64_t pass2_samples = 0;
            if (swr_ok && !aborted) {
                int64_t sample_pos = 0;
                guard_packets = 0;
                while (guard_packets++ < 400000) {
                    if ((guard_packets & 63) == 0) { pthread_mutex_lock(&job->cache->lock); aborted = job->cache->shutdown || job->cache->export_paused; pthread_mutex_unlock(&job->cache->lock); if (aborted) break; }
                    int ret = av_read_frame(fmt, pkt);
                    if (ret < 0) break;
                    if (pkt->stream_index != astream) { av_packet_unref(pkt); continue; }
                    avcodec_send_packet(dec, pkt);
                    av_packet_unref(pkt);
                    while (1) {
                        ret = avcodec_receive_frame(dec, frame);
                        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                        if (ret < 0) break;
                        uint8_t *outs[1] = { (uint8_t*)outbuf };
                        int out_samples = swr_convert(swr, outs, 4096, (const uint8_t **)frame->extended_data, frame->nb_samples);
                        for (int i = 0; i < out_samples; ++i) {
                            int64_t idx64 = (sample_pos * GCE_WAVE_BINS) / total_samples;
                            int idx = (int)idx64;
                            if (idx < 0) idx = 0;
                            if (idx >= GCE_WAVE_BINS) idx = GCE_WAVE_BINS - 1;
                            float v = outbuf[i];
                            if (v < -1.0f) v = -1.0f;
                            if (v > 1.0f) v = 1.0f;
                            if (mn[idx] > mx[idx]) { mn[idx] = v; mx[idx] = v; }
                            else { if (v < mn[idx]) mn[idx] = v; if (v > mx[idx]) mx[idx] = v; }
                            sample_pos++;
                        }
                    }
                }
                avcodec_send_packet(dec, NULL);
                while (1) {
                    int ret = avcodec_receive_frame(dec, frame);
                    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                    if (ret < 0) break;
                    uint8_t *outs[1] = { (uint8_t*)outbuf };
                    int out_samples = swr_convert(swr, outs, 4096, (const uint8_t **)frame->extended_data, frame->nb_samples);
                    for (int i = 0; i < out_samples; ++i) {
                        int64_t idx64 = (sample_pos * GCE_WAVE_BINS) / total_samples;
                        int idx = (int)idx64;
                        if (idx < 0) idx = 0;
                        if (idx >= GCE_WAVE_BINS) idx = GCE_WAVE_BINS - 1;
                        float v = outbuf[i];
                        if (v < -1.0f) v = -1.0f;
                        if (v > 1.0f) v = 1.0f;
                        if (mn[idx] > mx[idx]) { mn[idx] = v; mx[idx] = v; }
                        else { if (v < mn[idx]) mn[idx] = v; if (v > mx[idx]) mx[idx] = v; }
                        sample_pos++;
                    }
                }
                while (1) {
                    uint8_t *outs[1] = { (uint8_t*)outbuf };
                    int out_samples = swr_convert(swr, outs, 4096, NULL, 0);
                    if (out_samples <= 0) break;
                    for (int i = 0; i < out_samples; ++i) {
                        int64_t idx64 = (sample_pos * GCE_WAVE_BINS) / total_samples;
                        int idx = (int)idx64;
                        if (idx < 0) idx = 0;
                        if (idx >= GCE_WAVE_BINS) idx = GCE_WAVE_BINS - 1;
                        float v = outbuf[i];
                        if (v < -1.0f) v = -1.0f;
                        if (v > 1.0f) v = 1.0f;
                        if (mn[idx] > mx[idx]) { mn[idx] = v; mx[idx] = v; }
                        else { if (v < mn[idx]) mn[idx] = v; if (v > mx[idx]) mx[idx] = v; }
                        sample_pos++;
                    }
                }
                pass2_samples = sample_pos;
            }
            /* If pass 2 count differs significantly, refill with correct denominator */
            int64_t fill_samples = total_samples;
            if (pass2_samples > 4410) {
                int64_t diff = pass2_samples - total_samples; if (diff < 0) diff = -diff;
                if (diff > total_samples / 100) { /* >1% difference */
                    fill_samples = pass2_samples;
                    av_seek_frame(fmt, astream, 0, AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(dec);
                    swr_free(&swr);
                    swr = swr_alloc();
                    bool swr_ok3 = false;
                    if (swr) {
                        AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_MONO;
                        AVChannelLayout in_ch = dec->ch_layout;
                        if (in_ch.nb_channels <= 0) in_ch = (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
                        av_opt_set_chlayout(swr, "in_chlayout", &in_ch, 0);
                        av_opt_set_int(swr, "in_sample_rate", dec->sample_rate > 0 ? dec->sample_rate : 44100, 0);
                        av_opt_set_sample_fmt(swr, "in_sample_fmt", dec->sample_fmt, 0);
                        av_opt_set_chlayout(swr, "out_chlayout", &out_ch, 0);
                        av_opt_set_int(swr, "out_sample_rate", 44100, 0);
                        av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_FLT, 0);
                        swr_ok3 = (swr_init(swr) >= 0);
                    }
                    if (swr_ok3) {
                        for (int i = 0; i < GCE_WAVE_BINS; ++i) { mn[i] = 1.0f; mx[i] = -1.0f; }
                        int64_t sp3 = 0; int gp3 = 0;
                        while (gp3++ < 400000) {
                            int ret = av_read_frame(fmt, pkt);
                            if (ret < 0) break;
                            if (pkt->stream_index != astream) { av_packet_unref(pkt); continue; }
                            avcodec_send_packet(dec, pkt);
                            av_packet_unref(pkt);
                            while (1) {
                                ret = avcodec_receive_frame(dec, frame);
                                if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                                if (ret < 0) break;
                                uint8_t *outs[1] = { (uint8_t*)outbuf };
                                int os = swr_convert(swr, outs, 4096, (const uint8_t **)frame->extended_data, frame->nb_samples);
                                for (int i = 0; i < os; ++i) {
                                    int64_t idx64 = (sp3 * GCE_WAVE_BINS) / fill_samples;
                                    int idx = (int)idx64; if (idx < 0) idx = 0; if (idx >= GCE_WAVE_BINS) idx = GCE_WAVE_BINS - 1;
                                    float v = outbuf[i]; if (v < -1.0f) v = -1.0f; if (v > 1.0f) v = 1.0f;
                                    if (mn[idx] > mx[idx]) { mn[idx] = v; mx[idx] = v; } else { if (v < mn[idx]) mn[idx] = v; if (v > mx[idx]) mx[idx] = v; }
                                    sp3++;
                                }
                            }
                        }
                        avcodec_send_packet(dec, NULL);
                        while (1) {
                            int ret = avcodec_receive_frame(dec, frame);
                            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                            if (ret < 0) break;
                            uint8_t *outs[1] = { (uint8_t*)outbuf };
                            int os = swr_convert(swr, outs, 4096, (const uint8_t **)frame->extended_data, frame->nb_samples);
                            for (int i = 0; i < os; ++i) {
                                int64_t idx64 = (sp3 * GCE_WAVE_BINS) / fill_samples;
                                int idx = (int)idx64; if (idx < 0) idx = 0; if (idx >= GCE_WAVE_BINS) idx = GCE_WAVE_BINS - 1;
                                float v = outbuf[i]; if (v < -1.0f) v = -1.0f; if (v > 1.0f) v = 1.0f;
                                if (mn[idx] > mx[idx]) { mn[idx] = v; mx[idx] = v; } else { if (v < mn[idx]) mn[idx] = v; if (v > mx[idx]) mx[idx] = v; }
                                sp3++;
                            }
                        }
                        while (1) {
                            uint8_t *outs[1] = { (uint8_t*)outbuf };
                            int os = swr_convert(swr, outs, 4096, NULL, 0);
                            if (os <= 0) break;
                            for (int i = 0; i < os; ++i) {
                                int64_t idx64 = (sp3 * GCE_WAVE_BINS) / fill_samples;
                                int idx = (int)idx64; if (idx < 0) idx = 0; if (idx >= GCE_WAVE_BINS) idx = GCE_WAVE_BINS - 1;
                                float v = outbuf[i]; if (v < -1.0f) v = -1.0f; if (v > 1.0f) v = 1.0f;
                                if (mn[idx] > mx[idx]) { mn[idx] = v; mx[idx] = v; } else { if (v < mn[idx]) mn[idx] = v; if (v > mx[idx]) mx[idx] = v; }
                                sp3++;
                            }
                        }
                        pass2_samples = sp3;
                    }
                }
            }
            dbg_pass2_samples = pass2_samples;
            if (pass2_samples > 4410) {
                file_dur_ms = (pass2_samples * 1000) / 44100;
                if (file_dur_ms < 1) file_dur_ms = 1;
            }
        }
    }

    for (int i = 0; i < GCE_WAVE_BINS; ++i) {
        if (mn[i] > mx[i]) { mn[i] = 0.0f; mx[i] = 0.0f; }
    }

    if (swr) swr_free(&swr);
    if (pkt) av_packet_free(&pkt);
    if (frame) av_frame_free(&frame);
    if (dec) avcodec_free_context(&dec);
    if (fmt) avformat_close_input(&fmt);

    int nonzero_bins = 0;
    for (int i = 0; i < GCE_WAVE_BINS; ++i) { if (mn[i] != 0.0f || mx[i] != 0.0f) nonzero_bins++; }
    char dbgline[1024];
    float smin=1, smax=-1; int mid=GCE_WAVE_BINS/2;
    for(int i=0;i<GCE_WAVE_BINS;i++){ if(mn[i]<smin)smin=mn[i]; if(mx[i]>smax)smax=mx[i]; }
    snprintf(dbgline, sizeof(dbgline), "[wave] asset=%d dur_ms=%lld bins_nz=%d pass2=%lld min=%.3f max=%.3f m0=%.3f/%.3f m50=%.3f/%.3f path=%.512s\n",
             job->asset_id, (long long)file_dur_ms, nonzero_bins, (long long)dbg_pass2_samples, smin, smax, mn[0], mx[0], mn[mid], mx[mid], job->path);
    fprintf(stderr, "%s", dbgline);
    FILE *df = fopen("/tmp/gce_wave_debug.log", "a");
    if (df) { fputs(dbgline, df); fclose(df); }

    pthread_mutex_lock(&job->cache->lock);
    if (!job->cache->shutdown) {
        for (int i = 0; i < GCE_WAVE_CACHE; ++i) {
            gce_wave_entry_t *e = &job->cache->e[i];
            if (e->used && e->asset_id == job->asset_id && strcmp(e->path, job->path) == 0) {
                if (!aborted) {
                    memcpy(e->mn, mn, sizeof(mn));
                    memcpy(e->mx, mx, sizeof(mx));
                    e->duration_ms = file_dur_ms;
                    e->ready = true;
                } else {
                    e->used = false;
                    e->ready = false;
                }
                e->in_progress = false;
                break;
            }
        }
    }
    pthread_mutex_unlock(&job->cache->lock);
    free(job);
    return NULL;
}

bool gce_preview_get_waveform(gce_preview_t *pv, int asset_id, const char *path, int64_t src_ms, int64_t dur_ms, int bins, float *out_min, float *out_max) {
    if (!pv || !pv->wave_cache || !path || !path[0] || !out_min || !out_max || bins <= 0) return false;
    if (bins > GCE_WAVE_BINS) bins = GCE_WAVE_BINS;
    if (dur_ms <= 0) dur_ms = 1;
    if (src_ms < 0) src_ms = 0;
    gce_wave_cache_t *wc = (gce_wave_cache_t *)pv->wave_cache;
    pthread_mutex_lock(&wc->lock);
    int found = -1;
    for (int i = 0; i < GCE_WAVE_CACHE; ++i) {
        gce_wave_entry_t *e = &wc->e[i];
        if (e->used && e->asset_id == asset_id && strcmp(e->path, path) == 0) { found = i; break; }
    }
    if (found >= 0) {
        gce_wave_entry_t *e = &wc->e[found];
        if (e->ready) {
            int64_t file_dur = e->duration_ms > 0 ? e->duration_ms : 1;
            int64_t qsrc = src_ms;
            int64_t qdur = dur_ms;
            if (qsrc < 0) { qdur += qsrc; qsrc = 0; }
            if (qdur <= 0) { pthread_mutex_unlock(&wc->lock); return false; }
            if (qsrc >= file_dur) { pthread_mutex_unlock(&wc->lock); return false; }
            if (qsrc + qdur > file_dur) qdur = file_dur - qsrc;
            if (qdur <= 0) { pthread_mutex_unlock(&wc->lock); return false; }
            for (int i = 0; i < bins; ++i) {
                int64_t a_ms = qsrc + (qdur * i) / bins;
                int64_t b_ms = qsrc + (qdur * (i + 1)) / bins;
                if (b_ms <= a_ms) b_ms = a_ms + 1;
                int si = (int)((a_ms * GCE_WAVE_BINS) / file_dur);
                int ei = (int)((b_ms * GCE_WAVE_BINS) / file_dur);
                if (si < 0) si = 0;
                if (ei <= si) ei = si + 1;
                if (si >= GCE_WAVE_BINS) si = GCE_WAVE_BINS - 1;
                if (ei > GCE_WAVE_BINS) ei = GCE_WAVE_BINS;
                float mnv = 1.0f, mxv = -1.0f;
                for (int k = si; k < ei; ++k) {
                    if (e->mn[k] < mnv) mnv = e->mn[k];
                    if (e->mx[k] > mxv) mxv = e->mx[k];
                }
                if (mnv > mxv) { mnv = 0.0f; mxv = 0.0f; }
                out_min[i] = mnv; out_max[i] = mxv;
            }
            pthread_mutex_unlock(&wc->lock);
            return true;
        }
        pthread_mutex_unlock(&wc->lock);
        return false;
    }
    if (wc->export_paused) { pthread_mutex_unlock(&wc->lock); return false; }
    /* allocate slot */
    int slot = -1;
    for (int i = 0; i < GCE_WAVE_CACHE; ++i) if (!wc->e[i].used) { slot = i; break; }
    if (slot < 0) slot = 0; /* simple eviction */
    gce_wave_entry_t *e = &wc->e[slot];
    memset(e, 0, sizeof(*e));
    e->used = true;
    e->ready = false;
    e->in_progress = true;
    e->asset_id = asset_id;
    e->duration_ms = 1;
    snprintf(e->path, sizeof(e->path), "%s", path);
    pthread_mutex_unlock(&wc->lock);

    gce_wave_job_t *job = (gce_wave_job_t *)calloc(1, sizeof(*job));
    if (!job) return false;
    job->cache = wc;
    job->asset_id = asset_id;
    snprintf(job->path, sizeof(job->path), "%s", path);
    pthread_t th;
    if (pthread_create(&th, NULL, gce_wave_job_main, job) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&wc->lock);
        e->in_progress = false;
        e->used = false;
        pthread_mutex_unlock(&wc->lock);
        free(job);
    }
    return false;
}

gce_status_t gce_preview_init(gce_preview_t *pv, Display *dpy, int screen) {
    if (!pv || !dpy) return GCE_ERR_INVALID;
    memset(pv, 0, sizeof(*pv));
    pv->dpy = dpy;
    pv->screen = screen;
    pv->visual = DefaultVisual(dpy, screen);
    pv->depth = DefaultDepth(dpy, screen);
    pv->src_cache = calloc(1, sizeof(pv_src_cache_t));
    if (!pv->src_cache) return GCE_ERR_BACKEND;
    for (int i = 0; i < GCE_PREVIEW_SRC_CACHE; ++i) {
        ((pv_src_cache_t *)pv->src_cache)->src[i].vstream = -1;
        ((pv_src_cache_t *)pv->src_cache)->src[i].asset_id = -1;
    }
    pv->wave_cache = calloc(1, sizeof(gce_wave_cache_t));
    if (pv->wave_cache) {
        pthread_mutex_init(&((gce_wave_cache_t *)pv->wave_cache)->lock, NULL);
    }
    pthread_mutex_init(&pv->lock, NULL);
    pthread_cond_init(&pv->cond, NULL);
    pv->zoom = 1.0f;
    pv->has_last = false;
    pv->last_asset_id = -1;
    pv->last_pts_ms = 0;
    pv->last_w = 0;
    pv->last_h = 0;
    pv->fps_frames = 0;
    pv->fps_window_start_ms = pv_now_ms();
    pv->fps_value = 0.0f;

    /* audio */
    pv_audio_t *aud = (pv_audio_t *)calloc(1, sizeof(pv_audio_t));
    if (aud) {
        pthread_mutex_init(&aud->lock, NULL);
        aud->master_volume = 1.0f;
        aud->master_muted = false;
        for (int i = 0; i < PV_AUDIO_SLOTS; ++i) {
            aud->slots[i].req_asset_id = -1;
            aud->slots[i].req_volume = 1.0f;
            aud->slots[i].dec_asset_id = -1;
            aud->slots[i].decoded_ms = -1;
            aud->slots[i].astream = -1;
        }
        aud->running = (pthread_create(&aud->thread, NULL, pv_audio_thread_main, aud) == 0);
        pv->audio = aud;
    }

    pv->thread_running = (pthread_create(&pv->thread, NULL, pv_thread_main, pv) == 0);
    av_log_set_level(AV_LOG_ERROR);
    return GCE_OK;
}

void gce_preview_shutdown(gce_preview_t *pv) {
    if (!pv) return;
    /* stop audio thread */
    pv_audio_t *aud = pv_audio_get(pv);
    if (aud && aud->running) {
        pthread_mutex_lock(&aud->lock);
        aud->shutdown = true;
        pthread_mutex_unlock(&aud->lock);
        pthread_join(aud->thread, NULL);
        aud->running = false;
    }
    if (aud) {
        pthread_mutex_destroy(&aud->lock);
        free(aud);
        pv->audio = NULL;
    }
    if (pv->wave_cache) {
        gce_wave_cache_t *wc = (gce_wave_cache_t *)pv->wave_cache;
        pthread_mutex_lock(&wc->lock);
        wc->shutdown = true;
        pthread_mutex_unlock(&wc->lock);
        /* leak on purpose: detached waveform jobs may still be running at process exit */
    }

    if (pv->thread_running) {
        pthread_mutex_lock(&pv->lock);
        pv->shutdown = true;
        pthread_cond_broadcast(&pv->cond);
        pthread_mutex_unlock(&pv->lock);
        pthread_join(pv->thread, NULL);
        pv->thread_running = false;
    }
    pthread_mutex_destroy(&pv->lock);
    pthread_cond_destroy(&pv->cond);
    for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
        free(pv->frames[i].data);
        pv->frames[i].data = NULL;
    }
    free(pv->draw_buf);
    pv->draw_buf = NULL;
    pv->draw_buf_size = 0;
    free(pv->pick_canvas);
    pv->pick_canvas = NULL;
    pv->pick_w = pv->pick_h = 0;
    pv->pick_canvas = NULL;
    pv->pick_w = pv->pick_h = 0;
    pv->pick_view_x = pv->pick_view_y = 0;
    if (pv->src_cache) {
        pv_src_cache_t *sc = (pv_src_cache_t *)pv->src_cache;
        for (int i = 0; i < GCE_PREVIEW_SRC_CACHE; ++i) pv_source_close(&sc->src[i]);
        free(sc);
        pv->src_cache = NULL;
    }
}

void gce_preview_request(gce_preview_t *pv, int asset_id, const char *path, gce_asset_type_t type,
                         int64_t source_ms, int out_w, int out_h) {
    if (!pv || !path || asset_id < 0) return;
    norm_out_size(&out_w, &out_h);
    int64_t bms = bucket_ms(source_ms);
    pthread_mutex_lock(&pv->lock);
    if (pv_frame_cache_lookup_locked(pv, asset_id, bms, out_w, out_h, NULL)) {
        pthread_mutex_unlock(&pv->lock);
        return;
    }
    pv_enqueue_locked(pv, true, asset_id, path, type, source_ms, out_w, out_h);
    pthread_cond_signal(&pv->cond);
    pthread_mutex_unlock(&pv->lock);
}

void gce_preview_prefetch(gce_preview_t *pv, int asset_id, const char *path, gce_asset_type_t type,
                          int64_t source_ms, int out_w, int out_h) {
    if (!pv || !path || asset_id < 0) return;
    norm_out_size(&out_w, &out_h);
    int64_t bms = bucket_ms(source_ms);
    pthread_mutex_lock(&pv->lock);
    if (pv_frame_cache_lookup_locked(pv, asset_id, bms, out_w, out_h, NULL)) {
        pthread_mutex_unlock(&pv->lock);
        return;
    }
    pv_enqueue_locked(pv, false, asset_id, path, type, source_ms, out_w, out_h);
    pthread_cond_signal(&pv->cond);
    pthread_mutex_unlock(&pv->lock);
}

bool gce_preview_draw(gce_preview_t *pv, Drawable d, GC gc, int asset_id, int64_t source_ms,
                      int out_w, int out_h, int dst_x, int dst_y, int dst_w, int dst_h,
                      float off_x, float off_y, bool flip_h, bool flip_v) {
    if (!pv || !pv->dpy || dst_w <= 0 || dst_h <= 0) return false;
    norm_out_size(&out_w, &out_h);
    int64_t bms = bucket_ms(source_ms);
    pthread_mutex_lock(&pv->lock);
    gce_preview_frame_t *f = NULL;
    if (!pv_frame_cache_lookup_locked(pv, asset_id, bms, out_w, out_h, &f) || !f || !f->valid || !f->data) {
        pthread_mutex_unlock(&pv->lock);
        return false;
    }
    size_t sz = (size_t)f->bytes_per_line * (size_t)f->h;
    if (pv->draw_buf_size < sz) {
        uint8_t *nb = (uint8_t *)realloc(pv->draw_buf, sz);
        if (!nb) { pthread_mutex_unlock(&pv->lock); return false; }
        pv->draw_buf = nb;
        pv->draw_buf_size = sz;
    }
    memcpy(pv->draw_buf, f->data, sz);
    int fw = f->w, fh = f->h, bpl = f->bytes_per_line;
    pthread_mutex_unlock(&pv->lock);

    /* apply flips in-place on draw buffer (BGRA, 4 bytes/pixel) */
    if (flip_h) {
        for (int y = 0; y < fh; ++y) {
            uint8_t *row = pv->draw_buf + (size_t)y * (size_t)bpl;
            for (int x = 0; x < fw / 2; ++x) {
                uint8_t *p1 = row + x * 4;
                uint8_t *p2 = row + (fw - 1 - x) * 4;
                uint8_t tmp[4];
                memcpy(tmp, p1, 4); memcpy(p1, p2, 4); memcpy(p2, tmp, 4);
            }
        }
    }
    if (flip_v) {
        for (int y = 0; y < fh / 2; ++y) {
            uint8_t *r1 = pv->draw_buf + (size_t)y * (size_t)bpl;
            uint8_t *r2 = pv->draw_buf + (size_t)(fh - 1 - y) * (size_t)bpl;
            for (int x = 0; x < fw; ++x) {
                uint8_t *p1 = r1 + x * 4;
                uint8_t *p2 = r2 + x * 4;
                uint8_t tmp[4];
                memcpy(tmp, p1, 4); memcpy(p1, p2, 4); memcpy(p2, tmp, 4);
            }
        }
    }

    XImage *img = XCreateImage(pv->dpy, pv->visual, (unsigned)pv->depth, ZPixmap, 0, (char *)pv->draw_buf, (unsigned)fw, (unsigned)fh, 32, bpl);
    if (!img) return false;
    img->byte_order = LSBFirst;
    img->bitmap_bit_order = LSBFirst;

    int dx = dst_x + (dst_w - fw) / 2 + (int)off_x;
    int dy = dst_y + (dst_h - fh) / 2 + (int)off_y;

    XRectangle clip = {(short)dst_x, (short)dst_y, (unsigned short)dst_w, (unsigned short)dst_h};
    XSetClipRectangles(pv->dpy, gc, 0, 0, &clip, 1, Unsorted);
    XPutImage(pv->dpy, d, gc, img, 0, 0, dx, dy, (unsigned)fw, (unsigned)fh);
    XSetClipMask(pv->dpy, gc, None);

    /* keep draw_buf for reuse; do not let XDestroyImage free it */
    img->data = NULL;
    XDestroyImage(img);

    /* record last presented frame and fps */
    pv->has_last = true;
    pv->last_asset_id = asset_id;
    pv->last_pts_ms = bms;
    pv->last_w = out_w;
    pv->last_h = out_h;
    int64_t now = pv_now_ms();
    if (pv->fps_window_start_ms == 0) pv->fps_window_start_ms = now;
    pv->fps_frames++;
    int64_t elapsed = now - pv->fps_window_start_ms;
    if (elapsed >= 500) {
        pv->fps_value = (float)pv->fps_frames * 1000.0f / (float)elapsed;
        pv->fps_frames = 0;
        pv->fps_window_start_ms = now;
    }

    return true;
}



static inline void pv_sample_bgra_bilinear(const uint8_t *src, int sw, int sh, int sls, float sx, float sy, uint8_t out[4]) {
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx > (float)(sw - 1)) sx = (float)(sw - 1);
    if (sy > (float)(sh - 1)) sy = (float)(sh - 1);
    int x0 = (int)sx, y0 = (int)sy;
    int x1 = x0 + 1; if (x1 >= sw) x1 = sw - 1;
    int y1 = y0 + 1; if (y1 >= sh) y1 = sh - 1;
    float fx = sx - (float)x0, fy = sy - (float)y0;
    float w00 = (1.0f - fx) * (1.0f - fy);
    float w10 = fx * (1.0f - fy);
    float w01 = (1.0f - fx) * fy;
    float w11 = fx * fy;
    const uint8_t *p00 = src + (size_t)y0 * sls + x0 * 4;
    const uint8_t *p10 = src + (size_t)y0 * sls + x1 * 4;
    const uint8_t *p01 = src + (size_t)y1 * sls + x0 * 4;
    const uint8_t *p11 = src + (size_t)y1 * sls + x1 * 4;
    for (int c = 0; c < 4; ++c) {
        float v = p00[c]*w00 + p10[c]*w10 + p01[c]*w01 + p11[c]*w11;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        out[c] = (uint8_t)(v + 0.5f);
    }
}

static inline float pv_chroma_alpha(uint8_t b, uint8_t g, uint8_t r, uint32_t key_rgb, float similarity, float blend) {
    float kr = (float)((key_rgb >> 16) & 0xFF) / 255.0f;
    float kg = (float)((key_rgb >> 8) & 0xFF) / 255.0f;
    float kb = (float)(key_rgb & 0xFF) / 255.0f;
    float dr = (float)r / 255.0f - kr;
    float dg = (float)g / 255.0f - kg;
    float db = (float)b / 255.0f - kb;
    float dist = sqrtf(dr*dr + dg*dg + db*db);
    if (dist <= similarity) return 0.0f;
    if (blend > 0.0001f && dist < similarity + blend) return (dist - similarity) / blend;
    return 1.0f;
}

static void pv_blend_bgra(uint8_t *dst, int dw, int dh, int dls,
                           const uint8_t *src, int sw, int sh, int sls,
                           int off_x, int off_y, int dst_w, int dst_h,
                           float crop_l, float crop_r, float crop_t, float crop_b,
                           bool flip_h, bool flip_v, float opacity,
                           bool chroma_enabled, uint32_t chroma_color, float chroma_similarity, float chroma_blend,
                           int64_t local_ms, int64_t dur_ms, int64_t fade_in_ms, int64_t fade_out_ms, uint32_t fade_in_color, uint32_t fade_out_color) {
    if (!dst || !src || opacity <= 0.0f || sw <= 0 || sh <= 0 || dst_w <= 0 || dst_h <= 0) return;
    if (opacity > 1.0f) opacity = 1.0f;
    if (crop_l < 0.0f) crop_l = 0.0f;
    if (crop_r < 0.0f) crop_r = 0.0f;
    if (crop_t < 0.0f) crop_t = 0.0f;
    if (crop_b < 0.0f) crop_b = 0.0f;
    if (crop_l + crop_r > 0.99f) { float s2 = 0.99f / (crop_l + crop_r); crop_l *= s2; crop_r *= s2; }
    if (crop_t + crop_b > 0.99f) { float s2 = 0.99f / (crop_t + crop_b); crop_t *= s2; crop_b *= s2; }
    float src_x0 = (float)sw * crop_l;
    float src_y0 = (float)sh * crop_t;
    float src_cw = (float)sw * (1.0f - crop_l - crop_r);
    float src_ch = (float)sh * (1.0f - crop_t - crop_b);
    if (src_cw < 1.0f) src_cw = 1.0f;
    if (src_ch < 1.0f) src_ch = 1.0f;
    float fade_fg = 1.0f;
    uint32_t fade_fc = 0;
    bool fade_use_color = false;
    if (dur_ms > 0 && (fade_in_ms > 0 || fade_out_ms > 0)) {
        if (fade_in_ms > 0 && local_ms < fade_in_ms) {
            fade_fg = (local_ms <= 0) ? 0.0f : (float)local_ms / (float)fade_in_ms;
            fade_fc = fade_in_color; fade_use_color = true;
        }
        if (fade_out_ms > 0) {
            int64_t rem = dur_ms - local_ms;
            if (rem < fade_out_ms) {
                float fg2 = (rem <= 0) ? 0.0f : (float)rem / (float)fade_out_ms;
                if (fg2 < fade_fg) { fade_fg = fg2; fade_fc = fade_out_color; fade_use_color = true; }
                else if (!fade_use_color) { fade_fg = fg2; fade_fc = fade_out_color; fade_use_color = true; }
            }
        }
        if (fade_fg < 0.0f) fade_fg = 0.0f;
        if (fade_fg > 1.0f) fade_fg = 1.0f;
    }
    uint8_t fade_cr = (uint8_t)((fade_fc >> 16) & 0xFF);
    uint8_t fade_cg = (uint8_t)((fade_fc >> 8) & 0xFF);
    uint8_t fade_cb = (uint8_t)(fade_fc & 0xFF);
    for (int y = 0; y < dst_h; ++y) {
        int dy = off_y + y;
        if (dy < 0 || dy >= dh) continue;
        float syf = src_y0 + ((float)y + 0.5f) * src_ch / (float)dst_h - 0.5f;
        if (flip_v) syf = (src_y0 + src_ch - 0.5f) - ((float)y + 0.5f) * src_ch / (float)dst_h + 0.5f;
        uint8_t *drow = dst + (size_t)dy * (size_t)dls;
        for (int x = 0; x < dst_w; ++x) {
            int dx = off_x + x;
            if (dx < 0 || dx >= dw) continue;
            float sxf = src_x0 + ((float)x + 0.5f) * src_cw / (float)dst_w - 0.5f;
            if (flip_h) sxf = (src_x0 + src_cw - 0.5f) - ((float)x + 0.5f) * src_cw / (float)dst_w + 0.5f;
            uint8_t sp[4];
            pv_sample_bgra_bilinear(src, sw, sh, sls, sxf, syf, sp);
            if (fade_fg < 0.999f) {
                sp[0] = (uint8_t)(sp[0] * fade_fg + fade_cb * (1.0f - fade_fg));
                sp[1] = (uint8_t)(sp[1] * fade_fg + fade_cg * (1.0f - fade_fg));
                sp[2] = (uint8_t)(sp[2] * fade_fg + fade_cr * (1.0f - fade_fg));
            }
            float ca = chroma_enabled ? pv_chroma_alpha(sp[0], sp[1], sp[2], chroma_color, chroma_similarity, chroma_blend) : 1.0f;
            int alpha = (int)(opacity * ca * 255.0f + 0.5f);
            if (alpha <= 0) continue;
            uint8_t *dp = drow + dx * 4;
            if (alpha >= 255) {
                dp[0]=sp[0]; dp[1]=sp[1]; dp[2]=sp[2]; dp[3]=255;
            } else {
                int ia = 255 - alpha;
                dp[0] = (uint8_t)((sp[0] * alpha + dp[0] * ia) / 255);
                dp[1] = (uint8_t)((sp[1] * alpha + dp[1] * ia) / 255);
                dp[2] = (uint8_t)((sp[2] * alpha + dp[2] * ia) / 255);
                dp[3] = 255;
            }
        }
    }
}

bool gce_preview_render_timeline(gce_preview_t *pv, Display *dpy, Drawable d, GC gc,
                                 const gce_project_t *proj, const gce_ui_timeline_t *tl,
                                 int64_t playhead_ms, const gce_rect_t *view_rect, bool playing) {
    if (!pv || !proj || !tl || !view_rect) return false;
    (void)dpy;
    int vw = view_rect->w - 4; int vh = view_rect->h - 4;
    if (vw < 32 || vh < 32) return false;

    int vis[128]; int vn = 0;
    for (int i = 0; i < tl->clip_count && vn < 128; ++i) {
        const gce_tl_clip_t *c = &tl->clips[i];
        if (c->kind != GCE_TL_CLIP_VIDEO) continue;
        if (playhead_ms < c->start_ms || playhead_ms >= c->start_ms + c->duration_ms) continue;
        vis[vn++] = i;
    }
    if (vn == 0) return false;
    for (int i = 0; i < vn - 1; ++i) {
        for (int j = i + 1; j < vn; ++j) {
            if (tl->clips[vis[j]].layer_index > tl->clips[vis[i]].layer_index) { int t = vis[i]; vis[i] = vis[j]; vis[j] = t; }
        }
    }

    /* composite canvas at view size */
    size_t csz = (size_t)vw * (size_t)vh * 4;
    uint8_t *canvas = (uint8_t *)calloc(1, csz);
    if (!canvas) return false;

    bool any_drawn = false;
    float zoom = pv->zoom;
    if (zoom < 0.25f) zoom = 0.25f;
    if (zoom > 4.0f) zoom = 4.0f;

    for (int vi = 0; vi < vn; ++vi) {
        const gce_tl_clip_t *clip = &tl->clips[vis[vi]];
        if (clip->opacity <= 0.0f) continue;
        const gce_asset_t *asset = NULL;
        for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
            if (proj->assets[i].used && proj->assets[i].id == clip->asset_id) { asset = &proj->assets[i]; break; }
        }
        if (!asset || asset->type == GCE_ASSET_AUDIO) continue;

        float spd = clip->speed > 0.0f ? clip->speed : 1.0f;
        int64_t local_ms = clip->source_in_ms + (int64_t)((double)(playhead_ms - clip->start_ms) * spd);
        if (local_ms < 0) local_ms = 0;
        bool is_image = (asset->type == GCE_ASSET_IMAGE);
        int64_t req_ms = is_image ? 0 : local_ms;

        /* learn source aspect */
        double src_ar = 16.0 / 9.0;
        pthread_mutex_lock(&pv->lock);
        for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
            gce_preview_frame_t *f = &pv->frames[i];
            if (f->valid && f->asset_id == asset->id && f->src_w > 0 && f->src_h > 0) { src_ar = (double)f->src_w / (double)f->src_h; break; }
        }
        pthread_mutex_unlock(&pv->lock);
        if (src_ar <= 0.01) src_ar = 16.0 / 9.0;

        int base_w = vw, base_h = vh;
        int fit_h = (int)((double)base_w / src_ar);
        if (fit_h <= vh) { base_h = fit_h; } else { base_h = vh; base_w = (int)((double)base_h * src_ar); }
        if (base_w < 16) base_w = 16;
        if (base_h < 16) base_h = 16;
        float cz = clip->zoom > 0.0f ? clip->zoom : 1.0f;
        float csx = clip->scale_x > 0.0f ? clip->scale_x : 1.0f;
        float csy = clip->scale_y > 0.0f ? clip->scale_y : 1.0f;
        int req_w = (int)((float)base_w * zoom);
        int req_h = (int)((float)base_h * zoom);
        if (req_w < 16) req_w = 16;
        if (req_h < 16) req_h = 16;
        int cap_w = 1920, cap_h = 1920;
        if (req_w > cap_w) { req_h = (int)((long long)req_h * cap_w / req_w); req_w = cap_w; }
        if (req_h > cap_h) { req_w = (int)((long long)req_w * cap_h / req_h); req_h = cap_h; }
        if (req_w < 16) req_w = 16;
        if (req_h < 16) req_h = 16;
        norm_out_size(&req_w, &req_h);
        int disp_w = (int)((float)req_w * cz * csx);
        int disp_h = (int)((float)req_h * cz * csy);
        if (disp_w < 2) disp_w = 2;
        if (disp_h < 2) disp_h = 2;
        if (disp_w > 4096) disp_w = 4096;
        if (disp_h > 4096) disp_h = 4096;

        gce_preview_request(pv, asset->id, asset->path, asset->type, req_ms, req_w, req_h);
        if (playing && !is_image) {
            int64_t clip_end_local = clip->source_in_ms + (int64_t)((double)clip->duration_ms * (double)spd);
            for (int i = 1; i <= 8; ++i) {
                int64_t pms = local_ms + (int64_t)((double)i * 40.0 * (double)spd);
                if (clip->duration_ms > 0 && pms >= clip_end_local) break;
                gce_preview_prefetch(pv, asset->id, asset->path, asset->type, pms, req_w, req_h);
            }
        }

        int64_t bms = bucket_ms(req_ms);
        pthread_mutex_lock(&pv->lock);
        gce_preview_frame_t *f = NULL;
        pv_frame_cache_lookup_locked(pv, asset->id, bms, req_w, req_h, &f);
        if ((!f || !f->valid || !f->data) && pv->has_last && pv->last_asset_id == asset->id) {
            pv_frame_cache_lookup_locked(pv, pv->last_asset_id, pv->last_pts_ms, pv->last_w, pv->last_h, &f);
        }
        if (!f || !f->valid || !f->data) {
            /* per-clip fallback: nearest cached frame for same asset/size */
            int64_t best_d = INT64_MAX;
            for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
                gce_preview_frame_t *cf = &pv->frames[i];
                if (!cf->valid || !cf->data || cf->asset_id != asset->id) continue;
                if (cf->w != req_w || cf->h != req_h) continue;
                int64_t d = cf->pts_ms - bms; if (d < 0) d = -d;
                if (d < best_d) { best_d = d; f = cf; }
            }
        }
        if (!f || !f->valid || !f->data) {
            /* any cached frame for same asset (any size) */
            for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
                gce_preview_frame_t *cf = &pv->frames[i];
                if (cf->valid && cf->data && cf->asset_id == asset->id) { f = cf; break; }
            }
        }
        if (f && f->valid && f->data) {
            size_t sz = (size_t)f->bytes_per_line * (size_t)f->h;
            uint8_t *tmp = (uint8_t *)malloc(sz);
            if (tmp) {
                memcpy(tmp, f->data, sz);
                int fw = f->w, fh = f->h, bpl = f->bytes_per_line;
                pthread_mutex_unlock(&pv->lock);
                int64_t local_tl_ms = playhead_ms - clip->start_ms;
                float cl = clip->crop_l, cr = clip->crop_r, ct = clip->crop_t, cb = clip->crop_b;
                float crop_wf = 1.0f - cl - cr; if (crop_wf < 0.1f) crop_wf = 0.1f;
                float crop_hf = 1.0f - ct - cb; if (crop_hf < 0.1f) crop_hf = 0.1f;
                int crop_dw = (int)((float)disp_w * crop_wf); if (crop_dw < 1) crop_dw = 1;
                int crop_dh = (int)((float)disp_h * crop_hf); if (crop_dh < 1) crop_dh = 1;
                int off_x = (vw - crop_dw) / 2 + (int)clip->pos_x;
                int off_y = (vh - crop_dh) / 2 + (int)clip->pos_y;
                pv_blend_bgra(canvas, vw, vh, vw * 4, tmp, fw, fh, bpl, off_x, off_y, crop_dw, crop_dh, cl, cr, ct, cb, clip->flip_h, clip->flip_v, clip->opacity, clip->chroma_enabled, clip->chroma_color, clip->chroma_similarity, clip->chroma_blend, local_tl_ms, clip->duration_ms, clip->fade_in_ms, clip->fade_out_ms, clip->fade_in_color, clip->fade_out_color);
                any_drawn = true;
                pv->has_last = true;
                pv->last_asset_id = asset->id;
                pv->last_pts_ms = bms;
                pv->last_w = fw;
                pv->last_h = fh;
                free(tmp);
            } else {
                pthread_mutex_unlock(&pv->lock);
            }
        } else {
            pthread_mutex_unlock(&pv->lock);
        }
    }

    if (!any_drawn) {
        /* fallback: show cached frame for a currently visible asset, preserving clip transforms */
        pthread_mutex_lock(&pv->lock);
        gce_preview_frame_t *lf = NULL;
        const gce_tl_clip_t *lf_clip = NULL;
        bool last_visible = false;
        if (pv->has_last) {
            for (int vi = 0; vi < vn; ++vi) { if (tl->clips[vis[vi]].asset_id == pv->last_asset_id) { last_visible = true; lf_clip = &tl->clips[vis[vi]]; break; } }
        }
        if (last_visible) {
            pv_frame_cache_lookup_locked(pv, pv->last_asset_id, pv->last_pts_ms, pv->last_w, pv->last_h, &lf);
            if (!lf || !lf->valid || !lf->data) {
                for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
                    gce_preview_frame_t *f = &pv->frames[i];
                    if (f->valid && f->data && f->asset_id == pv->last_asset_id) { lf = f; break; }
                }
            }
        }
        if (!lf || !lf->valid || !lf->data) {
            for (int vi = 0; vi < vn && !lf; ++vi) {
                int aid = tl->clips[vis[vi]].asset_id;
                for (int i = 0; i < GCE_PREVIEW_CACHE_FRAMES; ++i) {
                    gce_preview_frame_t *f = &pv->frames[i];
                    if (f->valid && f->data && f->asset_id == aid) { lf = f; lf_clip = &tl->clips[vis[vi]]; break; }
                }
            }
        }
        if (lf && lf->valid && lf->data) {
            size_t sz = (size_t)lf->bytes_per_line * (size_t)lf->h;
            uint8_t *tmp = (uint8_t *)malloc(sz);
            if (tmp) {
                memcpy(tmp, lf->data, sz);
                int fw = lf->w, fh = lf->h, bpl = lf->bytes_per_line;
                pthread_mutex_unlock(&pv->lock);
                float cz2 = 1.0f, csx2 = 1.0f, csy2 = 1.0f, cl2=0, cr2=0, ct2=0, cb2=0, op2=1.0f;
                bool fh2=false, fv2=false; int px=0, py=0;
                double src_ar2 = (lf->src_w > 0 && lf->src_h > 0) ? ((double)lf->src_w / (double)lf->src_h) : ((double)fw/(double)fh);
                if (lf_clip) {
                    cz2 = lf_clip->zoom > 0.0f ? lf_clip->zoom : 1.0f;
                    csx2 = lf_clip->scale_x > 0.0f ? lf_clip->scale_x : 1.0f;
                    csy2 = lf_clip->scale_y > 0.0f ? lf_clip->scale_y : 1.0f;
                    cl2 = lf_clip->crop_l; cr2 = lf_clip->crop_r; ct2 = lf_clip->crop_t; cb2 = lf_clip->crop_b;
                    op2 = lf_clip->opacity; fh2 = lf_clip->flip_h; fv2 = lf_clip->flip_v;
                    px = (int)lf_clip->pos_x; py = (int)lf_clip->pos_y;
                }
                bool ce2 = lf_clip ? lf_clip->chroma_enabled : false;
                uint32_t cc2 = lf_clip ? lf_clip->chroma_color : 0x00FF00u;
                float cs2 = lf_clip ? lf_clip->chroma_similarity : 0.4f;
                float cb2b = lf_clip ? lf_clip->chroma_blend : 0.1f;
                int base_w2 = vw, base_h2 = vh;
                int fit_h2 = (int)((double)base_w2 / (src_ar2 > 0.01 ? src_ar2 : 16.0/9.0));
                if (fit_h2 <= vh) { base_h2 = fit_h2; } else { base_h2 = vh; base_w2 = (int)((double)base_h2 * (src_ar2 > 0.01 ? src_ar2 : 16.0/9.0)); }
                if (base_w2 < 16) base_w2 = 16;
                if (base_h2 < 16) base_h2 = 16;
                int req_w2 = (int)((float)base_w2 * zoom), req_h2 = (int)((float)base_h2 * zoom);
                if (req_w2 < 16) req_w2 = 16;
                if (req_h2 < 16) req_h2 = 16;
                int disp_w2 = (int)((float)req_w2 * cz2 * csx2);
                int disp_h2 = (int)((float)req_h2 * cz2 * csy2);
                if (disp_w2 < 2) disp_w2 = 2;
                if (disp_h2 < 2) disp_h2 = 2;
                float crop_wf = 1.0f - cl2 - cr2; if (crop_wf < 0.1f) crop_wf = 0.1f;
                float crop_hf = 1.0f - ct2 - cb2; if (crop_hf < 0.1f) crop_hf = 0.1f;
                int crop_dw = (int)((float)disp_w2 * crop_wf); if (crop_dw < 1) crop_dw = 1;
                int crop_dh = (int)((float)disp_h2 * crop_hf); if (crop_dh < 1) crop_dh = 1;
                int off_x = (vw - crop_dw) / 2 + px;
                int off_y = (vh - crop_dh) / 2 + py;
                pv_blend_bgra(canvas, vw, vh, vw * 4, tmp, fw, fh, bpl, off_x, off_y, crop_dw, crop_dh, cl2, cr2, ct2, cb2, fh2, fv2, op2, ce2, cc2, cs2, cb2b, 0, 0, 0, 0, 0, 0);
                any_drawn = true;
                free(tmp);
            } else pthread_mutex_unlock(&pv->lock);
        } else pthread_mutex_unlock(&pv->lock);
    }

    if (any_drawn) {
        /* save for color picking */
        size_t psz = csz;
        uint8_t *np = (uint8_t *)realloc(pv->pick_canvas, psz);
        if (np) { pv->pick_canvas = np; memcpy(pv->pick_canvas, canvas, psz); pv->pick_w = vw; pv->pick_h = vh; pv->pick_view_x = view_rect->x + 2; pv->pick_view_y = view_rect->y + 2; }
        /* upload composite to X */
        int dst_x = view_rect->x + 2;
        int dst_y = view_rect->y + 2;
        Visual *visu = DefaultVisual(pv->dpy, pv->screen);
        XImage *img = XCreateImage(pv->dpy, visu, (unsigned)DefaultDepth(pv->dpy, pv->screen), ZPixmap, 0,
                                   (char *)canvas, (unsigned)vw, (unsigned)vh, 32, vw * 4);
        if (img) {
            XPutImage(pv->dpy, d, gc, img, 0, 0, dst_x, dst_y, (unsigned)vw, (unsigned)vh);
            img->data = NULL; /* we free canvas ourselves */
            XDestroyImage(img);
        }
        int64_t now = pv_now_ms();
        if (pv->fps_window_start_ms == 0) pv->fps_window_start_ms = now;
        pv->fps_frames++;
        int64_t elapsed = now - pv->fps_window_start_ms;
        if (elapsed >= 1000) {
            pv->fps_value = (float)pv->fps_frames * 1000.0f / (float)elapsed;
            pv->fps_frames = 0;
            pv->fps_window_start_ms = now;
        }
    } else if (vn > 0) {
        static int64_t last_nf_log = 0;
        int64_t now2 = pv_now_ms();
        if (now2 - last_nf_log > 1000) { last_nf_log = now2; gce_log(GCE_LOG_WARN, "preview", "no frame drawn vn=%d first_asset=%d", vn, tl->clips[vis[0]].asset_id); }
    }
    free(canvas);
    return any_drawn;
}

void gce_preview_set_zoom(gce_preview_t *pv, float zoom) {
    if (!pv) return;
    if (zoom < 0.25f) zoom = 0.25f;
    if (zoom > 4.0f) zoom = 4.0f;
    pv->zoom = zoom;
    /* reset last frame because decode size changes */
    pv->has_last = false;
}

float gce_preview_get_zoom(const gce_preview_t *pv) {
    return pv ? pv->zoom : 1.0f;
}

float gce_preview_get_fps(const gce_preview_t *pv) {
    return pv ? pv->fps_value : 0.0f;
}

bool gce_preview_pick_color(const gce_preview_t *pv, int mx, int my, uint32_t *out_rgb) {
    if (!pv || !out_rgb || !pv->pick_canvas) return false;
    int x = mx - pv->pick_view_x;
    int y = my - pv->pick_view_y;
    if (x < 0 || y < 0 || x >= pv->pick_w || y >= pv->pick_h) return false;
    const uint8_t *px = pv->pick_canvas + ((size_t)y * (size_t)pv->pick_w + (size_t)x) * 4;
    uint8_t b = px[0], g = px[1], r = px[2];
    *out_rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    return true;
}
