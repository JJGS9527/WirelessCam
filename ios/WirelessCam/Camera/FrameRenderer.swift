import CoreVideo
import Foundation
import Metal

struct RenderedFrame {
    let preview: CVPixelBuffer?
    let originalSize: CVPixelBuffer?
    let landmarks: CVPixelBuffer?
}

/// One ordered Metal command buffer per delivered frame. When no image operation
/// is active the writer receives the original capture surface without a copy.
final class FrameRenderer {
    static let width = 1280
    static let height = 720
    private let cache: CVMetalTextureCache
    private let queue: MTLCommandQueue
    private let kernel: MTLComputePipelineState
    private var pools: [Int: CVPixelBufferPool] = [:]

    init() throws {
        guard let device = MTLCreateSystemDefaultDevice(), let q = device.makeCommandQueue(),
              let function = device.makeDefaultLibrary()?.makeFunction(name: "cameraFrame") else {
            throw CameraFault("metal", "无法初始化画面处理，请检查 Metal 支持")
        }
        var result: CVMetalTextureCache?
        guard CVMetalTextureCacheCreate(nil, nil, device, nil, &result) == kCVReturnSuccess,
              let cache = result else { throw CameraFault("metal", "纹理缓存创建失败") }
        self.cache = cache
        queue = q
        kernel = try device.makeComputePipelineState(function: function)
    }

    func reset() {
        pools.removeAll()
        CVMetalTextureCacheFlush(cache, 0)
    }

    private func buffer(_ w: Int, _ h: Int) throws -> CVPixelBuffer? {
        let key = w * 10000 + h
        if pools[key] == nil {
            let attributes: [String: Any] = [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
                kCVPixelBufferWidthKey as String: w, kCVPixelBufferHeightKey as String: h,
                kCVPixelBufferMetalCompatibilityKey as String: true,
                kCVPixelBufferIOSurfacePropertiesKey as String: [:] as [String: Any]
            ]
            var pool: CVPixelBufferPool?
            guard CVPixelBufferPoolCreate(nil, nil, attributes as CFDictionary, &pool) == kCVReturnSuccess,
                  let pool else { throw CameraFault("metal", "视频缓冲池创建失败") }
            pools[key] = pool
        }
        guard let pool = pools[key] else { return nil }
        let limit = [kCVPixelBufferPoolAllocationThresholdKey as String: w >= 3840 ? 5 : 9]
        var image: CVPixelBuffer?
        let result = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(nil, pool, limit as CFDictionary, &image)
        if result == kCVReturnWouldExceedAllocationThreshold { return nil }
        guard result == kCVReturnSuccess else { throw CameraFault("metal", "无法分配视频缓冲") }
        return image
    }

    private func texture(_ image: CVPixelBuffer, refs: inout [CVMetalTexture]) throws -> MTLTexture {
        var reference: CVMetalTexture?
        let result = CVMetalTextureCacheCreateTextureFromImage(nil, cache, image, nil, .bgra8Unorm,
                    CVPixelBufferGetWidth(image), CVPixelBufferGetHeight(image), 0, &reference)
        guard result == kCVReturnSuccess, let reference,
              let texture = CVMetalTextureGetTexture(reference) else {
            throw CameraFault("metal", "相机像素格式不支持 GPU 处理")
        }
        refs.append(reference)
        return texture
    }

    func render(_ image: CVPixelBuffer, settings s: Settings, angle: Int, face: FaceSample?,
                now: Int64, preview: Bool, recording: Bool, detect: Bool) throws -> RenderedFrame {
        let w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image)
        let weight: Float = s.track ? (face?.weight(at: now) ?? 0) : 0
        let live = s.codedSize(Self.width, Self.height)
        let full = VideoGeometry(s, source: angle, inputW: w, inputH: h)
        let process = s.skin || weight > 0 || s.flip != "none" || s.outputAngle(angle) != angle ||
                      w != full.width || h != full.height
        let equal = w == live.width && h == live.height
        if !process && (!preview || equal) && !detect {
            return RenderedFrame(preview: preview ? image : nil, originalSize: recording ? image : nil, landmarks: nil)
        }
        guard let commands = queue.makeCommandBuffer() else { throw CameraFault("metal", "GPU 队列创建失败") }
        var refs: [CVMetalTexture] = []
        let input = try texture(image, refs: &refs)
        var recordBuffer: CVPixelBuffer? = recording ? image : nil
        var small: CVPixelBuffer?
        var fullTexture: MTLTexture?
        // Vision must not hold on to a 4K capture surface while it runs. Never
        // detect on a previously warped image, which creates feedback jitter.
        var landmarks: CVPixelBuffer?
        if detect, let reduced = try buffer(640, 360) {
            let dest = try texture(reduced, refs: &refs)
            try compute(commands, input, dest, Settings(), 0, nil, 0)
            landmarks = reduced
        }
        if recording && process {
            recordBuffer = try buffer(full.width, full.height)
            if let recordBuffer {
                let dest = try texture(recordBuffer, refs: &refs)
                try compute(commands, input, dest, s, angle, face, weight)
                fullTexture = dest
            }
        }
        if preview {
            if equal && !process {
                small = image
            } else if let fullTexture, fullTexture.width == live.width && fullTexture.height == live.height {
                small = recordBuffer
            } else if let buf = try buffer(live.width, live.height) {
                let dest = try texture(buf, refs: &refs)
                if let fullTexture {
                    try compute(commands, fullTexture, dest, Settings(), 0, nil, 0)
                } else {
                    try compute(commands, input, dest, s, angle, face, weight)
                }
                small = buf
            }
        }
        withExtendedLifetime(refs) {
            commands.commit()
            commands.waitUntilCompleted()
        }
        guard commands.status == .completed else { throw CameraFault("metal", "GPU 未能完成画面处理") }
        return RenderedFrame(preview: small, originalSize: recordBuffer, landmarks: landmarks)
    }

    private func compute(_ commands: MTLCommandBuffer, _ input: MTLTexture, _ output: MTLTexture,
                         _ s: Settings, _ angle: Int, _ sample: FaceSample?, _ weight: Float) throws {
        guard let encoder = commands.makeComputeCommandEncoder() else { throw CameraFault("metal", "无法提交画面") }
        let flip = s.flipAxes(rotation: s.outputAngle(angle))
        let projection = s.projection(source: angle, inputW: input.width, inputH: input.height,
                                      outputW: output.width, outputH: output.height)
        typealias V = SIMD4<Float>
        var u = [V](repeating: .zero, count: 9)
        u[8] = V(Float(projection.sx), Float(projection.sy), Float(projection.turn), 0)
        u[0] = V(Float(input.width), Float(input.height), flip.x ? 1 : 0, flip.y ? 1 : 0)
        let skin: Float = s.skin ? 0.01 : 0
        u[1] = V(Float(s.beautySmooth) * skin, Float(s.beautyBright) * skin, Float(s.beautyRosy) * skin, weight)
        if weight > 0, let f = sample?.geometry {
            u[2] = V(Float(s.beautySlim), Float(s.beautyEyes), Float(s.beautyNose), Float(s.beautyChin)) * (weight * 0.01)
            u[3] = V(f.leftEye.x, f.leftEye.y, f.rightEye.x, f.rightEye.y)
            u[4] = V(f.leftJaw.x, f.leftJaw.y, f.rightJaw.x, f.rightJaw.y)
            u[5] = V(f.nose.x, f.nose.y, f.chin.x, f.chin.y)
            u[6] = V(f.across.x, f.across.y, f.mouth.x, f.mouth.y)
            u[7] = V(f.eyeSpan, f.width, f.chinGap, 0)
        }
        encoder.setComputePipelineState(kernel)
        encoder.setTexture(input, index: 0)
        encoder.setTexture(output, index: 1)
        u.withUnsafeBufferPointer { raw in
            encoder.setBytes(raw.baseAddress!, length: raw.count * MemoryLayout<V>.stride, index: 0)
        }
        let x = kernel.threadExecutionWidth
        let y = min(8, kernel.maxTotalThreadsPerThreadgroup / x)
        encoder.dispatchThreadgroups(MTLSize(width: (output.width+x-1)/x, height: (output.height+y-1)/y, depth: 1),
                                     threadsPerThreadgroup: MTLSize(width: x, height: y, depth: 1))
        encoder.endEncoding()
    }
}
