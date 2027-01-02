# 开发与验证

[项目首页](../README.md) · [使用手册](quick-start.md) · [通信协议](protocol.md) · [贡献指南](../CONTRIBUTING.md)

以下命令在 Windows PowerShell 的仓库根目录运行。开发工具和缓存都应留在各自的机器上。

## Windows 桌面端

1. 安装 Visual Studio 2022 或 2026 的 C++ 桌面开发工具。可用 Build Tools，需要 x64 MSVC、Windows SDK、CMake 3.28 以上和 Ninja。优先选 Visual Studio 随附的 CMake 和 Ninja，也可以放在 `PATH` 内。
2. 安装 Rust stable 的 `x86_64-pc-windows-msvc` 工具链，需要支持 Rust 2024 edition。脚本沿用本机 Cargo 配置和 `CARGO_HOME`。仓库提交了 `pc/core/Cargo.lock`，默认按锁文件构建。
3. 运行 `.\tools\build-pc.cmd RelWithDebInfo --checks`。日志位于 `pc\build\build-pc.log`，最后一行应为 `BUILD_EXIT=0`。输出目录 `pc\build\RelWithDebInfo` 同时包含桌面程序、测试程序和运行所需的 FFmpeg DLL。

### FFmpeg

脚本优先使用环境变量 `FFMPEG_DIR`，然后查找 `tools/ffmpeg` 里已有的 BtbN LGPL shared SDK。如果两者都不存在，构建脚本从 [BtbN/FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds/releases/tag/latest) 选择支持的 Windows x64 LGPL shared 压缩包，按发布元数据校验 SHA-256，再解压。下载日志在 `tools\ffmpeg\get-ffmpeg-dev.log`。在 GitHub 访问受限、接口限流或离线环境中，可预先安装共享库开发包。

```powershell
# 使用自己解压好的 SDK 根目录，可包含中文和空格
$env:FFMPEG_DIR = (Resolve-Path ".\本地依赖\FFmpeg SDK").Path
.\tools\build-pc.cmd RelWithDebInfo --checks
```

目录内需要 `include`、`lib` 和 `bin`，包括 avcodec、avformat、avutil、swscale、swresample 的头文件、MSVC 导入库和 DLL。打包还需要 `LICENSE.txt`，视频回归需要 `bin` 中的 `ffmpeg.exe` 和 `ffprobe.exe`。实际验证使用 FFmpeg 9.1 共享库。直接调用 CMake 时，可传 `-DFFMPEG_DIR=...`，默认不会联网。更换 SDK 主版本后用新的构建目录，避免混用 DLL。

## Android

安装 JDK 17 或更高版本（本次验证使用 JDK 21）、Android SDK Platform 34、对应构建工具和 Platform-Tools。必要时让 `JAVA_HOME` 指向 JDK 根目录。可用 Android Studio 打开 `android` 或使用 Gradle Wrapper。

- SDK 位置可以通过 `ANDROID_HOME` 配置。工具也识别 `ANDROID_SDK_ROOT`、`android/local.properties` 中的 `sdk.dir`、`PATH` 中的工具和 Windows 用户目录下的默认 SDK。请让多个配置指向同一份 SDK，避免构建和安装选用不同版本。
- 不要把 `local.properties`、签名文件、调试密钥和生成的 APK 一起提交。工程允许 Windows 含中文的路径。
- 若电脑上连接多部手机，先查看 `adb devices`。给安装脚本传序列号或设置 `ANDROID_SERIAL`，避免误装。覆盖安装需要相同签名，卸载前请备份未传输的原件。

```powershell
.\tools\build-android.cmd testDebugUnitTest assembleDebug assembleDebugAndroidTest lintDebug
.\tools\install-phone.cmd
```

查看 `android/build-android.log` 和 `android/install.log`。默认 APK 位于 `android/app/build/outputs/apk/debug/app-debug.apk`。安装脚本使用 `adb install -r`，首次启动时在手机上确认权限。macOS 或 Linux 上可进入 `android` 后运行 `./gradlew testDebugUnitTest assembleDebug`。

## iPhone

[安装和构建说明](../ios/README.md)包含签名步骤。Mac 上可在 `ios` 目录运行 `bash check-ios.sh`。Windows 可运行 `python ios/Tests/check-project.py`。安装了 Swift、Visual Studio C++ 工具、Python 和 Rust 时，还能运行 `.\tools\check-ios.ps1` 检查语法、核心逻辑、模拟相机、预览数据和 Windows 协议。Windows 测试无法验证苹果专用框架、签名和实机拍摄，详见[验证范围](iphone-validation.md)。

## 无需手机的回归测试

使用 Python 3.11 或更高版本，视频测试需要 NumPy，前端测试需要近期 Node.js。运行前先完成 Windows 的 `--checks` 构建。测试会打开临时窗口，请在有图形桌面的会话中运行。

```powershell
python tools\check-portability.py
python tools\check-tools.py
.\tools\cargo-core.cmd test --release --locked
node --test tools\check-panel-client.mjs
python tools\check-editor.py --native
python tools\check-scrub.py
python tools\check-panel.py
python tools\check-screen.py
.\tools\ui-test-all.cmd -SkipHardware
```

- 第一项检查 Git 工作区的路径、常见敏感字段、忽略规则和依赖校验值。还需人工核对照片、日志、文档和准备公开的 Git 历史。
- `check-tools.py` 只用临时目录、假令牌和回环服务器。剪辑测试创建合成视频，检查旋转、帧数、双音轨、项目恢复、导出和媒体池操作。侧栏测试如需覆盖视频播放，可将上述剪辑测试生成的 3 秒 `横屏.mp4` 通过 `--media` 传入。
- `check-scrub.py` 生成两份带帧号的静音素材，跨切点、变帧率和正反向拖动时逐次比对侧栏像素与帧时间，并检查松手后是否切回原片。加 `--large` 可测试 2880×2160 素材。耗时统计包含本机渲染与侧栏传输，不包含浏览器合成。
- `ui-test-all.cmd` 使用 PowerShell 7 的 `pwsh`，日志位于 `pc/build/ui-test/summary.log`。硬件相关测试请阅读脚本并选择合适的设备后单独运行。

### 屏幕录制验证

`check-screen.py` 默认只测试曲线、平移跟随、裁切上限、长视频时间精度和本地持久化。下列两条实录命令只选择独立测试窗口，分别使用新的媒体和工程目录。不会启动手机联机、麦克风或系统声音。

- `python tools/check-screen.py --background-window` 在后台绘制动态画面，通过真实录制按钮、60 fps 选项和倒计时启停录制，解码检查画面变化，再修改曲线、重开工程、取消渲染并追加成片。第二段录制会在录制中退出测试窗口，验证自动保留已录部分。
- `python tools/check-screen.py --capture-own-window` 会短暂显示置顶测试窗口，并在确认目标和输入空闲后移动系统鼠标，点击窗口内的两个测试按钮。请在电脑空闲时运行。其他操作移动鼠标或遮住目标时，测试会中止。
- `python tools/check-screen.py --take "<测试原片路径>"` 复制带两次点击的测试原片和两个同名文件，在副本上验证逐帧定位、锁定、贝塞尔手柄、局部重算、侧栏布局和加入时间线。
- `pc/build/RelWithDebInfo/WirelessCamScreenChecks.exe "<新建的空目录路径>" --codecs --hevc` 检查显卡裁切、负坐标显示器、缩略图颜色，用合成信号检查 H.264、H.265 和三条 AAC 音轨。测试不打开音频设备。目录必须尚未创建。没有 HEVC 编码器时可省略 `--hevc`。
- 单独启动录屏可用 `WirelessCam.exe --screen`。侧栏新会话支持 `open-codex-panel.ps1 -Screen`。两种启动方式都不会自动选择捕获目标。
- 验证安装包时加 `--exe "<安装路径>/WirelessCam.exe" --check-dir pc/build/Release --mf`。测试工具从构建目录运行，实际录屏和渲染由安装版完成，最后用 Windows 自带解码器核对两份视频的总帧数和音轨。

### Android 独立模拟器

Windows 上需要 Android SDK 的 Emulator、Platform-Tools（包括 `mke2fs.exe`）以及可用的硬件虚拟化环境。首次下载 Android 12 x86_64 镜像并初始化 6 GiB 的数据盘，建议在项目所在分区留出 15 GiB 空间。脚本使用虚拟后置相机，关闭前置相机和音频。数据在 `pc/build/android-emu` 中，重复启动会保留已有内容。

在第一个终端启动模拟器。默认控制台端口为 `5560`，如已占用，可在两个终端把 `$env:WCAM_EMULATOR_PORT` 设为相同的可用偶数端口。首次启动可能需要几分钟，日志见 `pc/build/android-emu/emu.log`。

```powershell
.\tools\emu.cmd start
```

在第二个终端确认设备名、目录和开机状态。最后一行返回 `1` 后，按[模拟器图像测试](preview-beauty.md#模拟器肤质和编码检查)安装应用并验证。如果设备目录与当前仓库不符，请先重新选择端口。

```powershell
$adb = & .\tools\android-tools.ps1 -Tool adb
$port = if ($env:WCAM_EMULATOR_PORT) { $env:WCAM_EMULATOR_PORT } else { '5560' }
$serial = "emulator-$port"
& $adb -s $serial emu avd name
& $adb -s $serial emu avd path
Join-Path (& .\tools\android-tools.ps1 -Tool link) 'avd\wcam31.avd'
& $adb -s $serial shell getprop sys.boot_completed
```

完成后运行 `.\tools\emu.cmd stop`。脚本会先核对模拟器目录，避免误关另一份项目或其他设备。

## 联机和诊断

手机端显示当前 IPv4 和配对码。`wcam_client.py` 使用 `--phone`、`WCAM_PHONE` 或本地文件 `tools/.wcam_phone.txt` 选择目标。首次配对可使用 `--pin`，请在可信环境中输入，命令历史可能保留参数。令牌文件 `tools/.wcam_tokens.json` 仅供此测试工具使用，和桌面程序的配对记录分开保存。测速可用 `.\tools\speedtest.ps1 -Phone $env:WCAM_PHONE -Name 文件名`。

⚠️ 联机测试可能启动摄像头和麦克风、修改拍摄参数、创建和清理测试文件。请使用已备份的专用测试设备，并退出占用相机的应用。实录检查方法见[画幅实测](framing.md)和[预览与美颜](preview-beauty.md)。

早期相机能力检测仅包含在调试 APK 中，已授权的 adb shell 可启动。运行前先在手机退出无线相机主界面。`suite` 可选 `all`、`video`、`pipeline`。检测报告和画面仅保留在本机。

```powershell
adb shell am start -n com.mg.wirelesscam/.probe.ProbeActivity --es suite all
adb pull /sdcard/Android/data/com.mg.wirelesscam/files/probe/ tools\probe-output\
```

## 本地打包

运行 `.\tools\package.ps1 -IncludeIOS` 会解压回测 Windows 包、复制 Android 调试包、生成 iOS 源码包及校验文件到 `publish`。`-PcOnly` 可跳过 Android。发布二进制前请核对[许可证](../LICENSE)、[第三方说明](../THIRD_PARTY_NOTICES.md)、对应源码及运行时分发条件。仓库不包含本机打包结果。

### 构建可分发的 Windows 安装包

安装 Inno Setup 6.3 或更新的 6.x 版本和 Python 3.11+。请先确认 SDK 的许可证、来源、版本及校验值。在仓库根目录运行下列命令。

```powershell
.\tools\build-pc.cmd Release --checks
python tools\check-editor.py --native --exe pc\build\Release\WirelessCam.exe
python tools\check-panel.py --exe pc\build\Release\WirelessCam.exe
.\tools\package.ps1 -Configuration Release -PcOnly -Installer
```

`Release` 静态链接 MSVC 运行时。`package.ps1` 根据 `Cargo.lock` 生成依赖许可清单，解压 ZIP 后验证工作区、预览提词和取景功能，再将同一组文件编译为当前用户安装程序。已准备 `cargo vendor --locked --versioned-dirs` 的目录时，可用 `-RustVendor` 传入，省去重复下载。若依赖放在仓库外的自定义目录，请在编译前将 `WCAM_RUST_VENDOR` 环境变量设为该目录的绝对路径，避免诊断信息带上本地路径。使用 `-InnoCompiler` 可指定 `ISCC.exe` 的路径。输出位于 `publish`，不包含私人数据或签名证书。发行前检查安装、卸载和数据保留情况。构建过程不会对 Windows 程序做 Authenticode 签名。

在独立目录验证安装时，可给安装程序传入 `/LOCALONLY=1` 和 `/DIR="新的测试目录"`。此模式不注册系统卸载项，也不创建开始菜单或桌面快捷方式。验证后可从测试目录运行 `unins000.exe`，检查自建文件是否保留。正常安装不需要这些参数。

### 签名 Android APK

```powershell
.\tools\build-android.cmd testDebugUnitTest assembleRelease
.\tools\sign-android.ps1
```

脚本只接受标准应用的 Release APK，会核验签名、文件对齐及包名。首次为**自己的独立发行渠道**创建密钥时才添加 `-CreateKey`，官方更新必须继续使用原签名密钥。脚本拒绝覆盖已有的 APK，可用 `-Destination` 指定新的发布目录。默认签名目录为 `%LOCALAPPDATA%\WirelessCamSigning`。私钥存放在加密 PKCS#12 中，口令受当前 Windows 账户的 DPAPI 保护。不要提交私钥、口令或备份。

更换电脑或重装系统前，用 `.\tools\sign-android.ps1 -BackupTo <仓库外的离线备份文件.p12>` 导出加密备份，按提示单独设置备份密码并分开保管。在新机器上可将备份作为 PKCS#12 密钥库供 `apksigner` 使用，别名为 `wirelesscam`。发布更新前对照上版证书的 SHA-256 指纹。

### 发布核对

把安装程序、免安装版、签名 APK 与对应版本的依赖源码放在同一个 GitHub Release。`package.ps1` 产生的校验表只含该次打包的文件。添加 APK 和依赖源码后，对最终公开的每个文件重新计算 SHA-256，并更新 `SHA256SUMS.txt`。用未登录的浏览器检查中英文 README 下载链接。不要上传整个 `publish` 目录、调试包或构建日志。

## 开发记录

| 步骤 | 内容 | 状态 |
|---|---|---|
| 1 | 相机能力检测 | 完成，见 [记录](step1-camera-capabilities.md) |
| 2 | 手机端 App：相机控制、本地拍照录像、网络服务 | 完成，见 [记录](step2-phone-app.md) |
| 3a | 电脑端界面：6 个区域、控件、提词器（示例数据） | 完成，见 [记录](step3a-pc-ui.md) |
| 3b | 电脑端连接手机：找手机、配对、投屏、点画面对焦、控制面板、麦克风电平；手机端 0.2.1（修正画面方向和拉伸、翻转设置、新界面） | 完成，见 [记录](step3b-pc-connect.md) |
| 4 | 电脑录音、文件传输、音画对齐、合成视频、删除手机上的原文件 | 完成，见 [记录](step4-transfer-merge.md) |
| 5 | 剪辑和导出：时间线播放、分割、删除、修剪、调整顺序、撤销，导出 MP4（H.264 只重新压缩剪切点附近） | 完成，见 [记录](step5-editing.md) |
| 6 | 时间线、剪辑预览、素材恢复、录制与传输异常处理、断线重连和本地打包 | 已实现，真机回归范围见 [验证记录](step6-workflow.md) |
| 7 | 屏幕录制、鼠标跟随、运镜与指针曲线、独立成片和时间线追加 | [操作说明](screen-recording.md) |

## 目录

| 路径 | 内容 |
|---|---|
| `ios/` | iPhone 端 Xcode 工程、[使用和构建说明](../ios/README.md)、独立核心与预览测试 |
| `android/` | Android App 的 Gradle 工程 |
| `android/app/src/main/java/com/mg/wirelesscam/` | App 源码。相机能力检测工具位于 `android/app/src/debug/` |
| `android/app/src/test/` | 单元测试 |
| `docs/protocol.md` | 手机与电脑之间的通信协议 |
| `tools/check-framing.py` | 在已配对的空闲手机上实录、下载并解码 MP4 和 JPEG，核对比例、实际采样区域、时间戳和录制锁定 |
| `tools/wcam_client.py` | 电脑上的测试客户端（Python，只用标准库） |
| `tools/build-android.cmd` | 跑单元测试并编译 APK，日志在 `android/build-android.log` |
| `tools/install-phone.cmd` | 安装到 USB 连接的手机，安装成功后启动 App |
| `tools/cycle.cmd` | 编译、安装、再用测试客户端跑指定测试 |
| `pc/ui/` | 电脑端自研界面库 |
| `pc/app/` | 电脑端软件 |
| `pc/core/` | 电脑端 Rust 核心库：连接手机、时钟同步、麦克风和录音、文件传输、音画对齐、H.264 编码参数处理 |
| `pc/media/` | 电脑端画面解码、合成视频、时间线播放、导出（FFmpeg） |
| `pc/screen/`、`pc/app/Screen*.cpp` | Windows 图形捕获、鼠标轨迹、声音混合、镜头曲线、预览和渲染 |
| `pc/app/Transfers.cpp` | 录像停止后的传输、对齐、合成、删除手机原文件 |
| `pc/app/Workspace.cpp`、`pc/app/SourceMonitor.cpp` | 六个桌面页面、面板布局和独立源素材预览 |
| `pc/app/CodexPanel.cpp`、`pc/core/src/panel.rs`、`pc/panel/` | 本机面板会话、回环连接和浏览器交互 |
| `tools/open-codex-panel.ps1`、`tools/check-panel.py` | 启动或复用面板、隔离测试和截图 |
| `pc/app/Editor.cpp` | 时间线：播放、剪辑、撤销、保存、导出 |
| `pc/app/TimelinePanel.cpp`、`pc/app/ClipPanel.cpp` | 时间线、标记、精确修剪和片段音量 |
| `pc/media/Thumbnails.cpp` | 素材封面和时间线缩略图 |
| `pc/tests/StateTests.cpp` | 变帧率编辑、断线恢复和原件清理条件测试 |
| `tools/check-editor.py` | 构造独立测试素材，检查导出画面、音频、项目恢复和批量导入 |
| `tools/package.ps1` | 生成并解压验证 Windows 包，复制 Android 调试包并输出校验值。加 `-IncludeIOS` 会同时检查和打包 iPhone 源码 |
| `pc/tests/` | 电脑端界面测试脚本 |
| `tools/build-pc.cmd` | 编译电脑端，日志在 `pc/build/build-pc.log` |
| `tools/ui-test-all.cmd` | 跑全部电脑端界面测试，结果在 `pc/build/ui-test/summary.log` |
| `tools/cargo-core.cmd` | 对 Rust 核心库运行 cargo，比如 `tools\cargo-core.cmd test` |
| `tools/get-ffmpeg-dev.ps1` | 下载编译电脑端用的 FFmpeg（`build-pc.cmd` 发现缺少时会自动运行） |
| `tools/phone-ui-shots.cmd` | 手机界面各种状态的截图 |
| `tools/phone-sync.ps1`、`phone-resume.ps1`、`phone-interrupt.ps1` | 用真手机测对齐精度、续传、录像中关掉软件（见 `docs/step4-transfer-merge.md`） |
| `tools/sync_check.py` | 量合成视频和手机原始视频的声音差多少 |
| `tools/files-edit.ps1`、`export-test.cmd`、`export_check.py` | 用真实视频测剪辑和导出，逐帧检查导出的文件（见 `docs/step5-editing.md`） |
| `tools/vs-tools.ps1` | 编译时找 Visual Studio 的 C++ 工具和 CMake |
| `tools/emu.cmd` | 使用本机 SDK 的 Android 模拟器，不用真手机即可测试界面 |
| `docs/ui-mockup.html` | 电脑端界面设计稿（浏览器打开） |
