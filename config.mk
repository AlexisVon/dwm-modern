# dwm-modern unified build configuration

VERSION      = 0.2.0
DWM_VERSION  = 6.8-modern
ST_VERSION   = 0.9.3-modern

PREFIX      ?= /usr/local
BINDIR      ?= $(PREFIX)/bin
MANPREFIX   ?= $(PREFIX)/share/man

CC          ?= cc
AR          ?= ar
PKG_CONFIG  ?= pkg-config

# Common C11 flags
BASE_CPPFLAGS = -D_POSIX_C_SOURCE=200809L -Isrc $(CPPFLAGS)
BASE_CFLAGS   = -std=c11 -MMD -MP -O2 -Wall -Wextra -Wno-unused-parameter $(CFLAGS)
BASE_LDFLAGS  = $(LDFLAGS)

# Per-component flags via pkg-config
X11_CFLAGS        := $(shell $(PKG_CONFIG) --cflags x11)
X11_LIBS          := $(shell $(PKG_CONFIG) --libs x11)
XINERAMA_CFLAGS   := $(shell $(PKG_CONFIG) --cflags xinerama) -DXINERAMA
XINERAMA_LIBS     := $(shell $(PKG_CONFIG) --libs xinerama)
XCURSOR_CFLAGS    := $(shell $(PKG_CONFIG) --cflags xcursor)
XCURSOR_LIBS      := $(shell $(PKG_CONFIG) --libs xcursor)
ST_PKG_CFLAGS     := $(shell $(PKG_CONFIG) --cflags x11 xft fontconfig freetype2)
ST_PKG_LIBS       := $(shell $(PKG_CONFIG) --libs x11 xft fontconfig freetype2) -lm -lrt -lutil

DWM_CFLAGS        = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(X11_CFLAGS) $(XINERAMA_CFLAGS) $(XCURSOR_CFLAGS) \
                    -D_DEFAULT_SOURCE -DVERSION=\"$(DWM_VERSION)\"
DWM_LIBS          = $(X11_LIBS) $(XINERAMA_LIBS) $(XCURSOR_LIBS)

CORE_PKG_CFLAGS   := $(shell $(PKG_CONFIG) --cflags x11 xext dbus-1)
CORE_PKG_LIBS     := $(shell $(PKG_CONFIG) --libs x11 xext dbus-1)
CORE_CFLAGS       = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(CORE_PKG_CFLAGS) -D_DEFAULT_SOURCE
CORE_LIBS         = $(CORE_PKG_LIBS)

CTL_CFLAGS        = $(BASE_CFLAGS) $(BASE_CPPFLAGS)
CTL_LIBS          =

CLIP_PKG_CFLAGS   := $(shell $(PKG_CONFIG) --cflags x11 xfixes xext xrandr libpng)
CLIP_PKG_LIBS     := $(shell $(PKG_CONFIG) --libs x11 xfixes xext xrandr libpng)
CLIP_CFLAGS       = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(CLIP_PKG_CFLAGS) -D_DEFAULT_SOURCE
CLIP_LIBS         = $(CLIP_PKG_LIBS)

UI_PKG_CFLAGS     := $(shell $(PKG_CONFIG) --cflags x11 xext cairo pangocairo)
UI_CFLAGS         = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(UI_PKG_CFLAGS) -D_DEFAULT_SOURCE

SHELL_PKG_CFLAGS  := $(shell $(PKG_CONFIG) --cflags x11 xext cairo pangocairo dbus-1)
SHELL_PKG_LIBS    := $(shell $(PKG_CONFIG) --libs x11 xext cairo pangocairo dbus-1) -lm -lpthread
SHELL_CFLAGS      = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(SHELL_PKG_CFLAGS) -D_GNU_SOURCE
SHELL_LIBS        = $(SHELL_PKG_LIBS)

SETTINGS_PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags x11 xext cairo pangocairo dbus-1)
SETTINGS_PKG_LIBS   := $(shell $(PKG_CONFIG) --libs x11 xext cairo pangocairo dbus-1) -lm
SETTINGS_CFLAGS     = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(SETTINGS_PKG_CFLAGS) -D_DEFAULT_SOURCE
SETTINGS_LIBS       = $(SETTINGS_PKG_LIBS)

LOCK_PKG_CFLAGS   := $(shell $(PKG_CONFIG) --cflags x11 xrandr xext cairo pangocairo pam)
LOCK_PKG_LIBS     := $(shell $(PKG_CONFIG) --libs x11 xrandr xext cairo pangocairo pam) -lm
LOCK_CFLAGS       = $(BASE_CFLAGS) $(BASE_CPPFLAGS) $(LOCK_PKG_CFLAGS) -D_DEFAULT_SOURCE
LOCK_LIBS         = $(LOCK_PKG_LIBS)

ST_CFLAGS         = -std=c11 -MMD -MP -O2 -Wall -Wno-deprecated-declarations \
                    -D_XOPEN_SOURCE=700 -D_DEFAULT_SOURCE -DVERSION=\"$(ST_VERSION)\" \
                    -Isrc $(ST_PKG_CFLAGS) $(CPPFLAGS) $(CFLAGS)
ST_LIBS           = $(ST_PKG_LIBS)

COMMON_CFLAGS     = $(BASE_CFLAGS) $(BASE_CPPFLAGS)
