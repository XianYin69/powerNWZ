# powerWALKMAN — 原生 Wayland 客户端（KDE/Wayland 上的 Media Go + Music Center 结合体）
# 依赖：wayland-client, wayland-cursor, xkbcommon, freetype2, fontconfig, ffmpeg/ffplay(运行时)
CC      ?= cc
CFLAGS  += -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L
CPPFLAGS += -Isrc -Iproto -Ithird_party $(shell pkg-config --cflags wayland-client wayland-cursor xkbcommon freetype2 fontconfig)
LDLIBS  += $(shell pkg-config --libs wayland-client wayland-cursor xkbcommon freetype2 fontconfig) -lm -pthread

PROTO_C = proto/xdg-shell-protocol.c proto/xdg-decoration-protocol.c
SRCS = src/main.c src/wl.c src/render.c src/font.c src/device.c src/audio.c src/ui.c src/util.c src/dnd.c src/transcode.c src/sync.c src/manuals.c
OBJS = $(SRCS:.c=.o) $(PROTO_C:.c=.o)

all: powerwalkman

# 协议文件若不存在则从随仓库的 xdg-shell.xml 生成
proto/xdg-shell-client-protocol.h proto/xdg-shell-protocol.c: proto/xdg-shell.xml
	wayland-scanner client-header $< proto/xdg-shell-client-protocol.h
	wayland-scanner private-code $< proto/xdg-shell-protocol.c

proto/xdg-decoration-client-protocol.h proto/xdg-decoration-protocol.c: proto/xdg-decoration-unstable-v1.xml
	wayland-scanner client-header $< proto/xdg-decoration-client-protocol.h
	wayland-scanner private-code $< proto/xdg-decoration-protocol.c

powerwalkman: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c src/pw.h proto/xdg-shell-client-protocol.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) powerwalkman

run: powerwalkman
	./powerwalkman

.PHONY: all clean run
