import Foundation
import VideoToolbox

/// VideoToolbox owns the compressed output until its callback returns. Convert it
/// here, then hand a small immutable packet to the network queue.
final class PreviewEncoder {
    private let capture: DispatchQueue
    private var session: VTCompressionSession?
    private var forceKey = true
    private var generation = 0
    private var pending = 0
    private var retryAfter: Int64 = 0
    var onPacket: ((PreviewPacket) -> Void)?
    var onFailure: ((CameraFault) -> Void)?

    init(capture: DispatchQueue) { self.capture = capture }
    deinit { if let session { VTCompressionSessionInvalidate(session) } }

    func close() {
        generation += 1
        if let session { VTCompressionSessionInvalidate(session) }
        session = nil
        forceKey = true
        retryAfter = 0
        pending = 0
    }

    func keyframe() { forceKey = true }

    private func makeSession(for image: CVPixelBuffer) throws -> VTCompressionSession {
        var result: VTCompressionSession?
        let attributes: [String: Any] = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
            kCVPixelBufferIOSurfacePropertiesKey as String: [:] as [String: Any]
        ]
        let rc = VTCompressionSessionCreate(allocator: nil, width: Int32(CVPixelBufferGetWidth(image)),
                    height: Int32(CVPixelBufferGetHeight(image)), codecType: kCMVideoCodecType_H264,
                    encoderSpecification: nil, imageBufferAttributes: attributes as CFDictionary,
                    compressedDataAllocator: nil, outputCallback: nil, refcon: nil, compressionSessionOut: &result)
        guard rc == noErr, let result else { throw CameraFault("preview", "无法初始化 H.264 预览编码器") }
        let properties: [String: Any] = [
            kVTCompressionPropertyKey_RealTime as String: true,
            kVTCompressionPropertyKey_AllowFrameReordering as String: false,
            kVTCompressionPropertyKey_ProfileLevel as String: kVTProfileLevel_H264_Main_AutoLevel,
            kVTCompressionPropertyKey_AverageBitRate as String: 2_500_000,
            kVTCompressionPropertyKey_ExpectedFrameRate as String: 30,
            kVTCompressionPropertyKey_MaxKeyFrameInterval as String: 30
        ]
        guard VTSessionSetProperties(result, propertyDictionary: properties as CFDictionary) == noErr,
              VTCompressionSessionPrepareToEncodeFrames(result) == noErr else {
            VTCompressionSessionInvalidate(result)
            throw CameraFault("preview", "设备暂时无法配置 H.264 实时预览")
        }
        return result
    }

    private func failure() {
        close()
        retryAfter = hostNanoseconds() + 2_000_000_000
        onFailure?(CameraFault("preview", "预览编码中断，正在重试"))
    }

    func encode(_ image: CVPixelBuffer, ptsNs: Int64) {
        guard pending < 3, hostNanoseconds() >= retryAfter else { return }
        if session == nil {
            do { session = try makeSession(for: image) }
            catch {
                retryAfter = hostNanoseconds() + 2_000_000_000
                onFailure?(CameraFault("preview", error.localizedDescription))
                return
            }
        }
        guard let session else { return }
        let epoch = generation
        let options = forceKey ? [kVTEncodeFrameOptionKey_ForceKeyFrame as String: true] as CFDictionary : nil
        forceKey = false
        pending += 1
        let status = VTCompressionSessionEncodeFrame(session, imageBuffer: image,
            presentationTimeStamp: CMTime(value: ptsNs, timescale: 1_000_000_000),
            duration: CMTime(value: 1, timescale: 30), frameProperties: options,
            infoFlagsOut: nil) { [weak self] result, flags, sample in
                guard let self else { return }
                let packet = sample.flatMap { Self.packet($0, ptsUs: ptsNs / 1000) }
                self.capture.async {
                    guard epoch == self.generation else { return }
                    self.pending = max(0, self.pending - 1)
                    if result != noErr { self.failure() }
                    else if let packet { self.onPacket?(packet) }
                    else if !flags.contains(.frameDropped) { self.forceKey = true }
                }
            }
        if status != noErr { failure() }
    }

    private static func packet(_ sample: CMSampleBuffer, ptsUs: Int64) -> PreviewPacket? {
        guard CMSampleBufferDataIsReady(sample),
              let block = CMSampleBufferGetDataBuffer(sample),
              let format = CMSampleBufferGetFormatDescription(sample) else { return nil }
        let attachments = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false)
                          as? [[String: Any]]
        let key = (attachments?.first?[kCMSampleAttachmentKey_NotSync as String] as? Bool) != true
        var count = 0
        var length: Int32 = 0
        guard CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, parameterSetIndex: 0,
              parameterSetPointerOut: nil, parameterSetSizeOut: nil, parameterSetCountOut: &count,
              nalUnitHeaderLengthOut: &length) == noErr else { return nil }
        var headers = [Data]()
        if key {
            guard count >= 2 else { return nil }
            for i in 0..<count {
                var p: UnsafePointer<UInt8>?
                var size = 0
                guard CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, parameterSetIndex: i,
                      parameterSetPointerOut: &p, parameterSetSizeOut: &size, parameterSetCountOut: nil,
                      nalUnitHeaderLengthOut: nil) == noErr, let p, size > 0 else { return nil }
                headers.append(Data(bytes: p, count: size))
            }
        }
        let n = CMBlockBufferGetDataLength(block)
        guard n > 0, n <= 8 * 1024 * 1024 else { return nil }
        var avcc = Data(count: n)
        let copied = avcc.withUnsafeMutableBytes { (bytes: UnsafeMutableRawBufferPointer) in
            CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: n, destination: bytes.baseAddress!)
        }
        guard copied == noErr, let data = AnnexB.convert(avcc, lengthSize: Int(length), headers: headers) else { return nil }
        return PreviewPacket(ptsUs: ptsUs, key: key, data: data)
    }
}
