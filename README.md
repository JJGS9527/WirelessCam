<p align="center">
  <picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/hero.svg"><img src="docs/hero.svg" width="100%" alt="WirelessCam 无线相机 · 拍摄、提词、剪辑"></picture>
</p>

<h3 align="center">用手机拍口播，用电脑录教程，在同一条时间线上剪辑。</h3>

<p align="center">
  <a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64-setup.exe"><picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@d99e093ea8b74632f4edc4b206e6c89b4da46d26/docs/download-windows.svg"><img src="docs/download-windows.svg" width="250" alt="下载 Windows x64 安装包 · EXE 0.7.1"></picture></a>
  &nbsp;
  <a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.2.7-android.apk"><picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@925d59f63580c7886c2602c7884a4df3402fab62/docs/download-android.svg"><img src="docs/download-android.svg" width="250" alt="下载 Android 10+ 安装包 · APK 0.2.7"></picture></a>
</p>

<p align="center">
  <a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64.zip">Windows 免安装版 ZIP</a>　·　<a href="https://github.com/JJGS9527/WirelessCam/releases/tag/v0.7.1">发行说明</a>　·　<a href="https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/SHA256SUMS.txt">SHA-256 校验</a>
</p>

<p align="center">
  <a href="README.en.md">English</a>　·　<a href="#快速开始">快速开始</a>　·　<a href="docs/screen-recording.md">录屏教程</a>　·　<a href="docs/quick-start.md">使用手册</a>　·　<a href="docs/framing.md">画质实测</a>　·　<a href="docs/development.md">开发指南</a>　·　<a href="LICENSE">GPL-3.0</a>
</p>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/workspace-capture.png"><img src="docs/workspace-capture.png" width="100%" alt="WirelessCam 桌面工作区，左侧为素材库，中间是画面与提词器，右侧是相机控制，底部为双音轨时间线"></picture>

**WirelessCam 无线相机** 支持手机拍摄和 Windows 录屏。拍口播时，手机和电脑通过局域网直连，电脑上可以监看、提词和录音，拍完的素材自动排到时间线上。录教程时只用电脑就行，录完还可以调整镜头怎么走。

| 平台 | 当前版本 | 可用范围 |
| :--- | :--- | :--- |
| [Windows x64](pc/) | `0.7.1` | 联机拍摄、屏幕录制、曲线编辑、离线剪辑、Codex 右侧面板 |
| [Android 10+](android/) | `0.2.7` | Camera2 原生端，已在荣耀 V30 上实录。可用镜头、帧率与编码规格取决于设备 |
| [iOS 16+](ios/README.md) | `0.2.6` | iPhone 源码版需 Mac 和 Xcode 构建签名。已验证 Swift 核心及 Windows 通信，尚未完成 Apple SDK 构建和真机测试 |

## Windows 0.7.1 · 录下操作，拍完再调镜头

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@d99e093ea8b74632f4edc4b206e6c89b4da46d26/docs/screen-curves.png"><img src="docs/screen-curves.png" width="100%" alt="录屏曲线编辑器，左侧对照原始构图，中间查看运镜效果，底部调节缩放与横纵位置"></picture>

1. **选范围**　按 **Shift+6** 进入「录屏」，选择全屏、窗口或框选区域。按 **F9** 开始或停止。新录屏默认 60 帧，系统声音和麦克风可分别开启。
2. **跟随鼠标**　镜头在点击前逐渐推近，停下时减速。小幅移动保持构图，快速跨屏时可暂时拉远。原片、鼠标轨迹和运镜曲线分别保存。
3. **调运镜**　旧录屏打开「运镜参数 → 一键平滑」，保留手动和锁定的关键帧。也可以拖动贝塞尔手柄，分别修改缩放、水平和垂直位置，再快速导出 MP4 或加入时间线。

30 帧原片可选 60 帧运镜输出。镜头和指针每秒重新计算 60 次，原片里的软件动画仍是 30 帧。[查看录屏、画质与曲线编辑教程 →](docs/screen-recording.md)

## 拖着播放头找准一帧

拖动红色五边形或竖线，预览会跟着播放头更新。时间线缩得很小时，按住 **Ctrl** 再拖动，每移动 3 个界面像素就前进或后退一帧。跨过剪辑点时，帧号会跟着切换到下一段素材。也可以按 **← / →** 微调一帧。

刚打开工程时，快速扫过整条时间线可能会跳过一些中间画面。停稳或松手后，预览会从原片读取当前帧。预览缓存不影响导出画质。[逐帧预览说明](docs/quick-start.md#拖动播放头逐帧预览)

## 拍摄时的两个实用功能

**看着镜头读稿。** 在录像预览中按 **P** 显示提词条，拖动右侧六个点就能调整位置。短句各占一行，长句优先在停顿处换行。文稿连续上滚，暂停后从原处继续。提词只显示在电脑预览里，不写入录像或导出文件。[查看提词效果](docs/preview-prompter.jpg) · [操作说明](docs/quick-start.md#在录像预览上看提词)

**手机换了 IP 也能找回。** 电脑端和 Android 0.2.7 会在同一局域网内重新查找已配对的设备。打开手机端，保持相机服务运行，需要时点电脑上的「重找」。

## 从第一句到成片

| 环节 | 在电脑上可以做什么 |
| :--- | :--- |
| **准备** | 打开 TXT 或 DOCX 提词稿，调整字号和滚动速度，选好电脑麦克风 |
| **拍摄** | 实时监看，点击画面对焦，切镜头、调曝光，以 `0.01×` 步长微调变焦 |
| **构图** | 自由选择 `16:9`、`9:16`、`1:1`、`4:3`、`3:4`。手机竖放也能拍横片，横放也能拍竖片 |
| **美颜** | 在手机端处理画面，单独调整磨皮、提亮、红润、瘦脸、大眼、瘦鼻与下巴。可用选项随设备变化 |
| **录屏** | 录制全屏、窗口或区域，按鼠标轨迹生成运镜，录完再调曲线 |
| **剪辑** | 用 I / O 选取范围，逐帧修剪、调整音轨、加标记，导出选中片段或整条时间线 |

> **画质优先**　固定画幅时，可以居中裁满或保留完整画面。裁满会损失视野，程序不会将裁后像素放大来凑标称分辨率。例如荣耀 V30 竖放、主摄 1.00×、4K 档拍横向 16:9，实录为 **2688 × 1512**。请以监看区显示的实际尺寸为准。[看五种画幅的实测对照 →](docs/framing.md)

<details>
<summary><strong>展开查看剪辑工作区和画幅控制</strong></summary>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/workspace-edit.png"><img src="docs/workspace-edit.png" width="100%" alt="剪辑工作区，源片预览、时间线、片段检查器和双音轨"></picture>

<picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@09618959e4599fc347a22125e5279ed734851c0f/docs/framing-pc.png"><img src="docs/framing-pc.png" width="100%" alt="方形画幅下的实际输出尺寸、变焦与构图设置"></picture>

</details>

## 快速开始

### 1　安装 Windows 桌面端

在 Windows 10 22H2 或 Windows 11（x64）上运行 [安装程序](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64-setup.exe)。装好后从开始菜单选择「无线相机 · 演示模式」即可试用，无需手机。也可以将 [免安装版](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.7.1-win-x64.zip) 完整解压，双击 `演示模式.cmd`。

本版 Windows 文件未做代码签名，系统可能显示「未知发布者」。请从本仓库下载，并用 `Get-FileHash` 对照 [SHA-256 校验表](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/SHA256SUMS.txt)。

<details>
<summary>开发者选项 · 从源码构建 Windows 端</summary>

准备 Visual Studio 2022 或 2026 的 C++ 桌面开发工具、Windows SDK、CMake 3.28+、Ninja 和 Rust stable MSVC。在 PowerShell 中运行以下命令。

```powershell
git clone https://github.com/JJGS9527/WirelessCam.git
cd WirelessCam
.\tools\build-pc.cmd
.\pc\build\RelWithDebInfo\WirelessCam.exe --demo
```

首次构建会下载并校验 FFmpeg 共享库开发包。已有本地 SDK 可设置 `FFMPEG_DIR`。[依赖配置、离线准备与日志位置](docs/development.md#ffmpeg)

</details>

| 想做的事 | 启动方式 |
| :--- | :--- |
| 录电脑屏幕，无需连接手机 | `WirelessCam.exe --screen` 或双击 `屏幕录制.cmd` |
| 使用自己的素材剪辑，停用手机搜索和麦克风 | `WirelessCam.exe --offline` |
| 用模拟 iPhone 查看操作界面 | `WirelessCam.exe --demo-iphone` |
| 连接真实手机，启动监看与电脑麦克风 | `WirelessCam.exe` |

### 2　连接 Android 手机（仅手机拍摄需要）

在 Android 10 或更高版本的手机上下载并安装 [已签名的 APK](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/WirelessCam-0.2.7-android.apk)。直接安装无需连接 USB，也无需开启调试。

从 GitHub 下载的正式版 0.2.6 可以直接覆盖升级到 0.2.7。首次升级后如提示配对，请输入手机上显示的六位配对码。

**装过调试版的用户请先备份待传视频。** 调试版与发行版签名不同。遇到签名冲突时，确认备份可用后再卸载调试版，安装发行版并重新配对。

<details>
<summary>开发者选项 · 从源码构建 Android 调试版</summary>

安装 JDK 17+ 和 Android SDK Platform 34、Build-Tools、Platform-Tools。可通过 `ANDROID_HOME` 指向本机 SDK。打开手机 USB 调试，连接并授权电脑后，在仓库根目录运行以下命令。

```powershell
.\tools\build-android.cmd
.\tools\install-phone.cmd
```

调试版安装完成后就可以拔掉 USB。

</details>

打开手机端，允许相机和麦克风。两端接入同一可信局域网，退出演示模式，启动 `WirelessCam.exe`，首次连接时选择手机并输入六位配对码。如果网络限制设备发现，可手动输入手机界面上的 IPv4 地址。

使用 iPhone 时，请先阅读 [Xcode 安装说明](ios/README.md)和[验证范围](docs/iphone-validation.md)。配对和日常控制仍在 Windows 上完成。

> [!WARNING]
> **请先备份重要素材。** 联机模式会自动接收待传文件，下载、处理并保存成功后会请求清理手机端原件，包括重连后发现的待传文件。只想剪本地视频时请使用 `--offline`。
>
> **请在可信局域网使用。** 手机协议使用明文传输。不要将服务端口映射到公网，也不要公开配对码、令牌文件或侧栏会话链接。

## 在 Codex 右侧拍摄

<table>
<tr>
<td width="39%" align="center"><picture><source media="screen" srcset="https://cdn.jsdelivr.net/gh/JJGS9527/WirelessCam@925d59f63580c7886c2602c7884a4df3402fab62/docs/preview-prompter.jpg"><img src="docs/preview-prompter.jpg" width="360" alt="Codex 侧栏的演示画面，左侧按句显示文稿，右侧预览内显示滚动提词"></picture></td>
<td valign="top">

**边写稿，边看镜头。** 右侧面板运行在本机，使用同一套桌面工作区。

1. **提词器** 在左侧编辑，点「完成」后自动按句排版。
2. **预览窗口** 检查取景和对焦，按 **P** 开关画面提词。
3. **素材库** 在预览下方挑选刚拍完的片段。
4. **控制面板** 设置镜头、画幅和美颜。

窗口变窄时，右侧区域自动上下排列，底部保留时间线。

安装版可从开始菜单选择「无线相机 · 复制 Codex 面板地址」。免安装版双击「复制 Codex 面板地址.cmd」。从源码构建的用户也可以在仓库根目录运行下面的命令。

```powershell
.\tools\open-codex-panel.ps1 -CopyLink
```

把复制的地址粘贴到 Codex 右侧浏览器。初次打开默认离线，链接只在本机当前会话有效。

[宽屏布局](docs/codex-wide.jpg) · [脸型微调](docs/codex-face.jpg) · [操作说明](docs/quick-start.md#驻留在-codex-右侧)

</td>
</tr>
</table>

## 深入了解

| 使用与实测 | 开发与贡献 |
| :--- | :--- |
| [使用手册与快捷键](docs/quick-start.md) | [构建、目录与回归测试](docs/development.md) |
| [画幅、裁剪与真实像素](docs/framing.md) | [手机与桌面通信协议](docs/protocol.md) |
| [预览性能与美颜](docs/preview-beauty.md) | [换机检查与数据迁移](docs/portability.md) |
| [断线恢复和传输验证](docs/step6-workflow.md) | [贡献指南](CONTRIBUTING.md) · [报告问题](https://github.com/JJGS9527/WirelessCam/issues) |

界面截图来自软件自带的演示工程。桌面端采用 C++、Win32、Direct3D 11 和 Rust，视频处理动态链接 [FFmpeg](https://ffmpeg.org/) 共享库（LGPLv3，[对应源码与构建配置](https://github.com/JJGS9527/WirelessCam/releases/download/v0.7.1/FFmpeg-9.1-97bfcd7fe3-source.zip)）。Android 端使用 Kotlin 与 Camera2，iPhone 工程使用 SwiftUI、AVFoundation 和 Metal。

本项目原创代码使用 [GNU GPL 第 3 版（GPL-3.0-only）](LICENSE)。第三方组件、模型和测试图片保留各自许可，详见[第三方说明](THIRD_PARTY_NOTICES.md)。
