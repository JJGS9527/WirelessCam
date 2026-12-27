import AVFoundation
import CoreImage
import ImageIO
import Foundation

/// Retain the native JPEG in automatic mode. A chosen aspect is rendered
/// exactly once in upright coordinates, using the same aperture as the monitor.
final class PhotoCapture: NSObject, AVCapturePhotoCaptureDelegate {
    private let store: MediaStore
    private let callback: (Result<Message, Error>) -> Void
    private let angle: Int
    private var settings = Settings()
    private var photo: AVCapturePhoto?
    private var failure: Error?
    let createdNs = hostNanoseconds()

    init(store: MediaStore, angle: Int, callback: @escaping (Result<Message, Error>) -> Void) {
        self.store = store
        self.angle = angle
        self.callback = callback
    }

    func take(_ hardware: CameraHardware) throws {
        let output = hardware.photo, s = hardware.settings
        guard let link = output.connection(with: .video), link.isActive,
              output.availablePhotoCodecTypes.contains(.jpeg) else {
            throw CameraFault("photo", "相机尚未准备好拍摄 JPEG")
        }
        settings = s
        let custom = s.frameMode != "auto"
        let orientation = custom ? 0 : (angle + (s.flip == "vertical" ? 180 : 0)) % 360
        if link.isVideoOrientationSupported {
            switch orientation {
            case 90: link.videoOrientation = .portrait
            case 180: link.videoOrientation = .landscapeLeft
            case 270: link.videoOrientation = .portraitUpsideDown
            default: link.videoOrientation = .landscapeRight
            }
        }
        if link.isVideoMirroringSupported {
            link.automaticallyAdjustsVideoMirroring = false
            link.isVideoMirrored = !custom && s.flip != "none"
        } else if !custom && s.flip != "none" {
            throw CameraFault("photo", "此镜头不支持照片翻转")
        }
        let request = AVCapturePhotoSettings(format: [AVVideoCodecKey: AVVideoCodecType.jpeg])
        request.maxPhotoDimensions = output.maxPhotoDimensions
        request.photoQualityPrioritization = .speed
        let flash: AVCaptureDevice.FlashMode = s.photoFlash == "on" ? .on : (s.photoFlash == "auto" ? .auto : .off)
        if !s.torch && output.supportedFlashModes.contains(flash) { request.flashMode = flash }
        output.capturePhoto(with: request, delegate: self)
    }

    private func render(_ data: Data) throws -> (Data, Int, Int) {
        let fault = CameraFault("photo", "无法生成指定比例的照片")
        guard let raw = CIImage(data: data, options: [.applyOrientationProperty: false]),
              let space = CGColorSpace(name: CGColorSpace.sRGB) else { throw fault }
        let aperture = CGFloat(settings.videoWidth) / CGFloat(settings.videoHeight)
        let sw = min(raw.extent.width, raw.extent.height * aperture)
        let sh = min(raw.extent.height, raw.extent.width / aperture)
        let roi = CGRect(x: raw.extent.midX - sw/2, y: raw.extent.midY - sh/2, width: sw, height: sh)
        let orientation: CGImagePropertyOrientation
        switch angle {
        case 90: orientation = .right
        case 180: orientation = .down
        case 270: orientation = .left
        default: orientation = .up
        }
        let subject = raw.cropped(to: roi).oriented(orientation)
        let iw = subject.extent.width, ih = subject.extent.height
        let target = settings.photoCanvas(width: Double(iw), height: Double(ih))
        guard target.width > 0 && target.height > 0 else { throw fault }
        let canvas = CGRect(x: 0, y: 0, width: CGFloat(target.width), height: CGFloat(target.height))
        let x = canvas.width / iw, y = canvas.height / ih
        let scale = settings.frameFit == "fit" ? min(x,y) : max(x,y)
        let transform = CGAffineTransform(translationX: canvas.midX, y: canvas.midY)
            .scaledBy(x: settings.flip == "horizontal" ? -scale : scale,
                      y: settings.flip == "vertical" ? -scale : scale)
            .translatedBy(x: -subject.extent.midX, y: -subject.extent.midY)
        let matte = CIImage(color: CIColor(red: 0, green: 0, blue: 0, alpha: 1)).cropped(to: canvas)
        let result = subject.transformed(by: transform).composited(over: matte)
            .cropped(to: canvas).settingProperties([:])
        guard let encoded = CIContext(options: [.cacheIntermediates: false]).jpegRepresentation(
            of: result, colorSpace: space, options: [:]) else { throw fault }
        return (encoded, target.width, target.height)
    }

    func photoOutput(_ output: AVCapturePhotoOutput, didFinishProcessingPhoto photo: AVCapturePhoto,
                     error: Error?) {
        self.photo = photo
        failure = error
    }

    func photoOutput(_ output: AVCapturePhotoOutput, didFinishCaptureFor resolvedSettings: AVCaptureResolvedPhotoSettings,
                     error: Error?) {
        if let error = error ?? failure { callback(.failure(error)); return }
        guard let image = photo, let data = image.fileDataRepresentation(), !data.isEmpty else {
            callback(.failure(CameraFault("photo", "未收到照片数据")))
            return
        }
        let size = resolvedSettings.photoDimensions
        let saved = store.reserve(video: false)
        do {
            let processed = settings.frameMode != "auto"
            let output: (Data, Int, Int)
            if processed { output = try render(data) }
            else { output = (data, Int(size.width), Int(size.height)) }
            try output.0.write(to: saved.temp, options: .atomic)
            let info: Message = ["type": "photoTaken", "width": output.1, "height": output.2,
                                 "rotation": processed ? 0 : angle, "sourceRotation": angle,
                                 "frameMode": settings.frameMode, "frameFit": settings.frameFit,
                                 "frameRatio": settings.frameRatio,
                                 "ms": Int((hostNanoseconds() - createdNs) / 1_000_000)]
            let event = try store.publish(saved.name, temp: saved.temp, details: info)
            callback(.success(event))
        } catch {
            store.cancel(saved.name, temp: saved.temp)
            callback(.failure(error))
        }
    }
}
