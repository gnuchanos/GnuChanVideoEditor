#define _POSIX_C_SOURCE 200809L
#include "ui/ui_project.h"
#include "ui/ui_timeline.h"

#include <ctype.h>
#include <dirent.h>
#include <execinfo.h>
#include <fcntl.h>
#include <libavformat/avformat.h>
#include <malloc.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char g_gce_debug_path[1200] = "/tmp/gce_project.debug";

static void gce_update_debug_path(const gce_project_t *proj) {
    if (proj && proj->file_path[0]) snprintf(g_gce_debug_path, sizeof(g_gce_debug_path), "%s.debug", proj->file_path);
    else if (proj && proj->name[0]) snprintf(g_gce_debug_path, sizeof(g_gce_debug_path), "%s.debug", proj->name);
}

static void gce_crash_signal_handler(int sig) {
    const char msg1[] = "\n[CRASH] signal=";
    const char msg2[] = " (heap corruption or fatal signal). Backtrace:\n";
    char num[16]; int n = 0; unsigned int v = (sig < 0) ? (unsigned int)(-sig) : (unsigned int)sig;
    if (v == 0) num[n++] = '0';
    else { char tmp[16]; int m=0; while (v && m<15) { tmp[m++] = (char)('0' + (v%10)); v/=10; } for (int i=m-1;i>=0;--i) num[n++]=tmp[i]; }
    void *bt[64];
    int bt_n = backtrace(bt, 64);
    int fd = open(g_gce_debug_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        (void)write(fd, msg1, sizeof(msg1)-1);
        (void)write(fd, num, (size_t)n);
        (void)write(fd, msg2, sizeof(msg2)-1);
        backtrace_symbols_fd(bt, bt_n, fd);
        (void)write(fd, "\n", 1);
        close(fd);
    }
    (void)write(STDERR_FILENO, msg1, sizeof(msg1)-1);
    (void)write(STDERR_FILENO, num, (size_t)n);
    (void)write(STDERR_FILENO, msg2, sizeof(msg2)-1);
    backtrace_symbols_fd(bt, bt_n, STDERR_FILENO);
    signal(sig, SIG_DFL);
    raise(sig);
}

void gce_project_install_crash_handlers(void) {
#ifdef M_CHECK_ACTION
    mallopt(M_CHECK_ACTION, 3);
#endif
    signal(SIGABRT, gce_crash_signal_handler);
    signal(SIGSEGV, gce_crash_signal_handler);
    signal(SIGBUS, gce_crash_signal_handler);
    signal(SIGFPE, gce_crash_signal_handler);
}

static void set_err(char *err, size_t errsz, const char *msg) {
    if (err && errsz) {
        snprintf(err, errsz, "%s", msg ? msg : "error");
    }
}

void gce_project_debug_log(const gce_project_t *proj, const char *fmt, ...) {
    gce_update_debug_path(proj);
    FILE *f = fopen(g_gce_debug_path, "a");
    if (!f) return;
    time_t now = time(NULL);
    struct tm tm; localtime_r(&now, &tm);
    char ts[32]; strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "[%s] ", ts);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void copy_str(char *dst, size_t dstsz, const char *src) {
    if (!dst || dstsz == 0) return;
    if (!src) src = "";
    snprintf(dst, dstsz, "%s", src);
}

static const char *path_basename(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static bool has_ext_ci(const char *name, const char *ext) {
    size_t n = strlen(name), e = strlen(ext);
    if (e > n) return false;
    const char *p = name + (n - e);
    for (size_t i = 0; i < e; ++i) {
        char a = (char)tolower((unsigned char)p[i]);
        char b = (char)tolower((unsigned char)ext[i]);
        if (a != b) return false;
    }
    return true;
}

static gce_asset_type_t detect_type(const char *path) {
    if (has_ext_ci(path, ".mp4") || has_ext_ci(path, ".mov") || has_ext_ci(path, ".mkv") ||
        has_ext_ci(path, ".avi") || has_ext_ci(path, ".webm") || has_ext_ci(path, ".mxf")) return GCE_ASSET_VIDEO;
    if (has_ext_ci(path, ".png") || has_ext_ci(path, ".jpg") || has_ext_ci(path, ".jpeg") ||
        has_ext_ci(path, ".bmp") || has_ext_ci(path, ".gif") || has_ext_ci(path, ".tif") ||
        has_ext_ci(path, ".tiff") || has_ext_ci(path, ".webp")) return GCE_ASSET_IMAGE;
    if (has_ext_ci(path, ".wav") || has_ext_ci(path, ".mp3") || has_ext_ci(path, ".aac") ||
        has_ext_ci(path, ".flac") || has_ext_ci(path, ".ogg") || has_ext_ci(path, ".m4a") ||
        has_ext_ci(path, ".opus") || has_ext_ci(path, ".wma") || has_ext_ci(path, ".aif") ||
        has_ext_ci(path, ".aiff") || has_ext_ci(path, ".mka")) return GCE_ASSET_AUDIO;
    return GCE_ASSET_UNKNOWN;
}

static int64_t probe_media_duration_ms(const char *path, gce_asset_type_t type) {
    if (!path || !path[0]) return 0;
    if (type == GCE_ASSET_IMAGE) return 5000; /* sensible default for still images */
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, path, NULL, NULL) < 0) return 0;
    int64_t dur_ms = 0;
    if (avformat_find_stream_info(fmt, NULL) >= 0) {
        if (fmt->duration > 0) {
            dur_ms = fmt->duration / (AV_TIME_BASE / 1000);
        } else {
            int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
            int as = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
            int si = (vs >= 0) ? vs : as;
            if (si >= 0 && fmt->streams[si]) {
                AVStream *st = fmt->streams[si];
                if (st->duration > 0 && st->time_base.den) {
                    dur_ms = av_rescale_q(st->duration, st->time_base, (AVRational){1, 1000});
                }
            }
        }
    }
    avformat_close_input(&fmt);
    if (dur_ms < 0) dur_ms = 0;
    return dur_ms;
}

const char *gce_asset_type_name(gce_asset_type_t t) {
    switch (t) {
        case GCE_ASSET_VIDEO: return "Video";
        case GCE_ASSET_IMAGE: return "Image";
        case GCE_ASSET_AUDIO: return "Audio";
        default: return "Other";
    }
}

void gce_project_init(gce_project_t *proj) {
    if (!proj) return;
    memset(proj, 0, sizeof(*proj));
    proj->next_bin_id = 1;
    proj->next_asset_id = 1;
}

static int add_bin_internal(gce_project_t *proj, int parent_id, const char *name) {
    for (int i = 0; i < GCE_MAX_BINS; ++i) {
        if (!proj->bins[i].used) {
            proj->bins[i].used = true;
            proj->bins[i].id = proj->next_bin_id++;
            proj->bins[i].parent_id = parent_id;
            proj->bins[i].expanded = true;
            copy_str(proj->bins[i].name, sizeof(proj->bins[i].name), name);
            return proj->bins[i].id;
        }
    }
    return -1;
}

void gce_project_new(gce_project_t *proj, const char *name) {
    if (!proj) return;
    gce_project_init(proj);
    copy_str(proj->name, sizeof(proj->name), name && name[0] ? name : "Untitled Project");
    proj->file_path[0] = '\0';
    proj->dirty = true;
}

int gce_project_add_bin(gce_project_t *proj, int parent_id, const char *name) {
    if (!proj || !name || !name[0]) return -1;
    int id = add_bin_internal(proj, parent_id, name);
    if (id >= 0) proj->dirty = true;
    return id;
}

static bool bin_exists(gce_project_t *proj, int bin_id) {
    if (bin_id < 0) return true; /* root */
    for (int i = 0; i < GCE_MAX_BINS; ++i) {
        if (proj->bins[i].used && proj->bins[i].id == bin_id) return true;
    }
    return false;
}

static int add_asset(gce_project_t *proj, int bin_id, const char *path) {
    if (!bin_exists(proj, bin_id)) bin_id = -1;
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
        if (!proj->assets[i].used) {
            proj->assets[i].used = true;
            proj->assets[i].id = proj->next_asset_id++;
            proj->assets[i].bin_id = bin_id;
            proj->assets[i].type = detect_type(path);
            proj->assets[i].duration_ms = probe_media_duration_ms(path, proj->assets[i].type);
            copy_str(proj->assets[i].name, sizeof(proj->assets[i].name), path_basename(path));
            copy_str(proj->assets[i].path, sizeof(proj->assets[i].path), path);
            proj->dirty = true;
            return proj->assets[i].id;
        }
    }
    return -1;
}

static int import_file(gce_project_t *proj, int bin_id, const char *path, char *err, size_t errsz) {
    gce_asset_type_t t = detect_type(path);
    if (t == GCE_ASSET_UNKNOWN) {
        set_err(err, errsz, "Desteklenmeyen dosya turu (resim/video/ses degil)");
        return -1;
    }
    if (add_asset(proj, bin_id, path) < 0) {
        set_err(err, errsz, "Asset kapasitesi dolu");
        return -1;
    }
    return 0;
}

int gce_project_import_path(gce_project_t *proj, int bin_id, const char *path, char *err, size_t errsz) {
    if (!proj || !path || !path[0]) { set_err(err, errsz, "Gecersiz yol"); return -1; }
    struct stat st;
    if (stat(path, &st) != 0) { set_err(err, errsz, "Yol bulunamadi"); return -1; }

    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) { set_err(err, errsz, "Klasor acilamadi"); return -1; }
        int imported = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char full[GCE_MAX_PATH];
            snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
            struct stat st2;
            if (stat(full, &st2) == 0 && S_ISREG(st2.st_mode)) {
                gce_asset_type_t t = detect_type(full);
                if (t != GCE_ASSET_UNKNOWN) {
                    if (add_asset(proj, bin_id, full) >= 0) imported++;
                }
            }
        }
        closedir(d);
        if (imported == 0) { set_err(err, errsz, "Klasorde desteklenen medya bulunamadi"); return -1; }
        set_err(err, errsz, "Klasorden medya aktarildi");
        return imported;
    }

    if (S_ISREG(st.st_mode)) {
        if (import_file(proj, bin_id, path, err, errsz) == 0) {
            set_err(err, errsz, "Medya projeye aktarildi");
            return 1;
        }
        return -1;
    }

    set_err(err, errsz, "Desteklenmeyen yol tipi");
    return -1;
}

gce_status_t gce_project_save(gce_project_t *proj, const gce_ui_timeline_t *tl,
                               int canvas_ratio, int canvas_res_index,
                               float master_volume, bool master_muted,
                               const char *path, char *err, size_t errsz) {
    if (!proj || !path || !path[0]) { set_err(err, errsz, "Gecersiz kayit yolu"); return GCE_ERR_INVALID; }
    FILE *f = fopen(path, "w");
    if (!f) { set_err(err, errsz, "Proje dosyasi yazilamadi"); return GCE_ERR_IO; }

    fprintf(f, "GCE_PROJECT 6\n");
    fprintf(f, "NAME\t%s\n", proj->name);
    fprintf(f, "CANVAS\t%d\t%d\n", canvas_ratio, canvas_res_index);
    fprintf(f, "MASTER\t%.6f\t%d\n", master_volume, master_muted ? 1 : 0);
    for (int i = 0; i < GCE_MAX_BINS; ++i) {
        if (proj->bins[i].used) {
            fprintf(f, "BIN\t%d\t%d\t%d\t%s\n", proj->bins[i].id, proj->bins[i].parent_id, proj->bins[i].expanded ? 1 : 0, proj->bins[i].name);
        }
    }
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
        if (proj->assets[i].used) {
            fprintf(f, "ASSET\t%d\t%d\t%d\t%lld\t%s\t%s\n",
                    proj->assets[i].id, proj->assets[i].bin_id, (int)proj->assets[i].type,
                    (long long)proj->assets[i].duration_ms, proj->assets[i].name, proj->assets[i].path);
        }
    }
    if (tl) {
        fprintf(f, "TL\t%lld\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%d\t%d\n",
                (long long)tl->duration_ms, (long long)tl->playhead_ms,
                (long long)tl->view_start_ms, (long long)tl->view_span_ms,
                tl->scroll_y_px, tl->next_layer_id, tl->next_clip_id, tl->next_link_group_id,
                tl->selected_layer_index, tl->selected_clip_id);
        for (int i = 0; i < tl->layer_count; ++i) {
            const gce_tl_layer_t *l = &tl->layers[i];
            fprintf(f, "LAYER\t%d\t%d\t%s\n", l->id, (int)l->kind, l->name);
        }
        for (int i = 0; i < tl->clip_count; ++i) {
            const gce_tl_clip_t *c = &tl->clips[i];
            fprintf(f, "CLIP\t%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%lld\t%lld\t%u\t%u\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%d\t%u\t%.6f\t%.6f\t%s\n",
                    c->id, c->asset_id, c->layer_index, (int)c->kind,
                    (long long)c->start_ms, (long long)c->duration_ms, (long long)c->source_in_ms,
                    c->link_group_id, c->selected ? 1 : 0, c->flip_h ? 1 : 0, c->flip_v ? 1 : 0,
                    c->pos_x, c->pos_y, c->volume, c->opacity, c->speed,
                    (long long)c->fade_in_ms, (long long)c->fade_out_ms,
                    (unsigned)c->fade_in_color, (unsigned)c->fade_out_color,
                    c->scale_x, c->scale_y, c->zoom, c->crop_l, c->crop_r, c->crop_t, c->crop_b,
                    c->chroma_enabled ? 1 : 0, (unsigned)c->chroma_color, c->chroma_similarity, c->chroma_blend,
                    c->label);
        }
    }
    fclose(f);
    copy_str(proj->file_path, sizeof(proj->file_path), path);
    proj->dirty = false;
    gce_project_debug_log(proj, "Project saved: %s clips=%d", path, tl ? tl->clip_count : -1);
    set_err(err, errsz, "Proje kaydedildi");
    return GCE_OK;
}

gce_status_t gce_project_load(gce_project_t *proj, gce_ui_timeline_t *tl,
                               int *out_canvas_ratio, int *out_canvas_res_index,
                               float *out_master_volume, bool *out_master_muted,
                               const char *path, char *err, size_t errsz) {
    if (out_canvas_ratio) *out_canvas_ratio = 0;
    if (out_canvas_res_index) *out_canvas_res_index = 0;
    if (out_master_volume) *out_master_volume = 1.0f;
    if (out_master_muted) *out_master_muted = false;
    if (!proj || !path || !path[0]) { set_err(err, errsz, "Gecersiz proje yolu"); return GCE_ERR_INVALID; }
    FILE *f = fopen(path, "r");
    if (!f) { set_err(err, errsz, "Proje dosyasi acilamadi"); return GCE_ERR_IO; }

    char line[4096];
    if (!fgets(line, sizeof(line), f) || strncmp(line, "GCE_PROJECT", 11) != 0) {
        fclose(f);
        set_err(err, errsz, "Gecersiz proje dosyasi");
        return GCE_ERR_INVALID;
    }

    gce_project_init(proj);
    if (tl) gce_ui_timeline_init(tl);
    int max_bin = 0, max_asset = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = '\0';
        if (strncmp(line, "NAME\t", 5) == 0) {
            copy_str(proj->name, sizeof(proj->name), line + 5);
        } else if (strncmp(line, "CANVAS\t", 7) == 0) {
            int cr = 0, cri = 0;
            if (sscanf(line + 7, "%d\t%d", &cr, &cri) >= 1) {
                if (out_canvas_ratio) *out_canvas_ratio = cr;
                if (out_canvas_res_index) *out_canvas_res_index = cri;
            }
        } else if (strncmp(line, "MASTER\t", 7) == 0) {
            float mv = 1.0f; int mm = 0;
            if (sscanf(line + 7, "%f\t%d", &mv, &mm) >= 1) {
                if (out_master_volume) *out_master_volume = mv;
                if (out_master_muted) *out_master_muted = mm ? true : false;
            }
        } else if (strncmp(line, "BIN\t", 4) == 0) {
            int id, parent, exp; char name[GCE_MAX_NAME];
            if (sscanf(line + 4, "%d\t%d\t%d\t%127[^\n]", &id, &parent, &exp, name) == 4) {
                for (int i = 0; i < GCE_MAX_BINS; ++i) if (!proj->bins[i].used) {
                    proj->bins[i].used = true;
                    proj->bins[i].id = id;
                    proj->bins[i].parent_id = parent;
                    proj->bins[i].expanded = exp ? true : false;
                    copy_str(proj->bins[i].name, sizeof(proj->bins[i].name), name);
                    if (id > max_bin) max_bin = id;
                    break;
                }
            }
        } else if (strncmp(line, "ASSET\t", 6) == 0) {
            int id, bin_id, type; long long dur_ms_ll = 0; char name[GCE_MAX_NAME]; char apath[GCE_MAX_PATH];
            char *p = line + 6;
            bool parsed = false;
            if (sscanf(p, "%d\t%d\t%d\t%lld\t%127[^\t]\t%1023[^\n]", &id, &bin_id, &type, &dur_ms_ll, name, apath) == 6) {
                parsed = true;
            } else if (sscanf(p, "%d\t%d\t%d\t%127[^\t]\t%1023[^\n]", &id, &bin_id, &type, name, apath) == 5) {
                dur_ms_ll = 0;
                parsed = true;
            }
            if (parsed) {
                for (int i = 0; i < GCE_MAX_ASSETS; ++i) if (!proj->assets[i].used) {
                    proj->assets[i].used = true;
                    proj->assets[i].id = id;
                    proj->assets[i].bin_id = bin_id;
                    proj->assets[i].type = (gce_asset_type_t)type;
                    proj->assets[i].duration_ms = (int64_t)dur_ms_ll;
                    copy_str(proj->assets[i].name, sizeof(proj->assets[i].name), name);
                    copy_str(proj->assets[i].path, sizeof(proj->assets[i].path), apath);
                    if (id > max_asset) max_asset = id;
                    break;
                }
            }
        } else if (tl && strncmp(line, "TL\t", 3) == 0) {
            long long d=60000,ph=0,vs=0,vsp=10000; int sy=0,nli=1,nci=1,nlg=1,sli=-1,sci=-1;
            int n = sscanf(line+3, "%lld\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%d\t%d",
                           &d,&ph,&vs,&vsp,&sy,&nli,&nci,&nlg,&sli,&sci);
            if (n >= 4) {
                /* replace default layers/clips with saved timeline data */
                tl->layer_count = 0;
                tl->clip_count = 0;
                tl->duration_ms = d; tl->playhead_ms = ph; tl->view_start_ms = vs; tl->view_span_ms = vsp;
                if (n >= 5) tl->scroll_y_px = sy;
                if (n >= 6) tl->next_layer_id = nli;
                if (n >= 7) tl->next_clip_id = nci;
                if (n >= 8) tl->next_link_group_id = nlg;
                if (n >= 9) tl->selected_layer_index = sli;
                if (n >= 10) tl->selected_clip_id = sci;
            }
        } else if (tl && strncmp(line, "LAYER\t", 6) == 0) {
            int id=0, kind=0; char name[48] = "";
            if (sscanf(line+6, "%d\t%d\t%47[^\n]", &id, &kind, name) >= 2) {
                if (tl->layer_count >= tl->layer_cap) {
                    int ncap = tl->layer_cap == 0 ? 8 : tl->layer_cap * 2;
                    void *nl = realloc(tl->layers, (size_t)ncap * sizeof(*tl->layers));
                    if (!nl) continue;
                    tl->layers = (gce_tl_layer_t *)nl; tl->layer_cap = ncap;
                }
                gce_tl_layer_t *l = &tl->layers[tl->layer_count++];
                memset(l, 0, sizeof(*l));
                l->id = id; l->kind = (gce_tl_layer_kind_t)kind;
                copy_str(l->name, sizeof(l->name), name[0] ? name : "Layer");
            }
        } else if (tl && strncmp(line, "CLIP\t", 5) == 0) {
            int id=0, asset_id=-1, layer_index=0, kind=0, link_group_id=0, selected=0, flip_h=0, flip_v=0;
            long long start_ms=0, duration_ms=0, source_in_ms=0;
            float pos_x=0.0f, pos_y=0.0f, volume=1.0f, opacity=1.0f, speed=1.0f;
            float scale_x=1.0f, scale_y=1.0f, zoom=1.0f;
            float crop_l=0.0f, crop_r=0.0f, crop_t=0.0f, crop_b=0.0f;
            int chroma_enabled=0; unsigned chroma_color=0x00FF00u; float chroma_similarity=0.40f, chroma_blend=0.10f;
            long long fade_in_ms=0, fade_out_ms=0;
            unsigned fade_in_color=0, fade_out_color=0;
            char label[64] = "";
            int n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%f\t%lld\t%lld\t%u\t%u\t%f\t%f\t%f\t%f\t%f\t%f\t%f\t%d\t%u\t%f\t%f\t%63[^\n]",
                           &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                           &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&speed,&fade_in_ms,&fade_out_ms,&fade_in_color,&fade_out_color,&scale_x,&scale_y,&zoom,&crop_l,&crop_r,&crop_t,&crop_b,&chroma_enabled,&chroma_color,&chroma_similarity,&chroma_blend,label);
            if (n < 32) {
                chroma_enabled = 0; chroma_color = 0x00FF00u; chroma_similarity = 0.40f; chroma_blend = 0.10f;
                n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%f\t%lld\t%lld\t%u\t%u\t%f\t%f\t%f\t%f\t%f\t%f\t%f\t%63[^\n]",
                           &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                           &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&speed,&fade_in_ms,&fade_out_ms,&fade_in_color,&fade_out_color,&scale_x,&scale_y,&zoom,&crop_l,&crop_r,&crop_t,&crop_b,label);
            }
            if (n < 28) {
                crop_l = crop_r = crop_t = crop_b = 0.0f;
                n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%f\t%lld\t%lld\t%u\t%u\t%f\t%f\t%f\t%63[^\n]",
                           &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                           &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&speed,&fade_in_ms,&fade_out_ms,&fade_in_color,&fade_out_color,&scale_x,&scale_y,&zoom,label);
            }
            if (n < 24) {
                scale_x = 1.0f; scale_y = 1.0f; zoom = 1.0f;
                n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%f\t%lld\t%lld\t%u\t%u\t%63[^\n]",
                           &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                           &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&speed,&fade_in_ms,&fade_out_ms,&fade_in_color,&fade_out_color,label);
            }
            if (n >= 21 && fade_out_ms >= 1900 && fade_out_ms <= 2100 && (fade_in_color > 0xFFFFFFu || fade_out_color > 0xFFFFFFu)) {
                unsigned mm = (fade_in_color > 0x80000000u) ? (0x100000000u - fade_in_color) : fade_in_color;
                unsigned dd = (fade_out_color > 0x80000000u) ? (0x100000000u - fade_out_color) : fade_out_color;
                char real_label[64];
                if (label[0] == ' ') snprintf(real_label, sizeof(real_label), "%lld-%02u-%02u%.44s", fade_out_ms, mm, dd, label);
                else snprintf(real_label, sizeof(real_label), "%lld-%02u-%02u %.43s", fade_out_ms, mm, dd, label);
                speed = 1.0f; fade_in_ms = 0; fade_out_ms = 0; fade_in_color = 0; fade_out_color = 0;
                snprintf(label, sizeof(label), "%s", real_label);
                gce_project_debug_log(proj, "CLIP repaired mangled21 id=%d", id);
            }
            if (n < 21) {
                fade_in_color = 0; fade_out_color = 0;
                n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%f\t%lld\t%lld\t%63[^\n]",
                           &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                           &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&speed,&fade_in_ms,&fade_out_ms,label);
                /* old 18-field format (no speed) can be misparsed as 19-field; detect and fallback */
                bool misparse_old18 = (n >= 19 && speed < 0.25f);
                if (!misparse_old18 && n >= 19 && label[0] == '-' && fade_out_ms >= 1900 && fade_out_ms <= 2100) misparse_old18 = true;
                if (misparse_old18) {
                    speed = 1.0f;
                    long long fi2=0, fo2=0; char lb2[64]="";
                    int n2 = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%lld\t%lld\t%63[^\n]",
                                   &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                                   &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&fi2,&fo2,lb2);
                    if (n2 >= 17) { fade_in_ms = fi2; fade_out_ms = fo2; snprintf(label, sizeof(label), "%s", lb2); n = n2; gce_project_debug_log(proj, "CLIP parse fallback(old18) id=%d asset=%d", id, asset_id); }
                }
                if (n < 18) {
                    speed = 1.0f;
                    n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%f\t%lld\t%lld\t%63[^\n]",
                               &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                               &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&opacity,&fade_in_ms,&fade_out_ms,label);
                    if (n < 17) {
                        opacity = 1.0f; fade_in_ms = 0; fade_out_ms = 0; speed = 1.0f;
                        n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%lld\t%lld\t%63[^\n]",
                                   &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                                   &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,&fade_in_ms,&fade_out_ms,label);
                        if (n < 16) {
                            fade_in_ms = 0; fade_out_ms = 0; opacity = 1.0f; speed = 1.0f;
                            n = sscanf(line+5, "%d\t%d\t%d\t%d\t%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%f\t%f\t%f\t%63[^\n]",
                                       &id,&asset_id,&layer_index,&kind,&start_ms,&duration_ms,&source_in_ms,
                                       &link_group_id,&selected,&flip_h,&flip_v,&pos_x,&pos_y,&volume,label);
                        }
                    }
                }
            }
            if (n >= 7) {
                if (tl->clip_count >= tl->clip_cap) {
                    int ncap = tl->clip_cap == 0 ? 16 : tl->clip_cap * 2;
                    void *nc = realloc(tl->clips, (size_t)ncap * sizeof(*tl->clips));
                    if (!nc) continue;
                    tl->clips = (gce_tl_clip_t *)nc; tl->clip_cap = ncap;
                }
                gce_tl_clip_t *c = &tl->clips[tl->clip_count++];
                memset(c, 0, sizeof(*c));
                c->id = id; c->asset_id = asset_id; c->layer_index = layer_index; c->kind = (gce_tl_clip_kind_t)kind;
                c->start_ms = start_ms; c->duration_ms = duration_ms; c->source_in_ms = source_in_ms;
                c->link_group_id = link_group_id; c->selected = selected ? true : false;
                c->flip_h = flip_h ? true : false; c->flip_v = flip_v ? true : false;
                c->pos_x = pos_x; c->pos_y = pos_y; c->volume = (n >= 14 ? volume : 1.0f);
                c->opacity = (opacity < 0.0f) ? 0.0f : (opacity > 1.0f ? 1.0f : opacity);
                /* treat contaminated 0.25 default as 1.0; valid minimum stays 0.25 via UI */
                float old_speed_val = speed;
                if (speed <= 0.001f || (speed > 0.249f && speed < 0.251f)) { speed = 1.0f; gce_project_debug_log(proj, "CLIP speed normalized id=%d %.3f->1.000", id, old_speed_val); }
                else if (speed < 0.25f) speed = 0.25f;
                if (speed > 4.0f) speed = 4.0f;
                c->speed = speed;
                if (scale_x < 0.1f) scale_x = 0.1f;
                if (scale_x > 10.0f) scale_x = 10.0f;
                if (scale_y < 0.1f) scale_y = 0.1f;
                if (scale_y > 10.0f) scale_y = 10.0f;
                if (zoom < 0.1f) zoom = 0.1f;
                if (zoom > 10.0f) zoom = 10.0f;
                c->scale_x = scale_x; c->scale_y = scale_y; c->zoom = zoom;
                if (crop_l < 0.0f) crop_l = 0.0f;
                if (crop_l > 0.99f) crop_l = 0.99f;
                if (crop_r < 0.0f) crop_r = 0.0f;
                if (crop_r > 0.99f) crop_r = 0.99f;
                if (crop_t < 0.0f) crop_t = 0.0f;
                if (crop_t > 0.99f) crop_t = 0.99f;
                if (crop_b < 0.0f) crop_b = 0.0f;
                if (crop_b > 0.99f) crop_b = 0.99f;
                if (crop_l + crop_r > 0.99f) { float _s=0.99f/(crop_l+crop_r); crop_l*=_s; crop_r*=_s; }
                if (crop_t + crop_b > 0.99f) { float _s=0.99f/(crop_t+crop_b); crop_t*=_s; crop_b*=_s; }
                c->crop_l = crop_l; c->crop_r = crop_r; c->crop_t = crop_t; c->crop_b = crop_b;
                c->chroma_enabled = chroma_enabled ? true : false;
                c->chroma_color = (uint32_t)chroma_color & 0xFFFFFFu;
                if (chroma_similarity < 0.0f) chroma_similarity = 0.0f;
                if (chroma_similarity > 1.0f) chroma_similarity = 1.0f;
                if (chroma_blend < 0.0f) chroma_blend = 0.0f;
                if (chroma_blend > 1.0f) chroma_blend = 1.0f;
                c->chroma_similarity = chroma_similarity;
                c->chroma_blend = chroma_blend;
                c->fade_in_ms = fade_in_ms < 0 ? 0 : fade_in_ms;
                c->fade_out_ms = fade_out_ms < 0 ? 0 : fade_out_ms;
                c->fade_in_color = ((uint32_t)fade_in_color > 0xFFFFFFu) ? 0u : (uint32_t)fade_in_color;
                c->fade_out_color = ((uint32_t)fade_out_color > 0xFFFFFFu) ? 0u : (uint32_t)fade_out_color;
                copy_str(c->label, sizeof(c->label), label[0] ? label : "Clip");
            }
        }
    }
    fclose(f);
    proj->next_bin_id = max_bin + 1;
    proj->next_asset_id = max_asset + 1;
    if (proj->next_bin_id < 1) proj->next_bin_id = 1;
    if (proj->next_asset_id < 1) proj->next_asset_id = 1;
    if (tl) {
        if (tl->next_layer_id < 1) tl->next_layer_id = 1;
        if (tl->next_clip_id < 1) tl->next_clip_id = 1;
        if (tl->next_link_group_id < 1) tl->next_link_group_id = 1;
        if (tl->duration_ms < 1000) tl->duration_ms = 1000;
        if (tl->view_span_ms < 100) tl->view_span_ms = 10000;
    }
    copy_str(proj->file_path, sizeof(proj->file_path), path);
    proj->dirty = false;
    gce_project_debug_log(proj, "Project loaded: %s assets=%d clips=%d", path, proj->next_asset_id, tl ? tl->clip_count : -1);
    set_err(err, errsz, "Proje yuklendi");
    return GCE_OK;
}

void gce_project_remove_asset(gce_project_t *proj, int asset_id) {
    if (!proj || asset_id < 0) return;
    for (int i = 0; i < GCE_MAX_ASSETS; ++i) {
        if (proj->assets[i].used && proj->assets[i].id == asset_id) {
            proj->assets[i].used = false;
            proj->assets[i].id = -1;
            proj->assets[i].bin_id = -1;
            proj->assets[i].name[0] = '\0';
            proj->assets[i].path[0] = '\0';
            proj->assets[i].type = GCE_ASSET_UNKNOWN;
            proj->dirty = true;
            return;
        }
    }
}
