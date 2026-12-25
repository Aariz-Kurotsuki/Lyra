VERSION := 0.5.0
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
	src/core/status.c src/core/project.c
UI_SRC := src/ui/theme.c src/ui/editor.c src/ui/project_ui.c src/ui/main.c

.PHONY: all test clean install uninstall

all: atlas-edit

atlas-edit: $(CORE_SRC) $(UI_SRC) src/core/buffer.h src/core/fileio.h \
	src/core/highlight.h src/core/search.h src/core/mesh.h src/core/json.h \
	src/core/session.h src/core/status.h src/core/project.h src/ui/theme.h src/ui/editor.h src/ui/project_ui.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(GTK_CFLAGS) -o $@ $(CORE_SRC) $(UI_SRC) $(GTK_LIBS) -lm

tests/test_core: tests/test_core.c $(CORE_SRC) src/core/buffer.h \
	src/core/fileio.h src/core/highlight.h src/core/search.h \
	src/core/mesh.h src/core/json.h src/core/session.h src/core/status.h \
	src/core/project.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/test_core.c $(CORE_SRC)

test: tests/test_core
	./tests/test_core

clean:
	rm -f atlas-edit tests/test_core

PREFIX ?= /usr/local
install: atlas-edit
	install -Dm755 atlas-edit $(DESTDIR)$(PREFIX)/bin/atlas-edit
	install -Dm644 data/atlas-edit.desktop $(DESTDIR)$(PREFIX)/share/applications/atlas-edit.desktop
	install -Dm644 data/atlas-edit.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/atlas-edit.svg

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/atlas-edit \
	      $(DESTDIR)$(PREFIX)/share/applications/atlas-edit.desktop \
	      $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/atlas-edit.svg
