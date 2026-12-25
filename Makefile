# powerNWZ — 原生 Wayland 客户端（KDE/Wayland 上的 Media Go + Music Center 结合体）
# 依赖：wayland-client, wayland-cursor, xkbcommon, freetype2, fontconfig, ffmpeg/ffplay(运行时)
CC      ?= cc
CFLAGS  += -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L
CPPFLAGS += -Isrc -Iproto -Ithird_party $(shell pkg-config --cflags wayland-client wayland-cursor xkbcommon freetype2 fontconfig)
LDLIBS  += $(shell pkg-config --libs wayland-client wayland-cursor xkbcommon freetype2 fontconfig) -lm -pthread

PROTO_C = proto/xdg-shell-protocol.c proto/xdg-decoration-protocol.c
SRCS = src/main.c src/wl.c src/render.c src/font.c src/device.c src/audio.c src/ui.c src/settings.c src/util.c src/dnd.c src/transcode.c src/sync.c src/icons.c src/theme.c src/senseme.c src/logo.c src/json.c src/modeldb.c src/studio.c src/studio_ui.c
OBJS = $(SRCS:.c=.o) $(PROTO_C:.c=.o)

all: powernwz

# 协议文件若不存在则从随仓库的 xdg-shell.xml 生成
proto/xdg-shell-client-protocol.h proto/xdg-shell-protocol.c: proto/xdg-shell.xml
	wayland-scanner client-header $< proto/xdg-shell-client-protocol.h
	wayland-scanner private-code $< proto/xdg-shell-protocol.c

proto/xdg-decoration-client-protocol.h proto/xdg-decoration-protocol.c: proto/xdg-decoration-unstable-v1.xml
	wayland-scanner client-header $< proto/xdg-decoration-client-protocol.h
	wayland-scanner private-code $< proto/xdg-decoration-protocol.c

powernwz: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

# 型号能力数据库：data/models.json -> src/models_data.h（改数据后 make 自动重建）
src/models_data.h: data/models.json tools/gen_models.py
	python3 tools/gen_models.py

# 生成的头/数据文件也要进依赖，否则改了图标或 logo 之后 .o 不会重建，
# 程序继续用旧数组（表现为"logo 是空的"，因为旧数组还在但内容换了）
GENERATED_DEPS = src/logo_data.h src/models_data.h

%.o: %.c src/pw.h src/modeldb.h src/json.h src/studio.h proto/xdg-shell-client-protocol.h $(GENERATED_DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) powernwz

# 发布包：把二进制 + 桌面文件 + 图标 + 说明打成 tar.gz（供 GitHub Actions 上传）
VERSION ?= $(shell git describe --tags --always --dirty 2>/dev/null || echo dev)
DIST_DIR = dist/powernwz-$(VERSION)

dist: powernwz
	rm -rf dist
	mkdir -p $(DIST_DIR)/icons
	cp powernwz $(DIST_DIR)/
	cp assets/powernwz.desktop $(DIST_DIR)/
	cp assets/app-icon/*.png $(DIST_DIR)/icons/
	cp README.md LICENSE $(DIST_DIR)/
	tar -czf dist/powernwz-$(VERSION)-linux-x86_64.tar.gz -C dist powernwz-$(VERSION)

run: powernwz
	./powernwz

.PHONY: all clean run dist
