# powerNWZ

原生 Wayland 窗口应用（C + `libwayland-client`），把 Sony Media Go 与 Music Center for WALKMAN 的用法合到一起，直接管理 USB 挂载的 Sony NWZ/WALKMAN 系列播放器。

本项目为独立开源实现，与 Sony Corporation 无隶属或背书关系；WALKMAN、SensMe™、Media Go 等为 Sony 的商标，仅用于描述所支持的设备与功能。许可证见 [LICENSE](LICENSE)（MIT）。

```sh
make                              # 生成 powernwz
./powernwz                        # 默认 /run/media/$USER/WALKMAN
./powernwz <挂载点>               # 指定设备根
./powernwz --maximized            # 启动即最大化
```

## 功能

- **媒体库**：MUSIC / PODCASTS / 最近播放 / 所有曲目，搜索、排序、中文/日文曲名、ID3 封面与 `.lrc` 歌词同步显示。
- **型号能力数据库**：内置 `data/models.json`（23 个 WALKMAN 机型，格式/Hi-Res/说明书 URL 均取自索尼官方帮助指南并实测），按型号记录支持的音频/视频格式、是否 Hi-Res、最高采样率与官方说明书 URL。转码判定、说明书入口、界面展示全部查这张表；换型号不用改代码。
- **SenseMe™ 频道**：按索尼那套频道（早晨/白天/傍晚/夜晚/午夜 + 所有歌曲随机 + 活力/休闲/欢快/轻柔/沙发音乐/抒情/舞曲/激烈）自动分组播放。设备的 12 TONE ANALYSIS 数据库在内置闪存里、UMS 挂载读不到，所以这里是**自建分析**：ffmpeg 解码每首中段 12 秒，算能量/亮度/低音/打击感/和声/节奏/调性感，按曲库自适应归一化后映射到频道，结果缓存在 `~/.cache/powernwz/senseme.v2`。首次分析 238 首约 2 分钟，之后秒开；界面里可「重新分析全部」。
- **播放**：ffplay 子进程播放，播放/暂停/上下首/进度跳转/音量（经 `pactl` 实时调 sink-input，非 ffplay 启动参数）。
- **拖拽导入/导出**：把本机文件拖进窗口即按类型归类写入设备——音乐/视频按「一个文件夹一个专属媒体文件」`<CAT>/<名称>/<名称>.<ext>`，播客例外按原目录名存放；从设备拖出可导出到本机。
- **内置转换**：不兼容格式（flac/mkv/webm 等）导入时按设置自动转码（音乐/播客→mp3 320k + loudnorm，视频→mp4 h264+aac）。**是否兼容由型号能力数据库判定**（E470 原生支持 mp3/wma/m4a/mp4/3gp/wav，这些不转）。
- **同步**：设备 ↔ 电脑媒体库的双向增量同步（文件名+大小+mtime，冲突取新），可在设置界面开关；平时可关闭。
- **音乐工作室**：侧栏「音乐工作室」打开独立窗口，6 个标签页：
  - **元信息**：编辑标题/艺人/专辑/流派/备注，直接写回 mp3 的 ID3v2.3 标签（UTF-8，只换头部标签块不重编码音频），也可在导出时随文件写入；
  - **10 段均衡器**（60/170/310/600/1k/3k/6k/12k/14k/16k Hz，±12 dB，6 套预设）+ 横向拖动滑块；
  - **转码**：mp3 / m4a / wav / flac，标注当前型号是否支持；
  - **歌词**：载入/扫描目录匹配 `.lrc`、逐行编辑文本与时间、±0.1s/±0.5s/±1s 微调、对齐当前播放位置、全局 offset、保存同名 `.lrc`；
  - **音频编辑**：裁切起点/终点、淡入/淡出、音量微调；
  - **导出**：可改作者/名称，目标选本机媒体库（`music/`）或 WALKMAN（`MUSIC/`），按「作者-媒体名称/<作者-名称.ext>」布局单向写入并附同名 `.lrc`（不经过扁平双向同步）。
  - 标题栏「导入音频…」或把文件拖进工作室窗口导入；导入即成为当前播放源。所有 ffmpeg 处理在「渲染/导出/试听预览」时执行（预览走后台线程+独立 ffplay，不干扰主播放器），渲染路径零 I/O。
- **设置窗口**：独立 Wayland 窗口（主界面点「设置」打开），含配色主题（8 套预设 + 自定义 `#RRGGBB` 强调色 + 深/浅底切换，持久化到 `~/.config/powernwz/theme`）、媒体库路径、自动同步开关、音量、自动转码开关、索尼官方说明书入口。`F2` 可快速切换深/浅底并保留当前强调色。
- **窗口**：xdg-shell + xdg-decoration（请求 KWin 画系统标题栏/边框），键盘/鼠标/xkbcommon。
- **外观**：图标用 Phosphor Icons (fill)，logo 来自 `assets/logo.png`（SVG 源），都渲染成 PNG 内嵌；logo 按主题映射灰阶（深色下亮、浅色下暗）。视图切换 140ms 淡入，列表滚动带缓动。

## 构建与运行

依赖：`wayland-client` >= 1.20（1.21+ 启用高精度滚轮 `axis_value120`）、`wayland-cursor`、`xkbcommon`、`freetype2`、`fontconfig`；运行时 `ffplay`/`ffmpeg`/`pactl`；协议 XML 随仓库（`proto/`）。

```sh
make                              # 生成 powernwz
./powernwz                        # 默认 /run/media/$USER/WALKMAN
./powernwz <挂载点>               # 指定设备根
./powernwz --maximized            # 启动即最大化
```

WALKMAN 未连接时程序照常以**离线模式**打开（可浏览设置、编辑媒体库）；插入设备后每秒自动检测并刷新媒体库，断开时自动停止播放。

**离线时自动改用本机媒体库**：设备未连接且设置里配了媒体库路径时，列表/搜索/播放/SenseMe 分析直接读该路径（`music/`、`Podcast/`，目录名不区分大小写；没有 `music/` 时扫根下音频）。设备插入后自动切回设备；同步与导入只在设备在线时可用（离线点同步/拖文件会提示）。

HiDPI：按 `wl_output` 的 scale 渲染缓冲区并用 `wl_surface_set_buffer_scale`，画面不糊。窗口支持最大化（F11 切换或双击系统标题栏），尺寸变化时重建缓冲区、布局自适应。字体为 Inter SemiBold + Noto Sans CJK SC Bold，字号加大。

命令行：

```sh
./powernwz --set-library <本机媒体库路径>        # 设置同步用媒体库
./powernwz --sync-now <本机媒体库> <设备根>      # 一次性双向同步
./powernwz --list-models                         # 打印型号能力数据库
```

## 型号能力数据库

`data/models.json` 是唯一事实来源，构建时由 `tools/gen_models.py` 内嵌成 `src/models_data.h`（离线可用）。每个型号一条：

```json
{
  "id": "NWZ-E470",
  "series": "NWZ-E470 Series",
  "match": ["NWZ-E47", "NWZ-E573"],
  "audio": ["mp3", "wma", "m4a", "mp4", "3gp", "wav"],
  "video": ["mp4", "m4v", "wmv"],
  "hires": false,
  "max_rate": 48000,
  "max_bits": 16,
  "manual": "https://helpguide.sony.net/gbmig/44252187/v1/cs/index.html"
}
```

- `match` 是型号匹配前缀（大小写不敏感子串），命中**最长**的那个条目；写 `["NWZ-E47"]` 就能盖住 E471/E473/E474/E475。
- `audio`/`video` 决定导入时哪些格式要转码；转码目标优先 mp3（不支持则 m4a）/mp4。
- `hires`/`max_rate`/`max_bits` 只做展示（侧栏与设置面板显示 Hi-Res 标记）。
- `manual` 为空 = 该型号走检索兜底（`site:helpguide.sony.net` 检索），不会失效。

**用户覆盖**：在 `~/.config/powernwz/models.json` 放同 `id` 的条目即可覆盖内置项；**字段级继承**——只写 `audio` 时，`match`/`video`/`manual` 等未写字段沿用内置值：

```json
{"models":[{"id":"NWZ-E470","audio":["mp3","m4a","wav"]}]}
```

改完 `data/models.json` 跑 `python3 tools/gen_models.py`（或直接 `make`，已加进依赖）。新增型号时请先实测 `manual` URL 返回 200，格式/Hi-Res 以索尼官方帮助指南《支持的格式》为准。

媒体库路径三种改法：① 设置面板点击输入框键盘输入后 Enter；② 打开设置面板后把文件夹拖进窗口；③ 上面命令行 `--set-library`。中文路径用 ② 或 ③ 最稳（无需输入法）。

## 重新生成内嵌资源

```sh
python3 tools/gen_icons.py      # 图标：11 个槽位，源在 tools/icons-svg/
python3 tools/gen_logo.py       # logo：assets/logo.png -> src/logo_data.h
python3 tools/gen_app_icons.py  # 应用图标：各尺寸 -> assets/app-icon/ 与 ~/.local/share/icons
```

应用图标（任务栏/桌面）用 `assets/logo.png` 原图直出，`~/.local/share/applications/powernwz.desktop`
里 `Icon=powernwz`、`StartupWMClass=powernwz` 与程序里的 `xdg_toplevel_set_app_id` 一致。

生成的头文件已加进 Makefile 依赖（`GENERATED_DEPS`），改完直接 `make` 会重建。
注意 `assets/icons/*.png` 与 `assets/logo.png` 实际是 Inkscape 存的 SVG 文本，扩展名不影响渲染。

## 发布

GitHub Actions 在每次发布（`v*` tag 推送到远端）时并行构建并上传以下安装包，见 `.github/workflows/release.yml`：

| 包 | 构建环境 | 文件 |
|---|---|---|
| 静态二进制包 | Ubuntu 22.04 | `powernwz-<版本>-linux-x86_64.tar.gz` |
| 源码包 | Ubuntu 22.04 | `powernwz-<版本>.tar.gz` |
| Debian/Ubuntu | `ubuntu:22.04` 容器 | `powernwz_<版本>_amd64.deb` |
| Fedora/RHEL | `fedora:41` 容器 | `powernwz-<版本>-1.fc41.x86_64.rpm` |
| Arch Linux | `archlinux:latest` 容器 | `powernwz-<版本>-1-x86_64.pkg.tar.zst` |
| AppImage | Ubuntu 22.04 + linuxdeploy | `powernwz-<版本>-x86_64.AppImage` |

本地也能打：

```sh
make deb VERSION=0.1.0            # 需要 dpkg-deb
make rpm-src VERSION=0.1.0        # 生成 dist/rpmbuild/，再跑 rpmbuild -bb
make source-tarball VERSION=0.1.0 # 恒为 powernwz-<版本>/ 目录，供 RPM/PKGBUILD 使用
```

## 快捷键

空格 播放/暂停 · ←/→ 上下首 · ↑/↓ 列表选择 · Enter 播放 · `/` 聚焦搜索 · `?` 帮助 · Esc 关闭面板/清搜索。

## 说明

- 电子说明书入口按当前型号打开索尼官方帮助指南（地址来自 `data/models.json` 的 `manual` 字段；未收录型号走 `site:helpguide.sony.net` 检索兜底，不在程序内编造说明内容）。核实记录见 `data/walkman_facts.md` 与 `data/helpguide_urls.md`。
- WALKMAN 是普通 USB 大容量存储，文件可直接读写；同步/导入按文件系统操作，不依赖 MTP。
- 拖拽接收走 `wl_data_device` 的 `text/uri-list`。
