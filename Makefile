# CQemuKit —— Linux / Termux 通用构建
#
#   make            编译出 ./cqemukit
#   make strict     五档优化（-O0/-O1/-O2/-O3/-Os）+ 严格告警，要求 0 告警
#   make check      纯逻辑单元测试（不需要终端，也不需要真 qemu）
#   make install    默认装到 $(PREFIX)/bin，PREFIX 可覆盖
#
CC      ?= cc
PKG     ?= pkg-config
PREFIX  ?= /usr/local

# 优先宽字符 ncursesw；没有 pkg-config 或查不到就退回 -lncursesw -ltinfo
CURSES_CFLAGS := $(shell $(PKG) --cflags ncursesw 2>/dev/null)
CURSES_LIBS   := $(shell $(PKG) --libs ncursesw 2>/dev/null)
ifeq ($(strip $(CURSES_LIBS)),)
CURSES_LIBS   := -lncursesw
# glibc 发行版把 tinfo 拆成单独的库；Termux / musl 没有这个库，探测不到就不加
TINFO_LIB     := $(shell $(CC) -print-file-name=libtinfo.so 2>/dev/null)
ifneq ($(wildcard $(TINFO_LIB)),)
CURSES_LIBS   += -ltinfo
endif
endif

WARN    := -Wall -Wextra
CFLAGS  ?= -O2 -g
# 独立的 ALL_CFLAGS：命令行传 CFLAGS 时也不会丢掉 -std / 告警 / 头文件路径
ALL_CFLAGS = $(CFLAGS) -std=c99 $(WARN) $(CURSES_CFLAGS) $(CPPFLAGS)
LDLIBS  += $(CURSES_LIBS) $(LDFLAGS)

SRCDIR  := src
OBJDIR  := build
BIN     := cqemukit

SRCS     := $(wildcard $(SRCDIR)/*.c)
LIB_SRCS := $(filter-out $(SRCDIR)/main.c,$(SRCS))
OBJS     := $(patsubst $(SRCDIR)/%.c,$(OBJDIR)/%.o,$(SRCS))
LIB_OBJS := $(patsubst $(SRCDIR)/%.c,$(OBJDIR)/%.o,$(LIB_SRCS))

.PHONY: all strict check clean install

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(ALL_CFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(OBJDIR)/%.o: $(SRCDIR)/%.c $(SRCDIR)/cqemukit.h | $(OBJDIR)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

$(OBJDIR):
	mkdir -p $(OBJDIR)

# 严格模式：-O0/-O1/-O2/-O3/-Os 全组合都要求 0 告警（set -e：第一条告警即失败）
strict:
	@set -e; for opt in -O0 -O1 -O2 -O3 -Os; do \
	  echo "== $$opt =="; \
	  $(CC) -std=c99 $$opt -Wall -Wextra -Wshadow -Wpedantic \
	        $(CURSES_CFLAGS) $(CPPFLAGS) -o /tmp/cqemukit-strict \
	        $(SRCS) $(LDLIBS); \
	done; rm -f /tmp/cqemukit-strict; echo "strict: 五档优化全部 0 告警"

# 纯逻辑单元测试：链接除 main.c 外的全部对象
check: $(LIB_OBJS) test/test_core.c
	$(CC) $(ALL_CFLAGS) -g -Isrc -o $(OBJDIR)/test_core test/test_core.c $(LIB_OBJS) $(LDLIBS)
	./$(OBJDIR)/test_core

install: $(BIN)
	install -D -m 0755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)

clean:
	rm -rf $(OBJDIR) $(BIN)