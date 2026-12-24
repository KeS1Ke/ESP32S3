# 固件宿主回归

在仓库根目录运行 `python tests/<脚本>`。C/C++ 用例需要 Python 3、C17 与 C++23 编译器（默认 `cc` / `c++`，可用 `CC` / `CXX` 覆盖）；临时编译目录在测试退出时自动清理。

| 入口 | 覆盖范围 |
| --- | --- |
| `run_doc_sync_tests.py` | 文档防漂移：校验全部 Markdown 相对链接、宿主测试清单、模块掩码、HTTP 路由与菜单图标列表（零编译依赖） |
| `run_lifecycle_tests.py` | 生产解码器编译检查、设置持久化、相机关闭与借帧 |
| `run_settings_tests.py` | NVS 首次启动与恢复、句柄释放、最新快照与重启前同步保存、写入错误 |
| `run_camera_tests.py` | RGB565 字节序、部分分配回滚、拍照分配失败释放借帧、关闭超时重试 |
| `run_resource_tests.py` | 内存余量边界、碎片化、准入失败释放锁与重试 |
| `run_media_command_tests.py` | 生产 FIFO 九组契约（满队、环绕、只读窥视、页面代次过滤） |
| `run_module_tests.py` | `media_command_queue` 视图与 Audio 命令准入 |
| `run_audio_page_tests.py` | 显式播放等待 Audio 页、离页暂停、回页续播 |
| `run_video_controls_tests.py` | Video 实体键状态机、音量步进与暂停期更新、AVI 的 MP3 跨块解码与尾帧排空、音频清空超时 |
| `run_voice_tests.py` | 63 抽头标量重采样与抗混叠、识别策略、模型目录校验、会话生命周期与媒体命令 |
| `run_wifi_tests.py` | STA 连接事件、扫描失败与连续扫描期间的重连、凭据清零、断连回滚、`forget` 门控与 NVS 持久化 |
| `run_scan_tests.py` | 扫描队列、异步启动、排序去重及失败路径 |
| `run_remote_tests.py` | 手机控制协议、配对与撤销、服务关闭重试、浏览器状态机（`test_remote_web.cjs`）与分块上传 |

`run_remote_tests.py` 另需 Node.js 与 cJSON 源码（通过 `IDF_PATH` 指向 ESP-IDF 根目录，或通过 `CJSON_SRC` 指向含 `cJSON.c` 的目录）；浏览器端状态机也可单独运行 `node tests/test_remote_web.cjs`。

宿主回归通过 `tests/host_stubs/` 覆盖已抽离的纯逻辑、状态机、队列与协议。依赖 LVGL 的 UI 页面、完整 `media.c` 胶水层以及真实 RTOS/射频/音视频/触摸交互需通过 ESP-IDF 构建与真机验收（见 [`docs/烧录与验收.md`](../docs/烧录与验收.md)）。
