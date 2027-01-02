# ESP32-S3 Media

Standalone ESP32-S3 multimedia firmware built with ESP-IDF and LVGL 9: SD-card audio and video playback, camera capture and gallery, LAN phone shutter control, and offline voice commands.

`ESP-IDF 5.5.5` · `LVGL 9.2.0` · `ESP32-S3R8` · [MITNC-1.0](LICENSE) · **English** · [Simplified Chinese](README.zh-CN.md)

![Functional overview of media playback, camera, and phone control](docs/media-en.svg)

*Illustrated overview of on-device apps and LAN phone control.*

## Target hardware

Board peripherals and pinouts differ across ESP32-S3 boards. Verify your schematic against [board wiring](docs/%E6%9D%BF%E7%BA%A7.md) and [component specs](docs/%E5%99%A8%E4%BB%B6.md) before flashing.

| Subsystem | Device | Bus / Notes |
| --- | --- | --- |
| MCU & Memory | ESP32-S3R8 + BY25Q128ES | 8 MB OSPI PSRAM, 16 MB Flash |
| Display & Touch | ST7789VW (240×320) + CHSC5432 | SPI2 (shared with SD) · I²C0 `0x2E` |
| Camera | GC0308 (QVGA RGB565) | DVP parallel · SCCB `0x21` |
| Audio & Mic | ES8311 + NS4150B + ES7210 | I²S0 + I²C0 (`0x18` / `0x40`) |
| Sensor & IO | SC7A20H + AW9523 | 4-way rotation (`0x19`) · power, reset & keys (`0x59`) |

## Build, flash, and SD layout

Create three folders at the root of the SD card and add at least one song and one photo for a first check:

```text
MUSIC/
  song.flac
PICTURE/
  photo.jpg
VIDEO/
  clip.avi
```

From the repository root in an ESP-IDF PowerShell session (replace `<PORT>` with your board's serial port):

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

A complete flash writes the bootloader, partition table, application, and the speech model at `0x410000`. See the [flashing checklist](docs/%E7%83%A7%E5%BD%95%E4%B8%8E%E9%AA%8C%E6%94%B6.md).

## On-device apps and controls

The home screen exposes **Settings**, **Gallery**, **Video**, **Audio**, **Camera**, and **Modules**. The SC7A20H accelerometer rotates display and touch coordinates across all four orientations.

- **Audio & Video**: Audio plays MP3, FLAC, and WAV with scrolling titles and a touch volume slider. Video plays AVI files containing MJPEG video and PCM16 or MP3 audio.

| Video playback action | Hardware key |
| --- | --- |
| Pause / resume | Tap `K0` |
| Volume up / down | Press `K1` or `K2` |
| Previous / next clip | Hold `K0` + press `K1` or `K2` |

- **Camera & Gallery**: Insert an SD card and open **Camera** for a live GC0308 preview, adjust orientation, capture JPEGs, and inspect or zoom saved photos in **Gallery**.
- **LAN phone remote**: Join the same trusted network and enable `HTTP :8080` in **Settings**. Scan the QR code or open the device address, enter the six-digit on-screen pairing code, and keep **Camera** open for [browser preview and shutter control](docs/%E6%89%8B%E6%9C%BA%E6%8E%A7%E5%88%B6.md). Disabling the service revokes the token; it starts disabled after every reboot.
- **Offline voice control**: Enable voice control for four Mandarin playback commands (play, pause, previous, next). Recognition runs locally via [`components/voice_control`](components/voice_control) without uploading audio or writing recordings to the SD card.

## Notes

- **Missing home tile**: Open **Modules**, apply your selection, and reboot. Disabled modules skip startup initialization; voice control requires Audio to be enabled.
- **AVI file fails to play**: Verify the underlying video and audio codecs—files sharing `.avi` can use unsupported encodings. See the [media format guide](docs/%E5%AA%92%E4%BD%93.md).

---

[User and developer guide](GUIDE.md) · [Board wiring](docs/%E6%9D%BF%E7%BA%A7.md) · [Flashing checklist](docs/%E7%83%A7%E5%BD%95%E4%B8%8E%E9%AA%8C%E6%94%B6.md) · [Third-party licenses](assets/LICENSING.md) · [License](LICENSE)
