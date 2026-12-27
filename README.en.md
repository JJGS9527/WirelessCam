<p align="center">
  <picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/hero.svg"><img src="docs/hero.svg" width="100%" alt="WirelessCam · Capture, prompt, edit"></picture>
</p>

<h3 align="center">Frame a shot on your phone. Record, read your script and edit on Windows.</h3>

<p align="center">
  <a href="README.md">简体中文</a> · <a href="#quick-start">Quick start</a> · <a href="docs/framing.md">Image quality tests</a> · <a href="docs/protocol.md">Protocol</a> · <a href="LICENSE">GPL-3.0</a>
</p>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/workspace-capture.png"><img src="docs/workspace-capture.png" width="100%" alt="WirelessCam capture workspace with a live monitor, teleprompter, camera settings and two audio tracks"></picture>

**WirelessCam** connects a phone directly to a Windows PC over a local network. Read a script next to the live view, record a take with your computer microphone, then trim and export it from the same workspace. The interface and detailed guides are currently in Chinese. Screenshots show the built-in demo.

| Platform | Version | Status |
| :--- | :--- | :--- |
| [Windows x64](pc/) | `0.6.4` | Capture, offline editor, demo and optional Codex side panel |
| [Android 10+](android/) | `0.2.6` | Camera2 app. Physical recording tests on an Honor V30. Available lenses, frame rates and codecs vary by device |
| [iPhone · iOS 16+](ios/README.md) | `0.2.6` | Source project. Swift core and Windows interoperability tested. Apple SDK build and device validation pending |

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

This repository distributes source. On Windows, install Visual Studio 2022 or 2026 with the C++ desktop workload, Windows SDK, CMake 3.28+, Ninja and stable Rust for x64 MSVC. Open PowerShell.

```powershell
git clone https://github.com/JJGS9527/WirelessCam.git
cd WirelessCam
.\tools\build-pc.cmd
.\pc\build\RelWithDebInfo\WirelessCam.exe --demo
```

The first build fetches a shared FFmpeg SDK and verifies its SHA-256. Set `FFMPEG_DIR` to an extracted SDK to use a local copy. See `pc/build/build-pc.log` for diagnostics.

| Launch option | Purpose |
| :--- | :--- |
| `--demo` or `--demo-iphone` | Explore simulated controls without a phone |
| `--offline` | Edit local media without phone discovery, transfers or microphone input |
| No option | Start live capture and enable the computer microphone |

### Pair a phone

For Android, install JDK 17+, SDK Platform 34, Build-Tools and Platform-Tools. Set `ANDROID_HOME` if needed. Connect a USB debugging device and authorize your computer.

```powershell
.\tools\build-android.cmd
.\tools\install-phone.cmd
```

If several devices are attached, pass a serial number to `install-phone.cmd`. Grant camera and microphone access on the phone, then disconnect USB. Join the same trusted LAN, quit the demo and launch `WirelessCam.exe`. Select the phone and enter the six-digit code. You can also enter the IPv4 address displayed by the phone.

For iPhone, use a Mac and Xcode to sign the [native project](ios/README.md). The desktop controller stays on Windows. [Verification status](docs/iphone-validation.md).

> [!WARNING]
> Back up important footage before connecting. Live mode retrieves pending files, including those found after reconnection, and requests deletion of phone originals after successful transfer, processing and saving. Use `--offline` for local editing.
>
> The phone protocol is unencrypted. Use a trusted LAN, keep service ports off the public Internet and treat pairing codes, tokens and panel links as private.

### Optional Codex panel

Run `.\tools\open-codex-panel.ps1 -CopyLink` after building the desktop app. Paste the temporary, local-only URL into the Codex side browser. The panel opens offline by default. [Compact view](docs/framing-compact.jpg) · [Wide view](docs/codex-wide.jpg)

## Development

The Windows client uses C++, Win32, Direct3D 11, Rust and FFmpeg. The Android app uses Kotlin and Camera2. The iOS project uses SwiftUI, AVFoundation and Metal.

See the [build and test guide](docs/development.md), [portability notes](docs/portability.md), [contribution guide](CONTRIBUTING.md) and [issue tracker](https://github.com/JJGS9527/WirelessCam/issues).

Original project code is licensed under [GPL-3.0-only](LICENSE). Models, fixtures and dependencies retain their own terms. See [third-party notices](THIRD_PARTY_NOTICES.md).
