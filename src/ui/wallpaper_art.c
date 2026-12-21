#include "ui/wallpaper_art.h"
#include "ui/surface.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef M_PI
#    define M_PI 3.14159265358979323846
#endif

static const char* const preset_names[AS_WP_COUNT] = {
    "peaks",
    "waves",
    "topo",
    "lowpoly",
    "isometric",
    "horizon",
    "aurora",
    "flow",
    "silk",
    "dunes",
    "rings",
    "prism",
    "crystals",
    "snowflake",
    "forest",
    "cosmos",
    "skyline",
    "zen",
};

static double
theme_luma(as_rgb c) {
    return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
}

static int
theme_is_light(const as_theme* t) {
    return theme_luma(t->bg_canvas) > 0.5;
}

static double
hash01(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = x * 374761393U + y * 668265263U + seed * 2147483647U;
    h = (h ^ (h >> 13)) * 1274126177U;
    h ^= (h >> 16);
    return (double) (h & 0xFFFFFFU) / (double) 0x1000000U;
}

static void
draw_radial_glow(cairo_t* cr, double cx, double cy, double r, as_rgb inner, as_rgb outer) {
    cairo_pattern_t* p = cairo_pattern_create_radial(cx, cy, 0.0, cx, cy, r);
    cairo_pattern_add_color_stop_rgba(p, 0.0, inner.r, inner.g, inner.b, 1.0);
    cairo_pattern_add_color_stop_rgba(p, 1.0, outer.r, outer.g, outer.b, 0.0);
    cairo_set_source(cr, p);
    cairo_paint(cr);
    cairo_pattern_destroy(p);
}

static void
draw_peaks(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_rgb sky_top = light ? as_rgb_mix(t->bg_canvas, t->accent_soft, 0.25)
                           : as_rgb_shade(t->bg_canvas, -0.02);
    as_rgb sky_bot = as_rgb_mix(t->bg_canvas, t->brand, light ? 0.18 : 0.20);

    cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, h * 0.72);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, sky_top.r, sky_top.g, sky_top.b);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, sky_bot.r, sky_bot.g, sky_bot.b);
    cairo_set_source(cr, sky);
    cairo_paint(cr);
    cairo_pattern_destroy(sky);

    double sun_x = w * 0.72;
    double sun_y = h * 0.27;
    double sun_r = (w < h ? w : h) * 0.075;
    draw_radial_glow(cr, sun_x, sun_y, sun_r * 4.8,
                     as_rgb_mix(sky_bot, light ? t->warning : t->brand, light ? 0.28 : 0.24),
                     sky_bot);

    as_rgb disc_top = as_rgb_mix(light ? t->bg_surface : t->fg_secondary,
                                 light ? t->warning : t->brand, light ? 0.25 : 0.35);
    as_rgb disc_bot = as_rgb_mix(light ? t->accent_soft : t->bg_canvas,
                                 light ? t->warning : t->brand, light ? 0.45 : 0.65);
    cairo_pattern_t* disc = cairo_pattern_create_linear(0, sun_y - sun_r, 0, sun_y + sun_r);
    cairo_pattern_add_color_stop_rgb(disc, 0.0, disc_top.r, disc_top.g, disc_top.b);
    cairo_pattern_add_color_stop_rgb(disc, 1.0, disc_bot.r, disc_bot.g, disc_bot.b);
    cairo_arc(cr, sun_x, sun_y, sun_r, 0, 2.0 * M_PI);
    cairo_set_source(cr, disc);
    cairo_fill(cr);
    cairo_pattern_destroy(disc);

    as_rgb star_col = as_rgb_mix(sky_top, light ? t->border_strong : t->fg_secondary,
                                 light ? 0.25 : 0.38);
    as_cairo_set_rgb(cr, star_col);
    for (int i = 0; i < 64; i++) {
        double sx = hash01((uint32_t) i, 1, 11) * w;
        double sy = hash01((uint32_t) i, 2, 11) * h * 0.45;
        double sr = 0.7 + hash01((uint32_t) i, 3, 11) * 0.9;
        cairo_arc(cr, sx, sy, sr, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }

    static const double base_y[5] = {0.46, 0.54, 0.63, 0.73, 0.84};
    static const double amp[5] = {0.095, 0.105, 0.095, 0.085, 0.070};
    static const double phase[5] = {0.4, 2.1, 4.3, 1.2, 3.6};
    static const double mix_t[5] = {0.46, 0.36, 0.26, 0.16, 0.07};

    const int steps = 96;
    for (int layer = 0; layer < 5; layer++) {
        as_rgb fill = as_rgb_mix(light ? t->bg_bar : t->bg_canvas,
                                 (layer % 2 == 0) ? t->accent : t->brand,
                                 mix_t[layer] * (light ? 0.82 : 0.75));
        if (light)
            fill = as_rgb_mix(fill, t->border_strong, 0.08 * layer);
        else
            fill = as_rgb_shade(fill, -0.015 * (4 - layer));

        as_rgb ridge = as_rgb_mix(fill, light ? t->bg_surface : t->fg_secondary,
                                  light ? 0.30 : 0.18 + 0.02 * layer);

        cairo_new_path(cr);
        cairo_move_to(cr, 0, h);
        double first_y = h * base_y[layer];
        for (int i = 0; i <= steps; i++) {
            double u = (double) i / (double) steps;
            double x = u * w;
            double f1 = sin(u * M_PI * (2.6 + layer * 0.55) + phase[layer]);
            double f2 = 0.52 * sin(u * M_PI * (6.1 + layer * 1.1) + phase[layer] * 1.7);
            double f3 = 0.24 * fabs(sin(u * M_PI * (11.5 + layer * 1.8) + phase[layer] * 0.9));
            double y = h * (base_y[layer] - amp[layer] * (0.45 + 0.55 * f1 + f2 - f3));
            if (i == 0)
                first_y = y;
            cairo_line_to(cr, x, y);
        }
        cairo_line_to(cr, w, h);
        cairo_close_path(cr);
        as_cairo_set_rgb(cr, fill);
        cairo_fill(cr);

        cairo_new_path(cr);
        cairo_move_to(cr, 0, first_y);
        for (int i = 1; i <= steps; i++) {
            double u = (double) i / (double) steps;
            double x = u * w;
            double f1 = sin(u * M_PI * (2.6 + layer * 0.55) + phase[layer]);
            double f2 = 0.52 * sin(u * M_PI * (6.1 + layer * 1.1) + phase[layer] * 1.7);
            double f3 = 0.24 * fabs(sin(u * M_PI * (11.5 + layer * 1.8) + phase[layer] * 0.9));
            double y = h * (base_y[layer] - amp[layer] * (0.45 + 0.55 * f1 + f2 - f3));
            cairo_line_to(cr, x, y);
        }
        as_cairo_set_rgb(cr, ridge);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }
}

static void
draw_waves(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.25, h * 0.18, span * 0.62,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.16 : 0.18), t->bg_canvas);
    draw_radial_glow(cr, w * 0.80, h * 0.26, span * 0.48,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.14 : 0.15), t->bg_canvas);

    const int n_bands = 7;
    const int steps = 80;
    for (int b = 0; b < n_bands; b++) {
        double k = (double) b / (double) (n_bands - 1);
        double base = h * (0.26 + 0.105 * b);
        double amp = h * (0.048 + 0.010 * (b % 3));
        double ph = 0.8 + b * 1.15;

        as_rgb c0 = as_rgb_mix(t->bg_canvas, (b % 2 == 0) ? t->accent : t->brand,
                               0.14 + 0.28 * k);
        as_rgb c1 = as_rgb_mix(t->bg_surface, (b % 2 == 0) ? t->brand : t->accent,
                               0.18 + 0.24 * k);
        as_rgb crest = as_rgb_mix(c1, light ? t->bg_surface : t->fg_secondary,
                                  light ? 0.35 : 0.28);

        cairo_pattern_t* pat = cairo_pattern_create_linear(0, base - amp, w, h);
        cairo_pattern_add_color_stop_rgb(pat, 0.0, c0.r, c0.g, c0.b);
        cairo_pattern_add_color_stop_rgb(pat, 1.0, c1.r, c1.g, c1.b);

        cairo_new_path(cr);
        cairo_move_to(cr, 0, h);
        for (int i = 0; i <= steps; i++) {
            double u = (double) i / (double) steps;
            double x = u * w;
            double y = base + amp * sin(u * M_PI * 2.2 + ph) +
                       amp * 0.42 * cos(u * M_PI * 4.4 - ph * 0.65);
            cairo_line_to(cr, x, y);
        }
        cairo_line_to(cr, w, h);
        cairo_close_path(cr);
        cairo_set_source(cr, pat);
        cairo_fill(cr);
        cairo_pattern_destroy(pat);

        cairo_new_path(cr);
        for (int i = 0; i <= steps; i++) {
            double u = (double) i / (double) steps;
            double x = u * w;
            double y = base + amp * sin(u * M_PI * 2.2 + ph) +
                       amp * 0.42 * cos(u * M_PI * 4.4 - ph * 0.65);
            if (i == 0)
                cairo_move_to(cr, x, y);
            else
                cairo_line_to(cr, x, y);
        }
        as_cairo_set_rgb(cr, crest);
        cairo_set_line_width(cr, 1.15);
        cairo_stroke(cr);
    }
}

static double
topo_field(double x, double y) {
    double v = 0.0;
    v += 0.55 * sin(x * 3.1 + cos(y * 2.3) * 1.15);
    v += 0.35 * cos(y * 3.7 - sin(x * 2.1) * 1.10);
    v += 0.25 * sin((x + y) * 2.8 + 0.7);
    double dx1 = x - 0.30, dy1 = y - 0.38;
    double dx2 = x - 0.74, dy2 = y - 0.66;
    v += 0.90 * exp(-(dx1 * dx1 + dy1 * dy1) * 9.5);
    v += 0.75 * exp(-(dx2 * dx2 + dy2 * dy2) * 8.0);
    return v;
}

static void
draw_topo(cairo_t* cr, int w, int h, const as_theme* t) {
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.30, h * 0.38, span * 0.46,
                     as_rgb_mix(t->bg_canvas, t->accent, 0.16), t->bg_canvas);
    draw_radial_glow(cr, w * 0.74, h * 0.66, span * 0.42,
                     as_rgb_mix(t->bg_canvas, t->brand, 0.14), t->bg_canvas);

    enum { NX = 96,
           NY = 54 };
    double field[NY + 1][NX + 1];
    double vmin = 1e9, vmax = -1e9;
    for (int j = 0; j <= NY; j++) {
        double y = (double) j / (double) NY;
        for (int i = 0; i <= NX; i++) {
            double x = (double) i / (double) NX;
            double v = topo_field(x, y);
            field[j][i] = v;
            if (v < vmin)
                vmin = v;
            if (v > vmax)
                vmax = v;
        }
    }

    double cw = (double) w / (double) NX;
    double ch = (double) h / (double) NY;
    const int n_levels = 16;

    as_rgb minor_col = as_rgb_mix(t->bg_canvas, t->border_strong, 0.58);
    as_rgb major_col = as_rgb_mix(t->bg_canvas, t->accent, 0.72);
    as_rgb peak_col = as_rgb_mix(t->bg_canvas, t->brand, 0.80);

    for (int lv = 1; lv < n_levels; lv++) {
        double thr = vmin + (vmax - vmin) * ((double) lv / (double) n_levels);
        int is_major = (lv % 4 == 0);
        as_rgb col = is_major ? ((lv >= n_levels - 4) ? peak_col : major_col) : minor_col;
        as_cairo_set_rgb(cr, col);
        cairo_set_line_width(cr, is_major ? 1.35 : 0.8);
        cairo_new_path(cr);

        for (int j = 0; j < NY; j++) {
            for (int i = 0; i < NX; i++) {
                double v0 = field[j][i];
                double v1 = field[j][i + 1];
                double v2 = field[j + 1][i + 1];
                double v3 = field[j + 1][i];

                double px[4], py[4];
                int cnt = 0;
                double x0 = i * cw, y0 = j * ch;

                if ((v0 < thr) != (v1 < thr)) {
                    double frac = (thr - v0) / (v1 - v0);
                    px[cnt] = x0 + frac * cw;
                    py[cnt] = y0;
                    cnt++;
                }
                if ((v1 < thr) != (v2 < thr)) {
                    double frac = (thr - v1) / (v2 - v1);
                    px[cnt] = x0 + cw;
                    py[cnt] = y0 + frac * ch;
                    cnt++;
                }
                if ((v2 < thr) != (v3 < thr)) {
                    double frac = (thr - v3) / (v2 - v3);
                    px[cnt] = x0 + frac * cw;
                    py[cnt] = y0 + ch;
                    cnt++;
                }
                if ((v3 < thr) != (v0 < thr)) {
                    double frac = (thr - v0) / (v3 - v0);
                    px[cnt] = x0;
                    py[cnt] = y0 + frac * ch;
                    cnt++;
                }

                if (cnt >= 2) {
                    cairo_move_to(cr, px[0], py[0]);
                    cairo_line_to(cr, px[1], py[1]);
                }
                if (cnt == 4) {
                    cairo_move_to(cr, px[2], py[2]);
                    cairo_line_to(cr, px[3], py[3]);
                }
            }
        }
        cairo_stroke(cr);
    }
}

static void
draw_lowpoly_tri(cairo_t* cr, double ax, double ay, double bx, double by,
                 double cx, double cy, int w, int h, const as_theme* t, int light) {
    double mx = (ax + bx + cx) / 3.0 / (double) w;
    double my = (ay + by + cy) / 3.0 / (double) h;
    double diag = mx * 0.62 + my * 0.38;
    double jitter = (hash01((uint32_t) (mx * 1000.0), (uint32_t) (my * 1000.0), 77) - 0.5) * 0.22;
    double shade = fmax(0.0, fmin(1.0, diag + jitter));

    as_rgb base = as_rgb_mix(t->bg_canvas, t->bg_elevated, shade * (light ? 0.65 : 0.88));
    as_rgb tint = (mx + (1.0 - my) > 1.0) ? t->accent : t->brand;
    double tint_amt = 0.08 + 0.24 * fabs(sin(mx * M_PI * 1.4 + my * M_PI * 0.9));
    as_rgb fill = as_rgb_mix(base, tint, tint_amt * (light ? 0.65 : 0.82));
    as_rgb edge = as_rgb_mix(fill, light ? t->bg_surface : t->border_subtle, 0.28);

    cairo_move_to(cr, ax, ay);
    cairo_line_to(cr, bx, by);
    cairo_line_to(cr, cx, cy);
    cairo_close_path(cr);
    as_cairo_set_rgb(cr, fill);
    cairo_fill_preserve(cr);
    as_cairo_set_rgb(cr, edge);
    cairo_set_line_width(cr, 0.65);
    cairo_stroke(cr);
}

static void
draw_lowpoly(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    enum { NX = 18,
           NY = 10 };
    double px[NY + 1][NX + 1];
    double py[NY + 1][NX + 1];
    double cw = (double) w / (double) NX;
    double ch = (double) h / (double) NY;

    for (int j = 0; j <= NY; j++) {
        for (int i = 0; i <= NX; i++) {
            double jx = (i == 0 || i == NX) ? 0.0 : (hash01((uint32_t) i, (uint32_t) j, 23) - 0.5) * 0.66;
            double jy = (j == 0 || j == NY) ? 0.0 : (hash01((uint32_t) i, (uint32_t) j, 59) - 0.5) * 0.66;
            px[j][i] = (i + jx) * cw;
            py[j][i] = (j + jy) * ch;
        }
    }

    for (int j = 0; j < NY; j++) {
        for (int i = 0; i < NX; i++) {
            if ((i + j) % 2 == 0) {
                draw_lowpoly_tri(cr, px[j][i], py[j][i], px[j][i + 1], py[j][i + 1],
                                 px[j + 1][i + 1], py[j + 1][i + 1], w, h, t, light);
                draw_lowpoly_tri(cr, px[j][i], py[j][i], px[j + 1][i + 1], py[j + 1][i + 1],
                                 px[j + 1][i], py[j + 1][i], w, h, t, light);
            } else {
                draw_lowpoly_tri(cr, px[j][i], py[j][i], px[j][i + 1], py[j][i + 1],
                                 px[j + 1][i], py[j + 1][i], w, h, t, light);
                draw_lowpoly_tri(cr, px[j][i + 1], py[j][i + 1], px[j + 1][i + 1], py[j + 1][i + 1],
                                 px[j + 1][i], py[j + 1][i], w, h, t, light);
            }
        }
    }
}

static void
draw_isometric(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.5, h * 0.35, span * 0.65,
                     as_rgb_mix(t->bg_canvas, t->accent, 0.14), t->bg_canvas);

    double rx = 44.0;
    double ry = rx * 0.5;
    double step_y = ry * 2.0;
    int cols = (int) (w / (rx * 2.0)) + 4;
    int rows = (int) (h / ry) + 10;

    as_rgb stroke_col = as_rgb_mix(t->bg_canvas, t->border_subtle, 0.85);
    cairo_set_line_width(cr, 1.0);

    for (int r = -2; r < rows; r++) {
        for (int c = -2; c < cols; c++) {
            double cx = c * rx * 2.0 + ((r & 1) ? rx : 0.0);
            double cy = r * ry;
            double nx = cx / (double) w;
            double ny = cy / (double) h;

            double wave = sin(nx * M_PI * 2.6 + ny * M_PI * 1.8) * 0.5 + 0.5;
            double jitter = hash01((uint32_t) (c + 10), (uint32_t) (r + 10), 131);
            double bh = 16.0 + (wave * 0.65 + jitter * 0.35) * 68.0;
            double ty = cy - bh;

            int hi = (jitter > 0.88 && wave > 0.45);
            as_rgb top_c = hi ? as_rgb_mix(t->bg_elevated, t->accent, light ? 0.38 : 0.52)
                              : as_rgb_mix(t->bg_elevated, t->brand, 0.04 + 0.10 * wave);
            as_rgb left_c = hi ? as_rgb_mix(t->bg_surface, t->accent, light ? 0.25 : 0.32)
                               : t->bg_surface;
            as_rgb right_c = hi ? as_rgb_mix(t->bg_bar, t->brand, light ? 0.22 : 0.28)
                                : t->bg_bar;

            /* Left face */
            cairo_move_to(cr, cx - rx, ty);
            cairo_line_to(cr, cx, ty + ry);
            cairo_line_to(cr, cx, cy + step_y + bh);
            cairo_line_to(cr, cx - rx, cy + step_y - ry + bh);
            cairo_close_path(cr);
            as_cairo_set_rgb(cr, left_c);
            cairo_fill_preserve(cr);
            as_cairo_set_rgb(cr, stroke_col);
            cairo_stroke(cr);

            /* Right face */
            cairo_move_to(cr, cx, ty + ry);
            cairo_line_to(cr, cx + rx, ty);
            cairo_line_to(cr, cx + rx, cy + step_y - ry + bh);
            cairo_line_to(cr, cx, cy + step_y + bh);
            cairo_close_path(cr);
            as_cairo_set_rgb(cr, right_c);
            cairo_fill_preserve(cr);
            as_cairo_set_rgb(cr, stroke_col);
            cairo_stroke(cr);

            /* Top face */
            cairo_move_to(cr, cx, ty - ry);
            cairo_line_to(cr, cx + rx, ty);
            cairo_line_to(cr, cx, ty + ry);
            cairo_line_to(cr, cx - rx, ty);
            cairo_close_path(cr);
            as_cairo_set_rgb(cr, top_c);
            cairo_fill_preserve(cr);
            as_cairo_set_rgb(cr, stroke_col);
            cairo_stroke(cr);
        }
    }
}

static void
draw_horizon(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    double hy = h * 0.58;
    double cx = w * 0.5;

    as_rgb sky_top = light ? as_rgb_mix(t->bg_canvas, t->accent_soft, 0.20)
                           : as_rgb_shade(t->bg_canvas, -0.02);
    as_rgb sky_bot = as_rgb_mix(t->bg_canvas, t->accent, light ? 0.16 : 0.24);
    cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, hy);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, sky_top.r, sky_top.g, sky_top.b);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, sky_bot.r, sky_bot.g, sky_bot.b);
    cairo_rectangle(cr, 0, 0, w, hy);
    cairo_set_source(cr, sky);
    cairo_fill(cr);
    cairo_pattern_destroy(sky);

    as_rgb dot_col = as_rgb_mix(sky_top, light ? t->border_strong : t->fg_secondary, 0.30);
    as_cairo_set_rgb(cr, dot_col);
    for (int y = 40; y < (int) hy - 20; y += 56) {
        for (int x = 40; x < w; x += 56) {
            cairo_rectangle(cr, x, y, 1.2, 1.2);
        }
    }
    cairo_fill(cr);

    double sun_r = (w < h ? w : h) * 0.17;
    draw_radial_glow(cr, cx, hy, sun_r * 2.8,
                     as_rgb_mix(sky_bot, t->brand, light ? 0.30 : 0.35), sky_bot);

    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, w, hy);
    cairo_clip(cr);
    cairo_arc(cr, cx, hy - sun_r * 0.05, sun_r, 0, 2.0 * M_PI);
    cairo_clip(cr);
    cairo_pattern_t* sun = cairo_pattern_create_linear(0, hy - sun_r, 0, hy);
    as_rgb s_top = as_rgb_mix(t->brand, light ? t->bg_surface : t->fg_secondary,
                              light ? 0.30 : 0.35);
    as_rgb s_bot = as_rgb_mix(t->accent, t->warning, 0.30);
    cairo_pattern_add_color_stop_rgb(sun, 0.0, s_top.r, s_top.g, s_top.b);
    cairo_pattern_add_color_stop_rgb(sun, 1.0, s_bot.r, s_bot.g, s_bot.b);
    cairo_paint(cr);
    cairo_pattern_destroy(sun);

    as_cairo_set_rgb(cr, sky_bot);
    for (int k = 1; k <= 5; k++) {
        double sy = hy - sun_r * (0.08 + k * 0.115);
        double sh = 1.5 + (5 - k) * 1.1;
        cairo_rectangle(cr, cx - sun_r - 2.0, sy, sun_r * 2.0 + 4.0, sh);
    }
    cairo_fill(cr);
    cairo_restore(cr);

    as_rgb ground_top = as_rgb_mix(t->bg_canvas, t->accent, light ? 0.08 : 0.10);
    as_rgb ground_bot = light ? t->bg_bar : as_rgb_shade(t->bg_canvas, -0.02);
    cairo_pattern_t* grd = cairo_pattern_create_linear(0, hy, 0, h);
    cairo_pattern_add_color_stop_rgb(grd, 0.0, ground_top.r, ground_top.g, ground_top.b);
    cairo_pattern_add_color_stop_rgb(grd, 1.0, ground_bot.r, ground_bot.g, ground_bot.b);
    cairo_rectangle(cr, 0, hy, w, h - hy);
    cairo_set_source(cr, grd);
    cairo_fill(cr);
    cairo_pattern_destroy(grd);

    as_rgb line_col = as_rgb_mix(t->bg_canvas, t->accent, light ? 0.55 : 0.62);
    as_cairo_set_rgb(cr, line_col);
    cairo_set_line_width(cr, 1.0);
    for (int i = -14; i <= 14; i++) {
        double bx = cx + i * (w / 10.0);
        cairo_move_to(cr, cx + i * 8.0, hy);
        cairo_line_to(cr, bx, h);
    }
    for (int j = 1; j <= 10; j++) {
        double u = (double) j / 10.0;
        double y = hy + (h - hy) * (u * u);
        cairo_move_to(cr, 0, y);
        cairo_line_to(cr, w, y);
    }
    cairo_stroke(cr);

    as_cairo_set_rgb(cr, as_rgb_mix(t->accent, t->brand, 0.5));
    cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, 0, hy + 0.5);
    cairo_line_to(cr, w, hy + 0.5);
    cairo_stroke(cr);
}

static void
draw_aurora(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.28, h * 0.24, span * 0.62,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.18 : 0.24), t->bg_canvas);
    draw_radial_glow(cr, w * 0.72, h * 0.60, span * 0.58,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.16 : 0.22), t->bg_canvas);

    as_rgb star_col = as_rgb_mix(t->bg_canvas, light ? t->border_strong : t->fg_secondary,
                                 light ? 0.28 : 0.45);
    as_cairo_set_rgb(cr, star_col);
    for (int i = 0; i < 90; i++) {
        double sx = hash01((uint32_t) i, 1, 211) * w;
        double sy = hash01((uint32_t) i, 2, 211) * h * 0.85;
        double sr = 0.6 + hash01((uint32_t) i, 3, 211) * 1.1;
        cairo_arc(cr, sx, sy, sr, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }

    static const double band_x[4] = {-0.10, 0.14, 0.40, 0.66};
    static const double band_w[4] = {0.30, 0.26, 0.28, 0.24};
    as_rgb band_cols[4] = {t->accent, t->brand, t->success, t->accent_soft};

    for (int b = 0; b < 4; b++) {
        double x0 = w * band_x[b];
        double bw = w * band_w[b];
        double skew = w * 0.22;

        cairo_pattern_t* pat = cairo_pattern_create_linear(x0, 0, x0 + bw + skew, h);
        as_rgb c_mid = as_rgb_mix(t->bg_canvas, band_cols[b], light ? 0.24 : 0.32);
        cairo_pattern_add_color_stop_rgba(pat, 0.0, t->bg_canvas.r, t->bg_canvas.g, t->bg_canvas.b, 0.0);
        cairo_pattern_add_color_stop_rgba(pat, 0.35, c_mid.r, c_mid.g, c_mid.b, 0.62);
        cairo_pattern_add_color_stop_rgba(pat, 0.65, c_mid.r, c_mid.g, c_mid.b, 0.42);
        cairo_pattern_add_color_stop_rgba(pat, 1.0, t->bg_canvas.r, t->bg_canvas.g, t->bg_canvas.b, 0.0);

        cairo_new_path(cr);
        cairo_move_to(cr, x0, 0);
        cairo_line_to(cr, x0 + bw, 0);
        cairo_line_to(cr, x0 + bw + skew, h);
        cairo_line_to(cr, x0 + skew, h);
        cairo_close_path(cr);
        cairo_set_source(cr, pat);
        cairo_fill(cr);
        cairo_pattern_destroy(pat);

        cairo_new_path(cr);
        cairo_move_to(cr, x0 + bw * 0.5, 0);
        cairo_line_to(cr, x0 + bw * 0.5 + skew, h);
        as_cairo_set_rgb(cr, as_rgb_mix(t->bg_canvas, band_cols[b], light ? 0.40 : 0.52));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }
}

static double
flow_angle(double nx, double ny) {
    return sin(nx * 3.8 + 0.4) * 1.45 + cos(ny * 4.2 - 0.7) * 1.25 +
           sin((nx - ny) * 2.9) * 0.85;
}

static void
draw_flow(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.28, h * 0.34, span * 0.55,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.14 : 0.18), t->bg_canvas);
    draw_radial_glow(cr, w * 0.74, h * 0.68, span * 0.50,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.12 : 0.16), t->bg_canvas);

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    const int cols = 25, rows = 12;
    const int steps = 36;
    double step_len = span * 0.011;

    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            double jx = hash01((uint32_t) c, (uint32_t) r, 307);
            double jy = hash01((uint32_t) c, (uint32_t) r, 419);
            double x = ((double) c + jx) / (double) cols * (double) w;
            double y = ((double) r + jy) / (double) rows * (double) h;

            double u = x / (double) w;
            double v = y / (double) h;
            double blend = hash01((uint32_t) c, (uint32_t) r, 521);
            as_rgb col = as_rgb_mix(t->accent, t->brand, 0.5 * u + 0.5 * blend);
            if (blend > 0.82)
                col = as_rgb_mix(col, t->success, 0.35);

            double alpha = (light ? 0.30 : 0.26) + 0.36 * (1.0 - fabs(v - 0.5) * 1.4);
            if (alpha < 0.12) alpha = 0.12;
            cairo_set_source_rgba(cr, col.r, col.g, col.b, alpha);
            cairo_set_line_width(cr, 0.9 + 1.15 * blend);

            cairo_new_path(cr);
            cairo_move_to(cr, x, y);
            for (int s = 0; s < steps; s++) {
                double ang = flow_angle(x / (double) w, y / (double) h);
                x += cos(ang) * step_len;
                y += sin(ang) * step_len;
                if (x < -40 || x > w + 40 || y < -40 || y > h + 40)
                    break;
                cairo_line_to(cr, x, y);
            }
            cairo_stroke(cr);
        }
    }
}

static void
draw_silk(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.52, h * 0.48, span * 0.62,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.14 : 0.20), t->bg_canvas);
    draw_radial_glow(cr, w * 0.22, h * 0.60, span * 0.44,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.12 : 0.16), t->bg_canvas);

    const int n_lines = 40;
    const int steps = 96;
    for (int i = 0; i < n_lines; i++) {
        double k = (double) i / (double) (n_lines - 1);
        double spread = (k - 0.5) * h * 0.52;
        double ph = k * 2.35;

        as_rgb c = as_rgb_mix(t->accent, t->brand, k);
        if (k > 0.65)
            c = as_rgb_mix(c, light ? t->accent : t->fg_secondary, (k - 0.65) * 0.85);
        double alpha = (light ? 0.24 : 0.22) + 0.34 * sin(k * M_PI);
        cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
        cairo_set_line_width(cr, 0.85 + 0.45 * sin(k * M_PI));

        cairo_new_path(cr);
        for (int s = 0; s <= steps; s++) {
            double u = (double) s / (double) steps;
            double x = u * (double) w;
            double env = sin(u * M_PI * 0.92 + 0.08);
            double wave1 = sin(u * M_PI * 2.15 + ph) * h * 0.16;
            double wave2 = cos(u * M_PI * 3.80 - ph * 0.7) * h * 0.055;
            double y = h * 0.52 + spread * (0.28 + 0.72 * env) + (wave1 + wave2) * (0.65 + 0.35 * sin(k * M_PI));
            if (s == 0)
                cairo_move_to(cr, x, y);
            else
                cairo_line_to(cr, x, y);
        }
        cairo_stroke(cr);
    }
}

static void
draw_dunes(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_rgb sky_top = light ? as_rgb_mix(t->bg_canvas, t->accent_soft, 0.18)
                           : as_rgb_shade(t->bg_canvas, -0.02);
    as_rgb sky_bot = as_rgb_mix(t->bg_canvas, light ? t->warning : t->brand, light ? 0.16 : 0.22);

    cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, h * 0.62);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, sky_top.r, sky_top.g, sky_top.b);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, sky_bot.r, sky_bot.g, sky_bot.b);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_set_source(cr, sky);
    cairo_fill(cr);
    cairo_pattern_destroy(sky);

    draw_radial_glow(cr, w * 0.78, h * 0.26, (w > h ? w : h) * 0.45,
                     as_rgb_mix(sky_bot, t->warning, light ? 0.22 : 0.24), sky_bot);

    static const double y0_frac[5] = {0.42, 0.52, 0.63, 0.75, 0.87};
    static const double amp_frac[5] = {0.065, 0.080, 0.090, 0.085, 0.070};
    static const double freq[5] = {1.35, 1.65, 1.95, 1.50, 2.25};
    static const double phase[5] = {0.5, 2.4, 4.1, 1.2, 3.3};

    const int steps = 96;
    for (int d = 0; d < 5; d++) {
        double k = (double) d / 4.0;
        as_rgb lit = as_rgb_mix(light ? t->bg_surface : t->bg_elevated,
                                (d % 2 == 0) ? t->warning : t->brand,
                                light ? (0.20 + 0.14 * (1.0 - k)) : (0.14 + 0.16 * (1.0 - k)));
        as_rgb shd = as_rgb_mix(light ? t->bg_bar : t->bg_canvas,
                                t->accent,
                                light ? (0.08 + 0.12 * k) : (0.06 + 0.14 * (1.0 - k)));
        if (!light)
            shd = as_rgb_shade(shd, -0.015 * d);

        cairo_pattern_t* pat = cairo_pattern_create_linear(0, h * (y0_frac[d] - amp_frac[d]),
                                                           w * 0.18, h * (y0_frac[d] + 0.24));
        cairo_pattern_add_color_stop_rgb(pat, 0.0, lit.r, lit.g, lit.b);
        cairo_pattern_add_color_stop_rgb(pat, 0.55, as_rgb_mix(lit, shd, 0.62).r,
                                         as_rgb_mix(lit, shd, 0.62).g,
                                         as_rgb_mix(lit, shd, 0.62).b);
        cairo_pattern_add_color_stop_rgb(pat, 1.0, shd.r, shd.g, shd.b);

        cairo_new_path(cr);
        cairo_move_to(cr, 0, h);
        for (int i = 0; i <= steps; i++) {
            double u = (double) i / (double) steps;
            double x = u * (double) w;
            double y = h * (y0_frac[d] - amp_frac[d] * sin(u * M_PI * freq[d] + phase[d]) +
                            amp_frac[d] * 0.30 * cos(u * M_PI * freq[d] * 1.9 - phase[d] * 0.6));
            cairo_line_to(cr, x, y);
        }
        cairo_line_to(cr, w, h);
        cairo_close_path(cr);
        cairo_set_source(cr, pat);
        cairo_fill(cr);
        cairo_pattern_destroy(pat);

        as_rgb crest = as_rgb_mix(lit, light ? t->bg_surface : t->fg_secondary,
                                  light ? 0.55 : 0.26);
        cairo_new_path(cr);
        for (int i = 0; i <= steps; i++) {
            double u = (double) i / (double) steps;
            double x = u * (double) w;
            double y = h * (y0_frac[d] - amp_frac[d] * sin(u * M_PI * freq[d] + phase[d]) +
                            amp_frac[d] * 0.30 * cos(u * M_PI * freq[d] * 1.9 - phase[d] * 0.6));
            if (i == 0)
                cairo_move_to(cr, x, y);
            else
                cairo_line_to(cr, x, y);
        }
        as_cairo_set_rgb(cr, crest);
        cairo_set_line_width(cr, 1.05);
        cairo_stroke(cr);
    }
}

static void
draw_crystal_shard(cairo_t* cr, double bx, double by, double len, double width,
                   double ang, as_rgb lit, as_rgb mid, as_rgb shd, as_rgb edge) {
    cairo_save(cr);
    cairo_translate(cr, bx, by);
    cairo_rotate(cr, ang);

    double hw = width * 0.5;
    double body = len * 0.72;
    double shoulder = width * 0.22;

    /* Left longitudinal facet */
    cairo_pattern_t* p_l = cairo_pattern_create_linear(-hw, 0, -hw * 0.1, -len);
    cairo_pattern_add_color_stop_rgb(p_l, 0.0, shd.r, shd.g, shd.b);
    cairo_pattern_add_color_stop_rgb(p_l, 1.0, lit.r, lit.g, lit.b);
    cairo_move_to(cr, -hw, 0);
    cairo_line_to(cr, -hw * 0.22, 0);
    cairo_line_to(cr, -hw * 0.12, -body - shoulder * 0.45);
    cairo_line_to(cr, -hw * 0.92, -body);
    cairo_close_path(cr);
    cairo_set_source(cr, p_l);
    cairo_fill(cr);
    cairo_pattern_destroy(p_l);

    /* Center longitudinal facet */
    cairo_pattern_t* p_c = cairo_pattern_create_linear(0, 0, 0, -len);
    cairo_pattern_add_color_stop_rgb(p_c, 0.0, mid.r, mid.g, mid.b);
    cairo_pattern_add_color_stop_rgb(p_c, 1.0, lit.r, lit.g, lit.b);
    cairo_move_to(cr, -hw * 0.22, 0);
    cairo_line_to(cr, hw * 0.36, 0);
    cairo_line_to(cr, hw * 0.30, -body - shoulder * 0.25);
    cairo_line_to(cr, -hw * 0.12, -body - shoulder * 0.45);
    cairo_close_path(cr);
    cairo_set_source(cr, p_c);
    cairo_fill(cr);
    cairo_pattern_destroy(p_c);

    /* Right shadow facet */
    cairo_pattern_t* p_r = cairo_pattern_create_linear(hw * 0.36, 0, hw, -body);
    cairo_pattern_add_color_stop_rgb(p_r, 0.0, shd.r, shd.g, shd.b);
    cairo_pattern_add_color_stop_rgb(p_r, 1.0, mid.r, mid.g, mid.b);
    cairo_move_to(cr, hw * 0.36, 0);
    cairo_line_to(cr, hw, 0);
    cairo_line_to(cr, hw * 0.88, -body);
    cairo_line_to(cr, hw * 0.30, -body - shoulder * 0.25);
    cairo_close_path(cr);
    cairo_set_source(cr, p_r);
    cairo_fill(cr);
    cairo_pattern_destroy(p_r);

    /* Tip facets */
    cairo_move_to(cr, -hw * 0.92, -body);
    cairo_line_to(cr, -hw * 0.12, -body - shoulder * 0.45);
    cairo_line_to(cr, 0, -len);
    cairo_close_path(cr);
    as_cairo_set_rgb(cr, lit);
    cairo_fill(cr);

    cairo_move_to(cr, -hw * 0.12, -body - shoulder * 0.45);
    cairo_line_to(cr, hw * 0.30, -body - shoulder * 0.25);
    cairo_line_to(cr, 0, -len);
    cairo_close_path(cr);
    as_cairo_set_rgb(cr, as_rgb_mix(lit, mid, 0.45));
    cairo_fill(cr);

    cairo_move_to(cr, hw * 0.30, -body - shoulder * 0.25);
    cairo_line_to(cr, hw * 0.88, -body);
    cairo_line_to(cr, 0, -len);
    cairo_close_path(cr);
    as_cairo_set_rgb(cr, as_rgb_mix(mid, shd, 0.55));
    cairo_fill(cr);

    /* Crisp ridge highlights */
    cairo_set_source_rgba(cr, edge.r, edge.g, edge.b, 0.65);
    cairo_set_line_width(cr, 0.9);
    cairo_move_to(cr, -hw, 0);
    cairo_line_to(cr, -hw * 0.92, -body);
    cairo_line_to(cr, 0, -len);
    cairo_line_to(cr, hw * 0.88, -body);
    cairo_line_to(cr, hw, 0);
    cairo_move_to(cr, -hw * 0.22, 0);
    cairo_line_to(cr, -hw * 0.12, -body - shoulder * 0.45);
    cairo_line_to(cr, 0, -len);
    cairo_move_to(cr, hw * 0.36, 0);
    cairo_line_to(cr, hw * 0.30, -body - shoulder * 0.25);
    cairo_line_to(cr, 0, -len);
    cairo_stroke(cr);

    cairo_restore(cr);
}

static void
draw_crystals(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.64, h * 0.72, span * 0.55,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.22 : 0.24), t->bg_canvas);
    draw_radial_glow(cr, w * 0.28, h * 0.82, span * 0.40,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.18 : 0.20), t->bg_canvas);

    as_rgb lit = as_rgb_mix(t->brand, light ? t->bg_surface : t->fg_secondary, light ? 0.42 : 0.34);
    as_rgb mid = as_rgb_mix(t->accent, t->brand, 0.45);
    as_rgb shd = as_rgb_mix(t->bg_canvas, t->accent, light ? 0.32 : 0.28);
    as_rgb edge = light ? t->bg_surface : as_rgb_mix(t->brand, t->fg_primary, 0.55);

    double u = (double) (w < h ? w : h);
    static const struct {
        double x, y, len, wid, ang, tint;
    } shards[] = {
        /* Secondary left cluster */
        {0.18, 1.04, 0.34, 0.085, -0.42, 0.10},
        {0.23, 1.05, 0.46, 0.105, -0.18, 0.25},
        {0.27, 1.04, 0.30, 0.075, 0.18, 0.15},
        {0.31, 1.05, 0.24, 0.065, 0.46, 0.05},
        /* Back row of primary right cluster */
        {0.56, 1.04, 0.48, 0.11, -0.34, 0.12},
        {0.64, 1.05, 0.72, 0.15, -0.06, 0.30},
        {0.71, 1.04, 0.62, 0.135, 0.22, 0.18},
        {0.79, 1.04, 0.42, 0.10, 0.48, 0.08},
        /* Front foreground spires */
        {0.52, 1.06, 0.32, 0.09, -0.58, 0.22},
        {0.60, 1.06, 0.54, 0.125, -0.22, 0.38},
        {0.66, 1.06, 0.58, 0.13, 0.08, 0.46},
        {0.74, 1.06, 0.44, 0.11, 0.34, 0.28},
        {0.84, 1.06, 0.28, 0.08, 0.62, 0.16},
        {0.62, 1.07, 0.26, 0.085, -0.04, 0.55},
        {0.70, 1.07, 0.22, 0.075, 0.19, 0.50},
    };
    for (size_t i = 0; i < sizeof(shards) / sizeof(shards[0]); i++) {
        as_rgb s_lit = as_rgb_mix(lit, t->fg_primary, shards[i].tint * (light ? 0.10 : 0.24));
        as_rgb s_mid = as_rgb_mix(mid, t->bg_elevated, (1.0 - shards[i].tint) * 0.22);
        as_rgb s_shd = as_rgb_mix(shd, t->bg_canvas, 0.25);
        draw_crystal_shard(cr, shards[i].x * w, shards[i].y * h,
                           shards[i].len * u, shards[i].wid * u,
                           shards[i].ang, s_lit, s_mid, s_shd, edge);
    }

    /* Floating crystal dust specks */
    for (int i = 0; i < 42; i++) {
        double sx = hash01((uint32_t) i, 1, 613) * w;
        double sy = hash01((uint32_t) i, 2, 613) * h * 0.78;
        double sr = 1.0 + hash01((uint32_t) i, 3, 613) * 1.8;
        cairo_set_source_rgba(cr, lit.r, lit.g, lit.b,
                              (light ? 0.35 : 0.42) * (0.4 + 0.6 * hash01((uint32_t) i, 4, 613)));
        cairo_move_to(cr, sx, sy - sr);
        cairo_line_to(cr, sx + sr * 0.65, sy);
        cairo_line_to(cr, sx, sy + sr);
        cairo_line_to(cr, sx - sr * 0.65, sy);
        cairo_close_path(cr);
        cairo_fill(cr);
    }
}

static void
draw_flake(cairo_t* cr, double cx, double cy, double radius, double rot,
           as_rgb col, double alpha, int detail) {
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, rot);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_source_rgba(cr, col.r, col.g, col.b, alpha);

    double lw = detail ? fmax(1.4, radius * 0.016) : fmax(0.8, radius * 0.045);
    cairo_set_line_width(cr, lw);

    /* Inner hexagonal core */
    double r_hex = radius * 0.16;
    cairo_new_path(cr);
    for (int k = 0; k < 6; k++) {
        double a = k * M_PI / 3.0;
        double px = cos(a) * r_hex;
        double py = sin(a) * r_hex;
        if (k == 0)
            cairo_move_to(cr, px, py);
        else
            cairo_line_to(cr, px, py);
    }
    cairo_close_path(cr);
    cairo_stroke(cr);

    if (detail) {
        cairo_set_line_width(cr, lw * 0.65);
        double r_ring = radius * 0.34;
        cairo_new_path(cr);
        for (int k = 0; k < 6; k++) {
            double a = k * M_PI / 3.0;
            double px = cos(a) * r_ring;
            double py = sin(a) * r_ring;
            if (k == 0)
                cairo_move_to(cr, px, py);
            else
                cairo_line_to(cr, px, py);
        }
        cairo_close_path(cr);
        cairo_stroke(cr);
    }

    for (int k = 0; k < 6; k++) {
        cairo_save(cr);
        cairo_rotate(cr, k * M_PI / 3.0);

        cairo_set_line_width(cr, lw);
        cairo_move_to(cr, 0, 0);
        cairo_line_to(cr, 0, -radius);
        cairo_stroke(cr);

        int tiers = detail ? 3 : 2;
        for (int tier = 1; tier <= tiers; tier++) {
            double d = radius * (detail ? (0.28 + tier * 0.19) : (0.36 + tier * 0.24));
            double blen = radius * (detail ? (0.32 - tier * 0.065) : (0.28 - tier * 0.07));
            double dx = blen * 0.866;
            double dy = blen * 0.50;
            cairo_set_line_width(cr, lw * (detail ? 0.80 : 0.85));
            cairo_move_to(cr, -dx, -(d + dy));
            cairo_line_to(cr, 0, -d);
            cairo_line_to(cr, dx, -(d + dy));
            cairo_stroke(cr);

            if (detail && tier <= 2) {
                double sx = dx * 0.55;
                double sy = d + dy * 0.55;
                double sl = blen * 0.36;
                cairo_set_line_width(cr, lw * 0.52);
                cairo_move_to(cr, -sx, -sy);
                cairo_line_to(cr, -sx, -(sy + sl));
                cairo_move_to(cr, sx, -sy);
                cairo_line_to(cr, sx, -(sy + sl));
                cairo_stroke(cr);
            }
        }

        if (detail) {
            double dr = radius * 0.05;
            cairo_move_to(cr, 0, -radius - dr);
            cairo_line_to(cr, dr * 0.72, -radius + dr * 0.2);
            cairo_line_to(cr, 0, -radius + dr * 1.4);
            cairo_line_to(cr, -dr * 0.72, -radius + dr * 0.2);
            cairo_close_path(cr);
            cairo_fill(cr);
        }

        cairo_restore(cr);
    }

    cairo_restore(cr);
}

static void
draw_snowflake(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    double u = (double) (w < h ? w : h);
    double hx = w * 0.64, hy = h * 0.48;
    draw_radial_glow(cr, hx, hy, span * 0.54,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.20 : 0.24), t->bg_canvas);
    draw_radial_glow(cr, w * 0.22, h * 0.26, span * 0.42,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.14 : 0.16), t->bg_canvas);

    as_rgb hero_col = as_rgb_mix(t->brand, light ? t->accent : t->fg_primary, light ? 0.45 : 0.52);
    as_rgb sub_col = as_rgb_mix(t->accent, t->brand, 0.55);

    for (int i = 0; i < 18; i++) {
        double fx = hash01((uint32_t) i, 1, 709) * w;
        double fy = hash01((uint32_t) i, 2, 709) * h;
        double fr = u * (0.025 + hash01((uint32_t) i, 3, 709) * 0.055);
        double frot = hash01((uint32_t) i, 4, 709) * M_PI;
        double falpha = (light ? 0.22 : 0.18) + 0.26 * hash01((uint32_t) i, 5, 709);
        draw_flake(cr, fx, fy, fr, frot, (i % 2 == 0) ? sub_col : hero_col, falpha, 0);
    }

    draw_flake(cr, hx, hy, u * 0.36, 0.22, hero_col, light ? 0.72 : 0.68, 1);

    for (int i = 0; i < 70; i++) {
        double sx = hash01((uint32_t) i, 1, 733) * w;
        double sy = hash01((uint32_t) i, 2, 733) * h;
        double sr = 0.8 + hash01((uint32_t) i, 3, 733) * 1.9;
        cairo_set_source_rgba(cr, hero_col.r, hero_col.g, hero_col.b,
                              (light ? 0.22 : 0.26) * hash01((uint32_t) i, 4, 733));
        cairo_arc(cr, sx, sy, sr, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }
}

static void
draw_pine(cairo_t* cr, double cx, double base_y, double height, double half_w) {
    int tiers = 3;
    for (int k = 0; k < tiers; k++) {
        double t0 = (double) k / (double) tiers;
        double top_y = base_y - height * (1.0 - t0 * 0.56);
        double bot_y = base_y - height * (0.48 - t0 * 0.24);
        double tw = half_w * (0.58 + t0 * 0.42);
        cairo_move_to(cr, cx, top_y);
        cairo_line_to(cr, cx + tw, bot_y);
        cairo_line_to(cr, cx - tw, bot_y);
        cairo_close_path(cr);
        cairo_fill(cr);
    }
}

static void
draw_forest(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_rgb sky_top = light ? as_rgb_mix(t->bg_canvas, t->accent_soft, 0.28)
                           : as_rgb_shade(t->bg_canvas, -0.02);
    as_rgb sky_bot = as_rgb_mix(t->bg_canvas, t->brand, light ? 0.22 : 0.26);

    cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, h * 0.72);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, sky_top.r, sky_top.g, sky_top.b);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, sky_bot.r, sky_bot.g, sky_bot.b);
    cairo_set_source(cr, sky);
    cairo_paint(cr);
    cairo_pattern_destroy(sky);

    double u = (double) (w < h ? w : h);
    double mx = w * 0.76, my = h * 0.24;
    draw_radial_glow(cr, mx, my, u * 0.44,
                     as_rgb_mix(sky_bot, light ? t->warning : t->fg_secondary, light ? 0.26 : 0.22),
                     sky_bot);
    as_rgb moon_col = as_rgb_mix(light ? t->bg_surface : t->fg_primary, t->warning, light ? 0.22 : 0.16);
    as_cairo_set_rgb(cr, moon_col);
    cairo_arc(cr, mx, my, u * 0.068, 0, 2.0 * M_PI);
    cairo_fill(cr);

    /* Distant bird silhouettes */
    as_cairo_set_rgb(cr, as_rgb_mix(sky_top, t->fg_secondary, light ? 0.35 : 0.42));
    cairo_set_line_width(cr, 1.25);
    static const double birds[3][3] = {{0.63, 0.20, 9.0}, {0.67, 0.23, 7.0}, {0.60, 0.25, 6.0}};
    for (int i = 0; i < 3; i++) {
        double bx = birds[i][0] * w, by = birds[i][1] * h, bs = birds[i][2];
        cairo_move_to(cr, bx - bs, by - bs * 0.25);
        cairo_curve_to(cr, bx - bs * 0.4, by - bs * 0.55, bx - bs * 0.15, by - bs * 0.1, bx, by);
        cairo_curve_to(cr, bx + bs * 0.15, by - bs * 0.1, bx + bs * 0.4, by - bs * 0.55, bx + bs, by - bs * 0.25);
        cairo_stroke(cr);
    }

    static const double layer_y[4] = {0.56, 0.66, 0.77, 0.90};
    static const double layer_h[4] = {0.11, 0.15, 0.20, 0.26};
    static const int layer_cnt[4] = {36, 28, 22, 16};
    for (int l = 0; l < 4; l++) {
        double k = (double) l / 3.0;
        as_rgb fill = light ? as_rgb_mix(t->bg_bar, (l < 2) ? t->brand : t->accent, 0.18 + 0.38 * k)
                            : as_rgb_mix(as_rgb_shade(t->bg_canvas, -0.03),
                                         (l < 2) ? t->brand : t->accent,
                                         0.38 * (1.0 - k * 0.72));
        as_cairo_set_rgb(cr, fill);

        cairo_new_path(cr);
        cairo_move_to(cr, 0, h);
        for (int i = 0; i <= 48; i++) {
            double uu = (double) i / 48.0;
            double gy = h * (layer_y[l] + 0.032 * sin(uu * M_PI * 2.2 + l * 1.35) +
                             0.015 * cos(uu * M_PI * 4.7 - l));
            cairo_line_to(cr, uu * w, gy);
        }
        cairo_line_to(cr, w, h);
        cairo_close_path(cr);
        cairo_fill(cr);

        for (int i = 0; i < layer_cnt[l]; i++) {
            double uu = ((double) i + 0.2 + 0.6 * hash01((uint32_t) i, (uint32_t) l, 809)) / (double) layer_cnt[l];
            double tx = uu * w;
            double gy = h * (layer_y[l] + 0.032 * sin(uu * M_PI * 2.2 + l * 1.35) +
                             0.015 * cos(uu * M_PI * 4.7 - l));
            double th = h * layer_h[l] * (0.68 + 0.56 * hash01((uint32_t) i, (uint32_t) l, 821));
            double tw = th * 0.23;
            draw_pine(cr, tx, gy + 8.0, th, tw);
        }

        if (l < 3) {
            cairo_pattern_t* mist = cairo_pattern_create_linear(0, h * (layer_y[l] - 0.06),
                                                                0, h * (layer_y[l] + 0.14));
            as_rgb mc = light ? t->bg_surface : as_rgb_mix(t->bg_canvas, t->brand, 0.20);
            cairo_pattern_add_color_stop_rgba(mist, 0.0, mc.r, mc.g, mc.b, 0.0);
            cairo_pattern_add_color_stop_rgba(mist, 0.55, mc.r, mc.g, mc.b, light ? 0.36 : 0.24);
            cairo_pattern_add_color_stop_rgba(mist, 1.0, mc.r, mc.g, mc.b, 0.0);
            cairo_rectangle(cr, 0, h * (layer_y[l] - 0.06), w, h * 0.20);
            cairo_set_source(cr, mist);
            cairo_fill(cr);
            cairo_pattern_destroy(mist);
        }
    }
}

static void
draw_cosmos_ring(cairo_t* cr, double px, double py, double pr, double tilt,
                 const as_theme* t, int light, int front_half) {
    cairo_save(cr);
    cairo_translate(cr, px, py);
    cairo_rotate(cr, tilt);
    cairo_scale(cr, 1.0, 0.26);

    double a0 = front_half ? 0.0 : M_PI;
    double a1 = front_half ? M_PI : 2.0 * M_PI;
    static const double r_mult[3] = {1.50, 1.82, 2.12};
    static const double r_width[3] = {10.0, 14.0, 5.0};
    for (int k = 0; k < 3; k++) {
        as_rgb rc = (k == 1) ? t->brand : t->accent;
        if (k == 2)
            rc = as_rgb_mix(rc, t->fg_secondary, 0.35);
        cairo_set_source_rgba(cr, rc.r, rc.g, rc.b,
                              (front_half ? 0.62 : 0.36) * (light ? 0.85 : 1.0) * (k == 2 ? 0.72 : 1.0));
        cairo_set_line_width(cr, r_width[k]);
        cairo_new_path(cr);
        cairo_arc(cr, 0, 0, pr * r_mult[k], a0, a1);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void
draw_cosmos(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_rgb bg = light ? t->bg_canvas : as_rgb_shade(t->bg_canvas, -0.02);
    as_cairo_set_rgb(cr, bg);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    double u = (double) (w < h ? w : h);
    double px = w * 0.68, py = h * 0.54;
    double pr = u * 0.24;

    draw_radial_glow(cr, px, py, pr * 3.0,
                     as_rgb_mix(bg, t->brand, light ? 0.22 : 0.26), bg);
    draw_radial_glow(cr, w * 0.20, h * 0.30, span * 0.42,
                     as_rgb_mix(bg, t->accent, light ? 0.14 : 0.16), bg);

    /* Starfield */
    as_rgb star_c = light ? t->border_strong : t->fg_secondary;
    for (int i = 0; i < 140; i++) {
        double sx = hash01((uint32_t) i, 1, 907) * w;
        double sy = hash01((uint32_t) i, 2, 907) * h;
        double sr = 0.6 + hash01((uint32_t) i, 3, 907) * 1.2;
        cairo_set_source_rgba(cr, star_c.r, star_c.g, star_c.b,
                              (light ? 0.30 : 0.28) + 0.48 * hash01((uint32_t) i, 4, 907));
        cairo_arc(cr, sx, sy, sr, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }

    /* Four-point star glints */
    static const double glints[5][2] = {{0.16, 0.22}, {0.34, 0.16}, {0.26, 0.72}, {0.88, 0.20}, {0.11, 0.54}};
    for (int i = 0; i < 5; i++) {
        double gx = glints[i][0] * w, gy = glints[i][1] * h, gs = 5.5 + (i % 3) * 2.5;
        cairo_set_source_rgba(cr, t->brand.r, t->brand.g, t->brand.b, light ? 0.55 : 0.75);
        cairo_move_to(cr, gx, gy - gs);
        cairo_line_to(cr, gx, gy + gs);
        cairo_move_to(cr, gx - gs, gy);
        cairo_line_to(cr, gx + gs, gy);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

    /* Wide subtle orbital paths */
    cairo_set_source_rgba(cr, t->border_subtle.r, t->border_subtle.g, t->border_subtle.b,
                          light ? 0.55 : 0.38);
    cairo_set_line_width(cr, 0.9);
    cairo_arc(cr, px, py, pr * 2.85, M_PI * 0.85, M_PI * 1.72);
    cairo_stroke(cr);
    cairo_arc(cr, px, py, pr * 3.55, M_PI * 0.96, M_PI * 1.56);
    cairo_stroke(cr);

    /* Small orbiting moon */
    double sat_a = M_PI * 1.18;
    double sat_x = px + cos(sat_a) * pr * 2.85;
    double sat_y = py + sin(sat_a) * pr * 2.85;
    as_cairo_set_rgb(cr, as_rgb_mix(t->brand, t->fg_secondary, 0.45));
    cairo_arc(cr, sat_x, sat_y, u * 0.018, 0, 2.0 * M_PI);
    cairo_fill(cr);

    /* Back ring arc */
    draw_cosmos_ring(cr, px, py, pr, -0.32, t, light, 0);

    /* Planet body */
    cairo_save(cr);
    cairo_arc(cr, px, py, pr, 0, 2.0 * M_PI);
    cairo_clip(cr);

    as_rgb p_lit = as_rgb_mix(t->brand, light ? t->bg_surface : t->fg_secondary, light ? 0.32 : 0.28);
    as_rgb p_mid = as_rgb_mix(t->bg_elevated, t->accent, 0.55);
    as_rgb p_shd = light ? as_rgb_mix(t->bg_bar, t->accent, 0.35) : as_rgb_shade(t->bg_canvas, -0.04);
    cairo_pattern_t* pp = cairo_pattern_create_radial(px - pr * 0.42, py - pr * 0.38, pr * 0.12,
                                                      px, py, pr * 1.08);
    cairo_pattern_add_color_stop_rgb(pp, 0.0, p_lit.r, p_lit.g, p_lit.b);
    cairo_pattern_add_color_stop_rgb(pp, 0.52, p_mid.r, p_mid.g, p_mid.b);
    cairo_pattern_add_color_stop_rgb(pp, 1.0, p_shd.r, p_shd.g, p_shd.b);
    cairo_set_source(cr, pp);
    cairo_paint(cr);
    cairo_pattern_destroy(pp);

    /* Atmospheric curved bands */
    cairo_translate(cr, px, py);
    cairo_rotate(cr, -0.32);
    for (int b = -2; b <= 2; b++) {
        cairo_set_source_rgba(cr, p_lit.r, p_lit.g, p_lit.b, (b == 0) ? 0.16 : 0.09);
        cairo_rectangle(cr, -pr * 1.2, b * pr * 0.28 - pr * 0.06, pr * 2.4, pr * 0.11);
        cairo_fill(cr);
    }
    cairo_restore(cr);

    /* Subtle rim highlight */
    cairo_set_source_rgba(cr, p_lit.r, p_lit.g, p_lit.b, light ? 0.45 : 0.50);
    cairo_set_line_width(cr, 1.4);
    cairo_arc(cr, px, py, pr, M_PI * 0.85, M_PI * 1.75);
    cairo_stroke(cr);

    /* Front ring arc */
    draw_cosmos_ring(cr, px, py, pr, -0.32, t, light, 1);
}

static void
draw_skyline(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    double hy = h * 0.74;

    as_rgb sky_top = light ? as_rgb_mix(t->bg_canvas, t->accent_soft, 0.24)
                           : as_rgb_shade(t->bg_canvas, -0.02);
    as_rgb sky_bot = as_rgb_mix(t->bg_canvas, t->accent, light ? 0.20 : 0.28);
    cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, hy);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, sky_top.r, sky_top.g, sky_top.b);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, sky_bot.r, sky_bot.g, sky_bot.b);
    cairo_rectangle(cr, 0, 0, w, hy);
    cairo_set_source(cr, sky);
    cairo_fill(cr);
    cairo_pattern_destroy(sky);

    draw_radial_glow(cr, w * 0.52, hy, (w > h ? w : h) * 0.46,
                     as_rgb_mix(sky_bot, t->brand, light ? 0.26 : 0.30), sky_bot);

    as_rgb star_c = light ? t->border_strong : t->fg_secondary;
    cairo_set_source_rgba(cr, star_c.r, star_c.g, star_c.b, light ? 0.25 : 0.38);
    for (int i = 0; i < 48; i++) {
        double sx = hash01((uint32_t) i, 1, 953) * w;
        double sy = hash01((uint32_t) i, 2, 953) * hy * 0.62;
        cairo_arc(cr, sx, sy, 0.8 + hash01((uint32_t) i, 3, 953) * 0.8, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }

    /* 3 depth layers of buildings */
    for (int l = 0; l < 3; l++) {
        double k = (double) l / 2.0;
        as_rgb bcol = light ? as_rgb_mix(t->bg_bar, t->accent, 0.14 + 0.30 * k)
                            : as_rgb_mix(t->bg_surface, t->bg_canvas, 0.28 + 0.58 * k);
        double x = -8.0;
        int idx = 0;
        while (x < w + 20.0) {
            double bw = 26.0 + hash01((uint32_t) idx, (uint32_t) l, 971) * (46.0 + l * 10.0);
            double bh = h * (0.09 + (0.14 + l * 0.08) * hash01((uint32_t) idx, (uint32_t) l, 983));
            double by = hy - bh;

            as_cairo_set_rgb(cr, bcol);
            cairo_rectangle(cr, x, by, bw - 2.0, bh);
            cairo_fill(cr);

            /* Stepped crown or spire on taller towers */
            if (hash01((uint32_t) idx, (uint32_t) l, 991) > 0.68) {
                double cw = (bw - 2.0) * 0.56;
                double ch = 12.0 + hash01((uint32_t) idx, (uint32_t) l, 997) * 18.0;
                cairo_rectangle(cr, x + ((bw - 2.0) - cw) * 0.5, by - ch, cw, ch);
                cairo_fill(cr);
                if (hash01((uint32_t) idx, (uint32_t) l, 1009) > 0.52) {
                    double spx = x + (bw - 2.0) * 0.5;
                    cairo_set_line_width(cr, 1.0);
                    cairo_move_to(cr, spx, by - ch);
                    cairo_line_to(cr, spx, by - ch - 18.0);
                    cairo_stroke(cr);
                }
            }

            /* Sparse lit windows on middle and front layers */
            if (l >= 1) {
                as_rgb wcol = (idx % 3 == 0) ? t->warning : t->brand;
                for (double wy = by + 10.0; wy < hy - 12.0; wy += 10.0) {
                    for (double wx = x + 6.0; wx < x + bw - 10.0; wx += 8.0) {
                        if (hash01((uint32_t) ((int) wx + idx * 7), (uint32_t) (int) wy, 1021) > 0.80) {
                            cairo_set_source_rgba(cr, wcol.r, wcol.g, wcol.b,
                                                  light ? 0.55 : (0.35 + 0.35 * k));
                            cairo_rectangle(cr, wx, wy, 2.5, 3.5);
                            cairo_fill(cr);
                        }
                    }
                }
            }

            x += bw;
            idx++;
        }
    }

    /* Water surface and shimmer reflections */
    as_rgb w_top = as_rgb_mix(t->bg_canvas, t->accent, light ? 0.16 : 0.22);
    as_rgb w_bot = light ? t->bg_bar : as_rgb_shade(t->bg_canvas, -0.03);
    cairo_pattern_t* wat = cairo_pattern_create_linear(0, hy, 0, h);
    cairo_pattern_add_color_stop_rgb(wat, 0.0, w_top.r, w_top.g, w_top.b);
    cairo_pattern_add_color_stop_rgb(wat, 1.0, w_bot.r, w_bot.g, w_bot.b);
    cairo_rectangle(cr, 0, hy, w, h - hy);
    cairo_set_source(cr, wat);
    cairo_fill(cr);
    cairo_pattern_destroy(wat);

    for (int i = 0; i < 42; i++) {
        double ry = hy + 6.0 + hash01((uint32_t) i, 1, 1039) * (h - hy - 10.0);
        double rx = hash01((uint32_t) i, 2, 1039) * w;
        double rw = 14.0 + hash01((uint32_t) i, 3, 1039) * 58.0;
        as_rgb rc = (i % 4 == 0) ? t->warning : t->brand;
        cairo_set_source_rgba(cr, rc.r, rc.g, rc.b, light ? 0.26 : 0.22);
        cairo_rectangle(cr, rx - rw * 0.5, ry, rw, 1.2);
        cairo_fill(cr);
    }

    as_cairo_set_rgb(cr, as_rgb_mix(t->accent, t->brand, 0.5));
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 0, hy + 0.5);
    cairo_line_to(cr, w, hy + 0.5);
    cairo_stroke(cr);
}

static void
draw_zen(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    double lake_y = h * 0.68;

    as_rgb sky_top = light ? as_rgb_mix(t->bg_canvas, t->bg_surface, 0.35)
                           : t->bg_canvas;
    as_rgb sky_bot = as_rgb_mix(t->bg_canvas, t->brand, light ? 0.14 : 0.18);
    cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, lake_y);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, sky_top.r, sky_top.g, sky_top.b);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, sky_bot.r, sky_bot.g, sky_bot.b);
    cairo_rectangle(cr, 0, 0, w, lake_y);
    cairo_set_source(cr, sky);
    cairo_fill(cr);
    cairo_pattern_destroy(sky);

    double u = (double) (w < h ? w : h);
    double mx = w * 0.27, my = h * 0.29;
    draw_radial_glow(cr, mx, my, u * 0.42,
                     as_rgb_mix(sky_bot, light ? t->warning : t->fg_primary, light ? 0.18 : 0.16),
                     sky_bot);
    as_rgb moon_c = light ? as_rgb_mix(t->bg_surface, t->warning, 0.28)
                          : as_rgb_mix(t->fg_primary, t->bg_canvas, 0.14);
    as_cairo_set_rgb(cr, moon_c);
    cairo_arc(cr, mx, my, u * 0.105, 0, 2.0 * M_PI);
    cairo_fill(cr);

    /* Two misty distant ink mountains */
    for (int l = 0; l < 2; l++) {
        as_rgb mcol = as_rgb_mix(t->bg_canvas, light ? t->border_strong : t->accent,
                                 (l == 0) ? (light ? 0.22 : 0.20) : (light ? 0.34 : 0.30));
        as_cairo_set_rgb(cr, mcol);
        cairo_new_path(cr);
        cairo_move_to(cr, 0, lake_y);
        for (int i = 0; i <= 64; i++) {
            double uu = (double) i / 64.0;
            double my_p = lake_y - h * ((l == 0 ? 0.18 : 0.11) +
                                        (l == 0 ? 0.11 : 0.08) * sin(uu * M_PI * 2.1 + l * 1.9) +
                                        0.04 * cos(uu * M_PI * 4.8 + l));
            cairo_line_to(cr, uu * w, my_p);
        }
        cairo_line_to(cr, w, lake_y);
        cairo_close_path(cr);
        cairo_fill(cr);
    }

    /* Calm ink lake */
    as_rgb l_top = as_rgb_mix(t->bg_canvas, t->brand, light ? 0.16 : 0.18);
    as_rgb l_bot = light ? t->bg_bar : as_rgb_shade(t->bg_canvas, -0.02);
    cairo_pattern_t* lak = cairo_pattern_create_linear(0, lake_y, 0, h);
    cairo_pattern_add_color_stop_rgb(lak, 0.0, l_top.r, l_top.g, l_top.b);
    cairo_pattern_add_color_stop_rgb(lak, 1.0, l_bot.r, l_bot.g, l_bot.b);
    cairo_rectangle(cr, 0, lake_y, w, h - lake_y);
    cairo_set_source(cr, lak);
    cairo_fill(cr);
    cairo_pattern_destroy(lak);

    /* Subtle horizontal moon shimmer and ripples */
    for (int i = 0; i < 14; i++) {
        double ry = lake_y + 10.0 + i * (h - lake_y - 16.0) / 14.0;
        double rw = u * (0.20 - (double) i * 0.009) * (0.65 + 0.55 * hash01((uint32_t) i, 1, 1087));
        cairo_set_source_rgba(cr, moon_c.r, moon_c.g, moon_c.b,
                              (light ? 0.34 : 0.22) * (1.0 - (double) i / 16.0));
        cairo_rectangle(cr, mx - rw * 0.5, ry, rw, 1.4);
        cairo_fill(cr);
    }

    /* Foreground ink silhouette color */
    as_rgb ink = light ? as_rgb_mix(t->fg_primary, t->bg_canvas, 0.18)
                       : as_rgb_shade(t->bg_canvas, -0.045);
    as_cairo_set_rgb(cr, ink);

    /* Rocky promontory on right */
    cairo_new_path(cr);
    cairo_move_to(cr, w * 0.54, h);
    cairo_curve_to(cr, w * 0.62, lake_y - h * 0.02, w * 0.72, lake_y - h * 0.07, w * 0.84, lake_y - h * 0.06);
    cairo_curve_to(cr, w * 0.92, lake_y - h * 0.05, w * 0.97, lake_y - h * 0.09, w, lake_y - h * 0.10);
    cairo_line_to(cr, w, h);
    cairo_close_path(cr);
    cairo_fill(cr);

    /* Minimalist leaning pine silhouette */
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, u * 0.018);
    cairo_move_to(cr, w * 0.84, lake_y - h * 0.05);
    cairo_curve_to(cr, w * 0.82, lake_y - h * 0.22, w * 0.74, lake_y - h * 0.30, w * 0.66, lake_y - h * 0.35);
    cairo_stroke(cr);

    cairo_set_line_width(cr, u * 0.010);
    cairo_move_to(cr, w * 0.77, lake_y - h * 0.25);
    cairo_curve_to(cr, w * 0.82, lake_y - h * 0.28, w * 0.88, lake_y - h * 0.29, w * 0.92, lake_y - h * 0.27);
    cairo_stroke(cr);

    cairo_set_line_width(cr, u * 0.008);
    cairo_move_to(cr, w * 0.75, lake_y - h * 0.27);
    cairo_curve_to(cr, w * 0.77, lake_y - h * 0.34, w * 0.79, lake_y - h * 0.40, w * 0.81, lake_y - h * 0.43);
    cairo_move_to(cr, w * 0.77, lake_y - h * 0.34);
    cairo_line_to(cr, w * 0.73, lake_y - h * 0.39);
    cairo_move_to(cr, w * 0.87, lake_y - h * 0.28);
    cairo_line_to(cr, w * 0.90, lake_y - h * 0.37);
    cairo_stroke(cr);

    /* Layered ink needle pads */
    static const double pads[5][4] = {
        {0.66, 0.33, 0.11, 0.032},
        {0.73, 0.29, 0.095, 0.028},
        {0.81, 0.25, 0.10, 0.030},
        {0.90, 0.31, 0.085, 0.026},
        {0.71, 0.38, 0.075, 0.022},
    };
    for (int i = 0; i < 5; i++) {
        cairo_save(cr);
        cairo_translate(cr, pads[i][0] * w, pads[i][1] * h);
        cairo_scale(cr, pads[i][2] * w * 0.5, pads[i][3] * h * 0.5);
        cairo_arc(cr, 0, 0, 1.0, 0, 2.0 * M_PI);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    /* Small minimalist torii gate silhouette */
    double gx = w * 0.72, gy = lake_y - h * 0.055;
    double gh = u * 0.085, gw = u * 0.068;
    cairo_set_line_width(cr, 3.0);
    cairo_move_to(cr, gx - gw * 0.36, gy);
    cairo_line_to(cr, gx - gw * 0.32, gy - gh);
    cairo_move_to(cr, gx + gw * 0.36, gy);
    cairo_line_to(cr, gx + gw * 0.32, gy - gh);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 4.0);
    cairo_move_to(cr, gx - gw * 0.58, gy - gh * 0.96);
    cairo_curve_to(cr, gx, gy - gh * 0.88, gx, gy - gh * 0.88, gx + gw * 0.58, gy - gh * 0.96);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 2.4);
    cairo_move_to(cr, gx - gw * 0.48, gy - gh * 0.72);
    cairo_line_to(cr, gx + gw * 0.48, gy - gh * 0.72);
    cairo_stroke(cr);
}

static void
draw_rings(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    double cx1 = w * 0.63, cy1 = h * 0.46;
    double cx2 = w * 0.24, cy2 = h * 0.68;

    draw_radial_glow(cr, cx1, cy1, span * 0.48,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.14 : 0.18), t->bg_canvas);
    draw_radial_glow(cr, cx2, cy2, span * 0.32,
                     as_rgb_mix(t->bg_canvas, t->brand, light ? 0.12 : 0.15), t->bg_canvas);

    as_rgb fine = as_rgb_mix(t->bg_canvas, t->border_subtle, light ? 0.85 : 0.68);
    double step1 = span * 0.030;
    for (int i = 1; i <= 24; i++) {
        double r = i * step1;
        as_cairo_set_rgb(cr, fine);
        cairo_set_line_width(cr, (i % 4 == 0) ? 1.1 : 0.75);
        cairo_arc(cr, cx1, cy1, r, 0, 2.0 * M_PI);
        cairo_stroke(cr);

        if (i % 3 == 0) {
            as_rgb arc_col = (i % 6 == 0) ? t->accent : t->brand;
            double a0 = (double) i * 0.73;
            double a1 = a0 + M_PI * (0.42 + 0.18 * sin((double) i));
            cairo_set_source_rgba(cr, arc_col.r, arc_col.g, arc_col.b, light ? 0.62 : 0.58);
            cairo_set_line_width(cr, 1.8);
            cairo_arc(cr, cx1, cy1, r, a0, a1);
            cairo_stroke(cr);
        }
    }

    double step2 = span * 0.026;
    for (int i = 1; i <= 10; i++) {
        double r = i * step2;
        double fade = 1.0 - (double) i / 12.0;
        cairo_set_source_rgba(cr, t->border_strong.r, t->border_strong.g, t->border_strong.b,
                              (light ? 0.28 : 0.22) * fade);
        cairo_set_line_width(cr, 0.8);
        cairo_arc(cr, cx2, cy2, r, 0, 2.0 * M_PI);
        cairo_stroke(cr);
    }

    as_cairo_set_rgb(cr, t->accent);
    cairo_arc(cr, cx1, cy1, 4.0, 0, 2.0 * M_PI);
    cairo_fill(cr);
    as_cairo_set_rgb(cr, t->brand);
    cairo_arc(cr, cx2, cy2, 2.8, 0, 2.0 * M_PI);
    cairo_fill(cr);
}

static void
draw_prism_poly(cairo_t* cr, const double pts[][2], int n,
                as_rgb c0, as_rgb c1, double alpha, as_rgb edge, double edge_alpha) {
    double min_x = pts[0][0], max_x = pts[0][0];
    double min_y = pts[0][1], max_y = pts[0][1];
    for (int i = 1; i < n; i++) {
        if (pts[i][0] < min_x) min_x = pts[i][0];
        if (pts[i][0] > max_x) max_x = pts[i][0];
        if (pts[i][1] < min_y) min_y = pts[i][1];
        if (pts[i][1] > max_y) max_y = pts[i][1];
    }

    cairo_pattern_t* pat = cairo_pattern_create_linear(min_x, min_y, max_x, max_y);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, c0.r, c0.g, c0.b, alpha);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, c1.r, c1.g, c1.b, alpha * 0.12);

    cairo_new_path(cr);
    cairo_move_to(cr, pts[0][0], pts[0][1]);
    for (int i = 1; i < n; i++)
        cairo_line_to(cr, pts[i][0], pts[i][1]);
    cairo_close_path(cr);
    cairo_set_source(cr, pat);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(pat);

    cairo_set_source_rgba(cr, edge.r, edge.g, edge.b, edge_alpha);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

static void
draw_prism(cairo_t* cr, int w, int h, const as_theme* t) {
    int light = theme_is_light(t);
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    draw_radial_glow(cr, w * 0.42, h * 0.40, span * 0.62,
                     as_rgb_mix(t->bg_canvas, t->accent, light ? 0.15 : 0.22), t->bg_canvas);

    as_rgb spec = light ? t->bg_surface : t->fg_secondary;
    double a_base = light ? 0.30 : 0.34;

    const double p1[4][2] = {{-0.05 * w, 0.18 * h}, {0.46 * w, -0.08 * h}, {0.64 * w, 0.72 * h}, {0.06 * w, 1.05 * h}};
    const double p2[4][2] = {{0.24 * w, -0.06 * h}, {0.82 * w, 0.12 * h}, {0.56 * w, 1.08 * h}, {0.10 * w, 0.80 * h}};
    const double p3[3][2] = {{0.44 * w, 0.04 * h}, {1.06 * w, -0.06 * h}, {0.88 * w, 1.04 * h}};
    const double p4[3][2] = {{0.02 * w, 0.62 * h}, {0.58 * w, 0.24 * h}, {0.48 * w, 1.06 * h}};
    const double p5[4][2] = {{0.34 * w, 0.42 * h}, {0.96 * w, 0.28 * h}, {1.06 * w, 0.88 * h}, {0.54 * w, 1.06 * h}};

    draw_prism_poly(cr, p1, 4, t->accent, t->bg_elevated, a_base, spec, light ? 0.55 : 0.18);
    draw_prism_poly(cr, p2, 4, t->brand, t->accent_soft, a_base * 0.92, spec, light ? 0.55 : 0.20);
    draw_prism_poly(cr, p3, 3, t->bg_elevated, t->accent, a_base * 0.85, t->brand, light ? 0.40 : 0.28);
    draw_prism_poly(cr, p4, 3, t->brand, t->bg_canvas, a_base * 0.88, spec, light ? 0.60 : 0.22);
    draw_prism_poly(cr, p5, 4, t->accent, t->brand, a_base * 0.72, spec, light ? 0.50 : 0.24);
}

const char*
as_wp_preset_name(as_wp_preset preset) {
    if (preset < 0 || preset >= AS_WP_COUNT)
        return preset_names[AS_WP_PEAKS];
    return preset_names[preset];
}

int as_wp_preset_from_name(const char* name) {
    if (!name || !name[0])
        return -1;
    for (int i = 0; i < AS_WP_COUNT; i++) {
        if (strcmp(name, preset_names[i]) == 0)
            return i;
    }
    return -1;
}

void as_wp_draw_builtin(cairo_t* cr, int w, int h, const as_theme* t, as_wp_preset preset) {
    switch (preset) {
    case AS_WP_WAVES:
        draw_waves(cr, w, h, t);
        break;
    case AS_WP_TOPO:
        draw_topo(cr, w, h, t);
        break;
    case AS_WP_LOWPOLY:
        draw_lowpoly(cr, w, h, t);
        break;
    case AS_WP_ISOMETRIC:
        draw_isometric(cr, w, h, t);
        break;
    case AS_WP_HORIZON:
        draw_horizon(cr, w, h, t);
        break;
    case AS_WP_AURORA:
        draw_aurora(cr, w, h, t);
        break;
    case AS_WP_FLOW:
        draw_flow(cr, w, h, t);
        break;
    case AS_WP_SILK:
        draw_silk(cr, w, h, t);
        break;
    case AS_WP_DUNES:
        draw_dunes(cr, w, h, t);
        break;
    case AS_WP_RINGS:
        draw_rings(cr, w, h, t);
        break;
    case AS_WP_PRISM:
        draw_prism(cr, w, h, t);
        break;
    case AS_WP_CRYSTALS:
        draw_crystals(cr, w, h, t);
        break;
    case AS_WP_SNOWFLAKE:
        draw_snowflake(cr, w, h, t);
        break;
    case AS_WP_FOREST:
        draw_forest(cr, w, h, t);
        break;
    case AS_WP_COSMOS:
        draw_cosmos(cr, w, h, t);
        break;
    case AS_WP_SKYLINE:
        draw_skyline(cr, w, h, t);
        break;
    case AS_WP_ZEN:
        draw_zen(cr, w, h, t);
        break;
    case AS_WP_PEAKS:
    default:
        draw_peaks(cr, w, h, t);
        break;
    }
}
