import Foundation

struct FileRequest {
    let method: String
    let path: String
    let token: String
    let range: String?

    /// The PC opens one connection per request and sends no entity body.
    init(_ data: Data) throws {
        let invalid = CameraFault("http", "请求格式不正确")
        guard data.count <= 16_384, let header = String(data: data, encoding: .utf8),
              header.hasSuffix("\r\n\r\n") else { throw invalid }
        // Drop the four CR/LF bytes without relying on Swift grapheme boundaries.
        let lines = String(decoding: data.dropLast(4), as: UTF8.self).components(separatedBy: "\r\n")
        let first = (lines.first ?? "").split(separator: " ")
        guard first.count == 3, first[2] == "HTTP/1.1" || first[2] == "HTTP/1.0" else { throw invalid }
        method = String(first[0])
        path = String(first[1])
        var fields = [String: String]()
        for line in lines.dropFirst() {
            guard let sep = line.firstIndex(of: ":") else { throw invalid }
            let key = line[..<sep].lowercased()
            guard fields[key] == nil else { throw invalid }
            fields[key] = String(line[line.index(after: sep)...]).trimmingCharacters(in: .whitespaces)
        }
        guard fields["transfer-encoding"] == nil, (fields["content-length"] ?? "0") == "0" else { throw invalid }
        token = fields["x-wcam-token"] ?? ""
        range = fields["range"]
    }

    func bounds(size: Int64) -> Range<Int64>? {
        guard let value = range else { return 0..<size }
        guard value.hasPrefix("bytes="), size > 0 else { return nil }
        let parts = value.dropFirst(6).split(separator: "-", omittingEmptySubsequences: false)
        guard parts.count == 2 else { return nil }
        if parts[0].isEmpty {
            guard let n = Int64(parts[1]), n > 0 else { return nil }
            return max(0, size - n)..<size
        }
        guard let start = Int64(parts[0]), start >= 0, start < size else { return nil }
        if parts[1].isEmpty { return start..<size }
        guard let end = Int64(parts[1]), end >= start else { return nil }
        return start..<(min(end, size - 1) + 1)
    }
}

struct FileResponse {
    let status: Int
    let length: Int64
    var data: Data?
    var file: FileHandle?
    var mime = "application/octet-stream"
    var contentRange: String?
    var header: Data {
        let labels = [200: "OK", 206: "Partial Content", 400: "Bad Request", 403: "Forbidden",
                      404: "Not Found", 405: "Method Not Allowed", 409: "Conflict",
                      416: "Range Not Satisfiable", 500: "Internal Server Error"]
        var text = "HTTP/1.1 \(status) \(labels[status] ?? "Error")\r\n"
        text += "Connection: close\r\nCache-Control: no-store\r\nContent-Type: \(mime)\r\n"
        text += "Content-Length: \(length)\r\nAccept-Ranges: bytes\r\n"
        if let contentRange { text += "Content-Range: \(contentRange)\r\n" }
        text += "\r\n"
        return Data(text.utf8)
    }
    static func empty(_ status: Int) -> FileResponse { FileResponse(status: status, length: 0) }
    static func json(_ message: Message, head: Bool = false) throws -> FileResponse {
        let payload = try Wire.encode(message)
        return FileResponse(status: 200, length: Int64(payload.count), data: head ? nil : payload, mime: "application/json")
    }
}

struct LocalMedia: Identifiable {
    let url: URL
    let bytes: Int64
    let modified: Date
    var id: String { url.lastPathComponent }
    var video: Bool { url.pathExtension == "mp4" }
}

/// Recording and network queues share only this short critical section. Never hold
/// the lock while streaming a video, or expose a half-written MP4 as a finished take.
final class MediaStore {
    private let directory: URL
    private let lock = NSLock()
    private var busy = Set<String>()
    private let manager = FileManager.default

    init(at root: URL) throws {
        directory = root.standardizedFileURL
        try manager.createDirectory(at: directory, withIntermediateDirectories: true)
    }

    static func allowed(_ name: String) -> Bool {
        guard name.utf8.count <= 54 else { return false }
        let pattern = #"^(VID_[0-9]{8}_[0-9]{6}(_[0-9]{1,6})?\.(mp4|json)|IMG_[0-9]{8}_[0-9]{6}(_[0-9]{1,6})?\.jpg)\z"#
        return name.range(of: pattern, options: .regularExpression) != nil
    }

    static func sidecar(_ file: String) -> String { String(file.dropLast(4)) + ".json" }

    func reserve(video: Bool, now: Date = Date()) -> (name: String, temp: URL) {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "yyyyMMdd_HHmmss"
        let stamp = formatter.string(from: now)
        lock.lock(); defer { lock.unlock() }
        var serial = 0
        while true {
            let postfix = serial == 0 ? "" : "_\(serial)"
            let name = (video ? "VID_" : "IMG_") + stamp + postfix + (video ? ".mp4" : ".jpg")
            let names = video ? [name, Self.sidecar(name)] : [name]
            if !names.contains(where: { busy.contains($0) || manager.fileExists(atPath: url($0).path) }) {
                busy.formUnion(names)
                return (name, url(".pending-" + UUID().uuidString + (video ? ".mp4" : ".jpg")))
            }
            serial += 1
        }
    }

    private func url(_ name: String) -> URL { directory.appendingPathComponent(name) }
    private func done(_ name: String) {
        busy.remove(name)
        if name.hasSuffix(".mp4") { busy.remove(Self.sidecar(name)) }
    }

    func cancel(_ name: String, temp: URL) {
        lock.lock(); defer { lock.unlock() }
        if temp.deletingLastPathComponent().standardizedFileURL.path == directory.path,
           temp.lastPathComponent.hasPrefix(".pending-") {
            try? manager.removeItem(at: temp)
        }
        done(name)
    }

    func publish(_ name: String, temp: URL, details: Message) throws -> Message {
        lock.lock(); defer { done(name); lock.unlock() }
        guard busy.contains(name), Self.allowed(name) else { throw CameraFault("file", "没有待保存的文件") }
        let size = try fileSize(temp)
        guard size > 0 else { throw CameraFault("file", "文件为空") }
        var event = details
        event["file"] = name
        event["bytes"] = size
        // Publish the completed media first under the same lock as /files.
        // A full volume can still allow a rename but reject a new JSON file.
        // The active PC also receives the timing fields in recordFinished.
        try manager.moveItem(at: temp, to: url(name))
        if name.hasSuffix(".mp4") {
            let sidecar = Self.sidecar(name)
            event["sidecar"] = sidecar
            do {
                try Wire.encode(event).write(to: url(sidecar), options: .atomic)
            } catch {
                event.removeValue(forKey: "sidecar")
            }
        }
        return event
    }

    static func size(of file: URL) -> Int64 {
        let attrs = try? FileManager.default.attributesOfItem(atPath: file.path)
        return (attrs?[.size] as? NSNumber)?.int64Value ?? 0
    }

    private func fileSize(_ file: URL) throws -> Int64 {
        let attrs = try manager.attributesOfItem(atPath: file.path)
        guard attrs[.type] as? FileAttributeType == .typeRegular, let n = attrs[.size] as? NSNumber else {
            throw CameraFault("file", "无效的媒体文件")
        }
        return n.int64Value
    }

    private func contents() throws -> [Message] {
        let names = try manager.contentsOfDirectory(atPath: directory.path)
        var result = [Message]()
        for name in names.sorted() where Self.allowed(name) {
            let item = url(name)
            guard let bytes = try? fileSize(item) else { continue }
            let attributes = try manager.attributesOfItem(atPath: item.path)
            let date = attributes[.modificationDate] as? Date ?? Date()
            result.append(["name": name, "size": bytes, "modified": Int64(date.timeIntervalSince1970 * 1000),
                           "busy": busy.contains(name)])
        }
        return result
    }

    func localMedia() throws -> [LocalMedia] {
        lock.lock(); defer { lock.unlock() }
        let names = try manager.contentsOfDirectory(atPath: directory.path)
        return names.compactMap { name -> LocalMedia? in
            guard Self.allowed(name), !name.hasSuffix(".json"), !busy.contains(name),
                  let bytes = try? fileSize(url(name)) else { return nil }
            let attributes = try? manager.attributesOfItem(atPath: url(name).path)
            return LocalMedia(url: url(name), bytes: bytes,
                              modified: attributes?[.modificationDate] as? Date ?? .distantPast)
        }.sorted { $0.modified > $1.modified }
    }

    /// This is invoked only by the iPhone's explicit confirmation dialog. The
    /// Windows DELETE operation continues to address one file at a time.
    func removeLocal(_ name: String) throws {
        lock.lock(); defer { lock.unlock() }
        guard Self.allowed(name), !name.hasSuffix(".json"), !busy.contains(name) else {
            throw CameraFault("file", "无法移除此文件")
        }
        _ = try fileSize(url(name))
        try manager.removeItem(at: url(name))
        if name.hasSuffix(".mp4") { try? manager.removeItem(at: url(Self.sidecar(name))) }
    }

    func respond(to request: FileRequest, authorized: Bool) throws -> FileResponse {
        guard authorized && !request.token.isEmpty else { return .empty(403) }
        guard ["GET", "HEAD", "DELETE"].contains(request.method) else { return .empty(405) }
        let head = request.method == "HEAD"
        lock.lock(); defer { lock.unlock() }
        if request.path == "/files" && request.method != "DELETE" {
            return try .json(["files": contents()], head: head)
        }
        guard request.path.hasPrefix("/files/"),
              let name = String(request.path.dropFirst(7)).removingPercentEncoding, Self.allowed(name) else {
            return .empty(404)
        }
        guard !busy.contains(name) else { return .empty(409) }
        let path = url(name)
        guard let size = try? fileSize(path) else { return .empty(404) }
        if request.method == "DELETE" {
            try manager.removeItem(at: path)
            return .empty(200)
        }
        guard let range = request.bounds(size: size) else {
            return FileResponse(status: 416, length: 0, contentRange: "bytes */\(size)")
        }
        let partial = request.range != nil
        let description = partial ? "bytes \(range.lowerBound)-\(range.upperBound - 1)/\(size)" : nil
        let mime = name.hasSuffix(".json") ? "application/json" : (name.hasSuffix(".jpg") ? "image/jpeg" : "video/mp4")
        let handle = head ? nil : try FileHandle(forReadingFrom: path)
        try handle?.seek(toOffset: UInt64(range.lowerBound))
        return FileResponse(status: partial ? 206 : 200, length: range.upperBound - range.lowerBound,
                            file: handle, mime: mime, contentRange: description)
    }
}
