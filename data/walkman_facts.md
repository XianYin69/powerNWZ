# Sony WALKMAN 型号能力核实表（第 1 片）

采集时间 2026-12-23；全部 URL 均为索尼官方 `helpguide.sony.net`，实测 HTTP 200 并解析正文。
字段含义：最高采样率/位深按官方《支持的格式》中无损 PCM/FLAC/AIFF 等条目取最大值；视频栏 `none` = 官方《支持的格式》只有「音乐」段、无视频段，按官方规范不支持视频播放（Android 机型理论上可装第三方播放器，不在本表范围）。容量指内置容量（官方《规格》），另有 microSD 支持的机型单列。

| 型号 | 音频格式 | FLAC | 最高采样率/位深 | 视频格式 | 来源URL | 可信度 |
|---|---|---|---|---|---|---|
| NWZ-E470/E570 (E473/E474/E475/E573/E574/E575) | MP3(.mp3), WMA(.wma), AAC-LC(.mp4/.m4a/.3gp), Linear PCM(.wav) | 否 | 48 kHz / 16 bit（Linear PCM 1411 kbps, 44.1 kHz；MP3/AAC 48 kHz） | AVC H.264 + MPEG-4(.mp4/.m4v, 最大720×480/30fps), WMV9(.wmv)；音频 AAC-LC/WMA | https://helpguide.sony.net/gbmig/44252187/v1/cs/contents/16/01/01/01.html | 高（官方中文规格页） |
| NWZ-B183/B183F | MP3(.mp3), WMA(.wma) | 否 | 48 kHz / (位深 unknown，仅列 MP3/WMA 码率) | none（无视频段） | https://helpguide.sony.net/dmp/nwzb180/v1/zh-cn/contents/TP0000388176.html ; 规格 https://helpguide.sony.net/dmp/nwzb180/v1/zh-cn/contents/TP0000388205.html | 高 |
| NWZ-A15/A17 | MP3, WMA, FLAC, Linear PCM(.wav), AAC/HE-AAC(.mp4/.m4a/.3gp), Apple Lossless, AIFF | 是 | 192 kHz / 24 bit（官方未给 Hi-Res 标志说明，但 192 kHz/24 bit 属 Hi-Res；FLAC 段未列位深，同页 Apple Lossless/AIFF 列 16/24 bit） | AVC H.264 + MPEG-4(.mp4/.m4v, 最大720×480), WMV9(.wmv) | https://helpguide.sony.net/dmp/nwza10/v1/zh-cn/contents/TP0000544434.html ; 规格 https://helpguide.sony.net/dmp/nwza10/v1/zh-cn/contents/TP0000544430.html | 高 |
| NWZ-F886/F887 | MP3, WMA, FLAC, Linear PCM(.wav), AAC/HE-AAC(.mp4/.m4a/.3gp), Apple Lossless, AIFF, DSD(.dsf/.dff, 2.8224 MHz, 需固件 1.20+) | 是 | 192 kHz / 24 bit（DSD 1 bit/2.8224 MHz；Hi-Res） | AVC H.264 + MPEG-4(.mp4/.m4v, 最大1920×1080), WMV9(.wmv) | https://helpguide.sony.net/dmp/nwzf880/v1/zh-cn/contents/TP0000229732.html | 高 |
| NW-ZX1 | MP3, WMA, FLAC, Linear PCM(.wav), AAC/HE-AAC(.mp4/.m4a/.3gp), Apple Lossless, AIFF, DSD(.dsf/.dff, 2.8224 MHz, 固件 1.10+) | 是 | 192 kHz / 24 bit（DSD 1 bit/2.8224 MHz；Hi-Res） | AVC H.264 + MPEG-4(.mp4/.m4v, 最大1920×1080/20Mbps), WMV9(.wmv) | https://helpguide.sony.net/dmp/nwzzx1/v1/zh-cn/contents/TP0000333992.html ; 规格 https://helpguide.sony.net/dmp/nwzzx1/v1/zh-cn/contents/TP0000333986.html | 高 |
| NW-ZX2 | MP3, WMA, FLAC, Linear PCM(.wav), AAC/HE-AAC(.mp4/.m4a/.3gp), Apple Lossless, AIFF, DSD(.dsf/.dff, 2.8224/5.6448 MHz) | 是 | 192 kHz / 24 bit（DSD 1 bit/5.6448 MHz；Hi-Res） | AVC H.264 + MPEG-4(.mp4/.m4v, 最大1920×1080), WMV9(.wmv) | https://helpguide.sony.net/dmp/nwzx2/v1/zh-cn/contents/TP0000650180.html ; 规格 https://helpguide.sony.net/dmp/nwzx2/v1/zh-cn/contents/TP0000650191.html | 高 |
| NW-ZX100/ZX100HN | MP3, WMA, FLAC, Linear PCM(.wav), AAC/HE-AAC(.mp4/.m4a/.3gp), Apple Lossless, AIFF, DSD(.dsf/.dff, 2.8224/5.6448 MHz) | 是 | 192 kHz / 24 bit（Hi-Res：>44.1kHz/16bit 显示 HR 标志） | none（《支持的格式》仅音乐段） | https://helpguide.sony.net/dmp/nwzx100/v1/zh-cn/contents/TP0001024555.html ; 规格 https://helpguide.sony.net/dmp/nwzx100/v1/zh-cn/contents/TP0001024566.html | 高 |
| NW-E393/E394/E395 | MP3, WMA, Linear PCM(.wav), AAC(.mp4/.m4a/.3gp) | 否 | 48 kHz / 16 bit（Linear PCM 1411 kbps/44.1kHz） | none | https://helpguide.sony.net/dmp/nwe390/v1/zh-cn/contents/TP0000898808.html ; 规格 https://helpguide.sony.net/dmp/nwe390/v1/zh-cn/contents/TP0000898805.html | 高 |
| NW-WS413/WS414 | MP3, WMA, Linear PCM(.wav), AAC(.mp4/.m4a/.3gp) | 否 | 48 kHz / 16 bit（Linear PCM 1411 kbps/44.1kHz） | none | https://helpguide.sony.net/dmp/nwws410/v1/zh-cn/contents/TP0000898052.html ; 规格 https://helpguide.sony.net/dmp/nwws410/v1/zh-cn/contents/TP0000898062.html | 高 |
| NW-WS623/WS625 | MP3, WMA, FLAC, Linear PCM(.wav), AAC(.mp4/.m4a/.3gp) | 是（仅 16 bit, ≤48 kHz，非 Hi-Res） | 48 kHz / 16 bit | none | https://helpguide.sony.net/dmp/nwws620/v1/zh-cn/contents/TP0001406943.html ; 规格 https://helpguide.sony.net/dmp/nwws620/v1/zh-cn/contents/TP0001406937.html | 高 |
| NW-A35/A35HN/A36HN/A37HN | MP3, WMA, FLAC, Linear PCM(.wav), AAC/HE-AAC(.mp4/.m4a/.3gp), Apple Lossless, AIFF, DSD(.dsf/.dff, 2.8224/5.6448/11.2896 MHz) | 是 | 192 kHz / 24 bit（DSD 1 bit/11.2896 MHz；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwa30/v1/zh-cn/contents/TP0001218061.html ; 规格 https://helpguide.sony.net/dmp/nwa30/v1/zh-cn/contents/TP0001218072.html | 高 |
| NW-A45/A45HN/A46HN/A47 | MP3, WMA, FLAC, WAV, AAC/HE-AAC, Apple Lossless, AIFF, DSD(.dsf/.dff), APE(.ape), MQA(.mqa.flac) | 是 | 192 kHz / 24 bit（DSD 1 bit/11.2896 MHz；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwa40/v1/zh-cn/contents/TP0001449595.html ; 规格 https://helpguide.sony.net/dmp/nwa40/v1/zh-cn/contents/TP0001449606.html | 高 |
| NW-A55/A55HN/A56/A56HN/A57 | MP3, WMA, FLAC, WAV, AAC/HE-AAC, Apple Lossless, AIFF, DSD, APE, MQA | 是 | 384 kHz / 24 bit（WAV/AIFF 32 bit 浮点/整数；DSD 1 bit/11.2896 MHz；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwa50/v1/zh-cn/contents/TP0001691621.html ; 规格 https://helpguide.sony.net/dmp/nwa50/v1/zh-cn/contents/TP0001691632.html | 高 |
| NW-A100TPS/A105/A105HN/A106/A106HN | 同上（MP3, WMA, FLAC, WAV, AAC/HE-AAC, Apple Lossless, AIFF, DSD, APE, MQA） | 是 | 384 kHz / 32 bit（WAV/AIFF 32 bit；FLAC 384 kHz/24 bit；DSD 11.2896 MHz；>352.8 kHz 降频播放；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwa100/v1/zh-cn/contents/TP0002734567.html ; 规格 https://helpguide.sony.net/dmp/nwa100/v1/zh-cn/contents/TP0002734589.html | 高 |
| NW-A306 | MP3, WMA, FLAC, WAV, AAC/HE-AAC, Apple Lossless, AIFF, DSD, APE, MQA | 是 | 384 kHz / 32 bit（FLAC 384 kHz/24 bit；DSD 11.2896 MHz；>352.8 kHz 降频播放；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/1301/v1/zh-cn/contents/TP1000843163.html ; 规格 https://helpguide.sony.net/dmp/1301/v1/zh-cn/contents/TP1000843160.html | 高 |
| NW-ZX300/ZX300A | MP3, WMA, FLAC, WAV, AAC/HE-AAC, Apple Lossless, AIFF, DSD, APE, MQA | 是 | 384 kHz / 32 bit（FLAC 384 kHz/24 bit；DSD 11.2896 MHz；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwzx300/v1/zh-cn/contents/TP0001551449.html ; 规格 https://helpguide.sony.net/dmp/nwzx300/v1/zh-cn/contents/TP0001551445.html | 高 |
| NW-ZX505/ZX507 | 同上 | 是 | 384 kHz / 32 bit（Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwzx500/v1/zh-cn/contents/TP0002734530.html ; 规格 https://helpguide.sony.net/dmp/nwzx500/v1/zh-cn/contents/TP0002734583.html | 高 |
| NW-ZX706/ZX707 | 同上 | 是 | 384 kHz / 32 bit（Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/1302/v1/zh-cn/contents/TP1000843186.html ; 规格 https://helpguide.sony.net/dmp/1302/v1/zh-cn/contents/TP1000843183.html | 高 |
| NW-ZX900 | 同上 | 是 | 384 kHz / 32 bit（Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/1303/v1/zh-cn/contents/TP1002318485.html ; 规格 https://helpguide.sony.net/dmp/1303/v1/zh-cn/contents/TP1002318482.html | 高 |
| NW-WM1A/WM1Z | MP3, WMA, FLAC, WAV, AAC/HE-AAC, Apple Lossless, AIFF, DSD, APE, MQA | 是 | 384 kHz / 32 bit（FLAC 384 kHz/24 bit；DSD 11.2896 MHz；Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwwm1/v1/zh-cn/contents/TP0001449462.html ; 规格 https://helpguide.sony.net/dmp/nwwm1/v1/zh-cn/contents/TP0001449454.html | 高 |
| NW-WM1AM2/NW-WM1ZM2 | 同上 | 是 | 384 kHz / 32 bit（Hi-Res 显示 HR） | none | https://helpguide.sony.net/dmp/nwwm1m2/v1/zh-cn/contents/TP1000543973.html ; 规格 https://helpguide.sony.net/dmp/nwwm1m2/v1/zh-cn/contents/TP1000543970.html | 高 |

## 容量（官方《规格》页）
- NWZ-E470/E570：4/8/16 GB（E473/E573=4GB，E474/E574=8GB，E475/E575=16GB）
- NWZ-B183/B183F：4 GB；NW-E393/E394/E395：4/8/16 GB；NW-WS413/414：4/8 GB；NW-WS623/625：4/16 GB
- NWZ-A15=16 GB, A17=64 GB；NW-A35/A35HN=16 GB, A36HN=32 GB, A37HN=64 GB
- NW-A45/A45HN=16 GB, A46HN=32 GB, A47=64 GB；NW-A55/A55HN=16 GB, A56/A56HN=32 GB, A57=64 GB
- NW-A100TPS/A105/A105HN=16 GB, A106/A106HN=32 GB；NW-A306=32 GB（约18 GB 可用）
- NW-ZX1=unknown（规格页未列容量文本）；NW-ZX2=128 GB；NW-ZX100/ZX100HN=128 GB
- NW-ZX300=64 GB, ZX300A=16 GB；NW-ZX505=16 GB, ZX507=64 GB；NW-ZX706=32 GB, ZX707=64 GB；NW-ZX900=64 GB
- NW-WM1A=128 GB, WM1Z=256 GB；NW-WM1AM2=128 GB, WM1ZM2=256 GB
- microSD 扩展：NWZ-A15/A17、NW-ZX2（microSDXC 64GB+）；NW-A35/A45/A55/A100/A306、NW-ZX300/ZX505/ZX706/ZX900、NW-WM1 系列均支持 microSD/microSDHC/microSDXC

## 未核实与边界
- `NWZ-E583/E584/E585` 帮助指南仅捷克语 (`dmp/nwze580/v1/cs/index.html`)，本次未解析格式页；容量/格式/视频标 unknown。
- `NWZ-W273S/W274S` 帮助指南首页 200，但未找到规格/格式页（contentslist01 404）；unknown。
- 新世代 Android 机型（A100/A306/ZX505/ZX706/ZX900/WM1AM2 等）官方《支持的格式》只列音乐，无视频段 → 表内记 none（内置 WALKMAN 播放器不支持视频；用户侧安装 Android 第三方播放器不在索尼官方规格范围）。
- 全部「支持」均受版权保护限制（DRM 文件不可播放），且 4 GB（APE 2 GB）以上单文件不可播放；采样率不保证所有编码器兼容。
