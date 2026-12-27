import SwiftUI

struct CameraSheetView: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var model: CameraModel
    let section: CameraSheet
    @State private var confirmReset = false
    @State private var deleting: LocalMedia?
    private var state: CameraSnapshot { model.state }
    private var title: String {
        switch section {
        case .network: return "连接 Windows"
        case .settings: return "拍摄设置"
        case .effects: return "美颜"
        case .library: return "本机素材"
        }
    }

    var body: some View {
        NavigationStack {
            Group {
                switch section {
                case .network: network
                case .settings: settings
                case .effects: Effects(model: model)
                case .library: library
                }
            }
            .navigationTitle(title)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) { Button("完成") { dismiss() } }
            }
        }
        .presentationDetents(section == .effects ? [.medium, .large] : [.large])
        .presentationDragIndicator(.visible)
    }

    private var network: some View {
        Form {
            Section {
                Toggle("允许电脑连接", isOn: Binding(get: { state.sharing }, set: model.share))
                if state.sharing {
                    LabeledContent("设备", value: state.link.name)
                    LabeledContent("本机 IP", value: state.link.address.isEmpty ? "未连接 Wi-Fi" : state.link.address)
                    if state.link.connected {
                        Label("电脑已连接", systemImage: "checkmark.circle.fill").foregroundColor(Palette.live)
                    } else if state.link.listening && !state.link.address.isEmpty {
                        LabeledContent("配对码") {
                            Text(state.link.pin).font(.system(size: 26, weight: .bold, design: .monospaced))
                                .tracking(3).privacySensitive().foregroundColor(Palette.accent)
                        }
                    }
                    if !state.link.message.isEmpty {
                        Text(state.link.message).font(.footnote).foregroundColor(.orange)
                        Button("重试局域网服务") { model.share(true) }.disabled(!state.running)
                    }
                }
            } footer: {
                Text("只在可信的 Wi-Fi 使用。预览、指令和素材在局域网内明文传输。关闭连接会断开电脑，手机可继续录像。")
            }
            Section("首次配对") {
                Label("手机和电脑加入同一局域网，在 iPhone 设置中允许本地网络访问。", systemImage: "1.circle")
                Label("在 Windows 无线相机中搜索本机，或手动填写上方 IP。", systemImage: "2.circle")
                Label("在电脑输入六位配对码。拍摄时请保持应用在前台。", systemImage: "3.circle")
                Button("打开系统设置", action: model.openSettings)
            }
            Section {
                Toggle("在当前电脑显示可用空间",
                       isOn: Binding(get: { state.shareSpace }, set: model.shareSpace))
                    .disabled(!state.link.connected)
                Button("撤销所有配对", role: .destructive) { confirmReset = true }
            } footer: {
                Text("仅将空间信息分享给你自己的电脑。断开连接后自动关闭。撤销配对不会删除已拍摄的文件。")
            }
        }
        .confirmationDialog("断开当前电脑并让所有旧配对失效？", isPresented: $confirmReset, titleVisibility: .visible) {
            Button("撤销所有配对", role: .destructive, action: model.unpair)
            Button("取消", role: .cancel) {}
        }
    }

    private var settings: some View {
        Form {
            Section("画面") {
                Picker("规格上限", selection: Binding(get: { state.settings.video }, set: model.setMode)) {
                    ForEach(state.profile.modes, id: \.self) { mode in
                        Text("\(mode.height == 2160 ? "4K" : "\(mode.height)p")  ·  \(mode.fps) fps  ·  \(mode.codec == "hevc" ? "HEVC" : "H.264")")
                            .tag(mode)
                    }
                }.disabled(state.settings.isPhoto)
                Picker("画幅比例", selection: Binding(get: { state.settings.frameRatio }, set: { value in
                    model.set(["frameRatio": value, "rotation": -1])
                })) {
                    Text("自动 · 跟随手机").tag("native")
                    Text("横屏 16:9").tag("16:9")
                    Text("竖屏 9:16").tag("9:16")
                    Text("方形 1:1").tag("1:1")
                    Text("横屏 4:3").tag("4:3")
                    Text("竖屏 3:4").tag("3:4")
                }
                if state.settings.frameMode != "auto" {
                    Picker("取景", selection: Binding(get: { state.settings.frameFit }, set: { model.set("frameFit", $0) })) {
                        Text("居中裁满").tag("fill")
                        Text("完整留边").tag("fit")
                    }.pickerStyle(.segmented)
                }
                Picker("方向校正", selection: Binding(get: { state.settings.rotation }, set: { model.set("rotation", $0) })) {
                    Text("跟随手机").tag(-1)
                    ForEach([0, 90, 180, 270], id: \.self) { n in Text("\(n)°").tag(n) }
                }
                Picker("翻转", selection: Binding(get: { state.settings.flip }, set: { model.set("flip", $0) })) {
                    Text("不翻转").tag("none")
                    Text("左右").tag("horizontal")
                    Text("上下").tag("vertical")
                }
                if state.profile.stabilization {
                    Toggle("视频防抖", isOn: Binding(get: { state.settings.stabilization },
                                                        set: { model.set("stabilization", $0) }))
                }
                if state.profile.flash {
                    Picker("拍照闪光", selection: Binding(get: { state.settings.photoFlash }, set: { model.set("photoFlash", $0) })) {
                        Text("关闭").tag("off")
                        Text("自动").tag("auto")
                        Text("开启").tag("on")
                    }
                }
            }.disabled(!state.running || state.busy)
            if state.profile.maxZoom > 1 {
                Section {
                    Stepper(value: Binding(get: { state.settings.zoom }, set: { model.set("zoom", $0) }),
                            in: 1...state.profile.maxZoom, step: 0.01) {
                        Text(String(format: "变焦  %.2f×", state.settings.zoom)).monospacedDigit()
                    }
                    Slider(value: Binding(get: { state.settings.zoom }, set: { model.set("zoom", $0) }),
                           in: 1...state.profile.maxZoom, step: 0.01)
                }.disabled(!state.running)
            }
            Section {
                LabeledContent("相机采集", value: state.running ? "\(state.fps) fps" : "未启动")
                LabeledContent("录像丢帧", value: "\(state.drops)")
                LabeledContent("手机麦克风", value: state.hasAudio ? "已启用" : "未启用")
                if state.freeBytes >= 0 {
                    LabeledContent("本机可用空间", value: ByteCountFormatter.string(fromByteCount: state.freeBytes, countStyle: .file))
                }
                if state.settings.track {
                    LabeledContent("人脸定位", value: state.face == "tracking" ? "\(state.inferenceMs) ms" : "暂无")
                }
                if !state.hasAudio { Button("检查麦克风权限", action: model.openSettings) }
            } footer: {
                Text("录像开始后固定方向和格式。拍照使用原生 JPEG，照片可能包含比预览更宽的区域。进入后台会结束录像。")
            }
        }
    }

    private var library: some View {
        List {
            if !model.mediaError.isEmpty { Text(model.mediaError).foregroundColor(.orange) }
            if model.media.isEmpty {
                VStack(spacing: 12) {
                    Image(systemName: "rectangle.stack").font(.largeTitle).foregroundColor(Palette.dim)
                    Text("暂无本机素材").font(.headline)
                    Text("拍摄完成后可以在这里导出。电脑合成并清理手机原片后，对应文件将从这里移除。")
                        .font(.footnote).foregroundColor(.secondary).multilineTextAlignment(.center)
                }.frame(maxWidth: .infinity).padding(.vertical, 40)
            }
            ForEach(model.media) { item in
                HStack(spacing: 12) {
                    Image(systemName: item.video ? "film" : "photo").foregroundColor(Palette.accent).frame(width: 24)
                    VStack(alignment: .leading, spacing: 5) {
                        Text(item.id).font(.caption.monospaced()).lineLimit(1).minimumScaleFactor(0.7)
                        Text(ByteCountFormatter.string(fromByteCount: item.bytes, countStyle: .file))
                            .font(.caption).foregroundColor(.secondary)
                    }
                    Spacer(minLength: 4)
                    ShareLink(item: item.url) { Image(systemName: "square.and.arrow.up").frame(width: 34, height: 42) }
                        .buttonStyle(.borderless).accessibilityLabel("导出 " + item.id)
                }
                .swipeActions(allowsFullSwipe: false) {
                    Button("删除", role: .destructive) { deleting = item }
                }
            }
        }
        .onAppear { model.loadLibrary() }
        .onChange(of: state.busy) { busy in if !busy { model.loadLibrary() } }
        .refreshable { model.loadLibrary() }
        .confirmationDialog("删除这份手机原片？", isPresented: Binding(
            get: { deleting != nil }, set: { if !$0 { deleting = nil } }
        ), titleVisibility: .visible, presenting: deleting) { item in
            Button("删除 " + item.id, role: .destructive) { model.loadLibrary(deleting: item.id) }
            Button("取消", role: .cancel) {}
        } message: { _ in Text("这会永久删除手机内的文件，请先确认已导出或已传到电脑。") }
    }
}

private struct Effects: View {
    @ObservedObject var model: CameraModel
    private var state: CameraSnapshot { model.state }
    private var s: Settings { state.settings }

    var body: some View {
        Form {
            Section {
                Toggle("启用美颜", isOn: Binding(get: { s.beautyEnabled }, set: { model.set("beautyEnabled", $0) }))
                    .disabled(state.busy || s.isPhoto || !state.running)
            } footer: {
                Text(s.isPhoto ? "美颜在录像模式生效，原生照片保留原画。" :
                    (state.recording ? "录像中可调整强度，切换开关请先停录。" : "预览与录像使用相同参数。"))
            }
            Section("肤质") {
                amount("磨皮", "beautySmooth", s.beautySmooth)
                amount("提亮", "beautyBright", s.beautyBright)
                amount("红润", "beautyRosy", s.beautyRosy)
            }.disabled(!s.active)
            Section {
                amount("瘦脸", "beautySlim", s.beautySlim)
                amount("大眼", "beautyEyes", s.beautyEyes)
                amount("瘦鼻", "beautyNose", s.beautyNose)
                amount("下巴", "beautyChin", s.beautyChin, min: -100)
                Button("重置脸型") {
                    model.set(["beautySlim": 0, "beautyEyes": 0, "beautyNose": 0, "beautyChin": 0])
                }
            } header: { Text("脸型") } footer: {
                Text("下巴向左缩短、向右拉长。仅处理画面中最大的人脸，关键点不会保存或传给电脑。")
            }
            .disabled(!s.active)
            Button("恢复默认强度") {
                model.set(["beautySmooth": 38, "beautyBright": 20, "beautyRosy": 12,
                           "beautySlim": 0, "beautyEyes": 0, "beautyNose": 0, "beautyChin": 0])
            }.disabled(!s.active)
        }
    }

    private func amount(_ name: String, _ key: String, _ value: Int, min: Int = 0) -> some View {
        HStack(spacing: 12) {
            Text(name).font(.callout).frame(width: 42, alignment: .leading)
            Slider(value: Binding(get: { Double(value) }, set: { model.set(key, Int($0.rounded())) }),
                   in: Double(min)...100, step: 1).accessibilityLabel(name)
            Text("\(value)").monospacedDigit().foregroundColor(Palette.accent).frame(width: 41, alignment: .trailing)
        }
    }
}
