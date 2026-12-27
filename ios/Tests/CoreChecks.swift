import Foundation

private func expect(_ ok: @autoclosure () throws -> Bool, _ name: String, line: Int = #line) throws {
    if try !ok() { throw CameraFault("test", "FAIL \(line) \(name)") }
}

private func refused(_ code: String, _ work: () throws -> Void, line: Int = #line) throws {
    do { try work() } catch let error as CameraFault where error.code == code { return }
    throw CameraFault("test", "FAIL \(line) expected \(code)")
}

func testProfile() -> CameraProfile {
    var p = CameraProfile(modes: [
        CameraMode(width: 1920, height: 1080, fps: 30, codec: "h264"),
        CameraMode(width: 1920, height: 1080, fps: 60, codec: "h264"),
        CameraMode(width: 3840, height: 2160, fps: 30, codec: "h264")])
    p.manualFocus = true
    p.tapFocus = true
    p.manualExposure = true
    p.manualWB = true
    p.beauty = true
    p.torch = true
    p.maxZoom = 4.0
    return p
}

@main
enum CoreChecks {
    static func main() throws {
        if CommandLine.arguments.contains("--frames") { try runFrames(); return }
        if CommandLine.arguments.contains("--bridge") { try runBridge(); return }
        try frames()
        try pairing()
        try configuration()
        try recording()
        try geometry()
        try transfers()
        #if WCAM_TEST_DOUBLES
        try CameraFlow.run()
        #endif
        print("PASS all WirelessCam Swift core checks")
    }

    static func frames() throws {
        let a = try Wire.json(["type": "set", "settings": ["device": "无线相机 🎥"]])
        let b = try Wire.json(["type": "recordStop"])
        let wire = a + b
        for split in 0...wire.count {
            var parser = CommandBuffer()
            let first = try parser.consume(wire.prefix(split))
            let all = first + (try parser.consume(wire.suffix(wire.count - split)))
            try expect(all.count == 2 && all[1]["type"] as? String == "recordStop", "fragmented TCP")
        }
        var one = CommandBuffer(), count = 0
        for byte in wire { count += try one.consume(Data([byte])).count }
        try expect(count == 2, "one byte reads")
        for bad: [UInt8] in [[0,0,0,0,1], [0,0,0,2,2], [0xff,0xff,0xff,0xff,1]] {
            var parser = CommandBuffer()
            try refused("protocol") { _ = try parser.consume(Data(bad)) }
        }
        let expected = Data([0,0,0,1,0x67,0,0,0,1,0x68,0,0,0,1,0x65,0x11,0,0,0,1,0x06])
        let avcc = Data([0,0,0,2,0x65,0x11,0,0,0,1,0x06])
        try expect(AnnexB.convert(avcc, lengthSize: 4, headers: [Data([0x67]), Data([0x68])]) == expected, "SPS PPS IDR")
        try expect(AnnexB.convert(avcc.dropLast(), lengthSize: 4, headers: []) == nil, "broken NAL")
        try expect(AnnexB.convert(Data([0,0]), lengthSize: 2, headers: []) == nil, "zero NAL")
        let idr = PreviewPacket(ptsUs: 0x0102, key: true, data: expected)
        let delta = PreviewPacket(ptsUs: 0x0103, key: false, data: Data([5]))
        let frame = Wire.video(idr)
        try expect(frame.prefix(14) == Data([0,0,0,UInt8(10+expected.count),2,1,0,0,0,0,0,0,1,2]), "frame header")
        var out = Outbox()
        try expect(!out.picture(delta) && out.next() == nil, "discard unsynchronized picture")
        try expect(!out.picture(idr), "keyframe")
        try out.command(["type": "recordStarted"])
        try expect(out.next()?[4] == 1 && out.next() == frame, "control priority")
        for _ in 0..<5 { _ = out.picture(delta) }
        try expect(out.picture(delta) && out.needsKey && out.next() == nil, "lag recovery")
        try expect(!out.picture(idr) && !out.needsKey && out.next() == frame, "keyframe recovery")
        print("PASS fragmented commands, AVCC to Annex B, keyframes and control priority")
    }

    static func pairing() throws {
        var pair = Pairing()
        let code = pair.pin
        try expect(code.count == 6, "6 digit PIN")
        let bad = ["type": "hello", "pin": code == "123456" ? "555555" : "123456"]
        try refused("pin_required") { _ = try pair.authorize(["type": "hello"], now: 0) }
        for _ in 0..<4 { try refused("auth") { _ = try pair.authorize(bad, now: 1) } }
        try refused("too_many") { _ = try pair.authorize(bad, now: 1) }
        let good = ["type": "hello", "pin": code]
        try refused("too_many") { _ = try pair.authorize(good, now: 10) }
        let token = try pair.authorize(good, now: 60_000_000_002)
        try expect(token.count == 64 && token.allSatisfy(\.isHexDigit), "token length")
        var restored = Pairing(tokens: pair.tokens)
        let retry = ["type": "hello", "token": token]
        try expect(try restored.authorize(retry, now: 0) == token, "token reconnect")
        restored = Pairing()
        try refused("pin_required") { _ = try restored.authorize(retry, now: 1) }
        print("PASS pairing, cooldown, token reconnect and revocation")
    }

    static func configuration() throws {
        let p = testProfile()
        let modes = p.capabilities["videoOptions"] as? [Message]
        try expect(p.capabilities["canPhotoDuringRecording"] as? Bool == false &&
                   p.capabilities["maxVideoPhotoFps"] as? Int == 30, "photo restrictions")
        try expect(modes?.count == 2 && modes?.first?["fps"] as? [Int] == [30,60], "modes")
        var s = try Settings().changing(["beautyEnabled": true, "beautySlim": 11, "beautyEyes": 22,
                                        "beautyNose": 33, "beautyChin": -44, "zoom": 55, "focusDistance": 8,
                                        "rotation": 90, "flip": "horizontal"], profile: p, busy: false)
        try expect(s.active && s.skin && s.track && s.beautyChin == -44 && s.beautyEyes == 22, "beauty")
        try expect(s.zoom == 4 && s.focusDistance == 1, "hardware limits")
        let point = s.focusPoint(x: 0.25, y: 0.375, angle: 90)
        try expect(point?.0 == 0.25 && point?.1 == 0.625, "portrait focus")
        try refused("busy") { _ = try s.changing(["flip": "none"], profile: p, busy: true) }
        try refused("busy") { _ = try s.changing(["beautyEnabled": false], profile: p, busy: true) }
        try refused("format") { _ = try s.changing(["fps": 120], profile: p, busy: false) }
        try refused("setting") { _ = try s.changing(["zoom": "not a number"], profile: p, busy: false) }
        s = try s.changing(["beautySlim": 300,"beautyChin": -190,"beautyNose": -3], profile: p, busy: true)
        try expect(s.beautySlim == 100 && s.beautyNose == 0 && s.beautyEyes == 22 && s.beautyChin == -100, "independent strength")
        s = try s.changing(["mode": "photo", "fps": 60, "shutterNs": 33_333_333], profile: p, busy: false)
        try expect(!s.track && !s.skin && s.shutterNs == 16_666_666, "photo bypass and frame timing")
        let fixed = CameraProfile(modes: p.modes)
        try refused("focus") { _ = try s.changing(["focusMode": "manual"], profile: fixed, busy: false) }
        try refused("exposure") { _ = try s.changing(["exposureMode": "manual"], profile: fixed, busy: false) }
        try refused("whiteBalance") { _ = try s.changing(["wbMode": "manual"], profile: fixed, busy: false) }
        try expect(p.capabilities["frameRatios"] as? [String] == Settings.ratios, "ratio capability")
        let ratios = ["16:9":(1920,1080), "9:16":(1080,1920), "1:1":(1080,1080), "4:3":(1440,1080), "3:4":(1080,1440)]
        for (ratio, display) in ratios {
            for source in [0,90,180,270] {
                for fit in ["fit", "fill"] {
                    let framed = try Settings().changing(["frameRatio": ratio, "frameFit": fit, "zoom": 1.013],
                                                            profile: p, busy: false)
                    try expect(framed.zoom == 1.01, "zoom rounding")
                    let w = framed.coded.width, h = framed.coded.height
                    let rotation = framed.outputAngle(source)
                    try expect((rotation == 90 ? (h,w) : (w,h)) == display, "display size")
                    #if WCAM_TEST_DOUBLES
                    var view = CameraSnapshot()
                    view.settings = framed
                    view.angle = rotation
                    try expect(abs(view.previewAspect - Double(display.0) / Double(display.1)) < 1e-8,
                               "viewfinder size and tap area")
                    #endif
                    let input = framed.captureMode(in: p.modes)
                    let clock = RecordingClock(name: "a.mp4", device: "test", settings: framed, angle: source, input: input)
                    try expect(clock.angle == rotation && clock.sourceAngle == source &&
                               clock.finished["width"] as? Int == w && clock.finished["height"] as? Int == h,
                               "locked MP4 coordinates")
                    for mode in [input,framed.video] {
                        let g = VideoGeometry(framed, source: source, inputW: mode.width, inputH: mode.height)
                        let sw = source % 180 == 0 ? mode.width : mode.height
                        let sh = source % 180 == 0 ? mode.height : mode.width
                        let dw = rotation % 180 == 0 ? g.width : g.height
                        let dh = rotation % 180 == 0 ? g.height : g.width
                        try expect(dw * display.1 == dh * display.0 && g.width % 2 == 0 && g.height % 2 == 0,
                                   "even pixel grid and exact framing")
                        try expect(fit == "fit" ? (dw <= sw || dh <= sh) : (dw <= sw && dh <= sh), "no enlargement")
                        try expect(g.fields["recordWidth"] as? Int == dw && g.fields["recordHeight"] as? Int == dh,
                                   "actual dimensions in display order")
                        if fit == "fill" && (rotation-source) % 180 != 0 && mode.height == 1080 && display.0 == 1920 {
                            try expect(dw == 1056 && dh == 594, "reverse HD without a larger input")
                        }
                    }
                    let canvas = framed.photoCanvas(width: source % 180 == 0 ? 4032 : 2268,
                                                    height: source % 180 == 0 ? 2268 : 4032)
                    try expect(canvas.width * display.1 == canvas.height * display.0, "JPEG aspect")
                    let middle = framed.focusPoint(x: 0.5, y: 0.5, angle: source)
                    try expect(middle?.0 == 0.5 && middle?.1 == 0.5, "focus center")
                    let projection = framed.projection(source: source, inputW: 1920, inputH: 1080,
                                                       outputW: w, outputH: h)
                    let boundary = framed.focusPoint(x: 0.001, y: 0.001, angle: source)
                    let matte = projection.sx < 0.99 || projection.sy < 0.99
                    try expect((boundary == nil) == matte, "exclude matte")
                    try refused("busy") { _ = try framed.changing(["frameRatio":"native"], profile:p, busy:true) }
                }
            }
        }
        try refused("setting") { _ = try Settings().changing(["frameRatio":"stretch"], profile:p, busy:false) }
        let ultra = try Settings().changing(["videoWidth":3840,"videoHeight":2160,"frameRatio":"16:9"],
                                            profile:p, busy:false)
        let reverse = RecordingClock(name: "b.mp4", device:"test", settings:ultra, angle:90)
        try expect(reverse.geometry.width == 2144 && reverse.geometry.height == 1206 &&
                   reverse.finished["sampleWidth"] as? Int == 2160 && reverse.finished["sampleHeight"] as? Int == 1215,
                   "reverse 4K fits inside the real 2160x1215 sample")
        let fast = try Settings().changing(["fps":60,"frameRatio":"16:9"], profile:p, busy:false)
        try expect(fast.captureMode(in:p.modes) == fast.video, "never trade fps silently for a larger mode")
        print("PASS five ratios, opposite-axis framing, zoom, black margins, JPEG and MP4 dimensions")
        print("PASS lens limits, rotation, busy recording and independent facial controls")
    }

    static func recording() throws {
        var s = Settings()
        s.fps = 60
        var item = RecordingClock(name: "test.mp4", device: "test", settings: s, angle: 90)
        let base: Int64 = 10_000_000_000
        var cadence = PreviewCadence(), previewCount = 0, startCount = 0
        item.audio(base / 1000 - 1)
        for frame: Int64 in 0..<600 {
            let elapsed = (frame * 1_000_000_000) / 60
            let time = base + elapsed
            if cadence.take(time) { previewCount += 1 }
            if let event = item.video(time / 1000, hostNs: time + 99_000, wallMs: 500) {
                startCount += 1
                try expect(event["t0MonoNs"] as? Int64 == base + 99_000, "host origin")
                try expect(event["rotation"] as? Int == 90, "orientation lock")
            }
            if frame == 0 {
                item.audio(base / 1000 - 1)
                item.audio(base / 1000 + 3500)
                item.audio(base / 1000 + 3500)
            }
        }
        item.drop()
        try expect(startCount == 1 && previewCount == 300 && item.videoFrames == 600, "60/30 fps cadence")
        try expect(item.firstAudioUs == 3500 && item.audioFrames == 1, "trim early and repeated audio")
        try expect(abs(item.durationUs - 10_000_000) <= 1 && item.droppedFrames == 1, "MP4 duration")
        try expect(item.finished["phoneAudio"] as? Bool == true && item.finished["t0MonoNs"] as? Int64 == base + 99_000,
                   "same timestamp after finalization")
        var silent = RecordingClock(name: "silent.mp4", device: "test", settings: s, angle: 0)
        _ = silent.video(100, hostNs: 500_000, wallMs: 80)
        _ = silent.video(100, hostNs: 550_000, wallMs: 90)
        try expect(silent.finished["phoneAudio"] as? Bool == false && silent.videoFrames == 1, "silent take")
        print("PASS 60/30 fps pacing, first frame, synchronized audio, duplicates and silent MP4 metadata")
    }

    static func geometry() throws {
        func ring(_ x: Float, _ y: Float) -> [Pixel] {
            [Pixel(x-0.02,y), Pixel(x,y-0.01), Pixel(x+0.02,y), Pixel(x,y+0.01)]
        }
        let a = ring(0.4,0.4), b = ring(0.6,0.4)
        let contour = [Pixel(0.26,0.37), Pixel(0.28,0.5), Pixel(0.3,0.58), Pixel(0.35,0.66),
                       Pixel(0.5,0.72), Pixel(0.65,0.66), Pixel(0.7,0.58), Pixel(0.72,0.5), Pixel(0.74,0.37)]
        for angle in [0,90,180,270] {
            let face = FaceGeometry.measure(eyes: [b,a], contour: contour, nose: ring(0.5,0.5),
                                            lips: ring(0.5,0.60), size: Pixel(1000,1000), angle: angle)
            guard let f = face else { throw CameraFault("test","geometry \(angle)") }
            try expect(abs(f.eyeSpan-200) < 0.01 && abs(f.chinGap-120) < 0.01, "upright geometry")
            let sample = FaceSample(geometry: f, atNs: 1, inferenceMs: 20)
            try expect(sample.weight(at: 80_000_001) == 1 && sample.weight(at: 220_000_001) == 0.5 &&
                       sample.weight(at: 310_000_001) == 0, "lost track fade")
        }
        try expect(FaceGeometry.measure(eyes: [a,b], contour: [], nose: [], lips: [],
                                        size: Pixel(1080,1920), angle: 90) == nil, "absent landmarks")
        print("PASS synthetic landmark geometry in four orientations and lost-track fade")
    }

    static func transfers() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("wcam-test-" + UUID().uuidString)
        let store = try MediaStore(at: root)
        defer { try? FileManager.default.removeItem(at: root) }
        func request(_ path: String, method: String = "GET", range: String = "", auth: Bool = true) throws -> FileResponse {
            let r = range.isEmpty ? "" : "Range: bytes=\(range)\r\n"
            let text = "\(method) \(path) HTTP/1.1\r\nHost: test\r\nX-WCam-Token: token\r\n\(r)\r\n"
            let request = try FileRequest(Data(text.utf8))
            return try store.respond(to: request, authorized: auth && request.token == "token")
        }
        let t = Date(timeIntervalSince1970: 1_798_181_412)
        let item = store.reserve(video: true, now: t), duplicate = store.reserve(video: true, now: t)
        try expect(item.name != duplicate.name, "no overwrite")
        store.cancel(duplicate.name, temp: duplicate.temp)
        let path = "/files/" + item.name
        try expect(try request(path).status == 409, "recording in progress")
        try expect(try request(path, auth: false).status == 403, "authorization")
        try Data("0123456789".utf8).write(to: item.temp)
        let msg = try store.publish(item.name, temp: item.temp, details: ["durationUs": 1_000_000])
        try expect(msg["bytes"] as? Int64 == 10 && msg["sidecar"] as? String == MediaStore.sidecar(item.name), "metadata")
        let head = try request(path, method: "HEAD")
        try expect(head.length == 10 && head.data == nil && head.file == nil, "HEAD")
        let part = try request(path, range: "3-6")
        defer { try? part.file?.close() }
        try expect(part.status == 206 && part.contentRange == "bytes 3-6/10" && part.length == 4, "206")
        try expect(try part.file?.read(upToCount: 4) == Data("3456".utf8), "seek")
        try part.file?.close()
        try expect(try request(path, method: "HEAD", range: "-3").contentRange == "bytes 7-9/10", "suffix")
        try expect(try request(path, method: "HEAD", range: "6-").length == 4, "resume")
        try expect(try request(path, range: "10-").status == 416, "unsatisfiable range")
        try expect(try request(path, range: "0-1,3-4").status == 416, "multiple ranges")
        try expect(try request("/files/%2E%2E%2Fprivate.mp4").status == 404, "no traversal")
        try expect(try request(path + "%0a").status == 404, "no trailing line feed")
        let listing = try request("/files")
        let decoded = try JSONSerialization.jsonObject(with: listing.data ?? Data()) as? Message
        try expect((decoded?["files"] as? [Message])?.count == 2, "listing")
        let local = try store.localMedia()
        try expect(local.count == 1 && local[0].video && local[0].bytes == 10, "no private files in library")
        try refused("file") { try store.removeLocal("../private") }
        let photo = store.reserve(video: false)
        try Data([1, 2, 3]).write(to: photo.temp)
        _ = try store.publish(photo.name, temp: photo.temp, details: [:])
        try expect(try store.localMedia().count == 2, "photo library")
        try store.removeLocal(photo.name)
        try expect(try store.localMedia().count == 1, "local deletion")
        try expect(try request(path, method: "DELETE").status == 200, "delete")
        try expect(try request(path).status == 404, "missing")
        // Simulate a failed metadata write after a successful writer finish.
        let saved = store.reserve(video: true)
        let metadata = root.appendingPathComponent(MediaStore.sidecar(saved.name))
        try FileManager.default.createDirectory(at: metadata, withIntermediateDirectories: false)
        try Data("take".utf8).write(to: saved.temp)
        let event = try store.publish(saved.name, temp: saved.temp, details: ["durationUs": 99])
        try expect(event["sidecar"] == nil && event["durationUs"] as? Int == 99, "metadata degraded")
        try expect(try request("/files/" + saved.name, method: "HEAD").length == 4, "recording remains accessible")
        try expect(try store.localMedia().first?.id == saved.name, "local recovery")
        print("PASS media publication, sidecar failure, ranges, resume, authorization and path checks")
    }
}
