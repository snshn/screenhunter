# screenhunter - automated cursor positioning and clicking tool
# See LICENSE file for copyright and license details.

PREFIX     ?= /usr/local
CC         ?= gcc
PKG_CONFIG ?= pkg-config
PROG       := screenhunter

CFLAGS     ?= -O2 -Wall -Wextra -Wpedantic
override CFLAGS += -std=c99 -D_XOPEN_SOURCE=700

PKG_CFLAGS := $(shell $(PKG_CONFIG) --cflags x11 xtst libpng 2>/dev/null)
PKG_LIBS   := $(shell $(PKG_CONFIG) --libs x11 xtst libpng 2>/dev/null)
ifeq ($(strip $(PKG_LIBS)),)
PKG_LIBS   := -lX11 -lXtst -lpng
endif

.PHONY: all clean install uninstall

all: $(PROG)

$(PROG): $(PROG).c
	$(CC) $(CFLAGS) $(PKG_CFLAGS) -o $@ $< $(LDFLAGS) $(PKG_LIBS)

clean:
	rm -f $(PROG)

install: all
	@echo "installing executable file to $(DESTDIR)$(PREFIX)/bin"
	@mkdir -p "$(DESTDIR)$(PREFIX)/bin"
	@cp -f $(PROG) "$(DESTDIR)$(PREFIX)/bin/$(PROG)"
	@chmod 755 "$(DESTDIR)$(PREFIX)/bin/$(PROG)"

uninstall:
	@echo "removing executable file from $(DESTDIR)$(PREFIX)/bin"
	@rm -f "$(DESTDIR)$(PREFIX)/bin/$(PROG)"
