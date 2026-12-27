#if WCAM_TEST_DOUBLES
import Dispatch
#else
import AVFoundation
#endif
import Foundation

extension CameraEngine: AVCaptureVideoDataOutputSampleBufferDelegate, AVCaptureAudioDataOutputSampleBufferDelegate {
    func captureOutput(_ output: AVCaptureOutput, didDrop sampleBuffer: CMSampleBuffer,
                       from connection: AVCaptureConnection) {
        guard output === hardware?.video else { return }
        movie?.drop()
    }

    func captureOutput(_ output: AVCaptureOutput, didOutput sample: CMSampleBuffer,
                       from connection: AVCaptureConnection) {
        guard let camera = hardware, !stopping else { return }
        if output === camera.audio {
            do { try movie?.appendAudio(sample) }
            catch { if let movie { finish(movie) } }
            return
        }
        guard output === camera.video, let renderer,
              let image = CMSampleBufferGetImageBuffer(sample) else { return }
        let pts = CMSampleBufferGetPresentationTimeStamp(sample)
        guard pts.isNumeric else { return }
        let s = camera.settings
        // During an active-format change old frames may already be in the callback queue.
        guard CVPixelBufferGetWidth(image) == camera.inputMode.width,
              CVPixelBufferGetHeight(image) == camera.inputMode.height else { return }
        let now = hostNanoseconds()
        lastPictureNs = now
        frames += 1
        let time = camera.hostTime(pts)
        let angle = sourceOrientation
        let preview = cadence.take(time)
        let recording = movie?.finishing == false
        let detect = preview && s.track && tracker.needsFrame(angle: angle, at: now)
        if !preview && !recording { return }
        let frame: RenderedFrame
        do {
            frame = try renderer.render(image, settings: s, angle: angle, face: tracker.latest, now: now,
                                        preview: preview, recording: recording, detect: detect)
        } catch {
            // Never silently splice unfiltered frames into a take.
            queue.async { [weak self, weak camera] in
                guard let self, let camera, self.hardware === camera else { return }
                self.interrupt("画面处理失败，已停止采集。请重新启动相机")
            }
            return
        }
        if let reduced = frame.landmarks {
            tracker.sample(reduced, size: Pixel(Float(camera.inputMode.width), Float(camera.inputMode.height)), angle: angle, at: now)
        }
        if recording, let take = movie {
            if let pixels = frame.originalSize {
                do {
                    if let start = try take.appendVideo(pixels, time: pts, hostNs: time) {
                        server.update(["recording": true, "recordFile": take.clock.name], event: start)
                        emit()
                    }
                } catch { finish(take) }
            } else { take.drop() }
        }
        if let small = frame.preview {
            onImage?(small, orientation)
            if state.link.connected { encoder.encode(small, ptsNs: time) }
        }
    }

    func tick() {
        guard let camera = hardware, !stopping else { return }
        let now = hostNanoseconds()
        if now - lastPictureNs > 8_000_000_000 {
            interrupt("相机长时间没有输出画面，请重新启动")
            return
        }
        if let movie, !movie.receivedPicture, !movie.finishing, now - movie.createdNs > 4_000_000_000 {
            finish(movie)
        }
        if now > noticeUntil { state.notice = "" }
        if now - lastFrames >= 1_000_000_000 {
            state.fps = Int((Double(frames) * 1_000_000_000 / Double(now - lastFrames)).rounded())
            frames = 0
            lastFrames = now
        }
        let stats = tracker.status(at: now, enabled: state.settings.track)
        state.face = stats.0
        state.inferenceMs = stats.1
        if let movie { state.drops = movie.clock.droppedFrames }
        if state.link.connected {
            var status = camera.telemetry
            status["type"] = "status"
            status["fps"] = state.fps
            status["rotation"] = orientation
            status["sourceRotation"] = sourceOrientation
            if let geometry = recordingGeometry {
                status.merge(geometry.fields) { _, next in next }
            }
            status["faceStatus"] = state.face
            status["faceInferenceMs"] = state.inferenceMs
            status["recording"] = movie?.receivedPicture == true
            if let movie, movie.receivedPicture {
                status["recordUs"] = movie.clock.durationUs
                status["recordBytes"] = movie.bytes
                status["recordFile"] = movie.clock.name
                status["droppedFrames"] = state.drops
            }
            server.send(status)
        }
        if now - lastDevice >= 2_000_000_000 {
            lastDevice = now
            state.freeBytes = freeSpace()
            let thermal = ProcessInfo.processInfo.thermalState
            if let movie, !movie.finishing,
               (state.freeBytes >= 0 && state.freeBytes < 128 * 1024 * 1024) || thermal == .critical {
                finish(movie)
                note(thermal == .critical ? "设备温度过高，正在结束录像" : "存储空间不足，正在结束录像")
            }
            if state.link.connected {
                let event: Message = [
                    "type": "device", "battery": battery, "charging": charging,
                    "thermal": thermal.rawValue, "ip": state.link.address,
                    "freeBytes": state.shareSpace ? state.freeBytes : Int64(-1)
                ]
                server.sendDevice(event, clientID: state.link.clientID)
            }
        }
        emit()
    }
}
