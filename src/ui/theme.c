#include "ui/theme.h"

#include "common/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static as_rgb
rgb_u32(uint32_t px) {
    as_rgb c;
    c.pixel = px & 0xFFFFFFU;
    c.r = (double) ((c.pixel >> 16) & 0xFFU) / 255.0;
    c.g = (double) ((c.pixel >> 8) & 0xFFU) / 255.0;
    c.b = (double) (c.pixel & 0xFFU) / 255.0;
    return c;
}

as_rgb
as_rgb_from_hex(const char* hex, as_rgb fallback) {
    if (!hex)
        return fallback;
    if (hex[0] == '#')
        hex++;
    if (strlen(hex) != 6)
        return fallback;
    char* end = NULL;
    unsigned long v = strtoul(hex, &end, 16);
    if (end == hex || *end != '\0')
        return fallback;
    return rgb_u32((uint32_t) v);
}

void as_theme_defaults(as_theme* t) {
    memset(t, 0, sizeof(*t));
    t->bg_canvas = rgb_u32(0x1D2021);
    t->bg_bar = rgb_u32(0x282828);
    t->bg_surface = rgb_u32(0x32302F);
    t->bg_elevated = rgb_u32(0x3C3836);
    t->bg_hover = rgb_u32(0x504945);

    t->fg_primary = rgb_u32(0xEBDBB2);
    t->fg_secondary = rgb_u32(0xD5C4A1);
    t->fg_muted = rgb_u32(0x928374);

    t->accent = rgb_u32(0x458588);
    t->accent_soft = rgb_u32(0x32484A);
    t->brand = rgb_u32(0x83A598);
    t->success = rgb_u32(0x98971A);
    t->warning = rgb_u32(0xD79921);
    t->urgent = rgb_u32(0xCC241D);

    t->border_subtle = rgb_u32(0x504945);
    t->border_strong = rgb_u32(0x665C54);
    t->border_focus = rgb_u32(0x458588);
    t->border_unfocused = rgb_u32(0x504945);

    snprintf(t->font_ui, sizeof(t->font_ui), "Hack Nerd Font Mono, WenQuanYi Micro Hei");
    snprintf(t->font_mono, sizeof(t->font_mono), "Hack Nerd Font Mono, WenQuanYi Micro Hei");
    t->font_xs = 11.0;
    t->font_sm = 12.0;
    t->font_md = 12.5;
    t->font_lg = 16.0;
    t->stroke_ui = 1;
}

void as_theme_from_cfg(as_theme* t, const as_cfg* cfg) {
    as_theme_defaults(t);
    if (!cfg)
        return;

    t->bg_canvas = as_rgb_from_hex(as_cfg_get(cfg, "color.bg.canvas", NULL), t->bg_canvas);
    t->bg_bar = as_rgb_from_hex(as_cfg_get(cfg, "color.bg.bar", NULL), t->bg_bar);
    t->bg_surface = as_rgb_from_hex(as_cfg_get(cfg, "color.bg.surface", NULL), t->bg_surface);
    t->bg_elevated = as_rgb_from_hex(as_cfg_get(cfg, "color.bg.elevated", NULL), t->bg_elevated);
    t->bg_hover = as_rgb_from_hex(as_cfg_get(cfg, "color.bg.hover", NULL), t->bg_hover);

    t->fg_primary = as_rgb_from_hex(as_cfg_get(cfg, "color.fg.primary", NULL), t->fg_primary);
    t->fg_secondary = as_rgb_from_hex(as_cfg_get(cfg, "color.fg.secondary", NULL), t->fg_secondary);
    t->fg_muted = as_rgb_from_hex(as_cfg_get(cfg, "color.fg.muted", NULL), t->fg_muted);

    t->accent = as_rgb_from_hex(as_cfg_get(cfg, "color.accent", NULL), t->accent);
    t->accent_soft = as_rgb_from_hex(as_cfg_get(cfg, "color.accent.soft", NULL), t->accent_soft);
    t->brand = as_rgb_from_hex(as_cfg_get(cfg, "color.brand", NULL), t->brand);
    t->success = as_rgb_from_hex(as_cfg_get(cfg, "color.success", NULL), t->success);
    t->warning = as_rgb_from_hex(as_cfg_get(cfg, "color.warning", NULL), t->warning);
    t->urgent = as_rgb_from_hex(as_cfg_get(cfg, "color.urgent", NULL), t->urgent);

    t->border_subtle = as_rgb_from_hex(as_cfg_get(cfg, "color.border.subtle", NULL), t->border_subtle);
    t->border_strong = as_rgb_from_hex(as_cfg_get(cfg, "color.border.strong", NULL), t->border_strong);
    t->border_focus = as_rgb_from_hex(as_cfg_get(cfg, "color.border.focus", NULL), t->border_focus);
    t->border_unfocused = as_rgb_from_hex(as_cfg_get(cfg, "color.border.unfocused", NULL), t->border_unfocused);

    const char* fui = as_cfg_get(cfg, "font.ui", NULL);
    if (fui && fui[0])
        snprintf(t->font_ui, sizeof(t->font_ui), "%s", fui);
    const char* fmo = as_cfg_get(cfg, "font.mono", NULL);
    if (fmo && fmo[0])
        snprintf(t->font_mono, sizeof(t->font_mono), "%s", fmo);

    t->font_xs = as_cfg_get_double(cfg, "font.size.xs", t->font_xs);
    t->font_sm = as_cfg_get_double(cfg, "font.size.sm", t->font_sm);
    t->font_md = as_cfg_get_double(cfg, "font.size.md", t->font_md);
    t->font_lg = as_cfg_get_double(cfg, "font.size.lg", t->font_lg);
    t->stroke_ui = as_cfg_get_int(cfg, "stroke.ui", t->stroke_ui);
}

void as_theme_load_user(as_theme* t, as_cfg* out_cfg) {
    as_cfg local;
    as_cfg* c = out_cfg ? out_cfg : &local;
    if (!out_cfg)
        as_cfg_init(c);

    char udir[256], uconf[320], tpath[320];
    as_user_config_dir(udir, sizeof(udir));
    snprintf(uconf, sizeof(uconf), "%s/dwm-modern.conf", udir);

    if (as_find_template_file("dwm-modern.conf", tpath, sizeof(tpath)) == 0)
        as_cfg_load_file(c, tpath);
    as_cfg_load_file(c, uconf);

    const char* theme = as_cfg_get(c, "theme.name", "gruvbox");
    char rel[128];
    snprintf(rel, sizeof(rel), "themes/%s.theme", theme);
    if (as_find_template_file(rel, tpath, sizeof(tpath)) == 0)
        as_cfg_load_file(c, tpath);
    snprintf(tpath, sizeof(tpath), "%s/themes/%s.theme", udir, theme);
    as_cfg_load_file(c, tpath);
    as_cfg_load_file(c, uconf);

    as_theme_from_cfg(t, c);
    if (!out_cfg)
        as_cfg_free(c);
}
