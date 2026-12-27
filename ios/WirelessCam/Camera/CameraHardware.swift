import AVFoundation
import Foundation

/// A capture graph is used by a single serial queue. Select an actual format for
/// every advertised rate instead of assuming all iPhones have the same cameras.
final class CameraHardware {
    let session = AVCaptureSession()
    let device: AVCaptureDevice
    let video = AVCaptureVideoDataOutput()
    let audio = AVCaptureAudioDataOutput()
    let photo = AVCapturePhotoOutput()
    private(set) var hasAudio = false
    private(set) var profile = CameraProfile(modes: [])
    private(set) var settings = Settings()
    private(set) var inputMode = Settings().video
    private var options: [(CameraMode, AVCaptureDevice.Format)] = []
    var front: Bool { device.position == .front }

    init(front: Bool, microphone: Bool, queue: DispatchQueue,
         delegate: AVCaptureVideoDataOutputSampleBufferDelegate & AVCaptureAudioDataOutputSampleBufferDelegate,
         preferred: Settings) throws {
        guard let camera = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video,
                                                   position: front ? .front : .back) else {
            throw CameraFault("camera", "当前设备没有可用的广角相机")
        }
        device = camera
        let input = try AVCaptureDeviceInput(device: camera)
        session.beginConfiguration()
        defer { session.commitConfiguration() }
        guard session.canAddInput(input) else { throw CameraFault("camera", "无法使用相机输入") }
        session.addInput(input)
        // Setting activeFormat below moves the session to inputPriority on iOS.
        guard session.canAddOutput(video) else { throw CameraFault("camera", "无法建立视频输出") }
        session.addOutput(video)
        // Native JPEG capture can cause AVFoundation to select preview-sized
        // buffers automatically. MP4 and Vision both require a predictable grid.
        video.automaticallyConfiguresOutputBufferDimensions = false
        video.deliversPreviewSizedOutputBuffers = false
        video.alwaysDiscardsLateVideoFrames = true
        video.videoSettings = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA
        ]
        video.setSampleBufferDelegate(delegate, queue: queue)
        if let connection = video.connection(with: .video) {
            if connection.isVideoOrientationSupported { connection.videoOrientation = .landscapeRight }
            if connection.isVideoMirroringSupported {
                connection.automaticallyAdjustsVideoMirroring = false
                connection.isVideoMirrored = false
            }
        }
        guard session.canAddOutput(photo) else { throw CameraFault("photo", "此镜头不支持照片输出") }
        session.addOutput(photo)
        if microphone, let mic = AVCaptureDevice.default(for: .audio),
           let sound = try? AVCaptureDeviceInput(device: mic), session.canAddInput(sound) {
            session.addInput(sound)
            if session.canAddOutput(audio) {
                session.addOutput(audio)
                audio.setSampleBufferDelegate(delegate, queue: queue)
                hasAudio = true
            } else { session.removeInput(sound) }
        }
        options = Self.formats(camera)
        guard let selected = options.first(where: { $0.0 == preferred.video }) ?? options.first else {
            throw CameraFault("format", "没有可用的 16:9 视频格式")
        }
        var next = preferred
        next.videoWidth = selected.0.width
        next.videoHeight = selected.0.height
        next.codec = selected.0.codec
        next.fps = selected.0.fps
        let requested = next.captureMode(in: options.map { $0.0 })
        let active = options.first(where: { $0.0 == requested }) ?? selected
        try select(active.1, fps: active.0.fps)
        inputMode = active.0
        profile = capabilities()
        if !profile.manualFocus { next.focusMode = "continuous" }
        if !profile.manualExposure { next.exposureMode = "auto" }
        if !profile.manualWB { next.wbMode = "auto" }
        next.torch = false
        settings = try next.changing([:], profile: profile, busy: false)
        try applyControls(settings, previous: nil)
    }

    private static func formats(_ device: AVCaptureDevice) -> [(CameraMode, AVCaptureDevice.Format)] {
        var result = [(CameraMode, AVCaptureDevice.Format)]()
        let hevcHD = AVOutputSettingsAssistant(preset: .hevc1920x1080)?.videoSettings != nil
        let hevc4k = AVOutputSettingsAssistant(preset: .hevc3840x2160)?.videoSettings != nil
        for (width,height) in [(1920,1080), (1280,720), (3840,2160)] {
            let candidates = device.formats.filter {
                let d = CMVideoFormatDescriptionGetDimensions($0.formatDescription)
                let type = CMFormatDescriptionGetMediaSubType($0.formatDescription)
                return Int(d.width) == width && Int(d.height) == height &&
                    (type == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                     type == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
            }
            for fps in (width >= 3840 ? [30,25,24] : [30,60,25,24]) {
                let matching = candidates.filter { f in
                    f.videoSupportedFrameRateRanges.contains {
                        $0.minFrameRate <= Double(fps) && $0.maxFrameRate >= Double(fps)
                    } && !f.supportedMaxPhotoDimensions.isEmpty
                }
                guard let f = matching.first(where: { $0.isVideoStabilizationModeSupported(.standard) })
                                ?? matching.first else { continue }
                let codecs = (width >= 3840 ? hevc4k : hevcHD) ? ["h264","hevc"] : ["h264"]
                for codec in codecs {
                    result.append((CameraMode(width: width, height: height, fps: fps, codec: codec), f))
                }
            }
        }
        return result
    }

    private func select(_ format: AVCaptureDevice.Format, fps: Int) throws {
        try device.lockForConfiguration()
        defer { device.unlockForConfiguration() }
        device.activeFormat = format
        let period = CMTime(value: 1, timescale: CMTimeScale(fps))
        device.activeVideoMinFrameDuration = period
        device.activeVideoMaxFrameDuration = period
        let dimensions = format.supportedMaxPhotoDimensions.sorted {
            Int64($0.width) * Int64($0.height) < Int64($1.width) * Int64($1.height)
        }
        if let size = dimensions.last(where: { Int64($0.width) * Int64($0.height) <= 13_000_000 }) ?? dimensions.first {
            photo.maxPhotoDimensions = size
        }
    }

    private func capabilities() -> CameraProfile {
        var p = CameraProfile(modes: options.map { $0.0 })
        let f = device.activeFormat
        let picture = photo.maxPhotoDimensions
        p.picture = (Int(picture.width), Int(picture.height))
        p.maxZoom = max(1, min(10, Double(min(f.videoMaxZoomFactor, device.maxAvailableVideoZoomFactor))))
        p.minISO = Int(ceil(f.minISO))
        p.maxISO = max(p.minISO, Int(f.maxISO))
        p.minShutter = max(1, CMTimeConvertScale(f.minExposureDuration, timescale: 1_000_000_000,
                                                 method: .roundTowardPositiveInfinity).value)
        p.maxShutter = max(p.minShutter, CMTimeConvertScale(f.maxExposureDuration, timescale: 1_000_000_000,
                                                            method: .roundTowardZero).value)
        p.minEV = Int(ceil(device.minExposureTargetBias * 2))
        p.maxEV = Int(floor(device.maxExposureTargetBias * 2))
        p.torch = device.hasTorch && device.isTorchModeSupported(.on)
        p.flash = device.hasFlash && photo.supportedFlashModes.contains(.on)
        p.stabilization = f.isVideoStabilizationModeSupported(.standard) &&
                          video.connection(with: .video)?.isVideoStabilizationSupported == true
        p.manualFocus = device.isFocusModeSupported(.locked) && device.isLockingFocusWithCustomLensPositionSupported
        p.tapFocus = device.isFocusPointOfInterestSupported && device.isFocusModeSupported(.autoFocus)
        p.manualExposure = device.isExposureModeSupported(.custom)
        p.manualWB = device.isWhiteBalanceModeSupported(.locked) && device.isLockingWhiteBalanceWithCustomDeviceGainsSupported
        p.canSwitchCamera = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video,
                                                     position: front ? .back : .front) != nil
        p.frontCamera = front
        p.beauty = true
        return p
    }

    func configure(_ partial: Message, busy: Bool) throws {
        var next = try settings.changing(partial, profile: profile, busy: busy)
        let requested = next.captureMode(in: profile.modes)
        if requested != inputMode {
            guard let new = options.first(where: { $0.0 == requested }) else {
                throw CameraFault("format", "未找到目标格式")
            }
            let old = device.activeFormat
            session.beginConfiguration()
            defer { session.commitConfiguration() }
            do {
                try select(new.1, fps: next.fps)
                let updated = capabilities()
                next = try next.changing(partial, profile: updated, busy: false)
                try applyControls(next, previous: nil)
                inputMode = new.0
                profile = updated
            } catch {
                try? select(old, fps: settings.fps)
                try? applyControls(settings, previous: nil)
                throw error
            }
        } else {
            try applyControls(next, previous: settings)
        }
        settings = next
    }

    func focus(x: Double, y: Double, angle: Int) throws {
        guard profile.tapFocus, x.isFinite, y.isFinite else { throw CameraFault("focus", "当前镜头不支持点击对焦") }
        guard let (u,v) = settings.focusPoint(x: x, y: y, angle: angle) else {
            throw CameraFault("focus", "请点击画面内的主体，黑边区域无法对焦")
        }
        let point = CGPoint(x: u, y: v)
        try device.lockForConfiguration()
        defer { device.unlockForConfiguration() }
        device.focusPointOfInterest = point
        device.focusMode = .autoFocus
        settings.focusMode = "auto"
        if settings.exposureMode == "auto", !settings.aeLock, device.isExposurePointOfInterestSupported,
           device.isExposureModeSupported(.continuousAutoExposure) {
            device.exposurePointOfInterest = point
            device.exposureMode = .continuousAutoExposure
        }
    }

    func hostTime(_ pts: CMTime) -> Int64 {
        guard let clock = session.synchronizationClock else { return hostNanoseconds() }
        let time = clock.convertTime(pts, to: CMClockGetHostTimeClock())
        guard time.isNumeric else { return hostNanoseconds() }
        return hostNanoseconds(time)
    }

    func stop() {
        video.setSampleBufferDelegate(nil, queue: nil)
        audio.setSampleBufferDelegate(nil, queue: nil)
        if device.hasTorch, device.isTorchActive, device.isTorchModeSupported(.off), (try? device.lockForConfiguration()) != nil {
            device.torchMode = .off
            device.unlockForConfiguration()
        }
        if session.isRunning { session.stopRunning() }
    }
}
