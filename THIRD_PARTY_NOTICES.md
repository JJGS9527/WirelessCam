# Third-party notices

Original WirelessCam source is licensed under [GPL-3.0-only](https://github.com/JJGS9527/WirelessCam/blob/main/LICENSE). The items below retain their own copyrights and terms. The Git tree contains source, test fixtures and the binary inputs listed here. Installers are separate [release assets](https://github.com/JJGS9527/WirelessCam/releases). Private signing keys, device credentials and Apple provisioning profiles are excluded.

## Files included in this repository

| Material | Attribution and source | Terms and verification |
| :--- | :--- | :--- |
| Face detector and landmark models | Google LLC / The MediaPipe Authors. [Short-range detector](https://storage.googleapis.com/mediapipe-assets/face_detection_short_range.tflite) and [landmark model](https://storage.googleapis.com/mediapipe-assets/face_landmark.tflite) | Unmodified. See [model notice](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/src/main/assets/face/NOTICE.txt) and [Apache 2.0 license with upstream notices](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/src/main/assets/face/LICENSE.txt) |
| `astronaut.png` in the Android test assets | NASA photograph of Eileen Collins, redistributed via [scikit-image](https://scikit-image.org/docs/stable/api/skimage.data.html#skimage.data.astronaut) | Public domain. [Upstream checksum registry](https://github.com/scikit-image/scikit-image/blob/v0.24.0/skimage/data/_registry.py) and [test notice](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/src/androidTest/assets/NOTICE.txt). Only used in tests |
| `gradlew`, `gradlew.bat` and `gradle-wrapper.jar` | [Gradle](https://github.com/gradle/gradle), Gradle, Inc. and contributors | Apache License 2.0. Script headers and the JAR's `META-INF/LICENSE` contain notices. [Gradle checksums](https://gradle.org/release-checksums/) |

The source check in `tools/check-portability.py` verifies the two model files, test photo and wrapper JAR. The wrapper configuration also pins the distribution checksum.

## Dependencies obtained during development

- **Windows video and audio.** The build helper selects a [BtbN LGPL shared build](https://github.com/BtbN/FFmpeg-Builds) of [FFmpeg](https://ffmpeg.org/). The desktop app dynamically links libavcodec, libavformat, libavutil, libswscale and libswresample. The package script copies the selected SDK's `LICENSE.txt` as `FFmpeg-LICENSE.txt`. The Windows release includes the shared libraries under LGPLv3. For the matching upstream code, build configuration and build recipes, see the FFmpeg source archive on the same [release page](https://github.com/JJGS9527/WirelessCam/releases). See the [FFmpeg license guide](https://ffmpeg.org/legal.html). An SDK supplied by the user may differ from the default.
- **Windows toolchain.** Microsoft Windows SDK, Visual C++ and its redistributable runtime are provided separately by Microsoft. The public Windows build links the MSVC runtime statically. Development builds may need the matching Visual C++ runtime DLLs.
- **Rust.** The exact dependency graph and checksums are in [Cargo.lock](https://github.com/JJGS9527/WirelessCam/blob/main/pc/core/Cargo.lock). Direct dependencies include `windows`, `encoding_rs`, `serde_json`, `tiny_http` and `miniz_oxide`. The Windows package includes a collected `Rust-NOTICES.txt` file with the upstream license texts, including the WHATWG notice in `encoding_rs`.
- **Android.** [LiteRT](https://github.com/google-ai-edge/LiteRT) and [Kotlin coroutines](https://github.com/Kotlin/kotlinx.coroutines) use Apache License 2.0. The app also uses the [Kotlin standard library](https://github.com/JetBrains/kotlin) and [AndroidX](https://github.com/androidx/androidx) under Apache 2.0. The on-device release includes the Apache license in its face model assets. Test libraries include JUnit and JSON-java. See [the Android build file](https://github.com/JJGS9527/WirelessCam/blob/main/android/app/build.gradle.kts) for the dependency versions.
- **Apple.** The Xcode project uses Apple system frameworks and requires a separately installed Apple SDK. No SDK or signing identities are included.

## Distribution

For an official binary, the corresponding WirelessCam source is the GitHub source archive at the same tag. Build instructions, dependency lockfiles, installer source and packaging scripts are included. Individual dependencies keep their own licenses. When redistributing a custom binary, check its dependencies and provide their matching sources and notices.

[Source repository](https://github.com/JJGS9527/WirelessCam) · [GPL v3](https://spdx.org/licenses/GPL-3.0-only.html) · [Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0)
