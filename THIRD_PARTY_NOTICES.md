# Third-party notices

Original WirelessCam source is licensed under [GPL-3.0-only](https://github.com/JJGS9527/WirelessCam/blob/main/LICENSE). The items below retain their own copyrights and terms. The public repository contains source, test fixtures and the specific binary inputs listed here. It does not ship device keys, APKs, Apple provisioning profiles, FFmpeg binaries or Microsoft runtime DLLs.

## Files included in this repository

| Material | Attribution and source | Terms and verification |
| :--- | :--- | :--- |
| Face detector and landmark models | Google LLC / The MediaPipe Authors. [Short-range detector](https://storage.googleapis.com/mediapipe-assets/face_detection_short_range.tflite) and [landmark model](https://storage.googleapis.com/mediapipe-assets/face_landmark.tflite) | Unmodified. See [model notice](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/src/main/assets/face/NOTICE.txt) and [Apache 2.0 license with upstream notices](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/src/main/assets/face/LICENSE.txt) |
| `astronaut.png` in the Android test assets | NASA photograph of Eileen Collins, redistributed via [scikit-image](https://scikit-image.org/docs/stable/api/skimage.data.html#skimage.data.astronaut) | Public domain. [Upstream checksum registry](https://github.com/scikit-image/scikit-image/blob/v0.24.0/skimage/data/_registry.py) and [test notice](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/src/androidTest/assets/NOTICE.txt). Only used in tests |
| `gradlew`, `gradlew.bat` and `gradle-wrapper.jar` | [Gradle](https://github.com/gradle/gradle), Gradle, Inc. and contributors | Apache License 2.0. Script headers and the JAR's `META-INF/LICENSE` contain notices. [Gradle checksums](https://gradle.org/release-checksums/) |

The source check in `tools/check-portability.py` verifies the two model files, test photo and wrapper JAR. The wrapper configuration also pins the distribution checksum.

## Dependencies obtained during development

- **Windows video and audio.** The build helper selects a [BtbN LGPL shared build](https://github.com/BtbN/FFmpeg-Builds) of [FFmpeg](https://ffmpeg.org/). The desktop app dynamically links libavcodec, libavformat, libavutil, libswscale and libswresample. The package script copies the selected SDK's `LICENSE.txt` as `FFmpeg-LICENSE.txt`. Check the actual build configuration, corresponding source and [FFmpeg licensing information](https://ffmpeg.org/legal.html) before redistributing binaries. An SDK supplied by the user may differ from the default.
- **Windows toolchain.** Microsoft Windows SDK, Visual C++ and its redistributable runtime are provided separately by Microsoft. Check the terms of your toolchain before distributing runtime files.
- **Rust.** The exact dependency graph and checksums are in [Cargo.lock](https://github.com/JJGS9527/WirelessCam/blob/main/pc/core/Cargo.lock). Direct dependencies include `windows`, `encoding_rs`, `serde_json`, `tiny_http` and `miniz_oxide`. Retain the applicable upstream notices, including the WHATWG notice in `encoding_rs`, when preparing a binary distribution.
- **Android.** [LiteRT](https://github.com/google-ai-edge/LiteRT) and [Kotlin coroutines](https://github.com/Kotlin/kotlinx.coroutines) use Apache License 2.0. Test libraries include JUnit and JSON-java. See [the Android build file](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/build.gradle.kts) for the dependency versions.
- **Apple.** The Xcode project uses Apple system frameworks and requires a separately installed Apple SDK. No SDK or signing identities are included.

## Distribution

The local packaging scripts are development tools. Before distributing an executable, review its exact runtime dependencies and include the relevant notices, license texts and corresponding source as applicable. [Source repository](https://github.com/JJGS9527/WirelessCam) · [GPL v3](https://spdx.org/licenses/GPL-3.0-only.html) · [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0)
