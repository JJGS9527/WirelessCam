#if WCAM_TEST_DOUBLES
import Dispatch
#else
import AVFoundation
#endif
import Foundation

struct CameraSnapshot {
    var running = false, hasAudio = false
    var sharing = true, shareSpace = false
    var link = LinkState()
    var profile = CameraProfile(modes: [])
    var settings = Settings()
    var recording = false, finishing = false, takingPhoto = false
    var recordUs: Int64 = 0, freeBytes: Int64 = -1
    var angle = 90, sourceAngle = 90, fps = 0, drops = 0
    var geometry: VideoGeometry?
    var previewAspect: Double {
        let size = settings.coded
        let aspect = Double(size.width) / Double(size.height)
        return angle % 180 == 0 ? aspect : 1 / aspect
    }
    var face = "off", inferenceMs = 0
    var error = "", notice = ""
    var busy: Bool { recording || takingPhoto || finishing }
}

final class CameraEngine: NSObject {
    let queue = DispatchQueue(label: "cam.capture", qos: .userInitiated)
    let server: CameraServer
    lazy var tracker = FaceTracker(capture: queue)
    lazy var encoder = PreviewEncoder(capture: queue)
    var renderer: FrameRenderer?
    var hardware: CameraHardware?
    var movie: MovieRecorder?
    var shot: PhotoCapture?
    var state = CameraSnapshot()
    var onState: ((CameraSnapshot) -> Void)?
    var onImage: ((CVPixelBuffer?, Int) -> Void)?
    var cadence = PreviewCadence()
    var currentAngle = 90
    var sourceOrientation: Int { movie?.clock.sourceAngle ?? (hardware?.settings ?? state.settings).angle(currentAngle) }
    var orientation: Int { movie?.clock.angle ?? (hardware?.settings ?? state.settings).outputAngle(sourceOrientation) }
    var recordingGeometry: VideoGeometry? {
        if let movie { return movie.clock.geometry }
        guard let hardware, !hardware.settings.isPhoto else { return nil }
        return VideoGeometry(hardware.settings, source: sourceOrientation,
                             inputW: hardware.inputMode.width, inputH: hardware.inputMode.height)
    }
    var battery = -1, charging = false
    var micPermission = false
    var monitor: DispatchSourceTimer?
    var lastDevice: Int64 = -2_000_000_000
    var lastFrames: Int64 = 0
    var frames = 0
    var lastPictureNs: Int64 = 0
    var noticeUntil: Int64 = 0
    var stopping = false
    private var resumeAfterStop = false
    private var completions: [() -> Void] = []
    private var observers = [NSObjectProtocol]()

    init(server: CameraServer) {
        self.server = server
        super.init()
        server.onLink = { [weak self] link in
            self?.queue.async { [weak self] in
                guard let self else { return }
                if !link.connected || link.clientID != self.state.link.clientID {
                    self.state.shareSpace = false
                    self.encoder.close()
                }
                self.state.link = link
                self.lastDevice = -2_000_000_000
                self.emit()
            }
        }
        server.onCommand = { [weak self] message in self?.command(message) }
        server.onKeyFrame = { [weak self] in
            self?.queue.async { [weak self] in self?.encoder.keyframe() }
        }
        encoder.onPacket = { [weak self] packet in self?.server.preview(packet) }
        encoder.onFailure = { [weak self] error in self?.report(error) }
    }

    func start(microphone: Bool) {
        queue.async { [self] in
            micPermission = microphone
            if stopping { resumeAfterStop = true; return }
            guard hardware == nil else { return }
            do {
                state.error = ""
                state.notice = ""
                renderer = try FrameRenderer()
                try openCamera(front: state.profile.frontCamera, preferred: state.settings)
                if state.sharing { server.start(initial: welcomeState) }
                let timer = DispatchSource.makeTimerSource(queue: queue)
                timer.schedule(deadline: .now(), repeating: .milliseconds(250), leeway: .milliseconds(15))
                timer.setEventHandler { [weak self] in self?.tick() }
                monitor = timer
                timer.resume()
                emit()
            } catch {
                releaseCamera()
                renderer = nil
                report(error)
            }
        }
    }

    private func openCamera(front: Bool, preferred: Settings) throws {
        let camera = try CameraHardware(front: front, microphone: micPermission,
                                        queue: queue, delegate: self, preferred: preferred)
        hardware = camera
        camera.session.startRunning()
        guard camera.session.isRunning else {
            releaseCamera()
            throw CameraFault("camera", "相机被占用或暂不可用，关闭其他相机后重试")
        }
        for name in [AVCaptureSession.runtimeErrorNotification, AVCaptureSession.wasInterruptedNotification] {
            let token = NotificationCenter.default.addObserver(forName: name, object: camera.session, queue: nil) {
                [weak self, weak camera] _ in
                self?.queue.async { [weak self, weak camera] in
                    guard let self, let camera, self.hardware === camera, !self.stopping else { return }
                    self.interrupt("相机被系统中断，请回到前台后重新启动")
                }
            }
            observers.append(token)
        }
        state.hasAudio = camera.hasAudio
        state.profile = camera.profile
        state.settings = camera.settings
        state.running = true
        state.fps = 0
        state.drops = 0
        frames = 0
        lastDevice = -2_000_000_000
        lastFrames = hostNanoseconds()
        lastPictureNs = lastFrames
        cadence = PreviewCadence()
    }

    private func releaseCamera() {
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        observers.removeAll()
        hardware?.stop()
        hardware = nil
        encoder.close()
        tracker.reset()
        renderer?.reset()
        onImage?(nil, 0)
        state.running = false
    }

    func switchCamera(front: Bool) throws {
        guard let old = hardware, front != old.front else { return }
        guard old.profile.canSwitchCamera, movie == nil, shot == nil else {
            throw CameraFault("busy", "当前无法切换镜头")
        }
        let previous = old.settings
        var next = previous
        next.torch = false
        next.zoom = 1
        next.focusMode = "continuous"
        next.exposureMode = "auto"
        next.aeLock = false
        next.awbLock = false
        next.wbMode = "auto"
        releaseCamera()
        do { try openCamera(front: front, preferred: next) }
        catch {
            do { try openCamera(front: !front, preferred: previous) }
            catch { interrupt("无法恢复相机，请重新启动"); return }
            throw CameraFault("camera", "切换失败，已恢复原镜头")
        }
        publishSettings(capabilities: true)
        refreshFormat()
    }

    func stop(completion: @escaping () -> Void = {}) {
        queue.async { [self] in
            resumeAfterStop = false
            completions.append(completion)
            shutDown()
        }
    }

    func interrupt(_ message: String) {
        state.error = message
        server.send(CameraFault("camera", message).event)
        shutDown()
    }

    private func shutDown() {
        guard !stopping else { return }
        stopping = true
        state.shareSpace = false
        monitor?.cancel()
        monitor = nil
        server.stop()
        if let movie, !movie.finishing { finish(movie) }
        releaseCamera()
        renderer = nil
        completeStopIfReady()
    }

    func completeStopIfReady() {
        emit()
        guard stopping, movie == nil, shot == nil else { return }
        stopping = false
        let callbacks = completions
        completions.removeAll()
        callbacks.forEach { $0() }
        if resumeAfterStop {
            resumeAfterStop = false
            start(microphone: micPermission)
        }
    }

    func rotate(_ angle: Int) {
        queue.async { [self] in
            let old = sourceOrientation
            currentAngle = angle
            if old != sourceOrientation && hardware != nil { refreshFormat(); emit() }
        }
    }

    func power(level: Int, charging: Bool) {
        queue.async { [self] in battery = level; self.charging = charging }
    }

    func setSharing(_ enabled: Bool) {
        queue.async { [self] in
            state.sharing = enabled
            if enabled && state.running { server.start(initial: welcomeState) }
            else { state.shareSpace = false; server.stop() }
            emit()
        }
    }

    func setSpaceVisible(_ enabled: Bool) {
        queue.async { [self] in
            state.shareSpace = enabled && state.link.connected
            lastDevice = -2_000_000_000
            emit()
        }
    }

    func resetPairing() {
        queue.async { [self] in
            state.shareSpace = false
            server.resetPairing()
        }
    }

    func emit() {
        state.recording = movie != nil
        state.finishing = movie?.finishing == true
        state.takingPhoto = shot != nil
        state.recordUs = movie?.clock.durationUs ?? 0
        state.angle = orientation
        state.sourceAngle = sourceOrientation
        state.geometry = recordingGeometry
        if let hardware {
            state.settings = hardware.settings
            state.profile = hardware.profile
        }
        onState?(state)
    }

    func note(_ text: String) {
        state.notice = text
        noticeUntil = hostNanoseconds() + 4_000_000_000
        emit()
    }

    func report(_ error: Error, code: String = "camera") {
        let failure = (error as? CameraFault) ?? CameraFault(code, "相机操作失败，请在手机上检查权限和存储空间")
        server.send(failure.event)
        if state.running { note(failure.message) }
        else { state.error = failure.message; emit() }
    }
}
