# dwm-modern top-level non-recursive Makefile

include config.mk

BUILD_DIR    = build
OBJ_DIR      = $(BUILD_DIR)/obj
LIB_DIR      = $(BUILD_DIR)/lib
BIN_DIR      = $(BUILD_DIR)/bin

# libdwmcommon.a
COMMON_SRC   = src/common/util.c src/common/ipc.c src/common/cfg.c src/common/eval.c
COMMON_OBJ   = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(COMMON_SRC))
LIBCOMMON    = $(LIB_DIR)/libdwmcommon.a

# libdwmui.a (0-Alpha Cairo/Pango)
UI_SRC       = src/ui/theme.c src/ui/surface.c src/ui/widget.c src/ui/wallpaper_art.c
UI_OBJ       = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(UI_SRC))
LIBUI        = $(LIB_DIR)/libdwmui.a

# dwm-modern (Layer 0 microkernel)
DWM_SRC      = src/dwm/dwm.c src/dwm/util.c
DWM_OBJ      = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(DWM_SRC))
BIN_DWM      = $(BIN_DIR)/dwm-modern

# dwm-core + dwm-ctl (Layer 1 headless session hub)
CORE_SRC     = src/core/core.c
CORE_OBJ     = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(CORE_SRC))
BIN_CORE     = $(BIN_DIR)/dwm-core

CTL_SRC      = src/core/ctl.c
CTL_OBJ      = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(CTL_SRC))
BIN_CTL      = $(BIN_DIR)/dwm-ctl

# dwm-clip (Layer 2 RAM clipboard + shot + pin)
CLIP_SRC     = src/clip/main.c src/clip/daemon.c src/clip/cli.c \
               src/clip/png_io.c src/clip/shot.c src/clip/pin.c
CLIP_OBJ     = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(CLIP_SRC))
BIN_CLIP     = $(BIN_DIR)/dwm-clip

# dwm-shell (Layer 2 unified 0-Alpha visual shell)
SHELL_SRC    = src/shell/main.c src/shell/wallpaper.c src/shell/bar.c \
               src/shell/tray.c src/shell/notify.c src/shell/ime.c \
               src/shell/menu.c src/shell/sysmon.c src/shell/page.c \
               src/shell/calendar.c src/shell/reminder.c src/shell/switcher.c \
               src/shell/script_popup.c
SHELL_OBJ    = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SHELL_SRC))
BIN_SHELL    = $(BIN_DIR)/dwm-shell

# dwm-settings (Layer 2 on-demand 7-group settings panel)
SETTINGS_SRC = src/settings/settings.c src/settings/fcitx_dbus.c
SETTINGS_OBJ = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SETTINGS_SRC))
BIN_SETTINGS = $(BIN_DIR)/dwm-settings

# dwm-lock (Layer 2 on-demand native PAM locker)
LOCK_SRC     = src/lock/lock.c
LOCK_OBJ     = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(LOCK_SRC))
BIN_LOCK     = $(BIN_DIR)/dwm-lock

# dwm-st (terminal)
ST_SRC       = src/st/st.c src/st/x.c
ST_OBJ       = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(ST_SRC))
BIN_ST       = $(BIN_DIR)/dwm-st

ALL_BINS     = $(BIN_DWM) $(BIN_CORE) $(BIN_CTL) $(BIN_CLIP) $(BIN_SHELL) $(BIN_SETTINGS) $(BIN_LOCK) $(BIN_ST)
ALL_OBJS     = $(COMMON_OBJ) $(UI_OBJ) $(DWM_OBJ) $(CORE_OBJ) $(CTL_OBJ) $(CLIP_OBJ) $(SHELL_OBJ) $(SETTINGS_OBJ) $(LOCK_OBJ) $(ST_OBJ)
ALL_DEPS     = $(ALL_OBJS:.o=.d)

.PHONY: all clean test install uninstall dwm-modern dwm-core dwm-ctl dwm-clip dwm-shell dwm-settings dwm-lock dwm-st common ui

all: $(ALL_BINS)

common: $(LIBCOMMON)
ui: $(LIBUI)
dwm-modern: $(BIN_DWM)
dwm-core: $(BIN_CORE)
dwm-ctl: $(BIN_CTL)
dwm-clip: $(BIN_CLIP)
dwm-shell: $(BIN_SHELL)
dwm-settings: $(BIN_SETTINGS)
dwm-lock: $(BIN_LOCK)
dwm-st: $(BIN_ST)

$(LIBCOMMON): $(COMMON_OBJ)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(OBJ_DIR)/common/%.o: src/common/%.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(COMMON_CFLAGS) -c $< -o $@

$(LIBUI): $(UI_OBJ)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(OBJ_DIR)/ui/%.o: src/ui/%.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(UI_CFLAGS) -c $< -o $@

src/dwm/config.h: src/dwm/config.def.h
	cp $< $@

$(OBJ_DIR)/dwm/%.o: src/dwm/%.c src/dwm/config.h config.mk
	@mkdir -p $(dir $@)
	$(CC) $(DWM_CFLAGS) -c $< -o $@

$(BIN_DWM): $(DWM_OBJ) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(DWM_OBJ) $(LIBCOMMON) $(DWM_LIBS)

$(OBJ_DIR)/core/core.o: src/core/core.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) -c $< -o $@

$(BIN_CORE): $(CORE_OBJ) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(CORE_OBJ) $(LIBCOMMON) $(CORE_LIBS)

$(OBJ_DIR)/core/ctl.o: src/core/ctl.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(CTL_CFLAGS) -c $< -o $@

$(BIN_CTL): $(CTL_OBJ) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(CTL_OBJ) $(LIBCOMMON) $(CTL_LIBS)

$(OBJ_DIR)/clip/%.o: src/clip/%.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(CLIP_CFLAGS) -c $< -o $@

$(BIN_CLIP): $(CLIP_OBJ) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(CLIP_OBJ) $(LIBCOMMON) $(CLIP_LIBS)

$(OBJ_DIR)/shell/%.o: src/shell/%.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(SHELL_CFLAGS) -c $< -o $@

$(BIN_SHELL): $(SHELL_OBJ) $(LIBUI) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(SHELL_OBJ) $(LIBUI) $(LIBCOMMON) $(SHELL_LIBS)

$(OBJ_DIR)/settings/%.o: src/settings/%.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(SETTINGS_CFLAGS) -c $< -o $@

$(BIN_SETTINGS): $(SETTINGS_OBJ) $(LIBUI) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(SETTINGS_OBJ) $(LIBUI) $(LIBCOMMON) $(SETTINGS_LIBS)

$(OBJ_DIR)/lock/%.o: src/lock/%.c config.mk
	@mkdir -p $(dir $@)
	$(CC) $(LOCK_CFLAGS) -c $< -o $@

$(BIN_LOCK): $(LOCK_OBJ) $(LIBUI) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(LOCK_OBJ) $(LIBUI) $(LIBCOMMON) $(LOCK_LIBS)

src/st/config.h: src/st/config.def.h
	cp $< $@

$(OBJ_DIR)/st/%.o: src/st/%.c src/st/config.h config.mk
	@mkdir -p $(dir $@)
	$(CC) $(ST_CFLAGS) -c $< -o $@

$(BIN_ST): $(ST_OBJ) $(LIBCOMMON)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_LDFLAGS) -o $@ $(ST_OBJ) $(LIBCOMMON) $(ST_LIBS)

install: all
	mkdir -p $(DESTDIR)$(BINDIR)
	install -m 755 $(BIN_DWM) $(DESTDIR)$(BINDIR)/dwm-modern
	install -m 755 $(BIN_CORE) $(DESTDIR)$(BINDIR)/dwm-core
	install -m 755 $(BIN_CTL) $(DESTDIR)$(BINDIR)/dwm-ctl
	install -m 755 $(BIN_CLIP) $(DESTDIR)$(BINDIR)/dwm-clip
	install -m 755 $(BIN_SHELL) $(DESTDIR)$(BINDIR)/dwm-shell
	install -m 755 $(BIN_SETTINGS) $(DESTDIR)$(BINDIR)/dwm-settings
	install -m 755 $(BIN_LOCK) $(DESTDIR)$(BINDIR)/dwm-lock
	install -m 755 $(BIN_ST) $(DESTDIR)$(BINDIR)/dwm-st
	mkdir -p $(DESTDIR)$(PREFIX)/share/dwm-modern/themes
	install -m 644 config/dwm-modern.conf $(DESTDIR)$(PREFIX)/share/dwm-modern/dwm-modern.conf
	install -m 644 config/apps.list $(DESTDIR)$(PREFIX)/share/dwm-modern/apps.list
	install -m 644 config/themes/*.theme $(DESTDIR)$(PREFIX)/share/dwm-modern/themes/
	mkdir -p $(DESTDIR)$(PREFIX)/share/xsessions
	install -m 644 config/dwm-modern.desktop $(DESTDIR)$(PREFIX)/share/xsessions/dwm-modern.desktop
	mkdir -p $(DESTDIR)$(MANPREFIX)/man1
	sed "s/VERSION/$(DWM_VERSION)/g" < src/dwm/dwm.1 > $(DESTDIR)$(MANPREFIX)/man1/dwm-modern.1
	sed "s/VERSION/$(ST_VERSION)/g" < src/st/st.1 > $(DESTDIR)$(MANPREFIX)/man1/dwm-st.1
	chmod 644 $(DESTDIR)$(MANPREFIX)/man1/dwm-modern.1 $(DESTDIR)$(MANPREFIX)/man1/dwm-st.1

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/dwm-modern $(DESTDIR)$(BINDIR)/dwm-core $(DESTDIR)$(BINDIR)/dwm-ctl \
	      $(DESTDIR)$(BINDIR)/dwm-clip $(DESTDIR)$(BINDIR)/dwm-shell $(DESTDIR)$(BINDIR)/dwm-settings \
	      $(DESTDIR)$(BINDIR)/dwm-lock $(DESTDIR)$(BINDIR)/dwm-st
	rm -rf $(DESTDIR)$(PREFIX)/share/dwm-modern
	rm -f $(DESTDIR)$(PREFIX)/share/xsessions/dwm-modern.desktop
	rm -f $(DESTDIR)$(MANPREFIX)/man1/dwm-modern.1 $(DESTDIR)$(MANPREFIX)/man1/dwm-st.1

clean:
	rm -rf $(BUILD_DIR)

test: all
	./tests/run_m1_tests.sh
	./tests/run_m2a_tests.sh
	./tests/run_m2b_tests.sh
	./tests/run_m3a_tests.sh
	./tests/run_m3b_tests.sh
	./tests/run_m4_tests.sh

-include $(ALL_DEPS)
