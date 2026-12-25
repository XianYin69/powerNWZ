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

# 安装前缀与打包用的版本/架构
PREFIX      ?= /usr/local
DESTDIR     ?=
APP_ID      = powernwz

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

# 安装：二进制 + desktop 文件 + hicolor 图标（DESTDIR 供打包用）
install: powernwz
	install -Dm755 powernwz $(DESTDIR)$(PREFIX)/bin/powernwz
	install -Dm644 assets/powernwz.desktop $(DESTDIR)$(PREFIX)/share/applications/powernwz.desktop
	for s in 16 24 32 48 64 128 256 512; do \
	    install -Dm644 assets/app-icon/$$s.png \
	        $(DESTDIR)$(PREFIX)/share/icons/hicolor/$${s}x$${s}/apps/powernwz.png; \
	done

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/powernwz
	rm -f $(DESTDIR)$(PREFIX)/share/applications/powernwz.desktop
	for s in 16 24 32 48 64 128 256 512; do \
	    rm -f $(DESTDIR)$(PREFIX)/share/icons/hicolor/$${s}x$${s}/apps/powernwz.png; \
	done

# 发布包：把二进制 + 桌面文件 + 图标 + 说明打成 tar.gz（供 GitHub Actions 上传）
VERSION ?= $(shell git describe --tags --always --dirty 2>/dev/null || echo dev)
ARCH    ?= $(shell uname -m)
DIST_DIR = dist/powernwz-$(VERSION)

# 源码包：与 GitHub tag 名字无关，目录名恒为 powernwz-<version>，便于 RPM spec %setup 与 PKGBUILD
source-tarball:
	rm -rf $(DIST_DIR)
	mkdir -p $(DIST_DIR)
	cp -a Makefile README.md LICENSE assets data proto src third_party tools $(DIST_DIR)/
	find $(DIST_DIR) -name '*.o' -delete
	rm -f $(DIST_DIR)/powernwz
	tar -czf dist/powernwz-$(VERSION).tar.gz -C dist powernwz-$(VERSION)

dist: powernwz
	rm -rf $(DIST_DIR)
	mkdir -p $(DIST_DIR)/icons
	cp powernwz $(DIST_DIR)/
	cp assets/powernwz.desktop $(DIST_DIR)/
	cp assets/app-icon/*.png $(DIST_DIR)/icons/
	cp README.md LICENSE $(DIST_DIR)/
	tar -czf dist/powernwz-$(VERSION)-linux-$(ARCH).tar.gz -C dist powernwz-$(VERSION)

# Debian/Ubuntu .deb（用 dpkg-deb，无需 debhelper）
DEB_ARCH ?= $(shell dpkg --print-architecture 2>/dev/null || echo amd64)
DEB_ROOT  = dist/deb
deb: powernwz
	rm -rf $(DEB_ROOT)
	$(MAKE) install DESTDIR=$(DEB_ROOT) PREFIX=/usr
	install -d $(DEB_ROOT)/DEBIAN
	printf '%s\n' \
	  'Package: powernwz' \
	  'Version: $(VERSION)' \
	  'Section: sound' \
	  'Priority: optional' \
	  'Architecture: $(DEB_ARCH)' \
	  'Maintainer: XianYin69 <XianYin69@users.noreply.github.com>' \
	  'Depends: libc6, libwayland-client0, libwayland-cursor0, libxkbcommon0, libfreetype6, libfontconfig1, ffmpeg' \
	  'Recommends: pulseaudio-utils | pipewire-bin' \
	  'Homepage: https://github.com/XianYin69/powerNWZ' \
	  'Description: Native Wayland media manager for Sony NWZ/WALKMAN players' \
	  ' Media library, playback, SensMe-style channels, drag-and-drop import,' \
	  ' transcoding, two-way sync and a built-in music studio for USB-mounted' \
	  ' Sony NWZ/WALKMAN players.' \
	  > $(DEB_ROOT)/DEBIAN/control
	install -Dm644 LICENSE $(DEB_ROOT)/usr/share/doc/powernwz/copyright
	dpkg-deb --root-owner-group --build $(DEB_ROOT) \
	  dist/powernwz_$(VERSION)_$(DEB_ARCH).deb

# rpm 源：把源码包与 spec 放进 rpmbuild 树，由 rpmbuild 完整执行 %build/%install
RPM_TOPDIR = dist/rpmbuild
rpm-src: source-tarball
	rm -rf $(RPM_TOPDIR)
	install -d $(RPM_TOPDIR)/BUILD $(RPM_TOPDIR)/BUILDROOT $(RPM_TOPDIR)/RPMS \
	           $(RPM_TOPDIR)/SOURCES $(RPM_TOPDIR)/SPECS $(RPM_TOPDIR)/SRPMS
	cp dist/powernwz-$(VERSION).tar.gz $(RPM_TOPDIR)/SOURCES/
	sed -e 's|@VERSION@|$(VERSION)|g' packaging/powernwz.spec.in \
	    > $(RPM_TOPDIR)/SPECS/powernwz.spec

# 只演示安装树（不产出包），供无 rpmbuild 的环境检查文件布局
rpm-tree: powernwz
	rm -rf dist/rpmbuild/BUILDROOT
	$(MAKE) install DESTDIR=$(RPM_TOPDIR)/BUILDROOT PREFIX=/usr

run: powernwz
	./powernwz

.PHONY: all clean run dist install uninstall deb rpm-src rpm-tree source-tarball
