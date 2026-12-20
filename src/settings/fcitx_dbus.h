#ifndef DWM_SETTINGS_FCITX_DBUS_H
#define DWM_SETTINGS_FCITX_DBUS_H

#define FCITX_MAX_ENABLED 16
#define FCITX_MAX_AVAIL 64

typedef struct {
    char name[64];
    char layout[32];
} FcitxImItem;

typedef struct {
    char name[64];
    char label[64];
} FcitxAvailIm;

typedef struct {
    int connected;
    char group[64];
    char default_layout[32];
    FcitxImItem enabled[FCITX_MAX_ENABLED];
    int nenabled;
    FcitxAvailIm avail[FCITX_MAX_AVAIL];
    int navail;
    int page_size;
    char prev_page[32];
    char next_page[32];
} FcitxState;

int fcitx_dbus_load(FcitxState* st);
int fcitx_dbus_set_group_ims(const FcitxState* st);
int fcitx_dbus_set_global(int page_size, const char* prev_page, const char* next_page);

#endif
