import AVFoundation
import SwiftUI
import UIKit

/// A single pending surface is enough for a live viewfinder. Keep the capture
/// queue independent from animation, menu tracking and sheet presentations.
final class MonitorFeed {
    private let lock = NSLock()
    private var frame: CVPixelBuffer?
    private var angle = 0
    private var scheduled = false
    @MainActor weak var screen: MonitorView?

    func accept(_ buffer: CVPixelBuffer?, _ rotation: Int) {
        lock.lock()
        frame = buffer
        angle = rotation
        let needed = !scheduled
        scheduled = true
        lock.unlock()
        if needed { DispatchQueue.main.async { [weak self] in self?.display() } }
    }

    @MainActor private func display() {
        lock.lock()
        let picture = frame, rotation = angle
        frame = nil
        scheduled = false
        lock.unlock()
        screen?.display(picture, angle: rotation)
    }
}

final class MonitorView: UIView {
    private let displayLayer = AVSampleBufferDisplayLayer()
    private var angle = 0

    override init(frame: CGRect) {
        super.init(frame: frame)
        clipsToBounds = true
        backgroundColor = .black
        displayLayer.videoGravity = .resizeAspect
        layer.addSublayer(displayLayer)
    }
    required init?(coder: NSCoder) { nil }

    override func layoutSubviews() {
        super.layoutSubviews()
        let turned = angle == 90 || angle == 270
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        displayLayer.bounds = CGRect(x: 0, y: 0, width: turned ? bounds.height : bounds.width,
                                     height: turned ? bounds.width : bounds.height)
        displayLayer.position = CGPoint(x: bounds.midX, y: bounds.midY)
        displayLayer.setAffineTransform(CGAffineTransform(rotationAngle: CGFloat(angle) * .pi / 180))
        CATransaction.commit()
    }

    func display(_ image: CVPixelBuffer?, angle: Int) {
        guard let image else { displayLayer.flushAndRemoveImage(); return }
        if angle != self.angle { self.angle = angle; setNeedsLayout() }
        if displayLayer.status == .failed { displayLayer.flush() }
        guard displayLayer.isReadyForMoreMediaData else { return }
        var format: CMVideoFormatDescription?
        guard CMVideoFormatDescriptionCreateForImageBuffer(allocator: nil, imageBuffer: image,
              formatDescriptionOut: &format) == noErr, let format else { return }
        var time = CMSampleTimingInfo(duration: .invalid, presentationTimeStamp: CMClockGetTime(CMClockGetHostTimeClock()),
                                      decodeTimeStamp: .invalid)
        var sample: CMSampleBuffer?
        guard CMSampleBufferCreateReadyWithImageBuffer(allocator: nil, imageBuffer: image, formatDescription: format,
              sampleTiming: &time, sampleBufferOut: &sample) == noErr, let sample else { return }
        if let list = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: true),
           CFArrayGetCount(list) > 0 {
            let first = unsafeBitCast(CFArrayGetValueAtIndex(list, 0), to: CFMutableDictionary.self)
            let yes: CFBoolean = kCFBooleanTrue
            CFDictionarySetValue(first, Unmanaged.passUnretained(kCMSampleAttachmentKey_DisplayImmediately).toOpaque(),
                                  Unmanaged.passUnretained(yes).toOpaque())
        }
        displayLayer.enqueue(sample)
    }
}

struct Monitor: UIViewRepresentable {
    let feed: MonitorFeed
    func makeUIView(context: Context) -> MonitorView {
        let view = MonitorView(frame: .zero)
        feed.screen = view
        return view
    }
    func updateUIView(_ uiView: MonitorView, context: Context) { feed.screen = uiView }
}
