import Dispatch
import Foundation

// Only the command-line test target includes these in-memory peripherals. The
// real engine consumes deterministic frame dimensions and timestamps. No media,
// network sockets or devices are opened here.
#if !WCAM_TEST_DOUBLES
    #error("Build the camera fixture with WCAM_TEST_DOUBLES")
#endif
func hostNanoseconds() -> Int64 { Int64(DispatchTime.now().uptimeNanoseconds) - 10_000 }
struct LinkState {
    var name = "iPhone"
    var address = "127.0.0.1"
    var pin = ""
    var listening = false
    var connected = false
    var clientID: UUID?
    var message = ""
}
#if os(Windows)
    struct TestThermal: RawRepresentable, Equatable {
        let rawValue: Int
        static let critical = TestThermal(rawValue: 3)
    }
    extension ProcessInfo { var thermalState: TestThermal { TestThermal(rawValue: 0) } }
#endif

class CameraServer {
    let store: MediaStore
    let name = "Mock-iPhone"
    var onLink: ((LinkState) -> Void)?
    var onCommand: ((Message) -> Void)?
    var onKeyFrame: (() -> Void)?
    var snap = Message()
    var events = [Message]()
    var running = false
    init(_ root: URL) throws { store = try MediaStore(at: root) }
    func start(initial: Message) {
        snap = initial
        running = true
    }
    func stop() { running = false }
    func send(_ m: Message) { events.append(m) }
    func resetPairing() {}
    func update(_ c: Message, event: Message? = nil) {
        snap.merge(c) { _, v in v }
        if let event { send(event) }
    }
    func preview(_ p: PreviewPacket) {}
    func previewFormat(_ f: Message) {
        snap["previewFormat"] = f
        send(f)
    }
    func sendDevice(_ m: Message, clientID: UUID?) { send(m) }
}
typealias CVPixelBuffer = Pixel
class PreviewEncoder {
    var onPacket: ((PreviewPacket) -> Void)?
    var onFailure: ((CameraFault) -> Void)?
    init(capture: DispatchQueue) {}
    func close() {}
    func keyframe() {}
    func encode(_ image: Pixel, ptsNs: Int64) {}
}
class FaceTracker {
    var latest: FaceSample? = nil
    init(capture: DispatchQueue) {}
    func reset() {}
    func status(at n: Int64, enabled: Bool) -> (String, Int) { (enabled ? "searching" : "off", 0) }
    func sample(_ image: Pixel, size: Pixel, angle: Int, at now: Int64) {}
    func needsFrame(angle: Int, at now: Int64) -> Bool { true }
}
struct RenderedFrame {
    let preview: CVPixelBuffer?
    let originalSize: CVPixelBuffer?
    let landmarks: CVPixelBuffer?
}
class FrameRenderer {
    static let width = 1280
    static let height = 720
    init() throws {}
    func reset() {}
    func render(
        _ image: CVPixelBuffer, settings: Settings, angle: Int, face: FaceSample?, now: Int64,
        preview: Bool, recording: Bool, detect: Bool
    ) throws -> RenderedFrame {
        RenderedFrame(preview: preview ? image : nil, originalSize: recording ? image : nil, landmarks: nil)
    }
}
class AVCaptureOutput {}
class AVCaptureConnection {}
class AVCaptureSession: NSObject {
    static let runtimeErrorNotification = Notification.Name("err")
    static let wasInterruptedNotification = Notification.Name("interrupted")
    var isRunning = false
    func startRunning() { isRunning = true }
}
protocol AVCaptureVideoDataOutputSampleBufferDelegate {}
protocol AVCaptureAudioDataOutputSampleBufferDelegate {}
struct CMTime {
    let t: Int64
    var isNumeric: Bool { true }
}
struct CMSampleBuffer {
    let image: CVPixelBuffer
    let time: CMTime
}
func CMSampleBufferGetImageBuffer(_ sample: CMSampleBuffer) -> CVPixelBuffer? { sample.image }
func CMSampleBufferGetPresentationTimeStamp(_ sample: CMSampleBuffer) -> CMTime { sample.time }
func CVPixelBufferGetWidth(_ image: Pixel) -> Int { Int(image.x) }
func CVPixelBufferGetHeight(_ image: Pixel) -> Int { Int(image.y) }
class CameraHardware {
    var session = AVCaptureSession()
    let video = AVCaptureOutput(), audio = AVCaptureOutput()
    let hasAudio: Bool
    let front: Bool
    var settings: Settings
    var inputMode: CameraMode { settings.captureMode(in: profile.modes) }
    var profile: CameraProfile
    var telemetry: Message { [:] }
    init(front: Bool, microphone: Bool, queue: DispatchQueue, delegate: CameraEngine, preferred: Settings)
        throws
    {
        self.front = front
        self.hasAudio = microphone
        settings = preferred
        var p = CameraProfile(modes: [Settings().video])
        p.canSwitchCamera = true
        p.frontCamera = front
        p.manualFocus = !front
        p.beauty = true
        p.torch = !front
        profile = p
        settings = try settings.changing([:], profile: p, busy: false)
    }
    func stop() { session.isRunning = false }
    func configure(_ changes: Message, busy: Bool) throws {
        settings = try settings.changing(changes, profile: profile, busy: busy)
    }
    func focus(x: Double, y: Double, angle: Int) throws { settings.focusMode = "auto" }
    func hostTime(_ t: CMTime) -> Int64 { t.t }
}
class MovieRecorder {
    private(set) var finishing = false
    var hasMicrophone: Bool
    var clock: RecordingClock
    var receivedPicture: Bool { clock.firstPTS != nil }
    var createdNs = hostNanoseconds()
    var bytes: Int64 { Int64(clock.videoFrames) * 1000 }
    init(store: MediaStore, settings: Settings, angle: Int, input: CameraMode, microphone: Bool, device: String) throws {
        hasMicrophone = microphone
        clock = RecordingClock(
            name: "VID_20261226_000000.mp4", device: device, settings: settings, angle: angle, input: input)
    }
    func finish(on q: DispatchQueue, completion: @escaping (Result<Message, Error>) -> Void) {
        finishing = true
        q.async {
            completion(
                self.receivedPicture
                    ? .success(
                        self.clock.finished.merging(["sidecar": MediaStore.sidecar(self.clock.name)]) {
                            _, latest in latest
                        }) : .failure(CameraFault("record", "no frames")))
        }
    }
    func appendVideo(_ pixels: Pixel, time: CMTime, hostNs: Int64) throws -> Message? {
        guard clock.acceptsVideo(time.t / 1000) else {
            drop()
            return nil
        }
        return clock.video(time.t / 1000, hostNs: hostNs, wallMs: 10)
    }
    func appendAudio(_ s: CMSampleBuffer) throws { clock.audio(s.time.t / 1000) }
    func drop() { clock.drop() }
}
class PhotoCapture {
    let cb: (Result<Message, Error>) -> Void
    init(store: MediaStore, angle: Int, callback: @escaping (Result<Message, Error>) -> Void) {
        cb = callback
    }
    func take(_ hardware: CameraHardware) throws {
        cb(.success(["type": "photoTaken", "file": "IMG_20261226_000000.jpg"]))
    }
}
