VERSION := 0.6.0
CC ?= cc
PKG_CONFIG ?= pkg-config

WARN := -Wall -Wextra -Wshadow -Wformat=2 -Wstrict-prototypes \
	-Wmissing-prototypes -Wpointer-arith -Wcast-qual -Wwrite-strings -Wundef
CFLAGS ?= -O2 -g
CPPFLAGS += -Isrc -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
	-DATE_VERSION=\"$(VERSION)\"
CFLAGS += -std=c99 -pthread $(WARN)
GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk+-3.0 cairo pango x11)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk+-3.0 cairo pango x11)

CORE_SRC := src/core/buffer.c src/core/fileio.c src/core/highlight.c \
	src/core/search.c src/core/mesh.c src/core/json.c src/core/session.c \
	src/core/status.c src/core/project.c src/core/extension.c \
	src/core/gitrepo.c
UI_SRC := src/ui/theme.c src/ui/editor.c src/ui/project_ui.c src/ui/main.c

.PHONY: all test clean install uninstall

all: atlas-edit

atlas-edit: $(CORE_SRC) $(UI_SRC) src/core/buffer.h src/core/fileio.h \
	src/core/highlight.h src/core/search.h src/core/mesh.h src/core/json.h \
	src/core/session.h src/core/status.h src/core/project.h \
	src/core/extension.h src/core/gitrepo.h src/ui/theme.h src/ui/editor.h src/ui/project_ui.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GTK_CFLAGS) -o $@ $(CORE_SRC) $(UI_SRC) $(GTK_LIBS) -lm

tests/test_core: tests/test_core.c $(CORE_SRC) src/core/buffer.h \
	src/core/fileio.h src/core/highlight.h src/core/search.h \
	src/core/mesh.h src/core/json.h src/core/session.h src/core/status.h \
	src/core/project.h src/core/extension.h src/core/gitrepo.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/test_core.c $(CORE_SRC)

test: tests/test_core
	./tests/test_core

clean:
	rm -f atlas-edit tests/test_core

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
APPDIR ?= $(DATADIR)/applications
ICONDIR ?= $(DATADIR)/icons/hicolor/scalable/apps
EXTDIR ?= $(DATADIR)/atlas-edit/extensions
EXT_FILES := $(wildcard data/extensions/*.ate)

install: atlas-edit
	install -Dm755 atlas-edit "$(DESTDIR)$(BINDIR)/atlas-edit"
	install -Dm644 data/atlas-edit.desktop "$(DESTDIR)$(APPDIR)/atlas-edit.desktop"
	install -Dm644 data/atlas-edit.svg "$(DESTDIR)$(ICONDIR)/atlas-edit.svg"
	@for f in $(EXT_FILES); do \
	  install -Dm644 "$$f" "$(DESTDIR)$(EXTDIR)/$$(basename "$$f")" || exit 1; \
	done
	@if [ -z "$(DESTDIR)" ]; then \
	  if command -v update-desktop-database >/dev/null 2>&1; then \
	    update-desktop-database "$(APPDIR)" >/dev/null 2>&1 || true; \
	  fi; \
	  if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
	    gtk-update-icon-cache -f -t "$(DATADIR)/icons/hicolor" >/dev/null 2>&1 || true; \
	  fi; \
	fi

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/atlas-edit" \
	      "$(DESTDIR)$(APPDIR)/atlas-edit.desktop" \
	      "$(DESTDIR)$(ICONDIR)/atlas-edit.svg"
	@for f in $(EXT_FILES); do \
	  rm -f "$(DESTDIR)$(EXTDIR)/$$(basename "$$f")"; \
	done
	@rmdir "$(DESTDIR)$(EXTDIR)" 2>/dev/null || true
	@if [ -z "$(DESTDIR)" ]; then \
	  if command -v update-desktop-database >/dev/null 2>&1; then \
	    update-desktop-database "$(APPDIR)" >/dev/null 2>&1 || true; \
	  fi; \
	  if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
	    gtk-update-icon-cache -f -t "$(DATADIR)/icons/hicolor" >/dev/null 2>&1 || true; \
	  fi; \
	fi
