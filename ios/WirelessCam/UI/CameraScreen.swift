import SwiftUI
import UIKit

enum Palette {
    static let base = Color(red: 0.052, green: 0.058, blue: 0.070)
    static let panel = Color(red: 0.103, green: 0.115, blue: 0.134)
    static let border = Color.white.opacity(0.10)
    static let accent = Color(red: 0.30, green: 0.81, blue: 0.87)
    static let live = Color(red: 0.36, green: 0.87, blue: 0.62)
    static let record = Color(red: 1.0, green: 0.27, blue: 0.28)
    static let dim = Color(red: 0.64, green: 0.69, blue: 0.74)
}

enum CameraSheet: Int, Identifiable {
    case network, effects, settings, library
    var id: Int { rawValue }
}

struct CameraScreen: View {
    @ObservedObject var model: CameraModel
    @State private var sheet: CameraSheet?
    private var state: CameraSnapshot { model.state }

    var body: some View {
        GeometryReader { geometry in
            if geometry.size.width > geometry.size.height {
                HStack(spacing: 10) {
                    Viewfinder(model: model)
                    ScrollView(showsIndicators: false) {
                        VStack(spacing: 12) { toolbar; connection; controls }
                    }
                    .frame(width: min(290, max(245, geometry.size.width * 0.37)))
                }
                .padding(10)
            } else {
                VStack(spacing: 10) {
                    toolbar
                    Viewfinder(model: model)
                    controls
                    connection
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 8)
            }
        }
        .background(Palette.base.ignoresSafeArea())
        .foregroundColor(.white)
        .tint(Palette.accent)
        .preferredColorScheme(.dark)
        .sheet(item: $sheet) { section in
            CameraSheetView(model: model, section: section)
                .preferredColorScheme(.dark)
                .tint(Palette.accent)
        }
    }

    private func icon(_ symbol: String, _ title: String, active: Bool = false,
                      action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol)
                .font(.system(size: 18, weight: .medium))
                .frame(width: 44, height: 44)
                .foregroundColor(active ? Palette.accent : .white)
                .background(active ? Palette.accent.opacity(0.14) : Palette.panel, in: Circle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(title)
    }

    private var toolbar: some View {
        HStack(spacing: 6) {
            VStack(alignment: .leading, spacing: 3) {
                Text("无线相机").font(.system(size: 18, weight: .bold))
                Text(state.profile.frontCamera ? "前置镜头" : "后置镜头")
                    .font(.caption2).foregroundColor(Palette.dim)
            }
            .lineLimit(1).minimumScaleFactor(0.75)
            Spacer(minLength: 2)
            if state.profile.torch {
                icon(state.settings.torch ? "flashlight.on.fill" : "flashlight.off.fill", "补光灯",
                     active: state.settings.torch) { model.set("torch", !state.settings.torch) }
                    .disabled(!state.running)
            }
            icon("wand.and.stars", "美颜", active: state.settings.active) { sheet = .effects }
                .disabled(!state.running)
            icon("slider.horizontal.3", "拍摄设置") { sheet = .settings }
        }
    }

    private var controls: some View {
        VStack(spacing: 8) {
            HStack(spacing: 22) {
                ForEach(["video", "photo"], id: \.self) { mode in
                    let selected = state.settings.mode == mode
                    Button { model.set("mode", mode) } label: {
                        Text(mode == "video" ? "录像" : "拍照")
                            .font(.system(size: 14, weight: .semibold))
                            .foregroundColor(selected ? Palette.accent : Palette.dim)
                            .padding(.horizontal, 10).frame(height: 32)
                            .background(selected ? Palette.accent.opacity(0.12) : .clear, in: Capsule())
                    }.disabled(state.busy || !state.running)
                }
            }
            HStack(spacing: 0) {
                icon("rectangle.stack", "本机素材") { sheet = .library }
                Spacer(minLength: 10)
                Button(action: model.shutter) {
                    ZStack {
                        Circle().strokeBorder(.white, lineWidth: 3).frame(width: 68, height: 68)
                        RoundedRectangle(cornerRadius: state.recording ? 6 : 29, style: .continuous)
                            .fill(state.settings.isPhoto ? Color.white : Palette.record)
                            .frame(width: state.recording ? 27 : 56, height: state.recording ? 27 : 56)
                        if state.finishing || state.takingPhoto { ProgressView().tint(.white) }
                    }
                }
                .animation(.easeOut(duration: 0.16), value: state.recording)
                .buttonStyle(.plain)
                .disabled(!state.running || state.finishing || state.takingPhoto)
                .opacity(state.running ? 1 : 0.4)
                .accessibilityLabel(state.recording ? "停止录像" : (state.settings.isPhoto ? "拍照" : "开始录像"))
                Spacer(minLength: 10)
                icon("arrow.triangle.2.circlepath.camera", "切换前后镜头", action: model.switchCamera)
                    .disabled(!state.running || !state.profile.canSwitchCamera || state.busy)
            }
            .padding(.horizontal, 12)
        }
    }

    private var linkTitle: String {
        if !state.sharing { return "单机拍摄" }
        if state.link.connected { return "已连接 Windows" }
        if state.link.listening && !state.link.address.isEmpty { return "等待电脑配对" }
        return "连接设置"
    }

    private var connection: some View {
        Button { sheet = .network } label: {
            HStack(spacing: 9) {
                Circle().fill(state.link.connected ? Palette.live : (state.sharing ? Palette.accent : Palette.dim))
                    .frame(width: 8, height: 8)
                VStack(alignment: .leading, spacing: 4) {
                    Text(linkTitle).font(.system(size: 14, weight: .semibold))
                    Text(state.sharing ? (state.link.address.isEmpty ? "查看 Wi-Fi 与权限" : state.link.address) : "开启局域网连接")
                        .font(.system(size: 12, design: .monospaced)).foregroundColor(Palette.dim)
                }
                Spacer(minLength: 0)
                if state.sharing && state.link.listening && !state.link.connected && !state.link.address.isEmpty {
                    Text(state.link.pin)
                        .font(.system(size: 22, weight: .semibold, design: .monospaced))
                        .tracking(2).foregroundColor(Palette.accent).privacySensitive()
                } else {
                    Image(systemName: state.link.connected ? "desktopcomputer" : "wifi")
                        .foregroundColor(Palette.dim)
                }
                Image(systemName: "chevron.right").font(.caption).foregroundColor(Palette.dim)
            }
            .lineLimit(1).minimumScaleFactor(0.7)
            .padding(13)
            .background(Palette.panel, in: RoundedRectangle(cornerRadius: 14))
        }.buttonStyle(.plain)
    }
}

private struct Viewfinder: View {
    @ObservedObject var model: CameraModel
    @State private var focusPoint: CGPoint?
    @State private var tap = 0
    private var state: CameraSnapshot { model.state }

    var body: some View {
        ZStack {
            Color.black
            if state.running {
                picture
                VStack(spacing: 8) {
                    HStack {
                        badge(quality, .white)
                        Spacer()
                        if state.recording { badge(timeCode, Palette.record) }
                        else if !state.hasAudio { badge("手机静音", .orange) }
                    }
                    Spacer()
                    if !state.notice.isEmpty {
                        Text(state.notice).font(.footnote).padding(9)
                            .multilineTextAlignment(.center).background(.black.opacity(0.72), in: Capsule())
                    }
                    HStack {
                        if state.settings.track {
                            badge(state.face == "tracking" ? "人脸跟踪" : (state.face == "unavailable" ? "跟踪不可用" : "寻找人脸"),
                                  state.face == "tracking" ? Palette.live : .orange)
                        }
                        Spacer()
                        if state.settings.focusMode != "continuous" {
                            Button(action: model.resetFocus) { badge("恢复自动对焦", Palette.accent) }
                        }
                    }
                }.padding(10)
            } else if model.starting || state.error.isEmpty {
                ProgressView("正在启动相机").tint(Palette.accent)
            } else {
                VStack(spacing: 14) {
                    Image(systemName: "camera").font(.largeTitle).foregroundColor(Palette.dim)
                    Text(state.error).font(.callout).multilineTextAlignment(.center)
                    Button(model.denied ? "打开设置" : "重新启动") {
                        if model.denied { model.openSettings() } else { model.activate() }
                    }.buttonStyle(.bordered)
                }.padding(24)
            }
        }
        .clipShape(RoundedRectangle(cornerRadius: 16, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 16).strokeBorder(state.recording ? Palette.record : Palette.border,
                                                                  lineWidth: state.recording ? 2 : 1))
    }

    private var picture: some View {
        GeometryReader { area in
            let ratio = CGFloat(state.previewAspect)
            let w = min(area.size.width, area.size.height * ratio)
            let h = w / ratio
            Monitor(feed: model.feed)
                .frame(width: w, height: h)
                .contentShape(Rectangle())
                .overlay(alignment: .topLeading) {
                    if let p = focusPoint {
                        RoundedRectangle(cornerRadius: 7)
                            .strokeBorder(Color.yellow, lineWidth: 1.5)
                            .frame(width: 56, height: 56).position(p)
                            .allowsHitTesting(false)
                    }
                }
                .gesture(SpatialTapGesture().onEnded { value in
                    guard state.profile.tapFocus, w > 0, h > 0 else { return }
                    guard model.focus(CGPoint(x: value.location.x / w, y: value.location.y / h)) else { return }
                    tap += 1
                    let stamp = tap
                    focusPoint = value.location
                    DispatchQueue.main.asyncAfter(deadline: .now() + 1.2) {
                        if stamp == tap { focusPoint = nil }
                    }
                })
                .position(x: area.size.width / 2, y: area.size.height / 2)
        }
    }

    private var quality: String {
        let s = state.settings
        if s.isPhoto {
            return s.frameRatio == "native" ? "\(s.photoWidth)×\(s.photoHeight) · JPEG" : "\(s.frameRatio) · JPEG"
        }
        guard let g = state.geometry else { return "\(s.fps) FPS" }
        let w = g.output % 180 == 0 ? g.width : g.height
        let h = g.output % 180 == 0 ? g.height : g.width
        return "\(w)×\(h) · \(s.fps) FPS"
    }

    private var timeCode: String {
        if state.finishing { return "保存中" }
        let sec = Int(state.recordUs / 1_000_000)
        return String(format: "REC  %02d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60)
    }

    private func badge(_ text: String, _ color: Color) -> some View {
        Text(text).font(.system(size: 12, weight: .semibold, design: .monospaced))
            .foregroundColor(color).lineLimit(1).minimumScaleFactor(0.75)
            .padding(.horizontal, 8).padding(.vertical, 6)
            .background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 6))
    }
}
