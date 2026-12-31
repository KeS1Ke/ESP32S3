# ESP32-S3 Media

**English** · [Simplified Chinese](README.zh-CN.md)

Multimedia firmware built with ESP-IDF 5.5.5 and LVGL 9.2.0. Browse photos, play music and video from an SD card, or preview and capture photos with a GC0308 camera.

- Rotate the display automatically and enable individual modules.
- Control playback with offline voice commands or a phone on the local network.

## Build and flash

Check the [board wiring](docs/板级.md) first. From the repository root in an ESP-IDF PowerShell session, replace `<PORT>` with the board’s serial port.

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

A full flash includes the bootloader, partition table, app, and speech model at `0x410000`.

[User and developer guide](GUIDE.md) · [Flashing checklist](docs/烧录与验收.md) · [Third-party licenses](assets/LICENSING.md) · [License](LICENSE)
