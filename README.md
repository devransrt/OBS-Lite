# OBS-Lite v2.3

**English** | [Türkçe](README.tr.md)

**OBS-Lite** is a lightweight, zero-copy, hardware-accelerated **4K60 screen recorder**, **Raw Input live macro hotkey engine**, **Broadcast-grade Studio Audio DSP**, **Image/Webcam (PiP) scene overlay**, and **built-in Virtual Camera (`OBS-Lite Virtual Camera`)** for Windows 10/11 (x64) — packaged as a **`1.8 MB` portable `.exe`** (`1.2 MB` LZMS installer) with no external dependencies, codec packs, or background console window.

![OBS-Lite Main UI (Dark Theme)](screenshots/main_ui_dark.png)

## What's New in v2.3

- **Raw Input (`RIDEV_INPUTSINK`) Global Hotkeys:** Reliable system-wide detection (`F12`, `Shift+F12`, `PrintScreen`, `Ctrl+PrintScreen`) with private WASAPI audio cues excluded from the recorded MP4.
- **Non-blocking Instant Stop:** `FinalizeRecordingWorker` closes MP4 files and performs lossless trimming in the background so the UI stays responsive.
- **True 4K Clarity & Selectable Preview Quality:** `PeakConstrainedVBR` (`45 Mbps` 4K30 / `65 Mbps` 4K60 / `20 Mbps` 1080p60) + DX11 Edge Enhancement; selectable `360p / 720p / 1080p / Ultra (4K)` preview.
- **OBS-style Image & Camera (PiP) Overlays:** WIC PNG/JPG overlays and Media Foundation webcam capture with drag-and-resize on the preview canvas.
- **Built-in DirectShow Virtual Camera:** `1280x720 @ 30 FPS` virtual camera (`OBS-Lite Virtual Camera`).

## Screenshots

| Dark Theme | Light Theme |
| :---: | :---: |
| ![Dark Theme](screenshots/main_ui_dark.png) | ![Light Theme](screenshots/main_ui_light.png) |

| Welcome Screen | Video & 4K Settings |
| :---: | :---: |
| ![Welcome Screen](screenshots/welcome_screen.png) | ![Video 4K Settings](screenshots/settings_video_4k.png) |

| Studio Audio DSP | Global Hotkeys |
| :---: | :---: |
| ![Studio Audio](screenshots/settings_studio_audio.png) | ![Hotkeys](screenshots/settings_hotkeys.png) |

| Virtual Devices | Stats Window |
| :---: | :---: |
| ![Virtual Devices](screenshots/settings_virtual_devices.png) | ![Stats](screenshots/stats_window.png) |

| Installer Wizard |
| :---: |
| ![Installer Wizard](screenshots/installer_wizard.png) |

## OBS-Lite vs Traditional Recorders

| Metric | **OBS-Lite v2.3** | Traditional Recorders (e.g. OBS Studio) |
| :--- | :--- | :--- |
| **Portable `.exe` size** | **~1.8 MB** (`1.2 MB` installer) | ~120–150+ MB installer (~350+ MB installed) |
| **External dependencies** | **None** (native Win32 + D3D11) | Multiple DLLs, runtime & plugin packs |
| **Capture pipeline** | **Zero-copy GPU** (`DXGI` / `WGC` + `D3D11`) | General-purpose multi-layer pipeline |
| **Background console window** | **None** (zero CMD) | Optional / varies |
| **Built-in Virtual Camera** | **Included** (`1280x720 @ 30 FPS` DirectShow) | Included |
| **Studio Audio DSP** | **Included** (WASAPI + Broadcast DSP) | Requires plugins / filters |

> *Note: Sizes reflect the actual `OBS-Lite v2.3.0` release binaries; traditional recorder figures are typical public installer ranges.*

## Build

```powershell
.\build.ps1
```

## Download

See the [Releases](../../releases) page for `OBS-Lite.exe` (portable) and `OBS-Lite-Setup.exe` (installer).

## License

See [LICENSE](LICENSE).
