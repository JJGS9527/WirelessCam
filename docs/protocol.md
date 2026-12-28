# 手机与电脑之间的通信协议（v0.2）

下文的相机取值、时钟名称和录制模式以 Android 实现为例。iOS 沿用相同的控制帧和文件协议，平台差异见文末“iPhone 0.2.6 与 Windows 0.6.5”。

手机端 App 在 Wi-Fi 上开三个端口：

| 端口 | 协议 | 用途 |
|---|---|---|
| 47801 | TCP | 控制连接：JSON 命令和事件，加上预览视频流 |
| 47802 | HTTP/1.1 | 下载和删除录像、照片，读取手机端日志 |
| 47803 | UDP | 局域网发现手机 |

另外手机会注册 mDNS 服务 `_wirelesscam._tcp`（端口 47801）。

同一时间只服务一台电脑：新的电脑通过验证后，旧的连接会收到 `bye` 并被断开。

数据不加密，只适合在自己家里或办公室的局域网里用。访问控制靠配对码和令牌（见下文）。

## 控制连接的帧格式

两个方向都使用同一种帧：

```
u32  length    大端序，等于 type 的 1 个字节 + payload 的长度
u8   type      1 = JSON（UTF-8 文本），2 = 视频
...  payload
```

视频帧（只有手机发给电脑）的 payload：

```
u8   flags     第 0 位 = 关键帧
i64  ptsUs     大端序，微秒。时间基准是手机的 BOOTTIME（SystemClock.elapsedRealtimeNanos / 1000）
...  data      H.264 Annex-B。关键帧前面带有 SPS 和 PPS，解码器可以从任意关键帧开始
```

预览流规格：录像模式 1280×720，拍照模式下照片是 4:3 时为 960×720；最高 30 帧，码率约 2–2.5 Mbit/s。

画面是相机传感器的原始方向（横向）。电脑显示时要按 `rotation` 顺时针旋转。

## 握手和配对

电脑连接后发的第一条消息必须是 `hello`：

```json
{"type": "hello", "token": "上次保存的令牌，没有就留空", "pin": "手机屏幕上的 6 位配对码"}
```

- 令牌有效：直接通过。
- 令牌无效但配对码正确：通过，`welcome` 里返回一个新令牌，电脑要保存下来，以后用它连接。
- 都不对：手机回 `{"type":"error","code":"auth"|"pin_required"|"too_many",...}` 后断开。配对码连续错 5 次，手机会拒绝配对 1 分钟。

手机端"重置配对"会换新配对码，并让所有旧令牌失效。

`welcome` 的内容：

```json
{
  "type": "welcome",
  "token": "...",
  "device": {"model": "OXF-AN00", "manufacturer": "HUAWEI", "android": "12", "sdk": 31, "app": "0.2.2"},
  "sourceId": "安装实例的 UUID",
  "ports": {"control": 47801, "http": 47802, "discovery": 47803},
  "capabilities": { ... 见下文 ... },
  "settings": { ... 见下文 ... },
  "previewFormat": {"type": "previewFormat", "codec": "h264", "width": 1280, "height": 720, "rotation": 90},
  "recording": false,
  "recordFile": "",
  "monoNs": 123456789,
  "bootMinusMonoNs": 987654321
}
```

新版 Android 在发现响应和 `welcome` 中提供可选的 `pairingHint`，取安装 UUID 去掉连字符后的前 12 位十六进制字符。它只用于从多台同型号设备中找到配对记录。iOS 使用已有的 `iPhone-XXXXXX` 实例名。两者都可在局域网内观察到，不能当作身份认证。不要在不可信的网络上配对或传输。旧版缺少标识时，桌面端仅在原地址和型号匹配时复用凭据，换地址或升级时可能需要重新输入配对码。

从手机端 0.2.2 起，`sourceId` 在配对后的 `welcome` 中标识本次安装。它由手机随机生成，保存在应用偏好中，供电脑把未完成的传输任务与原手机对应。重装应用或清除数据后会改变。它不参与认证。旧版客户端可以忽略该字段。

旧手机端或旧传输记录可能缺失来源标识。升级时应先连接原来录制的手机，完成遗留任务后再换机。没有来源标识的旧任务会绑定到首次连接且带有标识的手机。旧版手机没有提供标识时，电脑无法凭相同文件名区分不同手机。

`recordFile` 是正在录制的文件名，空闲时为空。电脑重连时按文件名和来源恢复对应的录制片段。相机无法初始化时，`cameraError` 包含错误说明，此时可能没有相机能力和预览格式。

电脑核心库会给每次连接分配仅在本进程有效的 `connectionId`，用于拒绝过期的文件操作。此字段仅用于 Rust 与本地界面之间的消息。

## 时钟同步

电脑每秒发一次 `ping`，手机立即回 `pong`。电脑不发任何消息超过 15 秒，手机就认为连接已经断开。

```json
{"type": "ping", "id": 1, "t0": 电脑发送时刻}
{"type": "pong", "id": 1, "t0": 原样返回, "t1": 手机收到的时刻, "t2": 手机回复的时刻, "bootMinusMonoNs": ...}
```

`t1`、`t2` 是手机的 CLOCK_MONOTONIC（纳秒，`System.nanoTime()`），和录像文件里的时间戳是同一个时钟。电脑在收到 pong 时记下 `t3`，然后：

- 往返时间 `rtt = (t3 - t0) - (t2 - t1)`
- 时钟差 `offset = ((t1 - t0) + (t2 - t3)) / 2`，即"手机时钟 − 电脑时钟"

取往返时间最短的那几次估算，结果最准。

预览帧的时间戳是 BOOTTIME。换算成 MONOTONIC 的方法是减去 `bootMinusMonoNs`。

## 电脑 → 手机的命令

| type | 参数 | 说明 |
|---|---|---|
| `set` | `settings`：部分设置 | 只修改给出的字段。手机回 `settings`（完整设置）；失败回 `error` |
| `getSettings` | | 手机回 `settings` |
| `tapFocus` | `x`、`y`：0–1 | 点击对焦和测光。坐标是预览画面（未旋转）里的比例位置 |
| `resetFocus` | | 回到连续自动对焦 |
| `photo` | | 拍照。成功回 `photoTaken` |
| `recordStart` | | 开始录像。收到第一帧后回 `recordStarted` |
| `recordStop` | | 停止录像。文件保存好后回 `recordFinished` |
| `keyframe` | | 让预览编码器尽快出一个关键帧 |

录像期间锁定模式、格式、帧率、编码、码率、画幅、方向、防抖、翻转和美颜总开关。修改被锁定的设置会收到 `error`（code `busy`）。录制中可以调变焦、对焦、曝光、白平衡和美颜强度。

## 手机 → 电脑的事件

| type | 内容 |
|---|---|
| `settings` | `settings`：当前完整设置 |
| `status` | 约每秒 4 次：`iso`、`exposureNs`、`frameDurationNs`、`focusDistance`、`afState`、`aeState`、`wbGains`（[红, 蓝]）、`lens`（wide/main/tele）、`zoom`、`fps`、`rotation`、`recording`，录像时另有 `recordUs`、`recordBytes`、`recordFile` |
| `device` | 每 2 秒：`battery`（%）、`charging`、`batteryTempC`、`thermal`（0 = 正常，数字越大越热）、`freeBytes`、`ip` |
| `previewFormat` | `codec`、`width`、`height`、`rotation`。切换模式后会重新发送 |
| `photoTaken` | `file`、`bytes`、`width`、`height`、`rotation`、`ms` |
| `recordStarted` | `file`、`t0MonoNs`（文件里时间 0 对应的手机 MONOTONIC 时刻）、`width`、`height`、`fps`、`codec`、`rotation` |
| `recordFinished` | 同 sidecar 文件的内容（见下文） |
| `error` | `code`、`message`（中文，可以直接显示） |
| `bye` | `message`：被另一台电脑顶掉 |

## 设置（settings）

| 字段 | 取值 | 说明 |
|---|---|---|
| `mode` | `video` / `photo` | 拍照模式不能录像。录像模式下的照片按实际 JPEG 输入和画幅取景 |
| `zoom` | 设备支持的倍率 | 相对主摄，新版按 0.01× 取整。具体镜头切换点和范围见能力回报 |
| `focusMode` | `continuous` / `auto` / `manual` | `auto` 表示点击对焦后锁定 |
| `focusDistance` | 0–10 | 手动对焦，单位屈光度（1/米）：0 = 无穷远，2 = 50 厘米，10 = 10 厘米 |
| `exposureMode` | `auto` / `manual` | |
| `evIndex` | -4–4 | 曝光补偿档位，每档 0.5 EV |
| `aeLock` | true / false | 曝光锁定 |
| `iso` | 50–6400 | 手动曝光 |
| `shutterNs` | 纳秒 | 手动曝光；录像时不会超过一帧的时长 |
| `wbMode` | `auto` / `incandescent` / `fluorescent` / `daylight` / `cloudy` / `manual` | |
| `wbKelvin` | 2500–10000 | 手动色温。第一次使用时手机会花约 2 秒校准 |
| `awbLock` | true / false | 白平衡锁定 |
| `torch` | true / false | 闪光灯常亮 |
| `photoFlash` | `off` / `on` / `auto` | 拍照闪光 |
| `videoWidth`、`videoHeight` | 1280×720 / 1920×1080 / 3840×2160 | 录像规格上限，实际尺寸见 `recordWidth` 和 `recordHeight` |
| `fps` | 24 / 25 / 30 / 60 / 120 | 具体组合见 `capabilities.videoOptions`。60 和 120 帧时不能拍照 |
| `codec` | `h264` / `hevc` | |
| `bitrate` | 比特/秒，0 = 自动 | 自动值：1080p30 16 Mbit/s，4K30 H.264 50 Mbit/s、H.265 35 Mbit/s |
| `stabilization` | true / false | 电子防抖和光学防抖 |
| `photoWidth`、`photoHeight` | 见 `capabilities.photoSizes` | 拍照模式的照片尺寸 |
| `rotation` | -1 / 0 / 90 / 180 / 270 | 校正源画面，-1 跟随重力。切换画幅时可同时重置为 -1 |
| `frameRatio` | `native` / `16:9` / `9:16` / `1:1` / `4:3` / `3:4` | 成片的显示比例。显式比例决定方向，单独设为 `native` 恢复自动 |
| `frameMode` | `auto` / `landscape` / `portrait` | 自动或固定成片方向。只传此字段时保留旧客户端按方向控制的含义 |
| `frameFit` | `fill` / `fit` | 分别为等比居中裁满、保留画面并补黑边 |
| `flip` | `none` / `horizontal` / `vertical` | 按显示方向翻转。安卓无需重新构图的照片可以只修改 EXIF。需要裁剪、转向或补黑边时按新构图写 JPEG |
| `beautyEnabled` | 布尔，默认 false | 0.2.3 起，普通录像和预览共用的手机端美颜开关。请在停录时切换，拍照和 120 帧以上高速模式暂时旁路 |
| `beautySmooth` | 整数 0–100，默认 38 | 肤色范围内的保边平滑 |
| `beautyBright` | 整数 0–100，默认 20 | 提亮肤色中间调 |
| `beautyRosy` | 整数 0–100，默认 12 | 红润强度 |
| `beautySlim` | 整数 0–100，默认 0 | 0.2.4 起，向内收窄两侧下颌 |
| `beautyEyes` | 整数 0–100，默认 0 | 双眼局部放大 |
| `beautyNose` | 整数 0–100，默认 0 | 横向收窄鼻翼 |
| `beautyChin` | 整数 −100–100，默认 0 | 负值缩短下巴，正值拉长，0 保持原样 |

## 能力（capabilities）

`videoOptions`（分辨率 + 编码 + 可用帧率）、`photoSizes`、`isoMin`/`isoMax`、`shutterMinNs`/`shutterMaxNs`、`evMin`/`evMax`/`evStep`、`minFocusDiopters`、`maxZoom`、`wideZoom`、`teleZoom`、`hasFlash`、`wbPresets`、`kelvinMin`/`kelvinMax`、`hasStabilization`、`canBeauty`（0.2.3 起为 true，缺省为 false）、`canFaceShape`（0.2.4 起为 true，缺省为 false，依赖 `canBeauty`）、`canFlip`（0.2.1 起为 true；没有这一项说明手机端是旧版）。

从 0.2.6 起，支持画幅控制的终端回报 `canFrameMode`、`frameRatios`、`lockFraming` 和 `zoomStep`。`frameRatios` 列出明确支持的五种显示比例，另有自动档。电脑收到旧手机的能力时隐藏缺失的控制项。

## 预览、取景和成片尺寸

例如，电脑发送 `{"type":"set","settings":{"rotation":-1,"frameMode":"landscape","frameRatio":"16:9","frameFit":"fill","zoom":1.01}}`。稳定后再开始录像。设置的录像规格和实际输入、取景、输出有不同的含义。

| 回报字段 | 含义 |
|---|---|
| `sourceRotation` | 原始相机输入转正所需的顺时针角度，含重力或手动校正 |
| `rotation` | 画面输出后播放器应再转过的角度。手机已在 GPU 处理两个方向的差值和翻转 |
| `previewFormat.width/height` | H.264 预览的编码尺寸，与原片等比。录像画幅变化时手机会另发 `previewFormat` |
| `frameInputWidth/Height` | 视频相机流的实际输入尺寸，以未旋转的相机坐标表示 |
| `sampleWidth/Height` | 在上述输入中保留的整像素范围，按转正后的显示方向表示 |
| `imageWidth/Height` | 成片除去黑边后的有效画面大小，按显示方向表示 |
| `recordWidth/Height` | 包括可能的黑边在内的成片大小，按显示方向表示 |
| `width/height` | `recordStarted`、`recordFinished` 和录像 JSON 的 MP4 编码尺寸，竖屏时需应用 `rotation` |
| `cropWidth/Height` | 安卓相机回报的数码变焦取景区域，坐标和视频流像素不同 |

表中的 `Width/Height` 简写表示同前缀的两个字段，例如 `recordWidth` 与 `recordHeight`。录制尺寸相关字段通过 `status`、`recordStarted`、`recordFinished` 和同名 JSON 回报。旧版本、拍照模式或切换尺寸期间可能缺失，客户端应等待新回报。录像期间固定本段采集和输出方向。预览本身可以缩放到监看窗口，不能据此推断成片尺寸。

将输入转正至成片坐标后，设输入为 `W×H`，输出为 `w×h`。裁满时比例因子为 `max(w/W,h/H)`，留边时为 `min(w/W,h/H)`。两者都不得大于 1。给定规格、帧率、实际相机输入和编码能力，手机选择满足条件的最大等比偶数画布。详见[实测](framing.md)。

`tapFocus` 坐标按预览编码画面归一化，电脑先撤销显示旋转。手机按实际输入比例逆向计算翻转、裁剪或补边以及转正操作，黑边不参与对焦。手机端 0.2.0 存在旧版预览转向问题，电脑会提示更新。

## HTTP 接口（端口 47802）

每个请求都要带令牌：请求头 `X-Wcam-Token: 令牌`，或者网址后加 `?token=令牌`。

| 请求 | 说明 |
|---|---|
| `GET /files` | `{"files": [{"name", "size", "modified", "busy"}]}` |
| `GET /files/名字` | 下载，支持 `Range`（可以断点续传） |
| `HEAD /files/名字` | 只取大小 |
| `DELETE /files/名字` | 删除。电脑合成成功后用它删除手机上的原始文件 |
| `GET /log` | 手机端 App 的日志（文本） |

正在录制的文件返回 409。

## 录像文件和 sidecar

每次录像在手机上生成两个文件：

- `VID_年月日_时分秒.mp4`：视频，加手机麦克风录的音频（AAC 48 kHz 单声道，只用于和电脑的音频对齐）。
- `VID_年月日_时分秒.json`：sidecar，内容和 `recordFinished` 事件相同：

```json
{
  "file": "VID_20261225_153012.mp4",
  "sidecar": "VID_20261225_153012.json",
  "bytes": 123456789,
  "t0MonoNs": 1234567890123,
  "durationUs": 9966667,
  "videoFrames": 300,
  "audioFrames": 467,
  "phoneAudio": true,
  "firstAudioUs": 1234,
  "audioSampleRate": 48000,
  "width": 1920, "height": 1080, "fps": 30, "codec": "h264", "bitrate": 16000000,
  "rotation": 90,
  "startedAtMs": 1798181412000,
  "device": "OXF-AN00"
}
```

MP4 里视频和音频的时间 0 都对应手机 MONOTONIC 时刻 `t0MonoNs`。电脑用时钟同步得到的 offset，就能算出这一时刻在电脑时钟上的位置，再和电脑录音对齐。

## 发现手机

电脑往各活动接口的 IPv4 定向广播地址、已配对的地址和 `255.255.255.255:47803` 发一个 UDP 包，内容以 `WCAM_DISCOVER` 开头。手机回复：

```json
{"service": "wirelesscam", "name": "Example phone", "pairingHint": "012345abcdef", "controlPort": 47801, "httpPort": 47802, "version": "0.2.7"}
```

Windows 同时通过 Bonjour 查询服务。Android 0.2.7 使用实例名 `WirelessCam-<pairingHint>`，手机获得新地址时会重新注册服务。电脑收到匹配的 PTR 和 SRV 记录后，向响应源单播 `WCAM_DISCOVER` 确认设备，兼容旧版使用机型的服务名。服务名本身不用于登录。

已配对设备按安装标识及机型匹配，地址变更后，连接成功才更新本地记录。点“重找”时会等待指定手机上线。没有安装标识的旧版仍按原地址匹配。如果网络同时限制广播和组播，可手动输入手机屏幕上的地址。

### 视频美颜与预览时序

电脑在握手声明 `canBeauty` 后下发开关和肤质参数，仅在同时声明 `canFaceShape` 时下发脸型参数。可用一条 `set` 同时启用和设置任意强度，手机返回完整 `settings`。录制中切换处理管线会返回 `busy` 和实际设置。调整强度不改变编码器。三项肤质为 0 时跳过肤色着色器，四项脸型为 0 时停止人脸采样，保留当前录像管线。手机无法建立美颜管线时，返回 `beauty` 错误，恢复原画并同步设置。原画直连不受此功能影响，镜像仍按 `flip` 工作。

从 0.2.4 起，`status.faceStatus` 取值为 `off`（未启用）、`searching`（尚未定位）、`tracking`（有可用几何信息）或 `unavailable`（本次会话无法跟踪）。`status.faceInferenceMs` 是最近一次成功定位的推理耗时，单位为毫秒，非跟踪状态为 0。该接口仅报告状态和耗时。人脸关键点仅在手机内存中供画面处理，不写入工程或媒体元数据。

H.264 投屏最多约 30 帧/秒，时间戳来自传感器。手机预览发送队列达到 6 帧或 256 KiB 后会丢弃依赖旧参考帧的积压画面，从关键帧恢复。MP4 文件和控制消息独立于此队列。


## iPhone 0.2.6 与 Windows 0.6.5

iOS 工程位于 [ios/](../ios/README.md)。以下为代码实现及联调约定。Windows 的本机回环测试使用 Swift 通信核心和实际 Rust 客户端，尚未在 iPhone 上验证相机、无线网和硬件编解码。

### 发现与握手

- iOS 使用 `NWListener` 发布 `_wirelesscam._tcp`。服务实例名为 `iPhone-` 加六位十六进制安装标识，不传送用户自定义的系统设备名。允许本地网络访问后，电脑还可向手机 IP 的 UDP 47803 单播 `WCAM_DISCOVER`。
- Windows 在各活动 IPv4 网络接口上发送 Bonjour PTR 查询。发现时核对响应 ID、PTR 实例、SRV 服务和固定控制端口，采用响应包的源 IP，不按 DNS 内指定的第三方地址连接。保留原 Android UDP 广播和手动 IP。
- `welcome.device` 增加 `platform = "iOS"` 和 `ios` 字段。`sourceId` 是安装实例的 UUID。令牌保存在应用私有目录，撤销配对后旧令牌失效。手机仅在前台提供服务。
- `ping`、`pong`、`recordStarted.t0MonoNs` 与预览时间戳都参照同一个应用内起点。通过 `AVCaptureSession.synchronizationClock` 将样本 PTS 转为宿主时钟，再减去应用内起点。`bootMinusMonoNs` 为 0。录像用实际首帧建立起点，保留原音视频时间间隔。

### 能力协商

| 字段 | iPhone 语义 | 未提供时 Windows 的行为 |
|---|---|---|
| `canSwitchCamera`, `frontCamera` | 可切换内置前后广角镜头、当前是否为前置 | 隐藏镜头方向选择 |
| `focusUnit` | `position`，手动调焦使用 0 到 1 的相对镜头位置，0 最近、1 最远 | 使用安卓屈光度 |
| `canManualFocus`, `canTapFocus`, `canManualExposure`, `canManualWB` | 逐项控制手动和点击选项 | 保留旧客户端原有选项 |
| `canPhotoDuringRecording`, `maxVideoPhotoFps` | 录制时不同时拍照，录像模式待机时 30 fps 以上需切换拍照模式 | 保留安卓录像时帧率限制 |
| `hasTorch` | 是否有补光灯，和照片闪光分开 | 沿用 `hasFlash` |
| `lockFraming` | 录制中锁定旋转、防抖等构图参数 | 沿用安卓行为 |

电脑可发送 `{"type":"switchCamera","front":true}`。切换镜头前须结束拍摄。切换镜头或视频格式后，手机的 `settings` 事件附带完整的 `capabilities`，电脑重新获取可选尺寸、帧率、焦距单位和曝光范围。普通滑杆增量仍使用 `set`，只更新被修改的控制项。

### 预览、拍摄和素材

- 预览使用不超过 1280×720 的等比 H.264 Annex B，最高 30 fps。视频文件按实际成片尺寸写入 H.264 或 HEVC。4K 最高 30 fps，720p 和 1080p 最高 60 fps。具体取决于活动镜头。MP4 使用画面变换和轨道旋转，照片按取景设置保留或重写 JPEG。
- 录像模式下可在开录前切换美颜，录像中可单独调七项强度。Vision 只接收未翻转、未变形的 640×360 图像，最多一个任务在途。`status` 的 `faceStatus` 和 `faceInferenceMs` 沿用安卓语义，不传送几何坐标。
- 录制期间不同时拍摄照片。未授权麦克风或没有写入有效音频帧时，元数据的 `phoneAudio` 为 false、`audioSampleRate` 为 0。可用时写入 AAC 单声道 48 kHz。`droppedFrames` 表示应用观察到的采集或写入丢帧数。
- 断网时手机继续本次录制，重新连接时用 `sourceId` 和 `recordFile` 恢复状态。进入后台或相机中断会尝试结束录像。视频和 JSON 完成前不会以正式文件名进入素材列表。
- `device.freeBytes` 默认 −1。用户允许后，仅向当前已配对的电脑发送本机可用空间用于展示。断开或替换连接时权限重置。iOS 不上报电池温度。`thermal` 为系统热状态的整数值。
- iOS 实现 `GET/HEAD /files` 及 `GET/HEAD/DELETE /files/文件名`，支持单段 Range 和 416 完成判断。只接受 `X-Wcam-Token` 请求头。`GET /log` 目前仅 Android 提供。
- 局域网协议为明文。只能在可信网络中使用，禁止将相关端口暴露到公网。设备之间的素材清理策略与 Android 相同。
