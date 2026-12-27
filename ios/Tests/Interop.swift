import Foundation

/// Stdio adapter for pc/core/tests/ios_peer.rs. Only compiled by the test runner.
/// Each input line is a JSON byte array, each output line is the exact response
/// bytes (including the real protocol headers). No listeners or device permissions.
func runBridge() throws {
    let root = FileManager.default.temporaryDirectory.appendingPathComponent("wcam-bridge-" + UUID().uuidString)
    let store = try MediaStore(at: root)
    defer { try? FileManager.default.removeItem(at: root) }
    let item = store.reserve(video: true, now: Date(timeIntervalSince1970: 1_798_181_412))
    try Data("synthetic test fixture".utf8).write(to: item.temp)
    _ = try store.publish(item.name, temp: item.temp, details: ["durationUs": 1_000_000, "rotation": 90])
    let profile = testProfile()
    var pairing = Pairing(), parser = CommandBuffer(), settings = Settings()
    func reply(_ body: Data) throws {
        var data = try JSONEncoder().encode([UInt8](body))
        data.append(10)
        try FileHandle.standardOutput.write(contentsOf: data)
    }
    while let line = readLine() {
        let data = Data(try JSONDecoder().decode([UInt8].self, from: Data(line.utf8)))
        if data == Data("pin".utf8) { try reply(Data(pairing.pin.utf8)); continue }
        if data == Data("WCAM_DISCOVER".utf8) {
            try reply(Wire.encode(Wire.announce(name: "iPhone-AABB22")))
            continue
        }
        if data.first != 0 {
            let request = try FileRequest(data)
            let response = try store.respond(to: request, authorized: pairing.tokens.contains(request.token))
            var output = response.header
            if let payload = response.data { output += payload }
            if let file = response.file {
                defer { try? file.close() }
                output += try file.read(upToCount: Int(response.length)) ?? Data()
            }
            try reply(output)
            continue
        }
        guard let message = try parser.consume(data).first else { throw CameraFault("test", "Missing command") }
        do {
            let event: Message
            switch message["type"] as? String {
            case "hello":
                let token = try pairing.authorize(message, now: 1)
                let state: Message = ["capabilities": profile.capabilities, "settings": settings.json,
                                      "previewFormat": ["type": "previewFormat", "width": 1280, "height": 720,
                                                        "codec": "h264", "rotation": 90],
                                      "recording": false, "recordFile": ""]
                event = Wire.welcome(name: "iPhone-AABB22", system: "test", id: "fixture",
                                     token: token, monoNs: 123_456_789, state: state)
            case "set":
                settings = try settings.changing(message["settings"] as? Message ?? [:], profile: profile, busy: false)
                event = ["type": "settings", "settings": settings.json]
            case "ping": event = Wire.pong(message, received: 100_000, now: 105_000)
            case "keyframe":
                let body = AnnexB.convert(Data([0,0,0,2,0x65,0x11]), lengthSize: 4,
                                          headers: [Data([0x67]), Data([0x68])])!
                try reply(Wire.video(PreviewPacket(ptsUs: 50_000, key: true, data: body)))
                continue
            default: throw CameraFault("test", "Unknown command")
            }
            try reply(Wire.json(event))
        } catch let error as CameraFault { try reply(Wire.json(error.event)) }
    }
}

/// Feed real, synthetic test-card access units through the exact NAL conversion
/// and binary video framing used by the live camera. Only the test uses Base64.
private struct FrameInput: Decodable {
    let key: Bool
    let ptsUs: Int64
    let headers: [Data]
    let payload: Data
}

func runFrames() throws {
    while let line = readLine() {
        let source = try JSONDecoder().decode(FrameInput.self, from: Data(line.utf8))
        guard let bytes = AnnexB.convert(source.payload, lengthSize: 4, headers: source.headers) else {
            throw CameraFault("test", "Invalid AVCC frame")
        }
        let wire = Wire.video(PreviewPacket(ptsUs: source.ptsUs, key: source.key, data: bytes))
        var encoded = wire.base64EncodedData()
        encoded.append(10)
        try FileHandle.standardOutput.write(contentsOf: encoded)
    }
}
