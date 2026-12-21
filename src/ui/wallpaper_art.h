#ifndef ASUCKLESS_UI_WALLPAPER_ART_H
#define ASUCKLESS_UI_WALLPAPER_ART_H

#include "ui/theme.h"

#include <cairo/cairo.h>

typedef enum {
    AS_WP_PEAKS = 0,
    AS_WP_WAVES,
    AS_WP_TOPO,
    AS_WP_LOWPOLY,
    AS_WP_ISOMETRIC,
    AS_WP_HORIZON,
    AS_WP_AURORA,
    AS_WP_FLOW,
    AS_WP_SILK,
    AS_WP_DUNES,
    AS_WP_RINGS,
    AS_WP_PRISM,
    AS_WP_CRYSTALS,
    AS_WP_SNOWFLAKE,
    AS_WP_FOREST,
    AS_WP_COSMOS,
    AS_WP_SKYLINE,
    AS_WP_ZEN,
    AS_WP_COUNT
} as_wp_preset;

const char* as_wp_preset_name(as_wp_preset preset);
int as_wp_preset_from_name(const char* name);
void as_wp_draw_builtin(cairo_t* cr, int w, int h, const as_theme* t, as_wp_preset preset);

#endif
