import Foundation

typealias Pixel = SIMD2<Float>

private func dot2(_ a: Pixel, _ b: Pixel) -> Float { a.x * b.x + a.y * b.y }
private func length2(_ v: Pixel) -> Float { dot2(v, v).squareRoot() }
private func midpoint(_ points: [Pixel]) -> Pixel {
    points.reduce(Pixel.zero, +) / Float(max(1, points.count))
}

/// Vision returns an upright image. The recording, preview and Metal kernels share
/// the original landscape sensor grid. All radii and offsets below are in pixels.
struct FaceGeometry {
    let leftEye: Pixel
    let rightEye: Pixel
    let leftJaw: Pixel
    let rightJaw: Pixel
    let nose: Pixel
    let chin: Pixel
    let mouth: Pixel
    var across: Pixel { (rightEye - leftEye) / max(1, eyeSpan) }
    var down: Pixel { Pixel(-across.y, across.x) }
    var eyeSpan: Float { length2(rightEye - leftEye) }
    var width: Float { length2(rightJaw - leftJaw) }
    var chinGap: Float { dot2(chin - mouth, down) }

    static func sensor(_ point: Pixel, size: Pixel, angle: Int) -> Pixel {
        let p: Pixel
        switch angle {
        case 90: p = Pixel(point.y, 1 - point.x)
        case 180: p = Pixel(1 - point.x, 1 - point.y)
        case 270: p = Pixel(1 - point.y, point.x)
        default: p = point
        }
        return p * size
    }

    /// Only build a warp for an unambiguous, sufficiently large face. Unstable
    /// profiles and missing features must leave the frame unmodified.
    static func measure(eyes: [[Pixel]], contour: [Pixel], nose: [Pixel], lips: [Pixel],
                        size: Pixel, angle: Int) -> FaceGeometry? {
        guard eyes.count == 2, eyes.allSatisfy({ $0.count >= 3 }),
              contour.count >= 7, nose.count >= 3, lips.count >= 4 else { return nil }
        let sorted = eyes.map(midpoint).sorted { $0.x < $1.x }
        func px(_ p: Pixel) -> Pixel { sensor(p, size: size, angle: angle) }
        let l = px(sorted[0]), r = px(sorted[1])
        let span = length2(r-l)
        guard span.isFinite, span >= max(14, min(size.x, size.y) * 0.035) else { return nil }
        let origin = (l+r) * 0.5
        let x = (r-l) / span, y = Pixel(-x.y, x.x)
        func height(_ p: Pixel) -> Float { dot2(p-origin, y) }
        func offset(_ p: Pixel) -> Float { dot2(p-origin, x) }
        let jaw = contour.map(px)
        guard let bottom = jaw.max(by: { height($0) < height($1) }) else { return nil }
        let h = height(bottom)
        let m = px(midpoint(lips))
        let n = px(midpoint(nose))
        guard h > span * 0.95, h < span * 2.8, abs(offset(n)) < span * 0.5,
              abs(offset(bottom)) < span * 0.75, height(m) > 0.36 * h,
              height(m) < 0.91 * h, height(n) > 0.02 * h, height(n) < height(m) else { return nil }
        func cheek(_ side: Float) -> Pixel? {
            let target = h * 0.57
            return jaw.filter { side * offset($0) > span * 0.52 }.min {
                abs(height($0)-target) < abs(height($1)-target)
            }
        }
        guard let a = cheek(-1), let b = cheek(1) else { return nil }
        let width = length2(b-a)
        guard width > span * 1.35, width < span * 3.7,
              abs(height(a) - height(b)) < h * 0.38 else { return nil }
        return FaceGeometry(leftEye: l, rightEye: r, leftJaw: a, rightJaw: b,
                            nose: n, chin: bottom, mouth: m)
    }

    func blended(after previous: FaceGeometry?) -> FaceGeometry {
        guard let p = previous, length2(nose - p.nose) < eyeSpan * 0.4,
              abs(eyeSpan - p.eyeSpan) < eyeSpan * 0.25, dot2(across, p.across) > 0.90 else { return self }
        let gain = clamp(0.46 + length2(nose - p.nose) / eyeSpan * 2, 0.46, 1)
        func mix(_ a: Pixel, _ b: Pixel) -> Pixel { a + (b-a) * gain }
        return FaceGeometry(leftEye: mix(p.leftEye, leftEye), rightEye: mix(p.rightEye, rightEye),
                            leftJaw: mix(p.leftJaw, leftJaw), rightJaw: mix(p.rightJaw, rightJaw),
                            nose: mix(p.nose, nose), chin: mix(p.chin, chin), mouth: mix(p.mouth, mouth))
    }
}

struct FaceSample {
    let geometry: FaceGeometry
    let atNs: Int64
    let inferenceMs: Int
    func weight(at now: Int64) -> Float {
        guard now >= atNs else { return 0 }
        return clamp(Float(300_000_000 - (now - atNs)) / 160_000_000, 0, 1)
    }
}
