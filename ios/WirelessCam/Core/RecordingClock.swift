import Foundation

/// Source PTS belong to AVCaptureSession. The Windows clock estimator, preview and
/// recordStarted event share a separate host clock. Never substitute wall time.
struct RecordingClock {
    let name: String
    let device: String
    let settings: Settings
    let angle: Int
    let sourceAngle: Int
    let geometry: VideoGeometry
    private(set) var firstPTS: Int64?
    private(set) var lastPTS: Int64?
    private(set) var lastAudio: Int64?
    private(set) var hostOrigin: Int64 = 0
    private(set) var startedAtMs: Int64 = 0
    private(set) var firstAudioUs: Int64 = 0
    private(set) var videoFrames = 0
    private(set) var audioFrames = 0
    private(set) var droppedFrames = 0

    init(name: String, device: String, settings: Settings, angle: Int, input: CameraMode? = nil) {
        self.name = name
        self.device = device
        self.settings = settings
        sourceAngle = angle
        let active = input ?? settings.video
        geometry = VideoGeometry(settings, source: angle, inputW: active.width, inputH: active.height)
        self.angle = settings.outputAngle(angle)
    }

    var durationUs: Int64 {
        guard let firstPTS, let lastPTS else { return 0 }
        return lastPTS - firstPTS + 1_000_000 / Int64(settings.fps)
    }

    func acceptsVideo(_ us: Int64) -> Bool { lastPTS.map { us > $0 } ?? true }

    mutating func drop() { droppedFrames += 1 }

    /// Call only after the writer successfully appended a non-duplicate picture.
    mutating func video(_ ptsUs: Int64, hostNs: Int64, wallMs: Int64) -> Message? {
        guard acceptsVideo(ptsUs) else { return nil }
        videoFrames += 1
        lastPTS = ptsUs
        guard firstPTS == nil else { return nil }
        firstPTS = ptsUs
        hostOrigin = hostNs
        startedAtMs = wallMs
        var event = common
        event["type"] = "recordStarted"
        return event
    }

    func acceptsAudio(_ us: Int64) -> Bool {
        guard let firstPTS, us >= firstPTS else { return false }
        return lastAudio.map { us > $0 } ?? true
    }

    mutating func audio(_ ptsUs: Int64) {
        guard let firstPTS, acceptsAudio(ptsUs) else { return }
        if audioFrames == 0 { firstAudioUs = ptsUs - firstPTS }
        lastAudio = ptsUs
        audioFrames += 1
    }

    private var common: Message {
        let event: Message = ["file": name, "t0MonoNs": hostOrigin, "startedAtMs": startedAtMs,
         "width": geometry.width, "height": geometry.height, "fps": settings.fps,
         "sourceRotation": sourceAngle, "frameMode": settings.frameMode,
         "frameFit": settings.frameFit, "frameRatio": settings.frameRatio,
         "codec": settings.codec, "bitrate": settings.actualBitrate, "rotation": angle, "device": device]
        return event.merging(geometry.fields) { _, next in next }
    }

    var finished: Message {
        var result = common
        result["type"] = "recordFinished"
        result["durationUs"] = durationUs
        result["videoFrames"] = videoFrames
        result["audioFrames"] = audioFrames
        result["droppedFrames"] = droppedFrames
        result["phoneAudio"] = audioFrames > 0
        result["firstAudioUs"] = firstAudioUs
        result["audioSampleRate"] = audioFrames > 0 ? 48_000 : 0
        return result
    }
}

/// Rate-limit the preview against capture timestamps rather than completion time.
/// A 60 fps camera feeds every other frame to the preview and all frames to MP4.
struct PreviewCadence {
    private var next: Int64?
    mutating func take(_ nowNs: Int64) -> Bool {
        let period: Int64 = 1_000_000_000 / 30
        if let next, nowNs >= next - 2 * period, nowNs + 2_000_000 < next { return false }
        next = max(nowNs - 2_000_000, min(next ?? nowNs, nowNs + 2_000_000)) + period
        return true
    }
}
