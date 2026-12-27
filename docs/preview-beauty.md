# 无线相机 0.6.2 侧栏播放与 0.2.4 视频美颜

[使用说明](quick-start.md) · [相机协议](protocol.md)

## 看懂两个帧率

手机上的录制编码器写入 MP4。它与投屏编码器分别工作，投屏上限约为 30 帧/秒。电脑播放时间线时跟随音频设备的时钟。Codex 顶栏的 fps 统计浏览器绘制时观察到的不同视频时间戳，重复画面和只移动播放头的刷新不会增加计数。浏览器在合成前仍可能丢帧，不能用这个数字推断手机文件的帧率。

### 侧栏如何刷新

- 主界面收到输入或取帧请求时直接唤醒。认证后的本机 `POST /frames` 持续传送变化区域，`POST /view` 处理输入和兼容旧版的整帧 JPEG。两者均校验回环地址、主机、来源、会话凭据、请求大小和 JSON。浏览器只接收本应用的绘制目标。
- 首帧和尺寸改变时传送完整图像。后续在后台比较 48 × 24 像素的小块、合并相邻区域，Direct2D 的 BGRA 转成不透明 RGBA。每条流独立保留自己的上一帧和可轮用的写入缓冲。慢连接不会占用 UI 线程等待网络写入。
- 记录以小端 32 位长度开头，包含 32 位 JSON 长度、UTF-8 状态和任意数量的矩形。矩形头为 4 个小端 16 位整数 x、y、宽、高，随后紧跟 RGBA 像素。记录边界与 HTTP 分块边界无关。丢失首帧或数据异常会触发整帧回退，输入命令不会重放。
- 隐藏标签页后停止拉流，恢复时重新拿完整画面。桌面窗口和侧栏继续共享工程与播放器。完全退出后再升级，避免旧进程继续提供旧代码。

### 录制和剪切

手机端在相机设为固定 30 帧及以下时逐帧投屏。实测 OXF-AN00 的 30 帧模式约为每秒 30.23 帧，叠加另一个 30 帧采样时钟会周期性出现 66 毫秒间隔。更高帧率及可变帧率预览仍按传感器时间采样，录制目标不经过预览限帧。无线拥塞时预览队列只留短时间的数据，必要时从新的关键帧恢复。电脑仍解码 H.264 参考帧，追赶时可以跳过过期画面的颜色转换。

时间线中原本连续的同一段素材在切开后沿用解码器。声轨和增益都相同时，连续音频保持采样连续。修改音量后保留片段增益和衔接淡变，切换声轨后按新的音轨读取。能从容器头得到完整 H.264、HEVC 或 AAC 参数时可省去重复探测，其他文件继续走完整探测。

## 美颜处理

“拍摄 → 4 控制面板 → 美颜”提供三个预设和原画对照。手机端握手声明支持后才允许下发设置。开启后沿用镜像录像的 GPU 路径，投屏和录制在同一传感器帧上读取同一份参数。零强度使用原画路径，关闭开关并且未镜像时录像恢复直连编码。肤色掩膜依据亮度、色度和相邻像素色差计算，不做人脸身份识别。色温和背景可能影响选择范围。

| 预设 | 磨皮 | 提亮 | 红润 |
|---|---:|---:|---:|
| 原画 | 0 | 0 | 0 |
| 自然 | 38 | 20 | 12 |
| 清透 | 46 | 44 | 16 |
| 暖肤 | 32 | 24 | 43 |

预设与滑杆只作用于新拍视频。120 帧及以上高速模式和照片不启用此处理。效果写入录制文件，不能在后期撤销。演示模式用模拟设备测试参数和录制互锁。

![侧栏中的美颜参数和录制预设，示例画面使用演示模式](codex-beauty.jpg)

## 0.2.4 脸型微调

在“美颜”中切换到“脸型”。开启美颜后，瘦脸、大眼、瘦鼻可以独立设为 0 到 100。下巴以 0 为中点，负值缩短、正值拉长，最大幅度为 100。点任一数值只清零这一项。选择“脸型归零”保留肤质参数，选择“原画”清零七项。关闭美颜保留当前数值。

![Codex 侧栏脸型页，使用演示工程](codex-face.jpg)

手机使用 [MediaPipe 人脸检测](https://github.com/google-ai-edge/mediapipe/tree/master/mediapipe/modules/face_detection)和 [468 点人脸网格](https://github.com/google-ai-edge/mediapipe/tree/master/mediapipe/modules/face_landmark)模型。两个模型随 APK 安装，由 LiteRT 在本机运行。授权说明见 [模型目录](../android/app/src/main/assets/face/NOTICE.txt)。不需要额外下载或在线账号。

- 四项默认均为 0。仅在普通视频美颜启用且至少一项非零时采样。优先跟踪一张较大、靠近中心的脸。遮挡、过小、出框、方向不对或过度侧脸都可能导致暂停。
- 取样来自未镜像、未处理的相机纹理，16:9 时大小为 384×216。单独线程最多处理一帧，繁忙时不排队。跟踪时按约 45 毫秒的最短间隔采样，未检测到人脸时降频。若超过 145 毫秒没有可靠结果，效果开始衰减，300 毫秒时恢复原始几何。
- 脸颊、双眼、鼻翼和下巴分别使用局部变形。预览和录像共用同一张网格，最后根据各自方向做镜像。状态栏显示是否跟踪到人脸。关键点不传给电脑，不做身份识别，录像会记录处理结果。
- 手机端 0.2.3 仍可调节肤质。若模型加载或取样失败，“脸型”页显示跟踪不可用，保持录像和原有肤质处理。

### 真机检查

在 OXF-AN00 的独立测试包中，使用 [scikit-image 附带的 NASA 公开测试照](https://scikit-image.org/docs/stable/api/skimage.data.html#skimage.data.astronaut)。照片只打入测试 APK，普通安装包不含测试照。四种画面方向均正确定位，连续 20 次跟踪的中位耗时为 5 至 6 毫秒。两路 EGL 像素测试分别覆盖 768×432 录像输入和 384×216 预览输入，检查各部位的局部变化、远处背景、下巴两个方向、双轴镜像、归零和空画面。此处没有调用硬件相机。

### 2026 年 12 月 26 日相机与侧栏实测

搭配电脑端 0.6.2 和荣耀 V30（OXF-AN00）手机端 0.2.4，通过 Wi-Fi 发送预览、调整参数并回传视频。录像使用 3840×2160、H.264、30 帧、水平镜像，关闭电子防抖。这些数字来自一次短测。

| 项目 | 观察结果 |
|---|---|
| 新增四项叠加 | 录像前的预览时间戳约 30.23 帧/秒。开录后叠加阶段约 29.76 帧/秒，8 次相机状态更新均在跟踪 |
| 录制中单项调节 | 分别收到瘦脸、大眼、瘦鼻的跟踪回执。切到下巴前跟踪中断，所以没有用这段录像判断下巴单项效果 |
| 下巴独立补测 | 在实机预览中单独设为 +87 和 −87，两次各取得 7 次跟踪回执，预览时间戳均为约 30.23 帧/秒 |
| 文件解码 | 385 帧全部可解码，首末视频帧间隔 12.736 秒，平均 30.15 帧/秒。相邻缩略图无完全相同帧。开头有一次 66.17 毫秒的间隔，帧间隔第 95 百分位为 33.08 毫秒 |
| 侧栏 | 固定尺寸读取约 8 秒，收到 235 个不同的视频时间戳，约 29.3 帧/秒。屏幕实际刷新还会受电脑负载和浏览器调度影响 |
| 时间线 | 已发布的电脑端在隔离工程中播放回传样片的原视频轨，静音并设置三个连续剪切点。894×920 侧栏按 125% 缩放，8.00 秒内送达 243 个不同视频帧，约 30.29 帧/秒。相邻画面间隔中位数 34.0 毫秒，最长 60.9 毫秒 |
| 回传 | 录像回传后和手机端测试文件的本地副本逐字节一致，自动回传队列清空。原有时间线的时长和片段数保持不变 |

## 0.6.1 与 0.2.3 实测

使用荣耀 V30（OXF-AN00，Android 12）、手机端 0.2.3 与电脑端 0.6.1。通过 USB 覆盖安装，保留配对和设置。视频流、控制和回传均使用 Wi‑Fi。手机录像设为 3840×2160、H.264、30 帧，关闭电子防抖和翻转。数据仅描述本次短测。

| 环节 | 验证方式 | 结果 |
|---|---|---|
| 升级前 | 0.2.1 投屏 7 秒 | 214 个视频包，按到达时间约 30.20 帧/秒，握手未声明美颜能力 |
| 预览采样 | 同一手机，比较固定 30 Hz 采样与跟随相机时钟 | 固定采样曾出现 66.16 毫秒的画面时间戳间隔。跟随相机时钟后，实录各段最大间隔为 33.08 毫秒 |
| 联机拍摄 | 在同一个录像文件中依次切换自然、原画、清透、暖肤、原画 | 五段均收到手机确认，投屏时间戳均约 30.23 帧/秒，应用未重启录制 |
| 文件 | 核对 MP4 视频和音频时间戳，逐帧解码 | 342 帧画面、525 个音频包。首末画面相隔 11.28 秒，帧间隔为 32.99–33.20 毫秒，无黑帧，相邻的 160×90 缩略图无完全重复 |
| 无线传输 | 录像中测量电脑收到相邻预览包的间隔 | 最长约 84 毫秒，同期录像文件帧间隔保持正常。回传文件与测试副本逐字节校验一致 |
| Codex 侧栏 | 接入同一台手机，读取绘制帧的时间戳 | 10 秒内送达 303 张不同画面。侧栏打开美颜后，五次观察均显示 30 fps |
| 时间线 | 4K 素材带两条静音 AAC 声轨，连续切三刀，窗口 910×935，缩放 125% | 12.01 秒内播放头前进 12.01 秒，约 30.19 张不同画面/秒。95% 的画面间隔不超过 48.8 毫秒，最大 78.7 毫秒 |

投屏包到达间隔包含无线网络、操作系统调度和读取线程的等待时间。侧栏读数反映送到浏览器绘制的画面，无法据此推算手机文件有没有掉帧。短测不能代表持续录制时的发热、其他镜头、所有帧率或所有电脑负载。

## 如何检查一段录像

在仓库根目录运行下面的命令，将路径换成想检查的本地 MP4。工具只读文件，不访问手机。省略 `--decode` 可只检查时间戳。

```powershell
python tools/check-recording.py ".\测试素材\录像.mp4" --decode
```

- `rate` 按首末时间戳计算每秒的包数。音频包数和图像帧率意义不同。
- `medianMs`、`p95Ms`、`maxMs` 是相邻显示时间戳间隔的中位数、95 分位和最大值。超过中位数 1.5 倍的间隔会计入 `longGaps`。`firstGapPositionsSec` 给出前十处位置，方便跳到对应时间复看。
- `--decode` 会解码首条视频轨，逐帧比较 160×90 缩略图，统计相邻完全相同的画面和极暗画面。静止镜头、黑场和可变帧率都可能触发这些统计，仍需结合画面内容判断。

## 开发验证

在 Windows 仓库根目录运行以下检查。性能测试用一个至少 15 秒、可以公开播放的静音 MP4。建议同时测试双音轨素材，音轨可用静音采样。脚本只使用独立测试目录，测量的是本机接口送达的不同帧。

```powershell
.\tools\build-pc.cmd RelWithDebInfo --checks
.\tools\cargo-core.cmd test --release
node --test tools/check-panel-client.mjs
python tools/check-panel.py --media ".\测试素材\横屏.mp4"
python tools/bench-panel.py --media ".\测试素材\4k.mp4" --seconds 12 --split
python tools/bench-panel.py --media ".\测试素材\4k.mp4" --snapshot
.\tools\ui-test-all.cmd -SkipHardware
python tools/check-editor.py --native
.\tools\build-android.cmd testDebugUnitTest assembleDebug assembleDebugAndroidTest lintDebug
```

### 人脸定位与双路像素检查

使用独立包名 `com.mg.wirelesscam.faceqa`。以下命令在已连接一台测试设备时运行。先确认相同包名没有旧安装。无需相机或麦克风权限，不会调用生产相机或连接已配对的桌面端。

```powershell
.\tools\build-android.cmd assembleDebug assembleDebugAndroidTest -PfaceQa
adb install android/app/build/outputs/apk/debug/app-debug.apk
adb install -t android/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb shell am instrument -w -r -e face true com.mg.wirelesscam.faceqa.test/com.mg.wirelesscam.BeautyChecks
```

测试应输出 `report=PASS` 和 `INSTRUMENTATION_CODE: -1`。测试结束后，可以移除本次安装的 `com.mg.wirelesscam.faceqa.test` 和 `com.mg.wirelesscam.faceqa`。再次运行不含 `-PfaceQa` 的常规 Android 构建，恢复正式包名。打包脚本会校验包名，避免分发测试专用版本。

模拟器与真机的验证范围有区别。Android 12 虚拟设备上曾遇到分析图像从 `ImageReader` 读出后出现条纹。Android 模拟器（`ranchu`、`goldfish`）改为在交换缓冲区前读取宽 384 像素的分析画面。普通手机沿用原来的异步取帧方式。

仅在模拟器的这项静态图测试中，人脸分析时钟按输入图每帧 1/30 秒推进，另插入超过 300 毫秒的间隔，确认跟踪失效后停止变形。结果中的 `syntheticClock=true` 表示模拟时钟，`slowestFrameMs` 是实际耗时。此项验证预览和录制两路像素，不能证明实时帧率。正常使用时的分析、预览、录像和真机测试都使用实际时钟。

### 模拟器肤质和编码检查

请先启动[独立测试模拟器](development.md#android-独立模拟器)，在第二个终端确认 `$adb`、`$serial` 和设备目录。只在使用虚拟后置相机、未授予录音权限的测试模拟器上运行。下面第一条命令会切回常规包名，避免误用 `-PfaceQa` 的构建产物。

```powershell
.\tools\build-android.cmd assembleDebug assembleDebugAndroidTest
& $adb -s $serial install -r android/app/build/outputs/apk/debug/app-debug.apk
& $adb -s $serial install -r -t android/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
& $adb -s $serial shell am instrument -w -r -e framing true com.mg.wirelesscam.test/com.mg.wirelesscam.BeautyChecks
python tools/check-beauty.py --serial $serial
```

第一组检查照片、画幅、方向和镜像。第二组把合成色块送入 GL 和编码器，解码 H.264 预览和 MP4 成片，比较两路颜色、缩小预览时的细条纹、时间戳和关闭效果后的像素。

如需加测 Camera2，仅在确认脚本以 `-camera-back emulated -camera-front none -no-audio` 启动该模拟器后，运行以下两条命令。只授予虚拟相机权限。此项检查开录后调节强度、锁定效果开关、停止录像以及恢复直连。

```powershell
& $adb -s $serial shell pm grant com.mg.wirelesscam android.permission.CAMERA
python tools/check-beauty.py --serial $serial --emulated-camera
```

模拟器可验证编码结果，不代表实机的热稳定性、镜头效果或 4K 帧率。真机检查应分别试原画、美颜、镜像叠加和恢复原画，并核对导入电脑后的文件。
