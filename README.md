# ESP32-S3 Media

**English** · [Simplified Chinese](README.zh-CN.md)

Multimedia firmware built with ESP-IDF 5.5.5 and LVGL 9.2.0. Browse photos, play music and video from an SD card, or preview and capture photos with a GC0308 camera.

## Six home screen tiles

| Page | What you can do |
| --- | --- |
| Settings | Connect to Wi-Fi, pick an accent color, enable offline voice control, or connect a phone by QR code or address. |
| Gallery | Browse SD card images full screen, zoom in, and delete photos. |
| Video | Play MJPEG video in AVI files with PCM16 or MP3 audio. |
| Audio | Play MP3, FLAC, and WAV files with scrolling titles and touch volume control. |
| Camera | Preview the GC0308 feed, change its orientation, and capture JPEG photos. |
| Modules | Choose which features to load. Apply and reboot to hide disabled tiles. |

The SC7A20H accelerometer supports four display orientations. During video playback, tap `K0` to pause or resume, use `K1` or `K2` for volume, or hold `K0` while pressing either key to change clips.

## Prepare an SD card

Place media in these folders at the card root. For a first check, open a song in Audio and a photo in Gallery.

```text
MUSIC/
  song.flac
PICTURE/
  photo.jpg
VIDEO/
  clip.avi
```

[Media formats](docs/媒体.md) · [Phone control](docs/手机控制.md) · [Offline voice](docs/语音控制.md)

## Build and flash

Check the [board wiring](docs/板级.md) first. From the repository root in an ESP-IDF PowerShell session, replace `<PORT>` with the board’s serial port.

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

A full flash includes the bootloader, partition table, app, and speech model at `0x410000`.

[User and developer guide](GUIDE.md) · [Flashing checklist](docs/烧录与验收.md) · [Third-party licenses](assets/LICENSING.md) · [License](LICENSE)
