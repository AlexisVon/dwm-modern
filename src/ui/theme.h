#ifndef ASUCKLESS_UI_THEME_H
#define ASUCKLESS_UI_THEME_H

#include "common/cfg.h"

#include <stdint.h>

typedef struct {
    double r;
    double g;
    double b;
    uint32_t pixel;
} as_rgb;

typedef enum {
    AS_SURFACE_FLAT = 0,
    AS_SURFACE_MACHINED
} as_surface_style;

typedef enum {
    AS_INNER_RECT = 0,
    AS_INNER_CHAMFER,
    AS_INNER_ROUND
} as_inner_shape;

typedef struct {
    /* 4-tier solid 0-Alpha elevation */
    as_rgb bg_canvas;
    as_rgb bg_bar;
    as_rgb bg_surface;
    as_rgb bg_elevated;
    as_rgb bg_hover;

    /* Text hierarchy */
    as_rgb fg_primary;
    as_rgb fg_secondary;
    as_rgb fg_muted;

    /* Semantic accents */
    as_rgb accent;
    as_rgb accent_soft;
    as_rgb brand;
    as_rgb success;
    as_rgb warning;
    as_rgb urgent;

    /* Crisp 1px hairline strokes */
    as_rgb border_subtle;
    as_rgb border_strong;
    as_rgb border_focus;
    as_rgb border_unfocused;

    /* Typography & geometry */
    char font_ui[128];
    char font_mono[128];
    double font_xs;
    double font_sm;
    double font_md;
    double font_lg;
    int stroke_ui;
    as_surface_style surface_style;
    as_inner_shape inner_shape;
    double inner_radius;
} as_theme;

as_rgb as_rgb_from_hex(const char* hex, as_rgb fallback);
as_rgb as_rgb_mix(as_rgb a, as_rgb b, double t);
as_rgb as_rgb_shade(as_rgb c, double delta);
void as_theme_defaults(as_theme* t);
void as_theme_from_cfg(as_theme* t, const as_cfg* cfg);
void as_theme_load_user(as_theme* t, as_cfg* out_cfg);

#endif
