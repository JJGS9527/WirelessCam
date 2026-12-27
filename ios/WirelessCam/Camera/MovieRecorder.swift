import AVFoundation
import Foundation

func microseconds(_ time: CMTime) -> Int64 {
    CMTimeConvertScale(time, timescale: 1_000_000, method: .roundHalfAwayFromZero).value
}

final class MovieRecorder {
    let createdNs = hostNanoseconds()
    private let store: MediaStore
    private let temporary: URL
    private let writer: AVAssetWriter
    private let video: AVAssetWriterInput
    private let audio: AVAssetWriterInput?
    private let adaptor: AVAssetWriterInputPixelBufferAdaptor
    private var lastVideoTime: CMTime = .invalid
    private(set) var clock: RecordingClock
    private(set) var finishing = false

    var bytes: Int64 { MediaStore.size(of: temporary) }
    var receivedPicture: Bool { clock.firstPTS != nil }
    var hasMicrophone: Bool { audio != nil }

    init(store: MediaStore, settings s: Settings, angle: Int, input: CameraMode, microphone: Bool, device: String) throws {
        let slot = store.reserve(video: true)
        self.store = store
        temporary = slot.temp
        let timing = RecordingClock(name: slot.name, device: device, settings: s, angle: angle, input: input)
        clock = timing
        let geometry = timing.geometry
        do {
            let movie = try AVAssetWriter(outputURL: slot.temp, fileType: .mp4)
            let codec: AVVideoCodecType = s.codec == "hevc" ? .hevc : .h264
            let compression: [String: Any] = [
                AVVideoAverageBitRateKey: s.actualBitrate,
                AVVideoExpectedSourceFrameRateKey: s.fps,
                AVVideoMaxKeyFrameIntervalKey: s.fps,
                AVVideoAllowFrameReorderingKey: false
            ]
            let output: [String: Any] = [
                AVVideoCodecKey: codec, AVVideoWidthKey: geometry.width,
                AVVideoHeightKey: geometry.height, AVVideoCompressionPropertiesKey: compression
            ]
            guard movie.canApply(outputSettings: output, forMediaType: .video) else {
                throw CameraFault("record", "本机不支持此录像编码，请选择 H.264 或降低分辨率")
            }
            let picture = AVAssetWriterInput(mediaType: .video, outputSettings: output)
            picture.expectsMediaDataInRealTime = true
            let w = CGFloat(geometry.width), h = CGFloat(geometry.height)
            switch s.outputAngle(angle) {
            case 90: picture.transform = CGAffineTransform(a: 0, b: 1, c: -1, d: 0, tx: h, ty: 0)
            case 180: picture.transform = CGAffineTransform(a: -1, b: 0, c: 0, d: -1, tx: w, ty: h)
            case 270: picture.transform = CGAffineTransform(a: 0, b: -1, c: 1, d: 0, tx: 0, ty: w)
            default: break
            }
            let attributes: [String: Any] = [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
                kCVPixelBufferWidthKey as String: geometry.width,
                kCVPixelBufferHeightKey as String: geometry.height
            ]
            let pixels = AVAssetWriterInputPixelBufferAdaptor(assetWriterInput: picture,
                                                               sourcePixelBufferAttributes: attributes)
            guard movie.canAdd(picture) else { throw CameraFault("record", "无法创建视频轨道") }
            movie.add(picture)
            var sound: AVAssetWriterInput?
            if microphone {
                let aac: [String: Any] = [
                    AVFormatIDKey: kAudioFormatMPEG4AAC, AVSampleRateKey: 48_000,
                    AVNumberOfChannelsKey: 1, AVEncoderBitRateKey: 96_000
                ]
                if movie.canApply(outputSettings: aac, forMediaType: .audio) {
                    let track = AVAssetWriterInput(mediaType: .audio, outputSettings: aac)
                    track.expectsMediaDataInRealTime = true
                    if movie.canAdd(track) { movie.add(track); sound = track }
                }
            }
            guard movie.startWriting() else {
                throw movie.error ?? CameraFault("record", "无法开始录像，请检查存储空间")
            }
            writer = movie
            video = picture
            audio = sound
            adaptor = pixels
        } catch {
            store.cancel(slot.name, temp: slot.temp)
            throw error
        }
    }

    func drop() { if !finishing { clock.drop() } }

    func appendVideo(_ buffer: CVPixelBuffer, time: CMTime, hostNs: Int64) throws -> Message? {
        guard !finishing, time.isNumeric else { return nil }
        guard writer.status == .writing else { throw writer.error ?? CameraFault("record", "录像写入中断") }
        let pts = microseconds(time)
        guard video.isReadyForMoreMediaData, clock.acceptsVideo(pts),
              CVPixelBufferGetWidth(buffer) == clock.geometry.width,
              CVPixelBufferGetHeight(buffer) == clock.geometry.height else { clock.drop(); return nil }
        if !receivedPicture { writer.startSession(atSourceTime: time) }
        guard adaptor.append(buffer, withPresentationTime: time) else {
            throw writer.error ?? CameraFault("record", "写入视频帧失败")
        }
        lastVideoTime = time
        let wallMs = receivedPicture ? 0 : Int64(Date().timeIntervalSince1970 * 1000)
        return clock.video(pts, hostNs: hostNs, wallMs: wallMs)
    }

    func appendAudio(_ sample: CMSampleBuffer) throws {
        guard !finishing, receivedPicture, let audio, writer.status == .writing,
              audio.isReadyForMoreMediaData, CMSampleBufferDataIsReady(sample) else { return }
        let pts = CMSampleBufferGetPresentationTimeStamp(sample)
        guard pts.isNumeric, clock.acceptsAudio(microseconds(pts)) else { return }
        if audio.append(sample) { clock.audio(microseconds(pts)) }
        else if writer.status == .failed { throw writer.error ?? CameraFault("record", "音频写入失败") }
    }

    func finish(on queue: DispatchQueue, completion: @escaping (Result<Message, Error>) -> Void) {
        guard !finishing else { return }
        finishing = true
        guard receivedPicture, writer.status == .writing else {
            if writer.status == .writing { writer.cancelWriting() }
            store.cancel(clock.name, temp: temporary)
            let error = writer.error ?? CameraFault("record", "未收到可用的视频帧")
            queue.async { completion(.failure(error)) }
            return
        }
        let frame = CMTime(value: 1, timescale: CMTimeScale(clock.settings.fps))
        writer.endSession(atSourceTime: CMTimeAdd(lastVideoTime, frame))
        video.markAsFinished()
        audio?.markAsFinished()
        writer.finishWriting { [self] in
            let result: Result<Message, Error>
            if writer.status == .completed {
                result = Result { try store.publish(clock.name, temp: temporary, details: clock.finished) }
            } else {
                let error = writer.error ?? CameraFault("record", "无法完成录像文件")
                store.cancel(clock.name, temp: temporary)
                result = .failure(error)
            }
            queue.async { completion(result) }
        }
    }
}
