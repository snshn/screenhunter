# screenhunter - automated cursor positioning and clicking tool
# See LICENSE file for copyright and license details.

PREFIX     ?= /usr/local
CC         ?= gcc
PKG_CONFIG ?= pkg-config
PROG       := screenhunter
TEST_BIN   := tests/test_matcher

CFLAGS     ?= -O2 -Wall -Wextra -Wpedantic
override CFLAGS += -std=c99 -D_XOPEN_SOURCE=700

ENABLE_X11     ?= 1
ENABLE_WAYLAND ?= 1

CORE_SRCS  := util.c png_loader.c matcher.c
SRCS       := screenhunter.c $(CORE_SRCS)
EXTRA_CFLAGS :=
EXTRA_LIBS   :=

PNG_CFLAGS := $(shell $(PKG_CONFIG) --cflags libpng 2>/dev/null)
PNG_LIBS   := $(shell $(PKG_CONFIG) --libs libpng 2>/dev/null)
ifeq ($(strip $(PNG_LIBS)),)
ifneq ($(wildcard /opt/homebrew/include/png.h),)
PNG_CFLAGS := -I/opt/homebrew/include
PNG_LIBS   := -L/opt/homebrew/lib -lpng
else
PNG_LIBS   := -lpng
endif
endif

ifeq ($(ENABLE_X11),1)
SRCS         += backend_x11.c
EXTRA_CFLAGS += -DSH_BACKEND_X11 $(shell $(PKG_CONFIG) --cflags x11 xtst 2>/dev/null)
X11_LIBS     := $(shell $(PKG_CONFIG) --libs x11 xtst 2>/dev/null)
ifeq ($(strip $(X11_LIBS)),)
X11_LIBS     := -lX11 -lXtst
endif
EXTRA_LIBS   += $(X11_LIBS)
endif

ifeq ($(ENABLE_WAYLAND),1)
SRCS         += backend_wayland.c
EXTRA_CFLAGS += -DSH_BACKEND_WAYLAND
endif

.PHONY: all test clean install uninstall

all: $(PROG)

$(PROG): $(SRCS) screenhunter.h
	$(CC) $(CFLAGS) $(PNG_CFLAGS) $(EXTRA_CFLAGS) -o $@ $(SRCS) $(LDFLAGS) $(EXTRA_LIBS) $(PNG_LIBS)

$(TEST_BIN): tests/test_matcher.c $(CORE_SRCS) screenhunter.h
	$(CC) $(CFLAGS) $(PNG_CFLAGS) -o $@ tests/test_matcher.c $(CORE_SRCS) $(LDFLAGS) $(PNG_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(PROG) $(TEST_BIN)

install: all
	@echo "installing executable file to $(DESTDIR)$(PREFIX)/bin"
	@mkdir -p "$(DESTDIR)$(PREFIX)/bin"
	@cp -f $(PROG) "$(DESTDIR)$(PREFIX)/bin/$(PROG)"
	@chmod 755 "$(DESTDIR)$(PREFIX)/bin/$(PROG)"

uninstall:
	@echo "removing executable file from $(DESTDIR)$(PREFIX)/bin"
	@rm -f "$(DESTDIR)$(PREFIX)/bin/$(PROG)"
