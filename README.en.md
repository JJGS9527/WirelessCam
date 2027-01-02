<p align="center">
  <picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/hero.svg"><img src="docs/hero.svg" width="100%" alt="WirelessCam · Capture, prompt, edit"></picture>
</p>

<h3 align="center">Film with your phone, record your screen and edit on Windows.</h3>

<p align="center">
  <a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64-setup.exe"><picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@d99e093ea8b74632f4edc4b206e6c89b4da46d26/docs/download-windows.svg"><img src="docs/download-windows.svg" width="250" alt="Download Windows x64 installer · EXE 0.7.1"></picture></a>
  &nbsp;
  <a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.2.7-android.apk"><picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@925d59f63580c7886c2602c7884a4df3402fab62/docs/download-android.svg"><img src="docs/download-android.svg" width="250" alt="Download for Android 10+ · APK 0.2.7"></picture></a>
</p>

<p align="center">
  <a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64.zip">Portable Windows ZIP</a>　·　<a href="https://github.com/JJGS9527/WirelessCam/releases/tag/v0.7.1">Release notes</a>　·　<a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/SHA256SUMS.txt">SHA-256 checksums</a>
</p>

<p align="center">
  <a href="README.md">简体中文</a> · <a href="#quick-start">Quick start</a> · <a href="docs/screen-recording.md">Screen recording</a> · <a href="docs/framing.md">Image quality tests</a> · <a href="docs/protocol.md">Protocol</a> · <a href="LICENSE">GPL-3.0</a>
</p>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/workspace-capture.png"><img src="docs/workspace-capture.png" width="100%" alt="WirelessCam capture workspace with a live monitor, teleprompter, camera settings and two audio tracks"></picture>

**WirelessCam** records your Windows screen on its own or connects to your phone over a local network. Read a script next to the live view, record a take with your computer microphone, then trim and export it from the same workspace. The interface and detailed guides are currently in Chinese. Screenshots show the built-in demo.

| Platform | Version | Status |
| :--- | :--- | :--- |
| [Windows x64](pc/) | `0.7.1` | Phone capture, screen recording, offline editing and an optional Codex side panel |
| [Android 10+](android/) | `0.2.7` | Camera2 app. Physical recording tests on an Honor V30. Available lenses, frame rates and codecs vary by device |
| [iPhone · iOS 16+](ios/README.md) | `0.2.6` | Source project. Swift core and Windows interoperability tested. Apple SDK build and device validation pending |

## Windows 0.7.1 · Record your screen and edit the camera move

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@d99e093ea8b74632f4edc4b206e6c89b4da46d26/docs/screen-curves.png"><img src="docs/screen-curves.png" width="100%" alt="Screen recording editor with the source view, camera crop, mouse events and editable zoom, X and Y curves"></picture>

1. **Record.** Press **Shift+6** and select a display, a window or a region. Press **F9** to start and stop. New recordings default to 60 fps. System audio and microphone capture are opt-in.
2. **Follow the pointer.** The camera eases into clicks and holds still during small movements. Fast sweeps can temporarily widen the view. The original recording, pointer events and camera curves stay separate.
3. **Refine the shot.** Open **运镜参数 → 一键平滑** to smooth an existing take while keeping manual and locked keys. Adjust zoom, X and Y using Bézier handles. Export an MP4 or add it to the timeline.

For a 30 fps recording, the optional 60 fps export renders the camera and pointer at 60 fps. The recorded application still updates at 30 fps. [Screen recording guide and shortcuts](docs/screen-recording.md)

## Find the frame you want

Drag the red playhead or its vertical line to preview a cut. On a zoomed-out timeline, hold **Ctrl** and drag left or right. Every three pixels move the playhead by one frame. The source frame number updates as you cross cuts. Use **← / →** to step one frame at a time.

Fast sweeps can skip intermediate frames while the cache fills. Hold still or release the mouse to see the selected frame decoded from the original video. The preview cache has no effect on export quality.

## Two tips for recording

**Read directly over the preview.** Press **P** to show the teleprompter and drag the six dots to move it. Short sentences get their own line. Longer ones wrap at natural pauses where possible. Pause and resume smooth scrolling without changing the original script. The overlay stays out of recordings and exports. [See the preview](docs/preview-prompter.jpg)

**Reconnect after an IP change.** The Windows app can find a paired Android 0.2.7 phone at its new address on the same LAN. Open the phone app and keep the camera service running. Select **重找** on the desktop to look for a specific phone.

## What you can do

- **Direct the shot.** Tap to focus, change exposure and adjust zoom in 0.01× increments. Set the output to 16:9, 9:16, 1:1, 4:3 or 3:4 independently of phone orientation.
- **Preserve detail.** Fill the frame with a centered crop or keep the whole image with bars. The app reports the actual output dimensions and avoids upscaling cropped pixels to a nominal resolution. [See measured results](docs/framing.md).
- **Record a take.** Load a TXT or DOCX script. Tune skin smoothing, brightness, warmth, face width, eye size, nose width and chin length on supported devices. Record the PC mic alongside phone audio.
- **Cut the result.** Mark in and out points, trim by frame, switch audio tracks and export a selection or the timeline.

<details>
<summary><strong>View the editing workspace and framing controls</strong></summary>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/workspace-edit.png"><img src="docs/workspace-edit.png" width="100%" alt="Editing workspace"></picture>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/framing-pc.png"><img src="docs/framing-pc.png" width="100%" alt="Square output, aspect ratio and zoom controls"></picture>

</details>

## Quick start

### Install on Windows

On Windows 10 22H2 or Windows 11 (x64), run the [installer](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64-setup.exe) and open **WirelessCam Demo** from the Start menu to try the app without a phone. For the [portable ZIP](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64.zip), extract the entire folder before launching `WirelessCam.exe`.

The Windows binaries are unsigned. Windows may show an unknown publisher. Download from this repository and compare `Get-FileHash` with the [SHA-256 list](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/SHA256SUMS.txt).

<details>
<summary>Developers · Build the Windows client from source</summary>

Install Visual Studio 2022 or 2026 with the C++ desktop workload, Windows SDK, CMake 3.28+, Ninja and stable Rust for x64 MSVC. Open PowerShell.

```powershell
git clone https://github.com/JJGS9527/WirelessCam.git
cd WirelessCam
.\tools\build-pc.cmd
.\pc\build\RelWithDebInfo\WirelessCam.exe --demo
```

The first build fetches a shared FFmpeg SDK and verifies its SHA-256. Set `FFMPEG_DIR` to an extracted SDK to use a local copy. See `pc/build/build-pc.log` for diagnostics.

</details>

| Launch option | Purpose |
| :--- | :--- |
| `--demo` or `--demo-iphone` | Explore simulated controls without a phone |
| `--screen` | Open the screen recorder without a phone. Choose a source before recording |
| `--offline` | Edit local media without phone discovery, transfers or microphone input |
| No option | Start live capture and enable the computer microphone |

### Pair a phone (optional)

Install the [signed APK](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.2.7-android.apk) on Android 10 or later. No USB connection or debugging tools are needed.

The signed GitHub APK updates the official 0.2.6 release in place. If prompted, enter the six-digit code displayed on your phone.

**Back up pending clips first if you used a debug build.** A different signing certificate prevents an in-place update. After confirming the backup, uninstall the conflicting build, install the release APK and pair again.

<details>
<summary>Developers · Build and install the Android debug APK</summary>

Install JDK 17+, SDK Platform 34, Build-Tools and Platform-Tools. Set `ANDROID_HOME` if needed. Connect a USB debugging device and authorize your computer.

```powershell
.\tools\build-android.cmd
.\tools\install-phone.cmd
```

If several devices are attached, pass a serial number to `install-phone.cmd`. Disconnect USB after installation.

</details>

Grant camera and microphone access on the phone. Join the same trusted LAN, quit the demo and launch `WirelessCam.exe`. For the first connection, select the phone and enter the six-digit code. If discovery is blocked, enter the IPv4 address shown on the phone.

For iPhone, use a Mac and Xcode to sign the [native project](ios/README.md). The desktop controller stays on Windows. [Verification status](docs/iphone-validation.md).

> [!WARNING]
> Back up important footage before connecting. Live mode retrieves pending files, including those found after reconnection, and requests deletion of phone originals after successful transfer, processing and saving. Use `--offline` for local editing.
>
> The phone protocol is unencrypted. Use a trusted LAN, keep service ports off the public Internet and treat pairing codes, tokens and panel links as private.

### Optional Codex panel

In the Windows Start menu, select the WirelessCam shortcut for copying the Codex panel URL. For a portable installation, run `复制 Codex 面板地址.cmd`. From a source build, run `.\tools\open-codex-panel.ps1 -CopyLink`. Paste the temporary, local-only URL into the Codex side browser. The panel opens offline by default. [Compact view](docs/framing-compact.jpg) · [Wide view](docs/codex-wide.jpg)

## Development

The Windows client uses C++, Win32, Direct3D 11, Rust and dynamically linked [FFmpeg](https://ffmpeg.org/) libraries (LGPLv3, [matching source and configuration](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/FFmpeg-9.1-97bfcd7fe3-source.zip)). The Android app uses Kotlin and Camera2. The iOS project uses SwiftUI, AVFoundation and Metal.

See the [build and test guide](docs/development.md), [portability notes](docs/portability.md), [contribution guide](CONTRIBUTING.md) and [issue tracker](https://github.com/JJGS9527/WirelessCam/issues).

Original project code is licensed under [GPL-3.0-only](LICENSE). Models, fixtures and dependencies retain their own terms. See [third-party notices](THIRD_PARTY_NOTICES.md).
