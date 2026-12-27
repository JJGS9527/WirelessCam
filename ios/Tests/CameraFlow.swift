import Dispatch
import Foundation

/// Execute the app's camera state machine without hardware. All transitions are
/// serialized on its real queue. Drain callbacks scheduled by the previous step.
enum CameraFlow {
    static func run() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(
            "ios-flow-" + UUID().uuidString)
        let server = try CameraServer(root)
        defer { try? FileManager.default.removeItem(at: root) }
        let engine = CameraEngine(server: server)
        let q = engine.queue
        func drain() {
            q.sync {}
            q.sync {}
            q.sync {}
        }
        func expect(_ check: @autoclosure () -> Bool, _ step: String, line: Int = #line) throws {
            if !q.sync(execute: { check() }) { throw CameraFault("test", "Failed \(step), line \(line)") }
        }
        func send(_ type: String, _ fields: Message = [:]) {
            var m = fields
            m["type"] = type
            engine.command(m)
            drain()
        }
        func frame(_ i: Int) {
            q.sync {
                let c = engine.hardware!
                let sample = CMSampleBuffer(image: Pixel(1920, 1080), time: CMTime(t: Int64(i) * 33_333_333))
                engine.captureOutput(c.video, didOutput: sample, from: AVCaptureConnection())
            }
        }
        func count(_ type: String) -> Int { server.events.filter { ($0["type"] as? String) == type }.count }
        engine.start(microphone: false)
        drain()
        try expect(engine.state.running && server.running, "foreground")
        server.onLink?(LinkState(connected: true, clientID: UUID()))
        drain()
        engine.setSpaceVisible(true)
        drain()
        try expect(engine.state.shareSpace, "grant space visibility")
        server.onLink?(LinkState(connected: true, clientID: UUID()))
        drain()
        try expect(!engine.state.shareSpace, "new peer did not inherit private info")
        send("set", ["settings": ["beautyEnabled": true, "beautyChin": -55]])
        send("switchCamera", ["front": true])
        try expect(engine.hardware?.front == true && !engine.state.profile.manualFocus, "front capabilities")
        send("recordStart")
        try expect(engine.movie != nil && count("recordStarted") == 0, "no start event before first picture")
        frame(1)
        frame(2)
        frame(3)
        frame(3)
        try expect(engine.movie?.clock.droppedFrames == 1, "duplicate frame dropped")
        try expect(
            count("recordStarted") == 1 && server.snap["recording"] as? Bool == true, "start exactly once")
        send("switchCamera", ["front": false])
        try expect(count("error") == 1 && engine.hardware?.front == true, "busy switch blocked")
        send("set", ["settings": ["beautyChin": 54]])
        try expect(engine.state.settings.beautyChin == 54, "live slider")
        engine.rotate(180)
        drain()
        try expect(engine.orientation == 90, "recording rotation held")
        server.onLink?(LinkState(connected: false))
        drain()
        frame(4)
        try expect(
            engine.movie?.clock.videoFrames == 4 && server.snap["recording"] as? Bool == true,
            "continue without peer")
        server.onLink?(LinkState(connected: true, clientID: UUID()))
        drain()
        try expect(
            engine.welcomeState["recording"] as? Bool == true && !engine.state.shareSpace,
            "reconnect while active")
        send("recordStop")
        try expect(
            engine.movie == nil && count("recordFinished") == 1 && engine.orientation == 180,
            "finalize at old rotation then update preview")
        send("photo")
        try expect(count("photoTaken") == 1 && engine.shot == nil, "photo completion")
        send("recordStart")
        send("recordStop")
        try expect(
            engine.movie == nil && count("recordFinished") == 1 && count("error") == 2, "no empty MP4 event")
        send("set", ["settings": ["frameRatio":"3:4", "frameFit":"fit"]])
        try expect(engine.formatMessage["width"] as? Int == 960 && engine.orientation == 90, "3:4 format")
        send("recordStart")
        frame(5)
        engine.rotate(90)
        drain()
        try expect(engine.sourceOrientation == 180 && engine.orientation == 90, "source pose lock")
        send("set", ["settings": ["frameRatio":"1:1"]])
        try expect(engine.state.settings.frameRatio == "3:4" && count("error") == 3, "ratio lock")
        frame(6)
        let completed = DispatchSemaphore(value: 0)
        engine.stop { completed.signal() }
        if completed.wait(timeout: .now() + 3) != .success {
            throw CameraFault("test", "background finish timeout")
        }
        drain()
        try expect(
            engine.movie == nil && !server.running && count("recordFinished") == 2, "background completion")
        print("PASS CameraEngine, CameraFrames and CameraCommands with test peripherals")
        print(
            "PASS client handoff, arming, busy switch, tuning, rotation lock, offline capture, reconnect and finalization"
        )
    }
}
