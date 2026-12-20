#ifndef ASUCKLESS_SHELL_PAGE_H
#define ASUCKLESS_SHELL_PAGE_H

#include "shell/shell.h"
#include "ui/surface.h"

#define PAGE_HDR_H 28

typedef struct {
    const char* id;
    const char* title;
    int w;
    int h;
    void (*on_open)(AshellCtx* ctx);
    void (*on_close)(AshellCtx* ctx);
    void (*on_render_header)(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                             int w, int hdr_h);
    void (*on_header_click)(AshellCtx* ctx, int x, int y, unsigned int btn);
    void (*on_render)(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                      int x, int y, int w, int h);
    void (*on_click)(AshellCtx* ctx, int x, int y, unsigned int btn);
    void (*on_key)(AshellCtx* ctx, XKeyEvent* kev);
    void (*on_tick)(AshellCtx* ctx, uint64_t now);
} ShellPageDef;

void page_init(AshellCtx* ctx);
int page_register(const ShellPageDef* def);
int page_open(AshellCtx* ctx, const char* id);
void page_toggle(AshellCtx* ctx, const char* id);
void page_close(AshellCtx* ctx);
int page_is_open(const char* id);
int page_is_any_open(void);
void page_mark_dirty(AshellCtx* ctx);
int page_handle_xevent(AshellCtx* ctx, XEvent* ev);
void page_tick(AshellCtx* ctx, uint64_t now);
void page_render(AshellCtx* ctx);
void page_destroy(AshellCtx* ctx);

#endif
