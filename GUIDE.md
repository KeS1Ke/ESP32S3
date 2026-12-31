[Project home](README.md)

# ESP32-S3 Media

**English** · [Simplified Chinese](GUIDE.zh-CN.md)

Multimedia firmware for ESP32-S3, built on ESP-IDF 5.5.5 and LVGL 9.2.0. Six menu tiles open **Setting, Gallery, Video, Audio, Camera, and Modules**, with four-way orientation driven by the SC7A20H accelerometer.

## Features

| Page | Capabilities |
| --- | --- |
| Setting | On-device Wi-Fi setup, rotation & accent settings, opt-in offline voice control, and LAN phone control (**Scan QR** / **Address mode**) |
| Gallery | Fullscreen SD picture viewer with prefetch, zoom, and file deletion |
| Video | AVI/MJPEG + PCM16 or MP3 audio; short K0 pauses/resumes, K1/K2 adjusts volume, hold K0 + K1/K2 switches clips |
| Audio | SD music playback (MP3/FLAC/WAV), 16 px bitmap marquee title, track stepping, and touch volume slider |
| Camera | GC0308 DVP live preview, preview transform toggles, and JPEG still capture |
| Modules | 5-bit persisted module mask and `APPLY & REBOOT`; disabled tiles are hidden and their boot steps are skipped after reboot |

## Boot Chain

`main/main.c` runs an 8-step boot sequence: resource report, settings load, board bring-up, conditional Wi-Fi / media / voice initialization gated by the saved module mask, followed by idle phone-control HTTP init and UI startup. Failures warn without aborting later steps.

```mermaid
flowchart LR
  app["app_main"] --> guard["resource_guard_boot_report"]
  guard --> set["settings_store_init / load"]
  set --> board["board_init(media_module)"]
  board --> wifi["wifi_init — Setting enabled"]
  wifi --> media["media_start — any media module"]
  media --> voice["voice_control_init — Audio enabled"]
  voice --> remote["remote_control_init"]
  remote --> ui["ui_start"]
```

## Documentation

Topic handbooks are maintained in Chinese as a single source of truth alongside the repository-level English agent guide and glossary. For schemas, registers, and UI tokens, treat source code as authoritative.

- **Agent routing & boundaries**: [`AGENTS.md`](AGENTS.md)
- **Domain glossary**: [`GLOSSARY.md`](GLOSSARY.md)
- **Chinese handbooks**: [Framework](docs/框架.md), [Board](docs/板级.md), [Display & Rotation](docs/显示与旋转.md), [UI](docs/界面.md), [Media](docs/媒体.md), [Wi-Fi Provisioning](docs/配网.md), [Phone Control](docs/手机控制.md), [Camera](docs/摄像头.md), [Voice Control](docs/语音控制.md), [Resource Lifecycle](docs/资源生命周期.md), [Hardware Components](docs/器件.md), [Build & Assets](docs/构建与素材.md), [Flashing & Acceptance](docs/烧录与验收.md)
- **ADRs**: [ADR 0001](docs/adr/0001-v4-ui-supersedes-cd-player.md), [ADR 0003](docs/adr/0003-phone-preview-and-media-upload.md)
- **Host tests**: [`tests/README.md`](tests/README.md)

Local chip and board PDFs reside in workspace `instruction/` (uncommitted); distilled hardware notes live in [the hardware components handbook](docs/器件.md).

## Build and Flash

From the repository root in an ESP-IDF 5.5.5 PowerShell environment (replace `<PORT>` with the board's USB-Serial/JTAG COM port):

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

A full flash must include all four images (bootloader, partition table, app, and the `0x410000` speech model); see [the flashing & acceptance handbook](docs/烧录与验收.md). Component dependencies are declared in [`main/idf_component.yml`](main/idf_component.yml) and per-component `idf_component.yml` manifests (`camera`, `media`, `voice_control`), and pinned in [`dependencies.lock`](dependencies.lock).

## License

The firmware's own source code is under the **MIT + NO CLAUDE License (`MITNC-1.0`)** — see [`LICENSE`](LICENSE) (MIT-style permissive terms for everyone except Anthropic, PBC). Third-party decoders, bitmap fonts, and artwork carry separate licenses documented in [`assets/LICENSING.md`](assets/LICENSING.md).
