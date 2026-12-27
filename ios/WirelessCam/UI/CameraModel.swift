import AVFoundation
import SwiftUI
import UIKit

@MainActor
final class CameraModel: ObservableObject {
    @Published private(set) var state = CameraSnapshot()
    @Published private(set) var denied = false
    @Published private(set) var starting = false
    @Published private(set) var media = [LocalMedia]()
    @Published var mediaError = ""
    let feed = MonitorFeed()

    private var engine: CameraEngine?
    private let disk = DispatchQueue(label: "cam.library", qos: .utility)
    private var foreground = false
    private var task: UIBackgroundTaskIdentifier = .invalid
    private var requested = false

    func activate() {
        foreground = true
        UIDevice.current.isBatteryMonitoringEnabled = true
        if !UIDevice.current.isGeneratingDeviceOrientationNotifications {
            UIDevice.current.beginGeneratingDeviceOrientationNotifications()
        }
        if state.running {
            UIApplication.shared.isIdleTimerDisabled = true
            rotate()
            power()
            return
        }
        guard !requested else { return }
        requested = true
        starting = true
        state.error = ""
        denied = false
        if engine == nil {
            do {
                let support = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                                          appropriateFor: nil, create: true)
                let server = try CameraServer(root: support.appendingPathComponent("WirelessCam", isDirectory: true),
                                              system: UIDevice.current.systemVersion)
                let camera = CameraEngine(server: server)
                camera.onState = { [weak self] update in
                    DispatchQueue.main.async {
                        guard let self else { return }
                        self.state = update
                        if update.running || !update.error.isEmpty { self.starting = false }
                        UIApplication.shared.isIdleTimerDisabled = self.foreground && update.running
                    }
                }
                let sink = feed
                camera.onImage = { image, angle in sink.accept(image, angle) }
                engine = camera
            } catch {
                state.error = "无法打开本机资料目录，请检查存储和设备锁定状态"
                requested = false
                starting = false
                return
            }
        }
        Task {
            defer { requested = false }
            let allowed = await permission(.video)
            guard allowed else {
                starting = false
                denied = true
                state.error = "请在设置中允许「无线相机」访问摄像头"
                return
            }
            guard foreground else { starting = false; return }
            let mic = await permission(.audio)
            guard foreground else { starting = false; return }
            rotate()
            power()
            engine?.start(microphone: mic)
        }
    }

    private func permission(_ type: AVMediaType) async -> Bool {
        switch AVCaptureDevice.authorizationStatus(for: type) {
        case .authorized: return true
        case .notDetermined: return await AVCaptureDevice.requestAccess(for: type)
        default: return false
        }
    }

    func background() {
        foreground = false
        UIApplication.shared.isIdleTimerDisabled = false
        UIDevice.current.isBatteryMonitoringEnabled = false
        guard let engine else { return }
        if task == .invalid {
            task = UIApplication.shared.beginBackgroundTask(withName: "完成录像文件") { [weak self] in
                Task { @MainActor in self?.endTask() }
            }
        }
        engine.stop { [weak self] in
            DispatchQueue.main.async {
                guard let self else { return }
                self.endTask()
                if self.foreground && !self.state.running && !self.starting { self.activate() }
            }
        }
    }

    private func endTask() {
        if task != .invalid { UIApplication.shared.endBackgroundTask(task); task = .invalid }
    }

    func rotate() {
        switch UIDevice.current.orientation {
        case .portrait: engine?.rotate(90)
        case .portraitUpsideDown: engine?.rotate(270)
        case .landscapeLeft: engine?.rotate(0)
        case .landscapeRight: engine?.rotate(180)
        default: break
        }
    }

    func power() {
        let device = UIDevice.current
        let charging = device.batteryState == .charging || device.batteryState == .full
        let level = device.batteryLevel
        engine?.power(level: level < 0 ? -1 : Int((level * 100).rounded()), charging: charging)
    }

    func set(_ changes: Message) { engine?.command(["type": "set", "settings": changes]) }
    func set(_ key: String, _ value: Any) { set([key: value]) }
    func setMode(_ mode: CameraMode) {
        set(["videoWidth": mode.width, "videoHeight": mode.height, "fps": mode.fps, "codec": mode.codec])
    }
    func shutter() {
        let action = state.recording ? "recordStop" : (state.settings.isPhoto ? "photo" : "recordStart")
        engine?.command(["type": action])
    }
    func switchCamera() { engine?.command(["type": "switchCamera", "front": !state.profile.frontCamera]) }
    func focus(_ fraction: CGPoint) -> Bool {
        guard state.profile.tapFocus else { return false }
        let p = FaceGeometry.sensor(Pixel(Float(fraction.x), Float(fraction.y)), size: Pixel(1,1), angle: state.angle)
        let x = Double(p.x), y = Double(p.y)
        guard state.settings.focusPoint(x: x, y: y, angle: state.sourceAngle) != nil else { return false }
        engine?.command(["type": "tapFocus", "x": x, "y": y])
        return true
    }
    func resetFocus() { engine?.command(["type": "resetFocus"]) }
    func share(_ enabled: Bool) { engine?.setSharing(enabled) }
    func shareSpace(_ enabled: Bool) { engine?.setSpaceVisible(enabled) }
    func unpair() { engine?.resetPairing() }
    func openSettings() {
        guard let url = URL(string: UIApplication.openSettingsURLString) else { return }
        UIApplication.shared.open(url)
    }

    func loadLibrary(deleting target: String? = nil) {
        guard let store = engine?.server.store else { return }
        disk.async { [weak self] in
            do {
                if let target { try store.removeLocal(target) }
                let items = try store.localMedia()
                DispatchQueue.main.async { self?.media = items; self?.mediaError = "" }
            } catch {
                DispatchQueue.main.async { self?.mediaError = "文件可能已由电脑移除，请刷新重试" }
            }
        }
    }
}
