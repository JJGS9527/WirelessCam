import Foundation
import Network

/// NWConnection delivers these callbacks on the same serial queue as the server.
class Peer {
    let id = UUID()
    let socket: NWConnection
    var onClose: (() -> Void)?
    private(set) var closed = false

    init(_ socket: NWConnection) { self.socket = socket }

    func start(on queue: DispatchQueue) {
        socket.stateUpdateHandler = { [weak self] state in
            switch state {
            case .ready: self?.read()
            case .failed, .cancelled: self?.close()
            default: break
            }
        }
        socket.start(queue: queue)
    }

    func read() {}

    func close() {
        guard !closed else { return }
        closed = true
        socket.cancel()
        onClose?()
        onClose = nil
    }
}

final class ControlPeer: Peer {
    var onMessage: ((Message) -> Void)?
    var lastReceive = hostNanoseconds()
    private var input = CommandBuffer()
    private var output = Outbox()
    private var sending = false
    private var ending = false

    override func read() {
        guard !ending, !closed else { return }
        socket.receive(minimumIncompleteLength: 1, maximumLength: 32 * 1024) { [weak self] data, _, complete, error in
            guard let self, !self.closed, !self.ending else { return }
            if let data {
                do {
                    let events = try self.input.consume(data)
                    for event in events {
                        guard !self.closed, !self.ending else { return }
                        self.lastReceive = hostNanoseconds()
                        self.onMessage?(event)
                    }
                } catch { self.close(); return }
            }
            if complete || error != nil { self.close() } else { self.read() }
        }
    }

    func end(_ message: Message) {
        guard !closed, !ending else { return }
        ending = true
        output = Outbox()
        do { try output.command(message); pump() }
        catch { close() }
    }

    func send(_ event: Message) {
        guard !closed, !ending else { return }
        do { try output.command(event); pump() }
        catch { close() }
    }

    func picture(_ packet: PreviewPacket) -> Bool {
        guard !ending, !closed else { return false }
        let requestIDR = output.picture(packet)
        pump()
        return requestIDR
    }

    func resetVideo() { output.resetVideo() }

    private func pump() {
        guard !sending, !closed else { return }
        guard let bytes = output.next() else {
            if ending { close() }
            return
        }
        sending = true
        socket.send(content: bytes, completion: .contentProcessed { [weak self] error in
            guard let self else { return }
            self.sending = false
            if error != nil { self.close() } else { self.pump() }
        })
    }
}

final class FilePeer: Peer {
    var respond: ((FileRequest) throws -> FileResponse)?
    var lastActivity = hostNanoseconds()
    private var input = Data()
    private var file: FileHandle?
    private var remaining: Int64 = 0

    override func read() {
        guard !closed else { return }
        socket.receive(minimumIncompleteLength: 1, maximumLength: 16_384) { [weak self] data, _, complete, error in
            guard let self, !self.closed else { return }
            if let data { self.input.append(data) }
            if self.input.count > 16_384 { self.reply(.empty(400)); return }
            if self.input.range(of: Data("\r\n\r\n".utf8)) != nil {
                guard let request = try? FileRequest(self.input) else { self.reply(.empty(400)); return }
                do { self.reply(try self.respond?(request) ?? .empty(403)) }
                catch { self.reply(.empty(500)) }
            } else if error != nil || complete { self.close() }
            else { self.read() }
        }
    }

    private func reply(_ response: FileResponse) {
        file = response.file
        remaining = file == nil ? 0 : response.length
        var first = response.header
        if let data = response.data { first.append(data) }
        write(first)
    }

    private func write(_ data: Data) {
        let last = remaining == 0
        socket.send(content: data, contentContext: last ? .finalMessage : .defaultMessage,
                    isComplete: true, completion: .contentProcessed { [weak self] error in
            guard let self, !self.closed else { return }
            self.lastActivity = hostNanoseconds()
            guard error == nil, self.remaining > 0, let file = self.file else { self.close(); return }
            do {
                guard let next = try file.read(upToCount: Int(min(self.remaining, 192 * 1024))),
                      !next.isEmpty else { self.close(); return }
                self.remaining -= Int64(next.count)
                self.write(next)
            } catch { self.close() }
        })
    }

    override func close() {
        try? file?.close()
        file = nil
        super.close()
    }
}
