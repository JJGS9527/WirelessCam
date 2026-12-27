#if WCAM_TEST_DOUBLES
import Dispatch
#else
import AVFoundation
#endif
import Foundation

extension CameraEngine {
    var formatMessage: Message {
        let shape = (hardware?.settings ?? state.settings).codedSize(FrameRenderer.width, FrameRenderer.height)
        return ["type": "previewFormat", "codec": "h264", "width": shape.width,
                "height": shape.height, "rotation": orientation, "sourceRotation": sourceOrientation]
    }

    var welcomeState: Message {
        let recording = movie?.receivedPicture == true
        return [
            "settings": state.settings.json, "capabilities": state.profile.capabilities,
            "previewFormat": formatMessage, "recording": recording,
            "recordFile": recording ? (movie?.clock.name ?? "") : ""
        ]
    }

    func refreshFormat() {
        tracker.reset()
        cadence = PreviewCadence()
        encoder.close()
        server.previewFormat(formatMessage)
    }

    func publishSettings(capabilities: Bool) {
        guard let hardware else { return }
        state.profile = hardware.profile
        state.settings = hardware.settings
        var change: Message = ["settings": state.settings.json]
        if capabilities { change["capabilities"] = state.profile.capabilities }
        var event = change
        event["type"] = "settings"
        server.update(change, event: event)
        emit()
    }

    func command(_ message: Message) {
        queue.async { [self] in
            guard let camera = hardware, !stopping else { return }
            do {
                switch message["type"] as? String {
                case "getSettings": publishSettings(capabilities: true)
                case "set":
                    guard let patch = message["settings"] as? Message else { throw CameraFault("setting", "缺少参数") }
                    guard shot == nil else { throw CameraFault("busy", "正在保存照片") }
                    let before = camera.settings
                    let priorInput = camera.inputMode
                    try camera.configure(patch, busy: movie != nil)
                    let after = camera.settings
                    let format = before.video != after.video || before.mode != after.mode || priorInput != camera.inputMode
                    if !after.track { tracker.reset() }
                    if format || before.coded != after.coded { renderer?.reset() }
                    publishSettings(capabilities: format)
                    if format || before.rotation != after.rotation || before.flip != after.flip ||
                       before.frameMode != after.frameMode || before.frameFit != after.frameFit ||
                       before.frameRatio != after.frameRatio {
                        refreshFormat()
                    } else if before.beautyEnabled != after.beautyEnabled {
                        encoder.keyframe()
                    }
                case "switchCamera":
                    guard let front = message["front"] as? Bool else { throw CameraFault("setting", "缺少镜头方向") }
                    try switchCamera(front: front)
                case "tapFocus":
                    guard let x = message["x"] as? NSNumber, let y = message["y"] as? NSNumber else {
                        throw CameraFault("focus", "缺少对焦位置")
                    }
                    try camera.focus(x: x.doubleValue, y: y.doubleValue, angle: sourceOrientation)
                    publishSettings(capabilities: false)
                case "resetFocus":
                    try camera.configure(["focusMode": "continuous"], busy: movie != nil)
                    publishSettings(capabilities: false)
                case "recordStart": try record(camera)
                case "recordStop":
                    guard let movie else { throw CameraFault("record", "没有正在进行的录像") }
                    finish(movie)
                case "photo": try takePhoto(camera)
                default: throw CameraFault("command", "不支持的拍摄命令")
                }
            } catch {
                report(error)
                publishSettings(capabilities: true)
            }
        }
    }

    private func record(_ camera: CameraHardware) throws {
        guard movie == nil, shot == nil, !camera.settings.isPhoto else {
            throw CameraFault("busy", "请在录像模式下开始拍摄")
        }
        state.freeBytes = freeSpace()
        if state.freeBytes >= 0 && state.freeBytes < 256 * 1024 * 1024 {
            note("可用空间不足 256 MB，请先导出并清理素材")
            server.send(CameraFault("record", "暂时无法录像，请在 iPhone 上查看原因").event)
            return
        }
        guard ProcessInfo.processInfo.thermalState != .critical else {
            throw CameraFault("record", "设备过热，请冷却后再试")
        }
        let recorder = try MovieRecorder(store: server.store, settings: camera.settings, angle: sourceOrientation,
                                         input: camera.inputMode, microphone: camera.hasAudio, device: server.name)
        movie = recorder
        state.drops = 0
        if !recorder.hasMicrophone { note("手机麦克风未启用，录像将没有手机音轨") }
        emit()
    }

    func finish(_ recording: MovieRecorder) {
        guard recording === movie, !recording.finishing else { return }
        recording.finish(on: queue) { [weak self, weak recording] result in
            guard let self, let recording, recording === self.movie else { return }
            let old = self.sourceOrientation
            self.movie = nil
            self.state.drops = recording.clock.droppedFrames
            let idle: Message = ["recording": false, "recordFile": ""]
            switch result {
            case .success(let event):
                self.server.update(idle, event: event)
                let warning = event["sidecar"] == nil ? "，未能另存同步信息" : ""
                self.note("已保存 " + recording.clock.name + warning)
            case .failure(let error):
                self.server.update(idle)
                self.report(error, code: "record")
            }
            if self.hardware != nil, old != self.sourceOrientation { self.refreshFormat() }
            self.completeStopIfReady()
        }
        emit()
    }

    private func takePhoto(_ camera: CameraHardware) throws {
        guard shot == nil, movie == nil else { throw CameraFault("busy", "请等待本次拍摄结束") }
        guard camera.settings.fps <= 30 || camera.settings.isPhoto else {
            throw CameraFault("photo", "请切换到拍照模式或选择 30 帧及以下格式")
        }
        let picture = PhotoCapture(store: server.store, angle: sourceOrientation) { [weak self] result in
            self?.queue.async { [weak self] in
                guard let self else { return }
                self.shot = nil
                switch result {
                case .success(let event):
                    self.server.send(event)
                    self.note("已保存 " + (event["file"] as? String ?? "照片"))
                case .failure(let error): self.report(error, code: "photo")
                }
                self.completeStopIfReady()
            }
        }
        shot = picture
        do { try picture.take(camera); emit() }
        catch { shot = nil; throw error }
    }

    func freeSpace() -> Int64 {
        let attributes = try? FileManager.default.attributesOfFileSystem(forPath: NSHomeDirectory())
        return (attributes?[.systemFreeSize] as? NSNumber)?.int64Value ?? -1
    }
}
