# ESP32-S3 多媒体固件

[English](README.md) · **中文**

基于 ESP-IDF 5.5.5 与 LVGL 9.2.0 的 ESP32-S3 多媒体固件。主菜单采用六格布局（**Setting、Gallery、Video、Audio、Camera、Modules**），屏幕随 SC7A20H 重力方向在四个姿态间自动切换。

## 功能概览

| 页面 | 功能 |
| --- | --- |
| Setting | 设备端 Wi-Fi 配网、旋转与主题强调色设置、离线语音开关、手机控制（支持 **Scan QR** 扫码与 **Address mode**） |
| Gallery | SD 卡图片全屏浏览、预取、缩放与删图 |
| Video | AVI/MJPEG + PCM16 / MP3 音轨播放；K0 短按暂停/继续、K1/K2 调音量、长按 K0 + K1/K2 选片 |
| Audio | SD 音乐（MP3/FLAC/WAV）播放、16 px 点阵滚动曲名、切歌与触摸音量条 |
| Camera | GC0308 DVP 实时预览、预览方向开关与 JPEG 拍照存盘 |
| Modules | 5 位模块掩码开关与 `APPLY & REBOOT`；关闭的图块在重启后隐藏并跳过对应启动步骤 |

## 启动链

`main/main.c` 按固定 8 步启动：先报告内存与复位信息、读取 NVS 设置与模块掩码，再按掩码条件启动 Wi-Fi、媒体模块与离线语音；手机控制 HTTP 服务默认空闲且与 UI 始终初始化。任一步失败仅告警，不中断后续启动。

```mermaid
flowchart LR
  app["app_main"] --> guard["resource_guard_boot_report"]
  guard --> set["settings_store_init / load"]
  set --> board["board_init(media_module)"]
  board --> wifi["wifi_init — Setting 开启"]
  wifi --> media["media_start — 任一媒体模块开启"]
  media --> voice["voice_control_init — Audio 开启"]
  voice --> remote["remote_control_init"]
  remote --> ui["ui_start"]
```

## 文档导航

技术分册统一维护中文单一事实源，易变结构/寄存器/控件常量以源码为准：

| 文档 | 内容 |
| --- | --- |
| [AGENTS.md](AGENTS.md) | 仓库级代理路由、架构边界与关键命令 |
| [术语表](GLOSSARY.md) | 领域术语定义与避免混用的词汇 |
| [框架](docs/框架.md) | 8 步启动链、任务与组件分层、页面与并发契约、新增功能块步骤 |
| [板级](docs/板级.md) | I²C0/SPI2 共享总线、AW9523 上电顺序、实体键与 GC0308 接线 |
| [显示与旋转](docs/显示与旋转.md) | ST7789 刷新取舍、四向姿态与触摸坐标映射 |
| [界面](docs/界面.md) | 主菜单与各功能页交互规则、按键分派与模块门控 |
| [媒体](docs/媒体.md) | SD 目录布局、图片/视频/音频/字库管线、编码取舍与排障 |
| [配网](docs/配网.md) | 设备端 Wi-Fi 扫描/连接流程与明文凭据安全边界 |
| [手机控制](docs/手机控制.md) | 局域网 HTTP 控制台、配对令牌、指令白名单、实时取景与分块上传 |
| [摄像头](docs/摄像头.md) | GC0308 HAL、预览变换、拍照存盘与待核项 |
| [语音控制](docs/语音控制.md) | 离线 MultiNet6 语音状态机、模型分区与 Audio 模块门控 |
| [资源生命周期](docs/资源生命周期.md) | 按需分配/回收边界、共享服务依赖与 `resource_guard` 准入 |
| [器件](docs/器件.md) | 板载器件手册摘要、寄存器要点与待核对缺口 |
| [构建与素材](docs/构建与素材.md) | 目标配置、分区表、嵌入素材与 `esp-sr` 空格路径兼容 |
| [烧录与验收](docs/烧录与验收.md) | 构建、四段烧录、故障恢复与上电验收清单 |
| [设计决策 (ADR)](docs/adr/0001-v4-ui-supersedes-cd-player.md) | 不可逆取舍：[ADR 0001](docs/adr/0001-v4-ui-supersedes-cd-player.md)、[ADR 0003](docs/adr/0003-phone-preview-and-media-upload.md) |
| [宿主回归测试](tests/README.md) | 宿主 C17/C++23、Node.js 与文档防漂移测试入口 |

本地芯片与原理图 PDF 放在仓库根 `instruction/`（不随仓库提交），其要点已整理至 [器件](docs/器件.md)。

## 编译与烧录

在已激活 ESP-IDF 5.5.5 环境的 PowerShell 中进入仓库根目录（将 `<PORT>` 替换为本机枚举的 USB-Serial/JTAG 串口）：

```powershell
idf.py --no-ccache build
idf.py --no-ccache -p <PORT> flash monitor
```

完整烧录必须写入引导程序、分区表、应用以及 `0x410000` 语音模型四段镜像，详见 [烧录与验收](docs/烧录与验收.md)。托管组件由 [`main/idf_component.yml`](main/idf_component.yml) 及 `camera`、`media`、`voice_control` 各组件的 `idf_component.yml` 声明，并统一锁定于 [`dependencies.lock`](dependencies.lock)。

## 许可

固件自研源码采用 **MIT + NO CLAUDE License（`MITNC-1.0`）** 许可，见 [`LICENSE`](LICENSE)（除 Anthropic, PBC 外按 MIT 宽松条款授权）。随仓库携带的第三方解码器、点阵字库与图像素材的独立许可与署名要求见 [`assets/LICENSING.zh-CN.md`](assets/LICENSING.zh-CN.md)（[English](assets/LICENSING.md)）。
