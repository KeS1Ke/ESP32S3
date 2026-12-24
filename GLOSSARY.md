# ESP32-S3 Media Firmware Glossary

Shared vocabulary for the S3 Media firmware domain. Defines what each concept is; implementation details live in source code and topic handbooks under `docs/`.

## Navigation & Modules

**模块掩码（Module Mask）**:
A 5-bit persisted bitmask (`settings_module_t`) controlling which feature tiles appear on the main menu and which boot services start after the next reboot.
_Avoid_: Feature flags, runtime toggle

**启动快照与编辑掩码（Boot Snapshot vs. Edited Mask）**:
The separation between the module mask loaded at boot (driving active menu tiles and services) and the mask edited on the Modules page (applied only after `Restart now`).
_Avoid_: Live mask

**页面退出与服务关闭（Page Exit vs. Service Shutdown）**:
Two distinct lifecycle actions: leaving a page releases page-owned UI buffers (and pauses Audio or stops Video), whereas persistent services such as Wi-Fi, voice control, and phone control stay active until explicitly turned off.
_Avoid_: Closing the app, stopping everything

## Display & Input

**姿态（Orientation Pose）**:
One of four screen rotations (primary landscape, portrait, inverted landscape, inverted portrait) driven by the SC7A20H gravity vector, from which LCD scan direction and touch coordinate mapping derive together.
_Avoid_: Auto-rotate toggle

**加速度计在线标志（Accelerometer Ready）**:
Whether the SC7A20H sensor responded on I²C0 at boot (logged as `orientation auto=on/off`), distinct from the user's `Auto rotate` preference.
_Avoid_: Auto-rotate state

**实体键（Hardware Keys K0/K1/K2）**:
The three board pushbuttons: K0 (GPIO0, active-low), K1 (AW9523 P0_0, active-low), and K2 (AW9523 P0_1, active-high), debounced by the board layer and dispatched by each page.
_Avoid_: Soft buttons, touch buttons

## Media & Camera

**媒体目录（Media Catalog）**:
The bounded, in-memory index of browsable SD card files (music, pictures, videos) maintained by the media task; distinct from the full filesystem contents of the SD card.
_Avoid_: SD directory, file tree

**视图模式（View Mode）**:
The single shared media display mode (`Picture` or `Video`) claimed explicitly by whichever page owns the frame stage on entry.
_Avoid_: Page mode

**画面框（Frame Box）**:
The target pixel rectangle requested by Gallery or Video from the media task for decoded output.
_Avoid_: Canvas, viewport crop

**预取（Prefetch）**:
Background decoding of the next Gallery picture into a third frame buffer so stepping forward displays immediately; abandoned when the user leaves Gallery or issues another command.
_Avoid_: Preload, cache

**帧绑定（Frame Binding）**:
The handshake where UI reports the currently displayed `frame_id` back to the media task so the producer never overwrites a buffer still scanned by LVGL.
_Avoid_: Double-buffer lock

**曲名跑马灯（Title Marquee）**:
The single-line 16 px bitmap track title rendered by the media task (ASCII + JP16 + GBK fallback) and horizontally scrolled when wider than the Audio card.
_Avoid_: Title label, LVGL font title

**实时取景（Live Preview）**:
Streaming bounded 320×240 RGB565 snapshots from an open Camera session to a paired phone; viewing it never saves a still photo.
_Avoid_: Video recording, shutter capture

**上传会话（Upload Session）**:
A single paired-phone chunked transfer writing into a hidden temporary file on SD and atomically renaming it into a fixed media folder upon verification.
_Avoid_: Sync, file manager
