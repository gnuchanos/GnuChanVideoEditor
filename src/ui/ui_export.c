#define _POSIX_C_SOURCE 200809L
#include "ui/ui_export.h"

#include "common/log.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, size_t errsz, const char *msg) {
    if (err && errsz) snprintf(err, errsz, "%s", msg);
}

typedef struct {
    AVFormatContext *fmt;
    AVCodecContext *dec;
    AVStream *st;
    int stream_index;
    AVFrame *frame;
    AVPacket *pkt;
    struct SwsContext *sws;
    int sws_src_w, sws_src_h, sws_src_fmt, sws_out_w, sws_out_h, sws_rot;
    int64_t last_pts_ms;
    int64_t decoded_pts_ms;
    int64_t decoded_dur_ms;
    uint8_t *rgba;
    int rgba_w, rgba_h;
    int rgba_linesize;
    bool valid;
    bool is_image;
    uint8_t *img_data; /* RGBA for image */
    int img_w, img_h, img_linesize;
    int rot_deg;
} exp_src_t;

static int exp_frame_rotation_deg(AVFrame *fr) {
    if (!fr) return 0;
    AVFrameSideData *sd = av_frame_get_side_data(fr, AV_FRAME_DATA_DISPLAYMATRIX);
    if (!sd || !sd->data || sd->size < (int)sizeof(int32_t) * 9) return 0;
    double rot = av_display_rotation_get((const int32_t *)sd->data);
    int r = (int)(rot + (rot >= 0 ? 0.5 : -0.5));
    r %= 360; if (r < 0) r += 360;
    if (r == 90 || r == 180 || r == 270) return r;
    return 0;
}

static void exp_rotate_bgra90(const uint8_t *src, int sw, int sh, uint8_t *dst) {
    for (int y = 0; y < sh; ++y) for (int x = 0; x < sw; ++x) {
        const uint8_t *sp = src + ((size_t)y * sw + x) * 4;
        uint8_t *dp = dst + ((size_t)x * sh + (sh - 1 - y)) * 4;
        memcpy(dp, sp, 4);
    }
}
static void exp_rotate_bgra180(const uint8_t *src, int sw, int sh, uint8_t *dst) {
    int n = sw * sh;
    for (int i = 0; i < n; ++i) memcpy(dst + (size_t)(n - 1 - i) * 4, src + (size_t)i * 4, 4);
}
static void exp_rotate_bgra270(const uint8_t *src, int sw, int sh, uint8_t *dst) {
    for (int y = 0; y < sh; ++y) for (int x = 0; x < sw; ++x) {
        const uint8_t *sp = src + ((size_t)y * sw + x) * 4;
        uint8_t *dp = dst + ((size_t)(sw - 1 - x) * sh + y) * 4;
        memcpy(dp, sp, 4);
    }
}

static void exp_src_close(exp_src_t *s) {
    if (!s) return;
    if (s->sws) { sws_freeContext(s->sws); s->sws = NULL; }
    if (s->rgba) { free(s->rgba); s->rgba = NULL; }
    if (s->img_data) { free(s->img_data); s->img_data = NULL; }
    if (s->pkt) av_packet_free(&s->pkt);
    if (s->frame) av_frame_free(&s->frame);
    if (s->dec) avcodec_free_context(&s->dec);
    if (s->fmt) avformat_close_input(&s->fmt);
    memset(s, 0, sizeof(*s));
    s->stream_index = -1;
}

static bool exp_src_open_video(exp_src_t *s, const char *path) {
    memset(s, 0, sizeof(*s)); s->stream_index = -1;
    if (avformat_open_input(&s->fmt, path, NULL, NULL) < 0) return false;
    if (avformat_find_stream_info(s->fmt, NULL) < 0) { exp_src_close(s); return false; }
    int si = av_find_best_stream(s->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (si < 0) { exp_src_close(s); return false; }
    s->stream_index = si; s->st = s->fmt->streams[si];
    const AVCodec *codec = avcodec_find_decoder(s->st->codecpar->codec_id);
    if (!codec) { exp_src_close(s); return false; }
    s->dec = avcodec_alloc_context3(codec);
    if (!s->dec) { exp_src_close(s); return false; }
    if (avcodec_parameters_to_context(s->dec, s->st->codecpar) < 0) { exp_src_close(s); return false; }
    s->dec->thread_count = 0;
    if (avcodec_open2(s->dec, codec, NULL) < 0) { exp_src_close(s); return false; }
    s->frame = av_frame_alloc();
    s->pkt = av_packet_alloc();
    if (!s->frame || !s->pkt) { exp_src_close(s); return false; }
    s->rot_deg = 0;
    if (s->st->codecpar) {
        for (int i = 0; i < s->st->codecpar->nb_coded_side_data; ++i) {
            const AVPacketSideData *sd = &s->st->codecpar->coded_side_data[i];
            if (sd->type == AV_PKT_DATA_DISPLAYMATRIX && sd->size >= (int)sizeof(int32_t)*9) {
                double rot = av_display_rotation_get((const int32_t *)sd->data);
                int r = (int)(rot + (rot >= 0 ? 0.5 : -0.5)); r %= 360; if (r < 0) r += 360;
                if (r==90||r==180||r==270) { s->rot_deg = r; break; }
            }
        }
    }
    return true;
}

static bool exp_src_open_image(exp_src_t *s, const char *path) {
    if (!exp_src_open_video(s, path)) return false;
    s->is_image = true;
    /* decode one frame */
    bool got = false;
    while (av_read_frame(s->fmt, s->pkt) >= 0) {
        if (s->pkt->stream_index == s->stream_index) {
            if (avcodec_send_packet(s->dec, s->pkt) == 0) {
                while (avcodec_receive_frame(s->dec, s->frame) == 0) {
                    int w = s->frame->width, h = s->frame->height;
                    if (w > 0 && h > 0) {
                        int rot = exp_frame_rotation_deg(s->frame);
                        struct SwsContext *sws = sws_getContext(w,h,s->dec->pix_fmt,w,h,AV_PIX_FMT_RGBA,SWS_FAST_BILINEAR,NULL,NULL,NULL);
                        if (sws) {
                            int linesize = w * 4;
                            uint8_t *buf = (uint8_t*)malloc((size_t)linesize*h);
                            if (buf) {
                                uint8_t *dst[4] = {buf,NULL,NULL,NULL}; int dstls[4] = {linesize,0,0,0};
                                sws_scale(sws, (const uint8_t* const*)s->frame->data, s->frame->linesize, 0, h, dst, dstls);
                                if (rot == 90 || rot == 270) {
                                    uint8_t *rbuf = (uint8_t*)malloc((size_t)h * w * 4);
                                    if (rbuf) {
                                        if (rot == 90) exp_rotate_bgra90(buf, w, h, rbuf);
                                        else exp_rotate_bgra270(buf, w, h, rbuf);
                                        free(buf); buf = rbuf; s->img_w = h; s->img_h = w; s->img_linesize = h * 4; got = true;
                                    } else { free(buf); buf = NULL; }
                                } else if (rot == 180) {
                                    uint8_t *rbuf = (uint8_t*)malloc((size_t)w * h * 4);
                                    if (rbuf) { exp_rotate_bgra180(buf, w, h, rbuf); free(buf); buf = rbuf; }
                                    s->img_w = w; s->img_h = h; s->img_linesize = linesize; got = (buf != NULL);
                                } else {
                                    s->img_w = w; s->img_h = h; s->img_linesize = linesize; got = true;
                                }
                                s->img_data = buf;
                            }
                            sws_freeContext(sws);
                        }
                    }
                    if (got) break;
                }
            }
        }
        av_packet_unref(s->pkt);
        if (got) break;
    }
    if (!got) { exp_src_close(s); return false; }
    /* keep fmt/dec closed for image, just keep img_data */
    if (s->pkt) av_packet_free(&s->pkt);
    if (s->frame) av_frame_free(&s->frame);
    if (s->dec) avcodec_free_context(&s->dec);
    if (s->fmt) avformat_close_input(&s->fmt);
    s->pkt=NULL; s->frame=NULL; s->dec=NULL; s->fmt=NULL;
    s->valid = true;
    return true;
}

static bool exp_src_decode_at(exp_src_t *s, int64_t local_ms, int out_w, int out_h) {
    if (!s) return false;
    if (s->is_image) {
        if (!s->img_data) return false;
        if (out_w <= 0) out_w = s->img_w;
        if (out_h <= 0) out_h = s->img_h;
        if (s->rgba && s->rgba_w == out_w && s->rgba_h == out_h && s->valid) return true;
        struct SwsContext *sws = sws_getContext(s->img_w,s->img_h,AV_PIX_FMT_RGBA,out_w,out_h,AV_PIX_FMT_RGBA,SWS_FAST_BILINEAR,NULL,NULL,NULL);
        if (!sws) return false;
        int linesize = out_w*4;
        uint8_t *buf = (uint8_t*)malloc((size_t)linesize*(out_h+2));
        if (!buf) { sws_freeContext(sws); return false; }
        uint8_t *srcd[4]={s->img_data,NULL,NULL,NULL}; int srcls[4]={s->img_linesize,0,0,0};
        uint8_t *dstd[4]={buf,NULL,NULL,NULL}; int dstls[4]={linesize,0,0,0};
        sws_scale(sws, (const uint8_t* const*)srcd, srcls, 0, s->img_h, dstd, dstls);
        sws_freeContext(sws);
        free(s->rgba); s->rgba=buf; s->rgba_w=out_w; s->rgba_h=out_h; s->rgba_linesize=linesize; s->valid=true;
        return true;
    }
    if (!s->fmt || !s->dec) return false;
    if (local_ms < 0) local_ms = 0;
    if (s->valid && s->rgba && s->rgba_w == out_w && s->rgba_h == out_h && s->decoded_dur_ms > 0) {
        int64_t tol = s->decoded_dur_ms > 40 ? s->decoded_dur_ms : 40;
        if (local_ms >= s->decoded_pts_ms - 10 && local_ms < s->decoded_pts_ms + tol) {
            return true;
        }
    }
    bool need_seek = !s->valid || local_ms < s->last_pts_ms - 200 || local_ms > s->last_pts_ms + 2000;
    if (need_seek) {
        int64_t ts = av_rescale_q(local_ms, (AVRational){1,1000}, s->st->time_base);
        av_seek_frame(s->fmt, s->stream_index, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(s->dec);
        s->valid = false;
    }
    bool got = false;
    int guard = 0;
    while (guard++ < 2000) {
        int ret = av_read_frame(s->fmt, s->pkt);
        if (ret < 0) {
            avcodec_send_packet(s->dec, NULL);
        } else {
            if (s->pkt->stream_index != s->stream_index) { av_packet_unref(s->pkt); continue; }
            avcodec_send_packet(s->dec, s->pkt);
            av_packet_unref(s->pkt);
        }
        for (;;) {
            ret = avcodec_receive_frame(s->dec, s->frame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) break;
            int64_t pts = s->frame->best_effort_timestamp;
            int64_t pts_ms = 0;
            if (pts != AV_NOPTS_VALUE) pts_ms = av_rescale_q(pts, s->st->time_base, (AVRational){1,1000});
            s->last_pts_ms = pts_ms;
            if (pts_ms + 50 >= local_ms || ret == AVERROR_EOF) {
                int rot = exp_frame_rotation_deg(s->frame);
                if (rot == 0) rot = s->rot_deg;
                else s->rot_deg = rot;
                int sw = out_w, sh = out_h;
                bool swap = (rot == 90 || rot == 270);
                if (swap) { sw = out_h; sh = out_w; }
                if (!s->sws || s->sws_src_w != s->frame->width || s->sws_src_h != s->frame->height || s->sws_src_fmt != (int)s->frame->format || s->sws_out_w != sw || s->sws_out_h != sh) {
                    if (s->sws) sws_freeContext(s->sws);
                    s->sws = sws_getContext(s->frame->width,s->frame->height,(enum AVPixelFormat)s->frame->format,
                                            sw,sh,AV_PIX_FMT_RGBA,SWS_FAST_BILINEAR,NULL,NULL,NULL);
                    s->sws_src_w = s->frame->width; s->sws_src_h = s->frame->height; s->sws_src_fmt = (int)s->frame->format; s->sws_out_w = sw; s->sws_out_h = sh;
                }
                if (!s->sws) break;
                int linesize = out_w*4;
                if (!s->rgba || s->rgba_w != out_w || s->rgba_h != out_h) {
                    free(s->rgba); s->rgba = (uint8_t*)malloc((size_t)linesize*(out_h+2));
                    s->rgba_w = out_w; s->rgba_h = out_h; s->rgba_linesize = linesize;
                }
                if (!s->rgba) break;
                uint8_t *scale_buf = s->rgba;
                uint8_t *tmp = NULL;
                if (swap || rot == 180) {
                    tmp = (uint8_t*)malloc((size_t)sw * (sh + 2) * 4);
                    if (!tmp) break;
                    scale_buf = tmp;
                }
                uint8_t *dstd[4]={scale_buf,NULL,NULL,NULL}; int dstls[4]={sw*4,0,0,0};
                sws_scale(s->sws, (const uint8_t* const*)s->frame->data, s->frame->linesize, 0, s->frame->height, dstd, dstls);
                if (rot == 90) exp_rotate_bgra90(scale_buf, sw, sh, s->rgba);
                else if (rot == 180) exp_rotate_bgra180(scale_buf, sw, sh, s->rgba);
                else if (rot == 270) exp_rotate_bgra270(scale_buf, sw, sh, s->rgba);
                free(tmp);
                s->decoded_pts_ms = pts_ms;
                int64_t dur_ms = 0;
                if (s->frame->duration > 0) dur_ms = av_rescale_q(s->frame->duration, s->st->time_base, (AVRational){1,1000});
                if (dur_ms <= 0 && s->st->avg_frame_rate.num > 0 && s->st->avg_frame_rate.den > 0)
                    dur_ms = (int64_t)s->st->avg_frame_rate.den * 1000 / s->st->avg_frame_rate.num;
                if (dur_ms <= 0 && s->st->r_frame_rate.num > 0 && s->st->r_frame_rate.den > 0)
                    dur_ms = (int64_t)s->st->r_frame_rate.den * 1000 / s->st->r_frame_rate.num;
                if (dur_ms <= 0) dur_ms = 34;
                s->decoded_dur_ms = dur_ms;
                s->valid = true; got = true;
                break;
            }
        }
        if (got) break;
        if (ret < 0 && ret != AVERROR(EAGAIN)) break;
    }
    return got && s->valid && s->rgba;
}

static inline void exp_sample_bgra_bilinear(const uint8_t *src, int sw, int sh, int sls, float sx, float sy, uint8_t out[4]) {
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx > (float)(sw - 1)) sx = (float)(sw - 1);
    if (sy > (float)(sh - 1)) sy = (float)(sh - 1);
    int x0 = (int)sx, y0 = (int)sy;
    int x1 = x0 + 1; if (x1 >= sw) x1 = sw - 1;
    int y1 = y0 + 1; if (y1 >= sh) y1 = sh - 1;
    float fx = sx - (float)x0, fy = sy - (float)y0;
    float w00 = (1.0f-fx)*(1.0f-fy), w10 = fx*(1.0f-fy), w01 = (1.0f-fx)*fy, w11 = fx*fy;
    const uint8_t *p00 = src + (size_t)y0*sls + x0*4;
    const uint8_t *p10 = src + (size_t)y0*sls + x1*4;
    const uint8_t *p01 = src + (size_t)y1*sls + x0*4;
    const uint8_t *p11 = src + (size_t)y1*sls + x1*4;
    for (int c=0;c<4;++c){ float v=p00[c]*w00+p10[c]*w10+p01[c]*w01+p11[c]*w11; if(v<0)v=0; if(v>255)v=255; out[c]=(uint8_t)(v+0.5f); }
}

static inline float exp_chroma_alpha(uint8_t b, uint8_t g, uint8_t r, uint32_t key_rgb, float similarity, float blend) {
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

static void blit_rgba(uint8_t *dst, int dw, int dh, int dls,
                      const uint8_t *src, int sw, int sh, int sls,
                      int off_x, int off_y, int dst_w, int dst_h,
                      float crop_l, float crop_r, float crop_t, float crop_b,
                      bool flip_h, bool flip_v, float opacity,
                      bool chroma_enabled, uint32_t chroma_color, float chroma_similarity, float chroma_blend,
                      int64_t local_ms, int64_t dur_ms, int64_t fade_in_ms, int64_t fade_out_ms,
                      uint32_t fade_in_color, uint32_t fade_out_color) {
    if (!dst || !src || opacity <= 0.0f || sw<=0||sh<=0||dst_w<=0||dst_h<=0) return;
    if (opacity > 1.0f) opacity = 1.0f;
    if (crop_l < 0.0f) crop_l = 0.0f;
    if (crop_r < 0.0f) crop_r = 0.0f;
    if (crop_t < 0.0f) crop_t = 0.0f;
    if (crop_b < 0.0f) crop_b = 0.0f;
    if (crop_l + crop_r > 0.99f) { float sc = 0.99f/(crop_l+crop_r); crop_l*=sc; crop_r*=sc; }
    if (crop_t + crop_b > 0.99f) { float sc = 0.99f/(crop_t+crop_b); crop_t*=sc; crop_b*=sc; }
    float src_x0 = (float)sw*crop_l, src_y0 = (float)sh*crop_t;
    float src_cw = (float)sw*(1.0f-crop_l-crop_r), src_ch = (float)sh*(1.0f-crop_t-crop_b);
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
    bool has_fade = fade_fg < 0.999f;

    bool no_transform = !flip_h && !flip_v && !chroma_enabled &&
                        crop_l == 0.0f && crop_r == 0.0f && crop_t == 0.0f && crop_b == 0.0f &&
                        dst_w == sw && dst_h == sh && src_x0 == 0.0f && src_y0 == 0.0f &&
                        src_cw == (float)sw && src_ch == (float)sh;
    if (no_transform) {
        for (int y = 0; y < dst_h; ++y) {
            int dy = off_y + y;
            if (dy < 0 || dy >= dh) continue;
            int sx0 = 0, dx0 = off_x, copy_w = dst_w;
            if (dx0 < 0) { sx0 -= dx0; copy_w += dx0; dx0 = 0; }
            if (dx0 + copy_w > dw) copy_w = dw - dx0;
            if (copy_w <= 0) continue;
            const uint8_t *srow = src + (size_t)y * sls + sx0 * 4;
            uint8_t *drow = dst + (size_t)dy * dls + dx0 * 4;
            if (!has_fade && opacity >= 0.999f) {
                memcpy(drow, srow, (size_t)copy_w * 4);
                for (int x = 0; x < copy_w; ++x) drow[x*4+3] = 255;
                continue;
            }
            for (int x = 0; x < copy_w; ++x) {
                const uint8_t *sp = srow + x * 4;
                uint8_t *dp = drow + x * 4;
                uint8_t sb = sp[0], sg = sp[1], sr = sp[2];
                if (has_fade) {
                    sb = (uint8_t)(sb * fade_fg + fade_cb * (1.0f - fade_fg));
                    sg = (uint8_t)(sg * fade_fg + fade_cg * (1.0f - fade_fg));
                    sr = (uint8_t)(sr * fade_fg + fade_cr * (1.0f - fade_fg));
                }
                int alpha = (int)(opacity * 255.0f + 0.5f);
                if (alpha >= 255) { dp[0]=sb; dp[1]=sg; dp[2]=sr; dp[3]=255; }
                else if (alpha > 0) {
                    int ia = 255 - alpha;
                    dp[0] = (uint8_t)((sb * alpha + dp[0] * ia) / 255);
                    dp[1] = (uint8_t)((sg * alpha + dp[1] * ia) / 255);
                    dp[2] = (uint8_t)((sr * alpha + dp[2] * ia) / 255);
                    dp[3] = 255;
                }
            }
        }
        return;
    }

    for (int y = 0; y < dst_h; ++y) {
        int dy = off_y + y;
        if (dy < 0 || dy >= dh) continue;
        uint8_t *drow = dst + (size_t)dy * dls;
        for (int x = 0; x < dst_w; ++x) {
            int dx = off_x + x;
            if (dx < 0 || dx >= dw) continue;
            float sxf = src_x0 + ((float)x + 0.5f) * src_cw / (float)dst_w - 0.5f;
            float syf = src_y0 + ((float)y + 0.5f) * src_ch / (float)dst_h - 0.5f;
            if (flip_h) sxf = (src_x0 + src_cw - 0.5f) - ((float)x + 0.5f) * src_cw / (float)dst_w + 0.5f;
            if (flip_v) syf = (src_y0 + src_ch - 0.5f) - ((float)y + 0.5f) * src_ch / (float)dst_h + 0.5f;
            uint8_t sp[4]; exp_sample_bgra_bilinear(src, sw, sh, sls, sxf, syf, sp);
            if (has_fade) {
                sp[0] = (uint8_t)(sp[0] * fade_fg + fade_cb * (1.0f - fade_fg));
                sp[1] = (uint8_t)(sp[1] * fade_fg + fade_cg * (1.0f - fade_fg));
                sp[2] = (uint8_t)(sp[2] * fade_fg + fade_cr * (1.0f - fade_fg));
            }
            float ca = chroma_enabled ? exp_chroma_alpha(sp[0], sp[1], sp[2], chroma_color, chroma_similarity, chroma_blend) : 1.0f;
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

int gce_export_mp4(const gce_project_t *proj, const gce_ui_timeline_t *tl,
                   int out_w, int out_h, float master_volume, bool master_muted,
                   const char *out_path, char *err, size_t errsz,
                   gce_export_progress_fn progress, void *ud) {
    if (err && errsz) err[0] = '\0';
    if (!proj || !tl || !out_path || !out_path[0]) { set_err(err,errsz,"invalid export args"); return -1; }
    if (out_w < 16 || out_h < 16) { set_err(err,errsz,"invalid output size"); return -1; }
    if (out_w % 2) out_w++;
    if (out_h % 2) out_h++;
    gce_log(GCE_LOG_INFO, "export", "start out=%dx%d master=%.2f muted=%d clips=%d path=%s", out_w, out_h, master_volume, master_muted?1:0, tl->clip_count, out_path);
    float master = master_muted ? 0.0f : master_volume;
    if (master < 0.0f) master = 0.0f;
    if (master > 2.0f) master = 2.0f;

    int64_t dur_ms = tl->duration_ms;
    int64_t content_end_ms = 0;
    for (int i = 0; i < tl->clip_count; ++i) {
        int64_t e = tl->clips[i].start_ms + tl->clips[i].duration_ms;
        if (e > content_end_ms) content_end_ms = e;
    }
    if (content_end_ms > 0 && dur_ms > content_end_ms + 1000) dur_ms = content_end_ms + 500;
    if (dur_ms < 1000) dur_ms = 1000;
    int fps = 30;
    int64_t total_frames = (dur_ms * fps + 999) / 1000;
    if (total_frames < 1) total_frames = 1;

    AVFormatContext *ofmt = NULL;
    if (avformat_alloc_output_context2(&ofmt, NULL, "mp4", out_path) < 0 || !ofmt) {
        set_err(err,errsz,"could not create mp4 output"); return -1;
    }

    /* video stream */
    const AVCodec *vcodec = avcodec_find_encoder_by_name("libx264");
    if (!vcodec) vcodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!vcodec) vcodec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    if (!vcodec) { set_err(err,errsz,"no video encoder found"); avformat_free_context(ofmt); return -1; }
    AVStream *vst = avformat_new_stream(ofmt, NULL);
    if (!vst) { set_err(err,errsz,"could not create video stream"); avformat_free_context(ofmt); return -1; }
    AVCodecContext *venc = avcodec_alloc_context3(vcodec);
    if (!venc) { set_err(err,errsz,"could not alloc video encoder"); avformat_free_context(ofmt); return -1; }
    venc->codec_id = vcodec->id;
    venc->width = out_w; venc->height = out_h;
    venc->time_base = (AVRational){1, fps};
    venc->framerate = (AVRational){fps, 1};
    venc->pix_fmt = AV_PIX_FMT_YUV420P;
    venc->gop_size = 60;
    venc->max_b_frames = 0;
    if (ofmt->oformat->flags & AVFMT_GLOBALHEADER) venc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (vcodec->id == AV_CODEC_ID_H264) av_opt_set(venc->priv_data, "preset", "ultrafast", 0);
    if (avcodec_open2(venc, vcodec, NULL) < 0) { set_err(err,errsz,"could not open video encoder"); avcodec_free_context(&venc); avformat_free_context(ofmt); return -1; }
    avcodec_parameters_from_context(vst->codecpar, venc);
    vst->time_base = venc->time_base;

    /* audio stream (AAC) - optional */
    AVCodecContext *aenc = NULL; AVStream *ast = NULL;
    const AVCodec *acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    int ar = 44100; int ach = 2;
    if (acodec) {
        ast = avformat_new_stream(ofmt, NULL);
        aenc = avcodec_alloc_context3(acodec);
        if (ast && aenc) {
            aenc->sample_rate = ar;
            av_channel_layout_default(&aenc->ch_layout, ach);
            aenc->sample_fmt = AV_SAMPLE_FMT_FLTP;

            aenc->time_base = (AVRational){1, ar};
            aenc->bit_rate = 192000;
            if (ofmt->oformat->flags & AVFMT_GLOBALHEADER) aenc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if (avcodec_open2(aenc, acodec, NULL) >= 0) {
                avcodec_parameters_from_context(ast->codecpar, aenc);
                ast->time_base = aenc->time_base;
            } else { avcodec_free_context(&aenc); aenc = NULL; ast = NULL; }
        } else { if (aenc) avcodec_free_context(&aenc); aenc = NULL; ast = NULL; }
    }

    if (!(ofmt->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&ofmt->pb, out_path, AVIO_FLAG_WRITE) < 0) {
            set_err(err,errsz,"could not open output file");
            if (aenc) avcodec_free_context(&aenc);
            avcodec_free_context(&venc); avformat_free_context(ofmt); return -1;
        }
    }
    if (avformat_write_header(ofmt, NULL) < 0) {
        set_err(err,errsz,"could not write mp4 header");
        if (!(ofmt->oformat->flags & AVFMT_NOFILE)) avio_closep(&ofmt->pb);
        if (aenc) avcodec_free_context(&aenc);
        avcodec_free_context(&venc); avformat_free_context(ofmt); return -1;
    }

    /* prepare video frame buffers */
    AVFrame *vframe = av_frame_alloc();
    vframe->format = venc->pix_fmt; vframe->width = out_w; vframe->height = out_h;
    av_frame_get_buffer(vframe, 32);
    uint8_t *canvas = (uint8_t*)malloc((size_t)out_w*out_h*4);
    AVPacket *pkt = av_packet_alloc();
    struct SwsContext *rgb2yuv = sws_getContext(out_w,out_h,AV_PIX_FMT_RGBA,out_w,out_h,venc->pix_fmt,SWS_FAST_BILINEAR,NULL,NULL,NULL);

    /* source cache by asset id */
    typedef struct { int asset_id; exp_src_t src; bool used; bool is_audio; } src_slot_t;
    src_slot_t *slots = (src_slot_t*)calloc(GCE_MAX_ASSETS, sizeof(src_slot_t));
    for (int i=0;i<GCE_MAX_ASSETS;i++){ slots[i].asset_id=-1; slots[i].src.stream_index=-1; }

    for (int64_t fi = 0; fi < total_frames; ++fi) {
        int64_t t_ms = (fi * 1000) / fps;
        memset(canvas, 0, (size_t)out_w*out_h*4);

        /* find topmost visible video clip (same as preview: layer 0 highest priority) */
        /* composite visible video clips bottom-to-top (higher layer_index first, layer 0 topmost) */
        int vis[128]; int vn = 0;
        for (int i = 0; i < tl->clip_count && vn < 128; ++i) {
            const gce_tl_clip_t *c = &tl->clips[i];
            if (c->kind != GCE_TL_CLIP_VIDEO) continue;
            if (t_ms < c->start_ms || t_ms >= c->start_ms + c->duration_ms) continue;
            vis[vn++] = i;
        }
        for (int i = 0; i < vn - 1; ++i) {
            for (int j = i + 1; j < vn; ++j) {
                if (tl->clips[vis[j]].layer_index > tl->clips[vis[i]].layer_index) { int tmp = vis[i]; vis[i] = vis[j]; vis[j] = tmp; }
            }
        }
        for (int vi = 0; vi < vn; ++vi) {
            const gce_tl_clip_t *clip = &tl->clips[vis[vi]];
            if (clip->opacity <= 0.0f) continue;
            const gce_asset_t *asset = NULL;
            for (int i=0;i<GCE_MAX_ASSETS;i++) if (proj->assets[i].used && proj->assets[i].id == clip->asset_id) { asset = &proj->assets[i]; break; }
            if (!asset || asset->type == GCE_ASSET_AUDIO) continue;
            /* get or open source slot */
            src_slot_t *sl = NULL;
            for (int i=0;i<GCE_MAX_ASSETS;i++) if (slots[i].used && slots[i].asset_id == asset->id) { sl=&slots[i]; break; }
            if (!sl) {
                for (int i=0;i<GCE_MAX_ASSETS;i++) if (!slots[i].used) { sl=&slots[i]; break; }
                if (sl) {
                    sl->used=true; sl->asset_id=asset->id; sl->is_audio=false;
                    bool ok = (asset->type == GCE_ASSET_IMAGE) ? exp_src_open_image(&sl->src, asset->path)
                                                               : exp_src_open_video(&sl->src, asset->path);
                    if (!ok) { sl->used=false; sl=NULL; }
                }
            }
            if (!sl) continue;
            float spd = clip->speed > 0.0f ? clip->speed : 1.0f;
            int64_t local_ms = clip->source_in_ms + (int64_t)((double)(t_ms - clip->start_ms) * spd);
            if (local_ms < 0) local_ms = 0;
            int sw=out_w, sh=out_h;
            if (sl->src.is_image) { sw=sl->src.img_w; sh=sl->src.img_h; }
            else if (sl->src.dec) { sw=sl->src.dec->width; sh=sl->src.dec->height; }
            if (sl->src.rot_deg == 90 || sl->src.rot_deg == 270) { int tmp=sw; sw=sh; sh=tmp; }
            if (sw<=0) sw=out_w;
            if (sh<=0) sh=out_h;
            float ar = (float)sw/(float)sh;
            int fw = out_w, fh = (int)(out_w/ar);
            if (fh > out_h) { fh = out_h; fw = (int)(out_h*ar); }
            float cz = clip->zoom > 0.0f ? clip->zoom : 1.0f;
            float csx = clip->scale_x > 0.0f ? clip->scale_x : 1.0f;
            float csy = clip->scale_y > 0.0f ? clip->scale_y : 1.0f;
            fw = (int)((float)fw * cz * csx);
            fh = (int)((float)fh * cz * csy);
            if (fw < 2) fw = 2;
            if (fh < 2) fh = 2;
            if (fw > 8192) fw = 8192;
            if (fh > 8192) fh = 8192;
            if (exp_src_decode_at(&sl->src, local_ms, fw, fh)) {
                int fw2 = sl->src.rgba_w, fh2 = sl->src.rgba_h, sls2 = sl->src.rgba_linesize;
                float cl = clip->crop_l, crp = clip->crop_r, ct = clip->crop_t, cb = clip->crop_b;
                float crop_wf = 1.0f - cl - crp; if (crop_wf < 0.1f) crop_wf = 0.1f;
                float crop_hf = 1.0f - ct - cb; if (crop_hf < 0.1f) crop_hf = 0.1f;
                int crop_dw = (int)((float)fw2 * crop_wf); if (crop_dw < 1) crop_dw = 1;
                int crop_dh = (int)((float)fh2 * crop_hf); if (crop_dh < 1) crop_dh = 1;
                int off_x = (out_w - crop_dw)/2 + (int)clip->pos_x;
                int off_y = (out_h - crop_dh)/2 + (int)clip->pos_y;
                int64_t local_tl_ms = t_ms - clip->start_ms;
                blit_rgba(canvas, out_w, out_h, out_w*4, sl->src.rgba, fw2, fh2, sls2, off_x, off_y, crop_dw, crop_dh, cl, crp, ct, cb, clip->flip_h, clip->flip_v, clip->opacity, clip->chroma_enabled, clip->chroma_color, clip->chroma_similarity, clip->chroma_blend,
                          local_tl_ms, clip->duration_ms, clip->fade_in_ms, clip->fade_out_ms, clip->fade_in_color, clip->fade_out_color);
            }
        }

        /* convert RGBA canvas to YUV */
        uint8_t *srcd[4] = {canvas,NULL,NULL,NULL}; int srcls[4] = {out_w*4,0,0,0};
        sws_scale(rgb2yuv, (const uint8_t* const*)srcd, srcls, 0, out_h, vframe->data, vframe->linesize);
        vframe->pts = fi;

        avcodec_send_frame(venc, vframe);
        while (avcodec_receive_packet(venc, pkt) == 0) {
            av_packet_rescale_ts(pkt, venc->time_base, vst->time_base);
            pkt->stream_index = vst->index;
            av_interleaved_write_frame(ofmt, pkt);
            av_packet_unref(pkt);
        }
        if (progress && (fi % 10 == 0 || fi == total_frames - 1)) {
            int pct = (int)((fi * 100) / total_frames);
            if (pct > 99) pct = 99;
            progress(pct, ud);
        }
    }

    /* flush video encoder */
    avcodec_send_frame(venc, NULL);
    while (avcodec_receive_packet(venc, pkt) == 0) {
        av_packet_rescale_ts(pkt, venc->time_base, vst->time_base);
        pkt->stream_index = vst->index;
        av_interleaved_write_frame(ofmt, pkt);
        av_packet_unref(pkt);
    }

    /* audio export: mix timeline audio clips */
    if (aenc && ast) {
        int64_t total_samples = (dur_ms * ar) / 1000;
        if (total_samples < 1) total_samples = 1;
        float *mix_l = (float*)calloc((size_t)total_samples, sizeof(float));
        float *mix_r = (float*)calloc((size_t)total_samples, sizeof(float));
        if (mix_l && mix_r) {
            for (int i = 0; i < tl->clip_count; ++i) {
                const gce_tl_clip_t *c = &tl->clips[i];
                if (c->kind != GCE_TL_CLIP_AUDIO) continue;
                const gce_asset_t *asset = NULL;
                for (int a=0;a<GCE_MAX_ASSETS;a++) if (proj->assets[a].used && proj->assets[a].id==c->asset_id){ asset=&proj->assets[a]; break; }
                if (!asset) continue;
                AVFormatContext *afmt = NULL; AVCodecContext *adec = NULL; SwrContext *swr = NULL;
                AVFrame *af = av_frame_alloc(); AVPacket *ap = av_packet_alloc();
                int astream = -1;
                if (avformat_open_input(&afmt, asset->path, NULL, NULL)>=0 && avformat_find_stream_info(afmt,NULL)>=0)
                    astream = av_find_best_stream(afmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
                if (astream >= 0) {
                    AVStream *st = afmt->streams[astream];
                    const AVCodec *ac = avcodec_find_decoder(st->codecpar->codec_id);
                    if (ac) { adec = avcodec_alloc_context3(ac);
                        if (adec && avcodec_parameters_to_context(adec, st->codecpar)>=0 && avcodec_open2(adec,ac,NULL)>=0) {
                            swr = swr_alloc();
                            AVChannelLayout out_ch; av_channel_layout_default(&out_ch, 2);
                            AVChannelLayout in_ch = adec->ch_layout; if (in_ch.nb_channels<=0) av_channel_layout_default(&in_ch,2);
                            av_opt_set_chlayout(swr, "in_chlayout", &in_ch, 0);
                            av_opt_set_int(swr, "in_sample_rate", adec->sample_rate>0?adec->sample_rate:ar, 0);
                            av_opt_set_sample_fmt(swr, "in_sample_fmt", adec->sample_fmt, 0);
                            av_opt_set_chlayout(swr, "out_chlayout", &out_ch, 0);
                            av_opt_set_int(swr, "out_sample_rate", ar, 0);
                            av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_FLTP, 0);
                            if (swr_init(swr) < 0) { swr_free(&swr); swr=NULL; }
                        } else { if (adec) avcodec_free_context(&adec); adec=NULL; }
                    }
                }
                if (adec && swr) {
                    float spd = c->speed > 0.0f ? c->speed : 1.0f;
                    int64_t clip_start_samp = (c->start_ms * ar) / 1000;
                    int64_t clip_dur_samp = (c->duration_ms * ar) / 1000;
                    int64_t src_off_samp = (c->source_in_ms * ar) / 1000;
                    int64_t src_cursor = -1; /* in output samples (ar) */
                    int64_t src_target_start = src_off_samp;
                    int64_t src_target_end = src_off_samp + (int64_t)((double)clip_dur_samp * spd);
                    /* seek to source_in */
                    if (c->source_in_ms > 0) {
                        int64_t seek_ts = av_rescale_q(c->source_in_ms, (AVRational){1,1000}, afmt->streams[astream]->time_base);
                        av_seek_frame(afmt, astream, seek_ts, AVSEEK_FLAG_BACKWARD);
                        avcodec_flush_buffers(adec);
                    }
                    float *outbufs[2]; outbufs[0]=(float*)malloc(4096*sizeof(float)); outbufs[1]=(float*)malloc(4096*sizeof(float));
                    int guard=0;
                    bool decoding_done = false;
                    while (!decoding_done && guard++ < 2000000) {
                        int rret = av_read_frame(afmt, ap);
                        if (rret < 0) {
                            avcodec_send_packet(adec, NULL);
                        } else {
                            if (ap->stream_index==astream) avcodec_send_packet(adec, ap);
                            av_packet_unref(ap);
                        }
                        for (;;) {
                            int fret = avcodec_receive_frame(adec, af);
                            if (fret == AVERROR(EAGAIN)) break;
                            if (fret == AVERROR_EOF) { decoding_done = true; break; }
                            if (fret < 0) { decoding_done = true; break; }
                            uint8_t *outs[2] = {(uint8_t*)outbufs[0], (uint8_t*)outbufs[1]};
                            int ns = swr_convert(swr, outs, 4096, (const uint8_t**)af->extended_data, af->nb_samples);
                            if (ns <= 0) continue;
                            int64_t pts = af->best_effort_timestamp;
                            if (pts == AV_NOPTS_VALUE) pts = af->pts;
                            int64_t frame_ss = src_cursor;
                            if (pts != AV_NOPTS_VALUE)
                                frame_ss = av_rescale_q(pts, afmt->streams[astream]->time_base, (AVRational){1, ar});
                            else if (src_cursor < 0)
                                frame_ss = 0;
                            if (src_cursor < 0) src_cursor = frame_ss;
                            /* if PTS jumped backward/forward a lot, trust PTS */
                            if (frame_ss + ns < src_cursor - ar || frame_ss > src_cursor + ar) src_cursor = frame_ss;
                            else src_cursor = frame_ss; /* prefer PTS for sync */
                            for (int s=0; s<ns; ++s) {
                                int64_t src_s = src_cursor + s;
                                if (src_s < src_target_start) continue;
                                if (src_s >= src_target_end) { decoding_done = true; break; }
                                int64_t tl_off = (int64_t)((double)(src_s - src_target_start) / (double)spd);
                                int64_t dst_s = clip_start_samp + tl_off;
                                if (dst_s >= clip_start_samp && dst_s < clip_start_samp + clip_dur_samp && dst_s >= 0 && dst_s < total_samples) {
                                    float vol = c->volume * master;
                                    int64_t local_samp = tl_off;
                                    int64_t fin_s = (c->fade_in_ms * ar) / 1000;
                                    int64_t fout_s = (c->fade_out_ms * ar) / 1000;
                                    int64_t dur_s = clip_dur_samp;
                                    float fg = 1.0f;
                                    if (fin_s > 0 && local_samp < fin_s) fg *= (local_samp <= 0) ? 0.0f : (float)local_samp / (float)fin_s;
                                    if (fout_s > 0 && dur_s > 0) { int64_t rem = dur_s - local_samp; if (rem < fout_s) fg *= (rem <= 0) ? 0.0f : (float)rem / (float)fout_s; }
                                    if (fg < 0.0f) fg = 0.0f;
                                    if (fg > 1.0f) fg = 1.0f;
                                    vol *= fg;
                                    mix_l[dst_s] += outbufs[0][s] * vol;
                                    mix_r[dst_s] += outbufs[1][s] * vol;
                                }
                            }
                            src_cursor += ns;
                            if (src_cursor >= src_target_end) { decoding_done = true; break; }
                        }
                        if (rret < 0 && !decoding_done) {
                            /* EOF on read, already sent NULL packet; receive loop will drain */
                        }
                    }
                    free(outbufs[0]); free(outbufs[1]);
                }
                if (swr) swr_free(&swr);
                if (ap) av_packet_free(&ap);
                if (af) av_frame_free(&af);
                if (adec) avcodec_free_context(&adec);
                if (afmt) avformat_close_input(&afmt);
            }
            /* encode mixed audio */
            AVFrame *aframe = av_frame_alloc();
            aframe->format = aenc->sample_fmt;
            aframe->ch_layout = aenc->ch_layout;
            aframe->sample_rate = ar;
            int afs = aenc->frame_size > 0 ? aenc->frame_size : 1024;
            aframe->nb_samples = afs;
            av_frame_get_buffer(aframe, 0);
            AVPacket *apkt = av_packet_alloc();
            int64_t asamp = 0;
            while (asamp < total_samples) {
                av_frame_make_writable(aframe);
                int ns = afs;
                if (asamp + ns > total_samples) ns = (int)(total_samples - asamp);
                memset(aframe->data[0], 0, (size_t)afs * sizeof(float));
                if (av_channel_layout_compare(&aenc->ch_layout, &(AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO) == 0 || aenc->ch_layout.nb_channels >= 2) {
                    if (aframe->data[1]) memset(aframe->data[1], 0, (size_t)afs * sizeof(float));
                }
                for (int s=0; s<ns; ++s) {
                    float l = mix_l[asamp+s]; if (l<-1) l=-1; if (l>1) l=1;
                    float r = mix_r[asamp+s]; if (r<-1) r=-1; if (r>1) r=1;
                    if (aenc->sample_fmt == AV_SAMPLE_FMT_FLTP) {
                        ((float*)aframe->data[0])[s] = l;
                        if (aenc->ch_layout.nb_channels >= 2 && aframe->data[1]) ((float*)aframe->data[1])[s] = r;
                    } else if (aenc->sample_fmt == AV_SAMPLE_FMT_S16) {
                        ((int16_t*)aframe->data[0])[s*2+0] = (int16_t)(l*32767);
                        ((int16_t*)aframe->data[0])[s*2+1] = (int16_t)(r*32767);
                    } else {
                        /* fallback: try FLTP layout */
                        if (aframe->data[0]) ((float*)aframe->data[0])[s] = l;
                        if (aenc->ch_layout.nb_channels >= 2 && aframe->data[1]) ((float*)aframe->data[1])[s] = r;
                    }
                }
                aframe->nb_samples = afs;
                aframe->pts = asamp;
                avcodec_send_frame(aenc, aframe);
                while (avcodec_receive_packet(aenc, apkt) == 0) {
                    av_packet_rescale_ts(apkt, aenc->time_base, ast->time_base);
                    apkt->stream_index = ast->index;
                    av_interleaved_write_frame(ofmt, apkt);
                    av_packet_unref(apkt);
                }
                asamp += ns;
            }
            avcodec_send_frame(aenc, NULL);
            while (avcodec_receive_packet(aenc, apkt) == 0) {
                av_packet_rescale_ts(apkt, aenc->time_base, ast->time_base);
                apkt->stream_index = ast->index;
                av_interleaved_write_frame(ofmt, apkt);
                av_packet_unref(apkt);
            }
            av_packet_free(&apkt);
            av_frame_free(&aframe);
        }
        free(mix_l); free(mix_r);
    }

    if (progress) progress(100, ud);
    av_write_trailer(ofmt);

    for (int i=0;i<GCE_MAX_ASSETS;i++) if (slots[i].used) exp_src_close(&slots[i].src);
    free(slots);
    free(canvas);
    if (rgb2yuv) sws_freeContext(rgb2yuv);
    if (pkt) av_packet_free(&pkt);
    if (vframe) av_frame_free(&vframe);
    if (aenc) avcodec_free_context(&aenc);
    if (venc) avcodec_free_context(&venc);
    if (!(ofmt->oformat->flags & AVFMT_NOFILE)) avio_closep(&ofmt->pb);
    avformat_free_context(ofmt);
    return 0;
}
