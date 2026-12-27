import Foundation

typealias Message = [String: Any]

struct CameraFault: Error, LocalizedError {
    let code: String
    let message: String
    init(_ code: String, _ message: String) { self.code = code; self.message = message }
    var errorDescription: String? { message }
    var event: Message { ["type": "error", "code": code, "message": message] }
}

enum Wire {
    static let version = "0.2.6"
    static let control: UInt16 = 47801
    static let http: UInt16 = 47802
    static let discovery: UInt16 = 47803
    static let service = "_wirelesscam._tcp"
    static let maxCommand = 128 * 1024

    static func encode(_ object: Message) throws -> Data {
        try JSONSerialization.data(withJSONObject: object)
    }

    static func json(_ object: Message) throws -> Data {
        let encoded = try encode(object)
        var data = Data()
        data.appendNetwork(UInt32(encoded.count + 1))
        data.append(1)
        data.append(encoded)
        return data
    }

    static func video(_ packet: PreviewPacket) -> Data {
        var data = Data(capacity: 14 + packet.data.count)
        data.appendNetwork(UInt32(10 + packet.data.count))
        data.append(2)
        data.append(packet.key ? 1 : 0)
        data.appendNetwork(packet.ptsUs)
        data.append(packet.data)
        return data
    }

    static func announce(name: String) -> Message {
        ["service": "wirelesscam", "name": name, "controlPort": Int(control),
         "httpPort": Int(http), "version": version]
    }

    static func welcome(name: String, system: String, id: String, token: String,
                        monoNs: Int64, state: Message) -> Message {
        var result = state
        result["type"] = "welcome"
        result["token"] = token
        result["sourceId"] = id
        result["device"] = ["model": name, "manufacturer": "Apple", "platform": "iOS",
                            "ios": system, "app": version]
        result["ports"] = ["control": Int(control), "http": Int(http), "discovery": Int(discovery)]
        result["monoNs"] = monoNs
        result["bootMinusMonoNs"] = 0
        return result
    }

    static func pong(_ ping: Message, received: Int64, now: Int64) -> Message {
        ["type": "pong", "id": ping["id"] ?? 0, "t0": ping["t0"] ?? 0,
         "t1": received, "t2": now, "bootMinusMonoNs": 0]
    }
}

extension Data {
    mutating func appendNetwork<T: FixedWidthInteger>(_ value: T) {
        var network = value.bigEndian
        Swift.withUnsafeBytes(of: &network) { append(contentsOf: $0) }
    }
}

/// Commands may span many TCP reads, or arrive together in one read. Retain only the trailing fragment.
struct CommandBuffer {
    private var bytes = Data()

    mutating func consume(_ incoming: Data) throws -> [Message] {
        bytes.append(incoming)
        var cursor = bytes.startIndex
        var messages = [Message]()
        while bytes.endIndex - cursor >= 5 {
            var length = 0
            for i in 0..<4 { length = length * 256 + Int(bytes[cursor+i]) }
            guard (2...Wire.maxCommand).contains(length), bytes[cursor+4] == 1 else {
                throw CameraFault("protocol", "控制数据的类型或长度有误")
            }
            let end = cursor + 4 + length
            if end > bytes.endIndex { break }
            let json = bytes.subdata(in: cursor+5..<end)
            guard let object = try JSONSerialization.jsonObject(with: json) as? Message,
                  let type = object["type"] as? String, !type.isEmpty, type.utf8.count <= 64 else {
                throw CameraFault("protocol", "缺少命令类型")
            }
            messages.append(object)
            cursor = end
        }
        if cursor > bytes.startIndex { bytes = Data(bytes[cursor...]) }
        return messages
    }
}

struct PreviewPacket {
    let ptsUs: Int64
    let key: Bool
    let data: Data
}

/// VideoToolbox produces length-prefixed NAL units. The Windows decoder consumes Annex B.
enum AnnexB {
    static func convert(_ avcc: Data, lengthSize: Int, headers: [Data]) -> Data? {
        guard [1, 2, 4].contains(lengthSize), !avcc.isEmpty else { return nil }
        var output = Data(capacity: avcc.count + 128)
        for header in headers where !header.isEmpty {
            output.appendNetwork(UInt32(1))
            output.append(header)
        }
        var i = avcc.startIndex
        while i < avcc.endIndex {
            guard avcc.endIndex - i >= lengthSize else { return nil }
            var length = 0
            for _ in 0..<lengthSize { length = length * 256 + Int(avcc[i]); i += 1 }
            guard length > 0, length <= avcc.endIndex - i else { return nil }
            output.appendNetwork(UInt32(1))
            output.append(contentsOf: avcc[i..<(i+length)])
            i += length
        }
        return output
    }
}

/// A video backlog must never delay a record/stop response. A discarded reference picture
/// invalidates later P frames, so resume only after the encoder has emitted an IDR.
struct Outbox {
    private var commands: [Data] = []
    private var images: [Data] = []
    private(set) var needsKey = true
    private(set) var queuedBytes = 0
    private var controlBytes = 0

    mutating func command(_ event: Message) throws {
        let frame = try Wire.json(event)
        guard commands.count < 100, controlBytes + frame.count <= 512 * 1024 else {
            throw CameraFault("slow", "电脑未能及时读取控制消息")
        }
        controlBytes += frame.count
        commands.append(frame)
    }

    /// Returns true only on the transition to waiting for a recovery keyframe.
    mutating func picture(_ packet: PreviewPacket) -> Bool {
        guard packet.key || !needsKey else { return false }
        let frame = Wire.video(packet)
        let overflow = images.count >= 5 || queuedBytes + frame.count > 256 * 1024
        if packet.key || overflow {
            resetVideo()
            if !packet.key { return true }
        }
        needsKey = false
        images.append(frame)
        queuedBytes += frame.count
        return false
    }

    mutating func resetVideo() {
        images.removeAll(keepingCapacity: true)
        queuedBytes = 0
        needsKey = true
    }

    mutating func next() -> Data? {
        if !commands.isEmpty {
            let frame = commands.removeFirst()
            controlBytes -= frame.count
            return frame
        }
        guard !images.isEmpty else { return nil }
        let frame = images.removeFirst()
        queuedBytes -= frame.count
        return frame
    }
}

struct Pairing {
    private(set) var pin: String
    private(set) var tokens: [String]
    private var failures = 0
    private var blockedUntil: Int64 = 0

    init(tokens: [String] = []) {
        self.tokens = Array(tokens.filter { $0.count == 64 && $0.allSatisfy(\.isHexDigit) }.suffix(8))
        pin = Self.newPin()
    }

    static func newPin() -> String { String(format: "%06d", Int.random(in: 0..<1_000_000)) }

    mutating func authorize(_ hello: Message, now: Int64) throws -> String {
        guard hello["type"] as? String == "hello" else {
            throw CameraFault("protocol", "请先配对")
        }
        if let token = hello["token"] as? String, tokens.contains(token) { return token }
        guard now >= blockedUntil else { throw CameraFault("too_many", "连续输入错误，请稍后重试") }
        guard let code = hello["pin"] as? String, !code.isEmpty else {
            throw CameraFault("pin_required", "请输入 iPhone 上显示的六位配对码")
        }
        guard code == pin else {
            failures += 1
            if failures >= 5 {
                failures = 0
                blockedUntil = now + 60_000_000_000
                throw CameraFault("too_many", "连续输入错误，请等待一分钟")
            }
            throw CameraFault("auth", "配对码不正确")
        }
        failures = 0
        let token = (0..<32).map { _ in String(format: "%02x", UInt8.random(in: .min ... .max)) }.joined()
        tokens = Array((tokens + [token]).suffix(8))
        pin = Self.newPin()
        return token
    }
}
