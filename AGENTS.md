# ESP32-S3 Media Firmware

ESP32-S3 media firmware on ESP-IDF 5.5.5 + LVGL 9.2.0. The repository root is the ESP-IDF firmware project root.

## Architecture Boundaries

- **One-way layering**: `components/ui` talks to `board`, `media`, `camera`, `wifi`, `settings_store`, `voice_control`, and `remote_control` exclusively through their public headers; `ui` never touches I²C, SPI, or SD files directly.
- **Thread ownership**: Mutate LVGL widgets only on the LVGL task; serialize multi-step I²C0 transactions with `board_i2c_lock()`; SD mounting belongs exclusively to `components/board/src/board_sd.c` and runs before the first LCD SPI transfer when any media module is enabled.
- **Language boundary**: Keep `components/ui`, `components/media`, `components/settings_store`, and `components/resource_guard` in pure C17. Use C++23 (`-fno-exceptions -fno-rtti`) only for RAII, hardware, storage, and protocol wrappers; expose C headers and `esp_err_t` across component boundaries (with `board_i2c_guard.hpp` as the sole C++ RAII header exception for C++ components).
- **Explicit registration**: List every new source file, dependency, and embedded asset in the component `CMakeLists.txt` (`SRCS`, `REQUIRES`, `EMBED_FILES`).
- **Protected trees**: Leave `managed_components/` unmodified (the `esp-sr` space-path linker fix lives in `CMakeLists.txt`). Keep `instruction/` as local, uncommitted hardware reference manuals.

## Key Commands

Run from the repository root:

- **ESP-IDF shell**: Set `IDF_PYTHON_ENV_PATH` to the local ESP-IDF Python 3.11 venv before sourcing `export.ps1`.
- **Build**: `idf.py --no-ccache build` (or `ninja -C build` once configured).
- **Full flash**: Flash all four images in `build/flash_args` (bootloader, partition table, app, and `0x410000` speech model): `idf.py -p <PORT> flash`, or from `build/`: `python -m esptool --chip esp32s3 -p <PORT> -b 460800 --before default_reset --after hard_reset write_flash @flash_args`.
- **Serial boot capture**: Clear `dtr=False` before pulsing `rts` on native USB-Serial/JTAG, then read at `115200` baud (holding DTR low traps the chip in download mode).
- **Verification**: Run `python tests/run_doc_sync_tests.py`, `python assets/icons/make_icons.py --check`, and relevant `python tests/run_*_tests.py` suites (full list in [`tests/README.md`](tests/README.md)).

## Documentation Map

Consult source code as the single source of truth for schemas, registers, and widget coordinates; reach for the docs below when the matching topic arises:

- **Terminology & canonical names**: [`GLOSSARY.md`](GLOSSARY.md)
- **Boot chain, task map, or adding a feature page**: [`docs/框架.md`](docs/框架.md)
- **I²C0/SPI2 bus sharing, AW9523 power-up, keys, or GC0308 wiring**: [`docs/板级.md`](docs/板级.md)
- **ST7789 refresh trade-offs, orientation states, or touch mapping**: [`docs/显示与旋转.md`](docs/显示与旋转.md)
- **UI navigation, page controls, or module gating rules**: [`docs/界面.md`](docs/界面.md)
- **SD layout, image/AVI/audio/font pipelines, or text-encoding trade-offs**: [`docs/媒体.md`](docs/媒体.md)
- **On-device Wi-Fi setup or plaintext credential boundary**: [`docs/配网.md`](docs/配网.md)
- **Phone HTTP console pairing, routes, security boundary, or upload protocol**: [`docs/手机控制.md`](docs/手机控制.md)
- **GC0308 camera HAL, preview transforms, or still capture**: [`docs/摄像头.md`](docs/摄像头.md)
- **Offline voice state machine, MultiNet6 model partition, or Audio gating**: [`docs/语音控制.md`](docs/语音控制.md)
- **On-demand memory cleanup, shared dependencies, or `resource_guard` thresholds**: [`docs/资源生命周期.md`](docs/资源生命周期.md)
- **Part datasheets, hardware errata, or schematic verification gaps**: [`docs/器件.md`](docs/器件.md)
- **Partitions, embedded assets, or third-party licensing**: [`docs/构建与素材.md`](docs/构建与素材.md), [`assets/LICENSING.zh-CN.md`](assets/LICENSING.zh-CN.md)
- **Flashing recovery or power-on acceptance checks**: [`docs/烧录与验收.md`](docs/烧录与验收.md)
- **Irreversible design trade-offs (ADRs)**: [`docs/adr/0001-v4-ui-supersedes-cd-player.md`](docs/adr/0001-v4-ui-supersedes-cd-player.md), [`docs/adr/0003-phone-preview-and-media-upload.md`](docs/adr/0003-phone-preview-and-media-upload.md)
