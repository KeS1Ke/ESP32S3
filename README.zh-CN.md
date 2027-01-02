<h1 align="center">ESP32-S3 多媒体固件</h1>

<p align="center">
  <strong>用触摸屏播放 SD 卡里的音乐和视频，拿起手机就能遥控拍照。</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/ESP--IDF%205.5.5-bf4938" alt="ESP-IDF 5.5.5" />
  <img src="https://img.shields.io/badge/LVGL%209.2.0-2675ad" alt="LVGL 9.2.0" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/MITNC--1.0-555" alt="MITNC-1.0" /></a>
</p>

<p align="center">
  <a href="README.md">英文版</a> · <strong>简体中文</strong>
</p>

<p align="center">
  <a href="#设备能做什么">设备能做什么</a> · <a href="#首次运行">首次运行</a> · <a href="#手机与语音控制">手机与语音控制</a> · <a href="#常见问题">常见问题</a> · <a href="GUIDE.zh-CN.md">完整指南</a>
</p>

![使用场景示意，播放音乐、拍摄照片、手机控制](docs/media-zh.svg)

## 设备能做什么

主菜单有设置、图库、视频、音频、相机和模块六个入口。转动设备时，SC7A20H 加速度计提供方向信息，屏幕和触摸坐标可随四个方向切换。

### 听歌和看视频

音频页支持 MP3、FLAC 和 WAV，长曲名滚动显示，拖动音量条调节音量。视频页读取 MJPEG 编码的 AVI 文件，音轨支持 PCM16 或 MP3。

| 播放视频时 | 操作 |
| --- | --- |
| 暂停或继续 | 短按 `K0` |
| 调节音量 | 按 `K1` 或 `K2` |
| 切换视频 | 按住 `K0`，再按 `K1` 或 `K2` |

### 拍一张照片

插入 SD 卡，打开相机页，用 GC0308 实时取景，按需切换预览方向。拍摄后打开图库，全屏查看或放大刚保存的 JPEG 照片。

## 首次运行

先对照[板级接线](docs/板级.md)核对屏幕、触摸、相机和 SD 卡引脚。固件使用 ST7789 屏幕和 CHSC5432 触摸控制器。只确认主控型号相同还不足以判断开发板兼容性。

在 SD 卡根目录准备以下文件夹。首次测试先放一张照片和一首歌，分别从图库和音频页打开。

```text
MUSIC/
  song.flac
PICTURE/
  photo.jpg
VIDEO/
  clip.avi
```

在已激活 ESP-IDF 的 PowerShell 中进入仓库根目录，将 `<PORT>` 换成设备串口。

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

完整烧录包含引导程序、分区表、应用和位于 `0x410000` 的语音模型。具体步骤见[烧录与验收](docs/烧录与验收.md)。

## 手机与语音控制

**用手机按快门**。让手机和设备接入同一个可信局域网，在设置中开启 `HTTP :8080`。扫码或在浏览器输入设备地址，再输入屏幕上的六位配对码。设备保持在相机页，即可从手机取景和拍照。关闭服务会撤销配对凭据，重启后默认关闭。[手机控制说明](docs/手机控制.md)

**离线切歌**。打开语音开关后，直接说「播放」「暂停」「上一首」或「下一首」。[语音模块](docs/语音控制.md)在设备上识别普通话指令，录音不会上传或写入 SD 卡。

## 常见问题

<details>
<summary><strong>为什么找不到某个菜单入口？</strong></summary>

在模块页检查开关，应用设置后重启。关闭的模块会隐藏入口并跳过相应的初始化。语音功能需要启用音频模块。

</details>

<details>
<summary><strong>为什么 AVI 文件无法播放？</strong></summary>

检查实际的视频和音频编码。扩展名相同的文件也可能使用不同的编码，详见[媒体格式](docs/媒体.md)。

</details>

---

[操作与开发指南](GUIDE.zh-CN.md) · [烧录与验收](docs/烧录与验收.md) · [第三方许可](assets/LICENSING.zh-CN.md) · [许可协议](LICENSE)
