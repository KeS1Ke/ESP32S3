# ESP32-S3 多媒体固件

[英文版](README.md) · **简体中文**

基于 ESP-IDF 5.5.5 和 LVGL 9.2.0 的多媒体固件。可浏览 SD 卡照片、播放音乐和视频，也能使用 GC0308 相机预览和拍照。

- 随设备方向自动旋转屏幕，可单独开关功能模块。
- 支持离线语音控制和局域网手机控制。

## 编译与烧录

先核对[板级接线](docs/板级.md)。在已激活 ESP-IDF 的 PowerShell 中进入仓库根目录，将 `<PORT>` 替换为开发板串口。

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

完整烧录须包含引导程序、分区表、应用和 `0x410000` 处的语音模型。

[操作与开发指南](GUIDE.zh-CN.md) · [烧录与验收](docs/烧录与验收.md) · [第三方许可](assets/LICENSING.zh-CN.md) · [许可协议](LICENSE)
