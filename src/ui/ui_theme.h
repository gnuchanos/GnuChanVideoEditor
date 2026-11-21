#ifndef GCE_UI_THEME_H
#define GCE_UI_THEME_H

typedef struct {
    const char *name;
    const char *bg;
    const char *panel;
    const char *panel_alt;
    const char *border;
    const char *text;
    const char *muted_text;
    const char *accent;
    const char *accent_soft;
    const char *header;
    const char *wave1;
    const char *wave2;
    const char *wave3;
    const char *wave4;
} gce_theme_t;

enum { GCE_THEME_COUNT = 10 };

const gce_theme_t *gce_theme_get(int index);
const char *gce_theme_name(int index);

#endif /* GCE_UI_THEME_H */
