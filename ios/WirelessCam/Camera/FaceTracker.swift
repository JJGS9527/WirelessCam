import Foundation
import CoreVideo
import ImageIO
import Vision

/// All state except the in-flight Vision job is confined to the capture queue.
/// Never enqueue a second camera buffer while a landmark request is outstanding.
final class FaceTracker {
    private let worker = DispatchQueue(label: "cam.landmarks", qos: .userInitiated)
    private let capture: DispatchQueue
    private var busy = false
    private var generation = 0
    private var angle = -1
    private var previousNs: Int64 = 0
    private var errors = 0
    private(set) var latest: FaceSample?

    init(capture: DispatchQueue) { self.capture = capture }

    func reset() {
        generation += 1
        latest = nil
        angle = -1
        errors = 0
        previousNs = 0
    }

    func status(at now: Int64, enabled: Bool) -> (String, Int) {
        guard enabled else { return ("off", 0) }
        if let sample = latest, sample.weight(at: now) > 0 { return ("tracking", sample.inferenceMs) }
        return errors >= 3 ? ("unavailable", 0) : ("searching", 0)
    }

    func needsFrame(angle rotation: Int, at now: Int64) -> Bool {
        if angle != rotation { reset(); angle = rotation }
        if let last = latest, last.weight(at: now) == 0 { latest = nil }
        let interval: Int64 = errors >= 3 ? 2_000_000_000 : 90_000_000
        return !busy && now - previousNs >= interval
    }

    /// image is a small, unmirrored surface and size is the full recording grid.
    func sample(_ image: CVPixelBuffer, size: Pixel, angle rotation: Int, at now: Int64) {
        guard !busy, angle == rotation else { return }
        previousNs = now
        busy = true
        let epoch = generation
        worker.async { [weak self] in
            guard let self else { return }
            let start = hostNanoseconds()
            let result = autoreleasepool { Result { try Self.measure(image, size: size, angle: rotation) } }
            let cost = Int((hostNanoseconds() - start) / 1_000_000)
            self.capture.async {
                self.busy = false
                guard self.generation == epoch else { return }
                switch result {
                case .failure: self.errors += 1
                case .success(let geometry):
                    self.errors = 0
                    guard let geometry, hostNanoseconds() - now < 300_000_000 else { return }
                    let value = geometry.blended(after: self.latest?.geometry)
                    self.latest = FaceSample(geometry: value, atNs: now, inferenceMs: cost)
                }
            }
        }
    }

    private static func measure(_ image: CVPixelBuffer, size: Pixel, angle: Int) throws -> FaceGeometry? {
        let orientation: CGImagePropertyOrientation
        switch angle {
        case 90: orientation = .right
        case 180: orientation = .down
        case 270: orientation = .left
        default: orientation = .up
        }
        let request = VNDetectFaceLandmarksRequest()
        let handler = VNImageRequestHandler(cvPixelBuffer: image, orientation: orientation, options: [:])
        try handler.perform([request])
        let faces = (request.results ?? []).filter { $0.confidence >= 0.5 }
        guard let face = faces.max(by: {
            $0.boundingBox.width * $0.boundingBox.height < $1.boundingBox.width * $1.boundingBox.height
        }), let landmarks = face.landmarks else { return nil }
        let box = face.boundingBox
        func points(_ region: VNFaceLandmarkRegion2D?) -> [Pixel] {
            (region?.normalizedPoints ?? []).map { point in
                Pixel(Float(box.minX + point.x * box.width), Float(1 - (box.minY + point.y * box.height)))
            }
        }
        return FaceGeometry.measure(eyes: [points(landmarks.leftEye), points(landmarks.rightEye)],
                                    contour: points(landmarks.faceContour), nose: points(landmarks.nose),
                                    lips: points(landmarks.outerLips), size: size, angle: angle)
    }
}
