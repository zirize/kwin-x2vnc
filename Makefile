# kwin-x2vnc. Needs a C compiler, pkg-config and the development files of GLib 2.74, libei 1.2, libxkbcommon and
# zlib (Debian: build-essential pkg-config libglib2.0-dev libei-dev libxkbcommon-dev zlib1g-dev).
#   make && sudo make install          make SANITIZE=1 BUILD=build-asan     for tests
PREFIX ?= /usr/local
CFLAGS ?= -O2 -g
BUILD ?= build
PKGS = gio-2.0 gio-unix-2.0 libei-1.0 xkbcommon zlib
WARN = -Wall -Wextra -Wno-deprecated-declarations
HARDEN = -fstack-protector-strong -fPIE
ifdef SANITIZE
HARDEN += -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
else
CPPFLAGS += -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
endif
ALL_CFLAGS = -std=gnu11 $(WARN) $(HARDEN) -D_GNU_SOURCE $(shell pkg-config --cflags $(PKGS)) -I$(BUILD) $(CPPFLAGS) $(CFLAGS)
LIBS = $(shell pkg-config --libs $(PKGS)) -lm
PARTS = rfb keymap options vncauth evdev portal
OBJS = $(PARTS:%=$(BUILD)/%.o)

all: $(BUILD)/kwin-x2vnc

$(BUILD)/kwin-x2vnc: $(BUILD)/daemon.o $(OBJS)
	$(CC) $(HARDEN) -pie -Wl,-z,relro,-z,now $(LDFLAGS) -o $@ $^ $(LIBS)

# What the unit tests call, without the daemon.
$(BUILD)/units: $(BUILD)/units.o $(BUILD)/rfb.o $(BUILD)/keymap.o $(BUILD)/options.o $(BUILD)/vncauth.o
	$(CC) $(HARDEN) -pie $(LDFLAGS) -o $@ $^ $(LIBS)

$(BUILD)/%.o: src/%.c src/x2vnc.h Makefile | $(BUILD)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(BUILD)/units.o: tests/units.c src/x2vnc.h Makefile | $(BUILD)
	$(CC) $(ALL_CFLAGS) -Isrc -c -o $@ $<

$(BUILD)/daemon.o: $(BUILD)/edge.h

$(BUILD)/edge.h: kwin/edge.js | $(BUILD)
	{ echo 'static const unsigned char edge_js[] = {'; od -An -v -tx1 $< | sed 's/ \(..\)/0x\1,/g'; echo '};'; } >$@

$(BUILD):
	mkdir -p $@

install: all
	install -D -m 755 $(BUILD)/kwin-x2vnc $(DESTDIR)$(PREFIX)/bin/kwin-x2vnc
	install -D -m 644 man/kwin-x2vnc.1 $(DESTDIR)$(PREFIX)/share/man/man1/kwin-x2vnc.1

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/kwin-x2vnc $(DESTDIR)$(PREFIX)/share/man/man1/kwin-x2vnc.1

clean:
	rm -rf build build-asan

.PHONY: all install uninstall clean
