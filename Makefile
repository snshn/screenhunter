# screenhunter - automated cursor positioning and clicking tool
# See LICENSE file for copyright and license details.

PREFIX     ?= /usr/local
CC         ?= gcc
PKG_CONFIG ?= pkg-config
UNAME_S    := $(shell uname -s 2>/dev/null || echo Windows)

CFLAGS     ?= -O2 -Wall -Wextra -Wpedantic
OBJCFLAGS  ?= -O2 -Wall -Wextra -fobjc-arc

CORE_SRCS  := util.c png_loader.c matcher.c
C_SRCS     := screenhunter.c $(CORE_SRCS)
OBJC_SRCS  :=
EXTRA_CFLAGS :=
EXTRA_LIBS   :=
EXEEXT     :=

IS_WINDOWS := 0
ifeq ($(OS),Windows_NT)
IS_WINDOWS := 1
endif
ifneq (,$(findstring MINGW,$(UNAME_S)))
IS_WINDOWS := 1
endif
ifneq (,$(findstring MSYS,$(UNAME_S)))
IS_WINDOWS := 1
endif
ifneq (,$(findstring CYGWIN,$(UNAME_S)))
IS_WINDOWS := 1
endif

PNG_CFLAGS := $(shell $(PKG_CONFIG) --cflags libpng 2>/dev/null)
PNG_LIBS   := $(shell $(PKG_CONFIG) --libs libpng 2>/dev/null)
ifeq ($(strip $(PNG_LIBS)),)
ifneq ($(wildcard /opt/homebrew/include/png.h),)
PNG_CFLAGS := -I/opt/homebrew/include
PNG_LIBS   := -L/opt/homebrew/lib -lpng
else ifneq ($(wildcard /usr/local/include/png.h),)
PNG_CFLAGS := -I/usr/local/include
PNG_LIBS   := -L/usr/local/lib -lpng
else
PNG_LIBS   := -lpng
endif
endif

ifeq ($(IS_WINDOWS),1)
EXEEXT       := .exe
C_SRCS       += backend_win32.c
EXTRA_CFLAGS += -DSH_BACKEND_WIN32
EXTRA_LIBS   += -lgdi32 -luser32
C_STD_FLAGS  := -std=c99
else ifeq ($(UNAME_S),Darwin)
OBJC_SRCS    += backend_macos.m
EXTRA_CFLAGS += -DSH_BACKEND_MACOS
EXTRA_LIBS   += -framework ScreenCaptureKit -framework CoreGraphics \
                -framework Foundation -framework ApplicationServices
C_STD_FLAGS  := -std=c99
else
ENABLE_X11     ?= 1
ENABLE_WAYLAND ?= 1
C_STD_FLAGS    := -std=c99 -D_XOPEN_SOURCE=700

ifeq ($(ENABLE_X11),1)
C_SRCS       += backend_x11.c
EXTRA_CFLAGS += -DSH_BACKEND_X11 $(shell $(PKG_CONFIG) --cflags x11 xtst 2>/dev/null)
X11_LIBS     := $(shell $(PKG_CONFIG) --libs x11 xtst 2>/dev/null)
ifeq ($(strip $(X11_LIBS)),)
X11_LIBS     := -lX11 -lXtst
endif
EXTRA_LIBS   += $(X11_LIBS)
endif

ifeq ($(ENABLE_WAYLAND),1)
C_SRCS       += backend_wayland.c
EXTRA_CFLAGS += -DSH_BACKEND_WAYLAND
endif
endif

PROG      := screenhunter$(EXEEXT)
TEST_BIN  := tests/test_matcher$(EXEEXT)
C_OBJS    := $(C_SRCS:.c=.o)
OBJC_OBJS := $(OBJC_SRCS:.m=.o)
ALL_OBJS  := $(C_OBJS) $(OBJC_OBJS)

.PHONY: all test clean install uninstall

all: $(PROG)

%.o: %.c screenhunter.h
	$(CC) $(CFLAGS) $(C_STD_FLAGS) $(PNG_CFLAGS) $(EXTRA_CFLAGS) -c -o $@ $<

%.o: %.m screenhunter.h
	$(CC) $(OBJCFLAGS) $(PNG_CFLAGS) $(EXTRA_CFLAGS) -c -o $@ $<

$(PROG): $(ALL_OBJS)
	$(CC) -o $@ $(ALL_OBJS) $(LDFLAGS) $(EXTRA_LIBS) $(PNG_LIBS)

$(TEST_BIN): tests/test_matcher.c $(CORE_SRCS) screenhunter.h
	$(CC) $(CFLAGS) $(C_STD_FLAGS) $(PNG_CFLAGS) -o $@ tests/test_matcher.c $(CORE_SRCS) $(LDFLAGS) $(PNG_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(PROG) $(TEST_BIN) $(ALL_OBJS)

install: all
	@echo "installing executable file to $(DESTDIR)$(PREFIX)/bin"
	@mkdir -p "$(DESTDIR)$(PREFIX)/bin"
	@cp -f $(PROG) "$(DESTDIR)$(PREFIX)/bin/$(PROG)"
	@chmod 755 "$(DESTDIR)$(PREFIX)/bin/$(PROG)"

uninstall:
	@echo "removing executable file from $(DESTDIR)$(PREFIX)/bin"
	@rm -f "$(DESTDIR)$(PREFIX)/bin/$(PROG)"
