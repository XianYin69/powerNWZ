# WALKMAN 官方帮助指南直达 URL（实测）

采集时间：2026-12-23 · 全部由 `curl -L -A "<Chrome UA>" -w "%{http_code}|%{url_effective}"` 实测，
逐条记录 HTTP 状态码与最终跳转 URL。

## 表

| 型号（官方手册封面机型名） | URL | HTTP | 最终 URL (effective) | 是否验证过 |
|---|---|---|---|---|
| NWZ-E470 Series (E473/E474/E475/E573-E575) | https://helpguide.sony.net/gbmig/44252187/v1/zh-cn/index.html | 200 | 同输入（无跳转） | 是（title=`NWZ-E470 Series \| WALKMAN帮助指南`） |
| NWZ-A15/A17 | https://helpguide.sony.net/dmp/nwza10/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含 “Digital Media Player NWZ-A15/A17”） |
| NWZ-B183/B183F | https://helpguide.sony.net/dmp/nwzb180/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含 “NWZ-B183/B183F”） |
| NWZ-E583/E584/E585 | https://helpguide.sony.net/dmp/nwze580/v1/cs/index.html | 200 | 同输入 | 是（正文捷克语；**该机型无 zh-cn/zh-tw**，见下表） |
| NWZ-F886/F887 | https://helpguide.sony.net/dmp/nwzf880/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含 “WALKMAN NWZ-F886/F887”） |
| NWZ-W273S/W274S | https://helpguide.sony.net/dmp/nwzw270s/v1/zh-cn/index.html | 200 | 同输入 | 是（title=`NWZ-W270S Series \| WALKMAN帮助指南`） |
| NW-E393/E394/E395 | https://helpguide.sony.net/dmp/nwe390/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含 “NW-E393/E394/E395”） |
| NW-A35/A35HN/A36HN/A37HN | https://helpguide.sony.net/dmp/nwa30/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-A45/A45HN/A46HN/A47 | https://helpguide.sony.net/dmp/nwa40/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-A55/A55HN/A56/A56HN/A57 | https://helpguide.sony.net/dmp/nwa50/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-A100TPS/A105/A105HN/A106/A106HN | https://helpguide.sony.net/dmp/nwa100/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-A306 | https://helpguide.sony.net/dmp/1301/v1/zh-cn/index.html | 200 | 同输入 | 是（title=`NW-A306 \| 帮助指南 \| 首页`） |
| NW-ZX100/ZX100HN | https://helpguide.sony.net/dmp/nwzx100/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含机型名） |
| NW-ZX2 | https://helpguide.sony.net/dmp/nwzx2/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含机型名） |
| NW-ZX300/ZX300A | https://helpguide.sony.net/dmp/nwzx300/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-ZX505/ZX507 | https://helpguide.sony.net/dmp/nwzx500/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-ZX706/NW-ZX707 | https://helpguide.sony.net/dmp/1302/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-ZX900 | https://helpguide.sony.net/dmp/1303/v1/zh-cn/index.html | 200 | 同输入 | 是（title=`NW-ZX900 \| 帮助指南 \| 首页`） |
| NW-WM1A/WM1Z | https://helpguide.sony.net/dmp/nwwm1/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-WM1AM2/NW-WM1ZM2 | https://helpguide.sony.net/dmp/nwwm1m2/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| NW-WS413/WS414 | https://helpguide.sony.net/dmp/nwws410/v1/zh-cn/index.html | 200 | 同输入 | 是（正文含机型名） |
| NW-WS623/WS625 | https://helpguide.sony.net/dmp/nwws620/v1/zh-cn/index.html | 200 | 同输入 | 是（title 含机型名） |
| （兜底）帮助指南产品线索引 | https://helpguide.sony.net/networkplayer/ | 200 | 同输入 | 是（只列 NSZ-GS7 各语言版，不含 WALKMAN 目录，仅作最后兜底） |

同一批数据另存为机器可读表：`data/helpguide_urls.tsv`（`型号 | URL | 状态码 | effective | 已验证`，竖线分隔）。

## 语言可用性（同一 slug 下各语言 index.html 的实测 200 清单）

| slug | 可用语言 |
|---|---|
| gbmig/44252187 (NWZ-E470) | zh-cn, cs |
| dmp/nwze580 (NWZ-E583/584/585) | cs, en, fr, de, es, it, nl, pt, ru —— **无 zh-cn / zh-tw** |
| dmp/1301 (NW-A306) | zh-cn, cs, zh-tw, en, ko, fr, de, es, it, nl, pt, ru |
| dmp/1302 (NW-ZX706/707) | zh-cn, zh-tw, en, ko, fr, ru —— **无 cs** |
| dmp/nwwm1m2 / nwws620 / nwzw270s / nwza10 / nwzb180 / nwzf880 / nwe390 | zh-cn, cs, zh-tw, en, ko, fr, de, es, it, nl, pt, ru |

注意：老机型手册的 `cs` 目录**其实是简体中文**（`gbmig/44252187/v1/cs/` 的 `lang="zh"`、正文为「帮助指南」），
而 `nwze580` 的 `cs` 才是捷克语。判定语言必须看 `<html lang>` / 正文，不能凭目录名。

## 找 URL 的可行方法（本机实测有效）

1. **搜索引擎 site: 检索**：`https://www.so.com/s?q=site%3Ahelpguide.sony.net+<型号>` 与
   `https://cn.bing.com/search?q=site%3Ahelpguide.sony.net+<型号>` 都能返回 helpguide 链接
   （so.com 一次能吐 5-7 条，bing 只给 1 条）。注意 `www.bing.com` 直连会 302 到 cn.bing.com，
   `-L` 跟随后仍 200。
2. **从子页反推 slug**：搜索结果里形如 `helpguide.sony.net/<slug>/v1/<lang>/contents/TPxxxx.html`，
   把 `<lang>` 换成 `zh-cn`、路径末段换成 `index.html` 即得首页。
3. **直猜 slug**：命名规律 = 型号去掉分隔符小写，如 `NW-A55` → `dmp/nwa50`、`NW-ZX507` → `dmp/nwzx500`；
   但新一代 Android 机是数字 ID（`NW-A306` → `dmp/1301`、`NW-ZX707` → `dmp/1302`、`NW-ZX900` → `dmp/1303`），
   猜不出时只能靠检索。
4. **不可用的入口**（已实测，别再试）：`helpguide.sony.net/` 根目录 404；`/robots.txt`、`/sitemap.xml` 404；
   `/dmp/`、`/gbmig/` 目录页 404；`dmp/nwzs760`、`dmp/nwze470`、`gbmig/44142748` 等猜测 slug 404。
5. **curl 无需伪装 UA**：本机 `curl` 不带 UA 也返回 200（带 Chrome UA 同样 200），`pdsh_fetch` 对该域名失败。

## 尚未覆盖 / 待确认

- NWZ-S760、NWZ-WH1、NWZ-EX710、nwzw380、nwwm2/3/4/5/6、NW-A307（除 A306 同手册外）、NWZ-E570/E783：
  检索未摸到 zh-cn 帮助指南；`dmp/nwws620`(WS623/625) 是能确认的较新 Sport 系列。
- 每个型号的「支持格式 / Hi-Res」原文在手册的 **规格（Specifications）→ 支持的文件格式** 一节，
  需按型号逐页取，本片未覆盖。
