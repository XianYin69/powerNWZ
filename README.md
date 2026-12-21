# powerWALKMAN

原生 Wayland 窗口应用（C + `libwayland-client`），把 Sony Media Go 与 Music Center for WALKMAN 的用法合到一起，直接管理 USB 挂载的 WALKMAN。当前设备：Sony NWZ-E470 Series（`/run/media/ethanyan/WALKMAN`，14G）。

## 功能

- **媒体库**：MUSIC / PODCASTS / 最近播放 / 所有曲目，搜索、排序、中文/日文曲名、ID3 封面与 `.lrc` 歌词同步显示。
- **播放**：ffplay 子进程播放，播放/暂停/上下首/进度跳转/音量（经 `pactl` 实时调 sink-input，非 ffplay 启动参数）。
- **拖拽导入/导出**：把本机文件拖进窗口即按类型归类写入设备——音乐/视频按「一个文件夹一个专属媒体文件」`<CAT>/<名称>/<名称>.<ext>`，播客例外按原目录名存放；从设备拖出可导出到本机。
- **内置转换**：不兼容格式（flac/mkv/webm 等）导入时按设置自动转码（音乐/播客→mp3 320k + loudnorm，视频→mp4 h264+aac）。E470 原生支持 mp3/m4a/wav/wma/mp4/3gp，这些不转。
- **同步**：设备 ↔ 电脑媒体库的双向增量同步（文件名+大小+mtime，冲突取新），可在设置界面开关；平时可关闭。
- **设置界面**：媒体库路径、自动同步开关、音量、自动转码开关、索尼官方说明书入口。
- **窗口**：xdg-shell + xdg-decoration（请求 KWin 画系统标题栏/边框），键盘/鼠标/xkbcommon。

## 构建与运行

依赖：`wayland-client`、`wayland-cursor`、`xkbcommon`、`freetype2`、`fontconfig`；运行时 `ffplay`/`ffmpeg`/`pactl`；协议 XML 随仓库（`proto/`）。

```sh
make                              # 生成 powerwalkman
./powerwalkman                    # 默认 /run/media/ethanyan/WALKMAN
./powerwalkman <挂载点>           # 指定设备根
./powerwalkman --maximized        # 启动即最大化
```

WALKMAN 未连接时程序照常以**离线模式**打开（可浏览设置、编辑媒体库）；插入设备后每秒自动检测并刷新媒体库，断开时自动停止播放。

HiDPI：按 `wl_output` 的 scale 渲染缓冲区并用 `wl_surface_set_buffer_scale`，画面不糊。窗口支持最大化（F11 切换或双击系统标题栏），尺寸变化时重建缓冲区、布局自适应。字体为 Inter SemiBold + Noto Sans CJK SC Bold，字号加大。

命令行：

```sh
./powerwalkman --set-library <本机媒体库路径>        # 设置同步用媒体库
./powerwalkman --sync-now <本机媒体库> <设备根>      # 一次性双向同步
```

媒体库路径三种改法：① 设置面板点击输入框键盘输入后 Enter；② 打开设置面板后把文件夹拖进窗口；③ 上面命令行 `--set-library`。中文路径用 ② 或 ③ 最稳（无需输入法）。

## 快捷键

空格 播放/暂停 · ←/→ 上下首 · ↑/↓ 列表选择 · Enter 播放 · `/` 聚焦搜索 · `?` 帮助 · Esc 关闭面板/清搜索。

## 说明

- 电子说明书入口打开索尼官方下载中心 `https://service.sony.com.cn/download.html`，按型号 `NWZ-E470` 查询官方手册（不在程序内编造说明内容）。
- WALKMAN 是普通 USB 大容量存储，文件可直接读写；同步/导入按文件系统操作，不依赖 MTP。
- 拖拽接收走 `wl_data_device` 的 `text/uri-list`。
