# 许可

本仓库**自研源码**采用 MIT + NO CLAUDE License（`MITNC-1.0`）许可证，见 [`../LICENSE`](../LICENSE)。

以下三类内容不在上述 MITNC-1.0 授权范围内，各自保留独立许可或署名要求（英文版：[`LICENSING.md`](LICENSING.md)）：

## 随仓库携带的第三方源码

除注明处外均未修改；版权声明保留在各文件内部，各自适用下表所列许可。

| 文件 | 许可 | 说明 |
| --- | --- | --- |
| `components/media/third_party/dr_flac.h` | 公有领域或 MIT-0 | FLAC 解码器（mackron/dr_libs） |
| `components/media/third_party/minimp3.h` | CC0 / 公有领域 | MP3 解码器（lieff/minimp3） |
| `components/media/third_party/pngle/{pngle.c,pngle.h}` | MIT | PNG 解码器（kikuchan/pngle） |
| `components/media/third_party/pngle/miniz.{c,h}` | 公有领域（Unlicense） | miniz 1.15（richgel999/miniz）；通过 `components/media/CMakeLists.txt` 编译期宏重命名 `tinfl`/`mz_*` 避免与 ROM 符号冲突（不改动 `miniz.c` 源文件） |
| `components/media/third_party/tjpgd/*` | ChaN TJpgDec 条款（再分发源码须保留版权声明） | JPEG 解码器（ChaN） |
| `components/media/third_party/font/font8x8_basic.h` | 公有领域 | IBM VGA 8×8 字模 |

## 点阵字库

| 文件 | 许可 | 说明 |
| --- | --- | --- |
| `components/media/third_party/font/title_font8x16.h` | 项目 MITNC-1.0 | Audio 曲名自绘 8×16 细体拉丁字模 |
| `components/media/third_party/font/jp16.bin` | 公有领域 | 东云 Gothic 16 日文 16×16 点阵（固件嵌入副本，与卡上副本逐字节相同） |
| `sdcard/SYSTEM/FONT/JP16.BIN` | 公有领域 | 同上（SD 卡副本）；取字顺序见 [`docs/媒体.md`](../docs/媒体.md) |
| `sdcard/SYSTEM/FONT/UNIGBK.BIN` | 源自 FatFS `cc936.c`（ChaN，宽松许可） | Unicode ↔ GBK 对照表（174,336 B） |
| `GBK16.FON` | **本仓库不附带** | 中文点阵需用户自行拷至 SD 卡 `/sdcard/SYSTEM/FONT/` |

## 图像素材

### 主菜单壁纸（所有者授权）

- 作品：`source/menu-bg.png` 及其转换后的 `menu-bg-320x240.rgb565`、`menu-bg-240x320.rgb565`（各 153,600 B）。
- 授权：由设备所有者提供并授权纳入本仓库随固件分发，**非 Creative Commons 作品**，不得标注 CC 许可。

### 校园插画占位图（CC BY 3.0）

- 作品：`source/school.png` 及转换后的 `school-320x240.rgb565`、`school-240x320.rgb565`（仅用于 Gallery 占位）。
- 作者与来源：Homunculus，“Anime School Background”，https://opengameart.org/content/anime-school-background
- 许可：Creative Commons Attribution 3.0 Unported（CC BY 3.0），https://creativecommons.org/licenses/by/3.0/

### 菜单图标

六枚菜单瓦片（`icons/icon-{settings,gallery,video,audio,camera,modules}.rgb565a8`，66×66、13,068 B/枚）由 [`icons/make_icons.py`](icons/make_icons.py) 合成：

- **Google Material Symbols（Apache-2.0）**：`image`、`music_note`、`photo_camera`、`settings`，来源 https://github.com/google/material-design-icons（许可：https://github.com/google/material-design-icons/blob/master/LICENSE），经裁剪、反白与缩放嵌入 56×56 渐变超椭圆瓦片。
- **本仓库原创（无第三方署名要求）**：`icons/source/video.png` 与 `icons/source/modules.png`。

## 运行时第三方组件

ESP-IDF 托管组件（LVGL、esp32-camera、esp-sr、esp_codec_dev 等）及 lwIP（BSD-3-Clause）、LVGL 内置 Nayuki QR Code generator（MIT）遵守各自组件随附许可，由 [`main/idf_component.yml`](../main/idf_component.yml) 及 `camera`、`media`、`voice_control` 各组件的 `idf_component.yml` 声明，并统一锁定于 [`dependencies.lock`](../dependencies.lock)。
