<h1 align="center">ESP32-S3 Media</h1>

<p align="center">
  <strong>Play media from an SD card, browse photos and use your phone as a camera remote.</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/ESP--IDF%205.5.5-bf4938" alt="ESP-IDF 5.5.5" />
  <img src="https://img.shields.io/badge/LVGL%209.2.0-2675ad" alt="LVGL 9.2.0" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/MITNC--1.0-555" alt="MITNC-1.0" /></a>
</p>

<p align="center">
  <strong>English</strong> · <a href="README.zh-CN.md">Simplified Chinese</a>
</p>

<p align="center">
  <a href="#on-the-device">On the device</a> · <a href="#first-boot">First boot</a> · <a href="#phone-and-voice-controls">Phone and voice controls</a> · <a href="#faq">FAQ</a> · <a href="GUIDE.md">Guide</a>
</p>

![Media playback, camera and local phone controls](docs/media-en.svg)

## On the device

The home screen opens Settings, Gallery, Video, Audio, Camera and Modules. An SC7A20H accelerometer supplies orientation data so the display and touch coordinates can follow four rotations.

### Play music and video

Audio plays MP3, FLAC and WAV tracks with scrolling titles and a touch volume slider. Video accepts AVI files with MJPEG video and PCM16 or MP3 audio.

| During video playback | Controls |
| --- | --- |
| Pause or resume | Tap `K0` |
| Change volume | Press `K1` or `K2` |
| Switch clips | Hold `K0` and press `K1` or `K2` |

### Take a photo

Insert an SD card and open Camera for a live GC0308 preview. Adjust the preview orientation, take a picture and open Gallery to view the saved JPEG full screen or zoom in.

## First boot

Compare your display, touch, camera and SD connections with the [board wiring](docs/%E6%9D%BF%E7%BA%A7.md). This build targets an ST7789 display and a CHSC5432 touch controller. Boards with the same ESP32-S3 chip can have different peripherals and pin assignments.

Create these folders at the root of the card. For a first check, put one photo and one song on the card and open them from Gallery and Audio.

```text
MUSIC/
  song.flac
PICTURE/
  photo.jpg
VIDEO/
  clip.avi
```

From the repository root in an ESP-IDF PowerShell session, replace `<PORT>` with your board's serial port.

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

A complete flash includes the bootloader, partition table, application and speech model at `0x410000`. See the [flashing checklist](docs/%E7%83%A7%E5%BD%95%E4%B8%8E%E9%AA%8C%E6%94%B6.md).

## Phone and voice controls

**Use your phone as a shutter.** Join the same trusted network and enable `HTTP :8080` in Settings. Scan the QR code or enter the device address, then type the six-digit code shown on the screen. Keep Camera open for the [browser preview and shutter](docs/%E6%89%8B%E6%9C%BA%E6%8E%A7%E5%88%B6.md). Turning off the service revokes the pairing token. The service starts disabled after a reboot.

**Skip tracks offline.** Enable voice control for four spoken Mandarin commands covering play, pause, previous and next. The [speech component](components/voice_control) recognizes commands on the device without uploading audio or saving it to the card.

## FAQ

<details>
<summary><strong>Why is a tile missing?</strong></summary>

Check Modules, apply your selection and reboot. Disabled modules skip their startup steps. Voice control requires Audio to be enabled.

</details>

<details>
<summary><strong>Why does an AVI file fail to play?</strong></summary>

Check the actual video and audio codecs. Files with the same extension can use different encodings. See the [media format guide](docs/%E5%AA%92%E4%BD%93.md).

</details>

---

[User and developer guide](GUIDE.md) · [Flashing checklist](docs/%E7%83%A7%E5%BD%95%E4%B8%8E%E9%AA%8C%E6%94%B6.md) · [Third-party licenses](assets/LICENSING.md) · [License](LICENSE)
