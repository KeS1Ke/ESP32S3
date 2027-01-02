# ESP32-S3 多媒体固件

[英文版](README.md) · **简体中文**

基于 ESP-IDF 5.5.5 和 LVGL 9.2.0 的多媒体固件。可浏览 SD 卡照片、播放音乐和视频，也能使用 GC0308 相机预览和拍照。

## 六个主菜单入口

| 页面 | 可以做什么 |
| --- | --- |
| 设置 | 连接 Wi-Fi、调整主题色、开启离线语音，通过扫码或输入地址连接手机。 |
| 图库 | 全屏浏览 SD 卡图片，放大查看或删除照片。 |
| 视频 | 播放 MJPEG 编码的 AVI 视频，支持 PCM16 和 MP3 音轨。 |
| 音频 | 播放 MP3、FLAC 和 WAV，滚动显示曲名，通过触摸调节音量。 |
| 相机 | 使用 GC0308 实时取景，调整预览方向并拍摄 JPEG 照片。 |
| 模块 | 选择需要的功能，应用并重启后隐藏已关闭的入口。 |

SC7A20H 加速度计支持四向自动旋转。播放视频时，短按 `K0` 暂停或继续，按 `K1` 或 `K2` 调音量，按住 `K0` 再按 `K1` 或 `K2` 切换视频。

## 准备 SD 卡

在卡根目录按以下结构放入媒体文件。首次测试可先放入一首歌和一张图片，分别从音频和图库打开。

```text
MUSIC/
  song.flac
PICTURE/
  photo.jpg
VIDEO/
  clip.avi
```

[支持的格式与编码要求](docs/媒体.md) · [手机控制](docs/手机控制.md) · [离线语音](docs/语音控制.md)

## 编译与烧录

先核对[板级接线](docs/板级.md)。在已激活 ESP-IDF 的 PowerShell 中进入仓库根目录，将 `<PORT>` 替换为开发板串口。

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

完整烧录须包含引导程序、分区表、应用和 `0x410000` 处的语音模型。

[操作与开发指南](GUIDE.zh-CN.md) · [烧录与验收](docs/烧录与验收.md) · [第三方许可](assets/LICENSING.zh-CN.md) · [许可协议](LICENSE)
