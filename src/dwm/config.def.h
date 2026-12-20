/* See LICENSE.dwm file for copyright and license details. */

/* appearance */
static const unsigned int default_borderpx = 1;
static const unsigned int default_gappx = 0;
static const unsigned int snap = 32;
static const char default_border_norm[] = "#2B2F3A";
static const char default_border_sel[] = "#3B82F6";

/* tagging & layout defaults */
static const int default_tagcount = 1;
static const float default_mfact = 0.55f;
static const int default_nmaster = 1;
static const int resizehints = 0;
static const int lockfullscreen = 1;
static const int refreshrate = 120;
static const int default_pin_above_fs = 0;
static const int default_master_right = 0;

/* window rules: class, instance, title, tags mask, isfloating, isabove, ignorehints, monitor */
static const Rule rules[] = {
    {"dwm-clip-pin", NULL, NULL, ~0U, 1, 1, 0, -1},
    {"xfreerdp", NULL, NULL, 0, 0, 0, 1, -1},
    {"FreeRDP", NULL, NULL, 0, 0, 0, 1, -1},
};

/* default mouse bindings on client windows (hot-rebindable via dwm.sock) */
static const BtnBind default_buttons[] = {
    {Mod4Mask, Button1, BtnMove},
    {Mod4Mask, Button2, BtnToggleFloat},
    {Mod4Mask, Button3, BtnResize},
};
