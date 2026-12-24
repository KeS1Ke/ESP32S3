# Licensing

This repository's own source code is under the MIT + NO CLAUDE License (`MITNC-1.0`) — see [`../LICENSE`](../LICENSE).

Three categories outside that MITNC-1.0 grant keep their own licenses or attribution terms (Chinese version: [`LICENSING.zh-CN.md`](LICENSING.zh-CN.md)):

## Bundled Third-Party Source

Unmodified unless noted; copyright notices remain in the source files.

| File | License | Notes |
| --- | --- | --- |
| `components/media/third_party/dr_flac.h` | Public domain or MIT-0 | FLAC decoder (mackron/dr_libs) |
| `components/media/third_party/minimp3.h` | CC0 / public domain | MP3 decoder (lieff/minimp3) |
| `components/media/third_party/pngle/{pngle.c,pngle.h}` | MIT | PNG decoder (kikuchan/pngle) |
| `components/media/third_party/pngle/miniz.{c,h}` | Public domain (Unlicense) | miniz 1.15 (richgel999/miniz); `tinfl`/`mz_*` symbols are renamed via compile definitions in `components/media/CMakeLists.txt` (`miniz.c` itself is unmodified) |
| `components/media/third_party/tjpgd/*` | ChaN TJpgDec terms (source redistributions must retain copyright notice) | JPEG decoder (ChaN) |
| `components/media/third_party/font/font8x8_basic.h` | Public domain | IBM VGA 8×8 glyphs |

## Bitmap Fonts

| File | License | Notes |
| --- | --- | --- |
| `components/media/third_party/font/title_font8x16.h` | Project MITNC-1.0 | Original thin 8×16 Latin bitmaps for Audio titles |
| `components/media/third_party/font/jp16.bin` | Public domain | Shinonome Gothic 16 Japanese 16×16 bitmap font (firmware copy, byte-identical to SD copy) |
| `sdcard/SYSTEM/FONT/JP16.BIN` | Public domain | Same font for the SD card; lookup order in [`docs/媒体.md`](../docs/媒体.md) |
| `sdcard/SYSTEM/FONT/UNIGBK.BIN` | Derived from FatFS `cc936.c` (ChaN, permissive) | Unicode ↔ GBK table (174,336 B) |
| `GBK16.FON` | **Not shipped** | Must be placed by the user under `/sdcard/SYSTEM/FONT/` for Chinese glyphs |

## Artwork

### Main Menu Wallpaper Source (Owner-Authorized)

- Work: `source/menu-bg.png` (archived menu wallpaper source; `menu-bg-*.rgb565` blobs are no longer generated or embedded in firmware).
- Terms: Provided by the device owner and authorized for inclusion and redistribution in this repository. **Not** a Creative Commons work; do not claim CC licensing.

### Gallery Placeholder Illustration (CC BY 3.0)

- Work: `source/school.png` and converted `school-320x240.rgb565`, `school-240x320.rgb565` (Gallery placeholder only).
- Author & Source: Homunculus, "Anime School Background", https://opengameart.org/content/anime-school-background
- License: Creative Commons Attribution 3.0 Unported (CC BY 3.0), https://creativecommons.org/licenses/by/3.0/

### Menu Icons

The six menu tiles (`icons/icon-{settings,gallery,video,audio,camera,modules}.rgb565a8`, 66×66, 13,068 B each) are composited by [`icons/make_icons.py`](icons/make_icons.py):

- **Google Material Symbols (Apache-2.0)**: `image`, `music_note`, `photo_camera`, `settings` from https://github.com/google/material-design-icons (license: https://github.com/google/material-design-icons/blob/master/LICENSE), cropped, recolored white, and composited onto 56×56 gradient squircles.
- **Repository originals (no third-party attribution)**: `icons/source/video.png` and `icons/source/modules.png`.

## Managed Runtime Components

ESP-IDF managed components (LVGL, esp32-camera, esp-sr, esp_codec_dev, etc.), lwIP (BSD-3-Clause), and LVGL's bundled Nayuki QR Code generator (MIT) retain their own licenses; dependencies are declared in [`main/idf_component.yml`](../main/idf_component.yml) and per-component `idf_component.yml` manifests (`camera`, `media`, `voice_control`), and locked in [`dependencies.lock`](../dependencies.lock).
