import Foundation
import Network
import CoreMedia
import Darwin

// Use elapsed time since the app started. Network timestamps and video PTS use
// the same origin. The device's absolute uptime never crosses the wire.
private let appOrigin = CMClockGetTime(CMClockGetHostTimeClock())

func hostNanoseconds(_ time: CMTime? = nil) -> Int64 {
    let origin = appOrigin
    let current = time ?? CMClockGetTime(CMClockGetHostTimeClock())
    return CMTimeConvertScale(CMTimeSubtract(current, origin), timescale: 1_000_000_000,
                              method: .roundHalfAwayFromZero).value
}

// The system may name the LAN adapter differently on another device or a USB Ethernet dock.
private func wifiAddress(on path: NWPath?) -> String {
    let adapters = (path?.availableInterfaces ?? []).filter { $0.type == .wifi || $0.type == .wiredEthernet }
    guard !adapters.isEmpty else { return "" }
    var addresses = [String: String]()
    var cursor: UnsafeMutablePointer<ifaddrs>?
    guard getifaddrs(&cursor) == 0, let first = cursor else { return "" }
    defer { freeifaddrs(first) }
    while let entry = cursor {
        cursor = entry.pointee.ifa_next
        guard let addr = entry.pointee.ifa_addr, addr.pointee.sa_family == UInt8(AF_INET),
              entry.pointee.ifa_flags & UInt32(IFF_UP) != 0 else { continue }
        let name = String(cString: entry.pointee.ifa_name)
        guard adapters.contains(where: { $0.name == name }) else { continue }
        var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
        if getnameinfo(addr, socklen_t(addr.pointee.sa_len), &host, socklen_t(NI_MAXHOST), nil, 0, NI_NUMERICHOST) == 0 {
            addresses[name] = String(cString: host)
        }
    }
    return adapters.compactMap { addresses[$0.name] }.first ?? ""
}

private struct Installation: Codable {
    let id: String
    var tokens: [String]
    var name: String { "iPhone-" + String(id.prefix(6)).uppercased() }
}

struct LinkState {
    var name = "iPhone"
    var address = ""
    var pin = ""
    var listening = false
    var connected = false
    var clientID: UUID?
    var message = ""
}

/// All connection state lives on io. The camera never waits here for an acknowledgement.
final class CameraServer {
    let store: MediaStore
    let name: String
    let sourceID: String
    var onLink: ((LinkState) -> Void)?
    var onCommand: ((Message) -> Void)?
    var onKeyFrame: (() -> Void)?

    private let io = DispatchQueue(label: "cam.lan", qos: .userInitiated)
    private let identityURL: URL
    private let system: String
    private var installation: Installation
    private var pairing: Pairing
    private var state = LinkState()
    private var snapshot = Message()
    private var listeners = [NWListener]()
    private var ready = Set<UInt16>()
    private var candidates = [UUID: ControlPeer]()
    private var peer: ControlPeer?
    private var downloads = [UUID: FilePeer]()
    private var probes = [UUID: NWConnection]()
    private var pathMonitor: NWPathMonitor?
    private var watchdog: DispatchSourceTimer?
    private var generation = 0

    init(root: URL, system: String) throws {
        var root = root
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        var flags = URLResourceValues()
        flags.isExcludedFromBackup = true
        try root.setResourceValues(flags)
        let url = root.appendingPathComponent("installation.json")
        identityURL = url
        let identity: Installation
        if FileManager.default.fileExists(atPath: url.path) {
            identity = try JSONDecoder().decode(Installation.self, from: Data(contentsOf: url))
        } else {
            identity = Installation(id: UUID().uuidString, tokens: [])
            try JSONEncoder().encode(identity).write(to: url, options: [.atomic, .completeFileProtection])
        }
        installation = identity
        pairing = Pairing(tokens: identity.tokens)
        self.system = system
        store = try MediaStore(at: root.appendingPathComponent("Media", isDirectory: true))
        name = identity.name
        sourceID = identity.id
        state.name = identity.name
        state.pin = pairing.pin
    }

    func start(initial: Message) {
        io.async { [self] in
            // Retry after the system reports a waiting listener, e.g. following
            // a local network permission change. Leave a healthy session alone.
            if !listeners.isEmpty {
                guard !state.listening, peer == nil else { return }
                shutDown()
            }
            snapshot = initial
            state.message = ""
            state.address = ""
            generation += 1
            let monitor = NWPathMonitor()
            pathMonitor = monitor
            monitor.pathUpdateHandler = { [weak self, weak monitor] path in
                guard let self, let monitor, self.pathMonitor === monitor else { return }
                let address = wifiAddress(on: path)
                if self.state.address != address { self.state.address = address; self.emit() }
            }
            monitor.start(queue: io)
            do {
                try listen(Wire.control)
                try listen(Wire.http)
                // On iOS this is for direct unicast from a known PC. Bonjour handles first discovery.
                try listen(Wire.discovery)
                let timer = DispatchSource.makeTimerSource(queue: io)
                timer.schedule(deadline: .now(), repeating: .seconds(2))
                timer.setEventHandler { [weak self] in self?.tick() }
                watchdog = timer
                timer.resume()
            } catch {
                shutDown()
                state.message = "局域网服务启动失败，请检查无线网络和本地网络权限"
            }
            emit()
        }
    }

    func stop() { io.async { [self] in shutDown(); emit() } }

    func resetPairing() {
        io.async { [self] in
            do {
                try save(Pairing())
                disconnectAll()
                emit()
            } catch { state.message = "无法保存新的配对设置"; emit() }
        }
    }

    func update(_ changes: Message, event: Message? = nil) {
        io.async { [self] in
            snapshot.merge(changes) { _, new in new }
            if let event { peer?.send(event) }
        }
    }

    func send(_ event: Message) {
        io.async { [weak self] in self?.peer?.send(event) }
    }

    func sendDevice(_ message: Message, clientID: UUID?) {
        io.async { [weak self] in
            guard let peer = self?.peer, peer.id == clientID else { return }
            peer.send(message)
        }
    }

    func preview(_ packet: PreviewPacket) {
        io.async { [weak self] in
            guard let self, let peer else { return }
            if peer.picture(packet) { onKeyFrame?() }
        }
    }

    func previewFormat(_ format: Message) {
        io.async { [self] in
            snapshot["previewFormat"] = format
            peer?.resetVideo()
            peer?.send(format)
        }
    }

    private func save(_ next: Pairing) throws {
        var item = installation
        item.tokens = next.tokens
        try JSONEncoder().encode(item).write(to: identityURL, options: [.atomic, .completeFileProtection])
        installation = item
        pairing = next
    }

    private func emit() {
        state.connected = peer != nil
        state.clientID = peer?.id
        state.listening = ready.contains(Wire.control) && ready.contains(Wire.http)
        state.pin = pairing.pin
        onLink?(state)
    }

    private func disconnectAll() {
        let old = Array(candidates.values)
        peer = nil
        old.forEach { $0.close() }
        Array(downloads.values).forEach { $0.close() }
        probes.values.forEach { $0.cancel() }
        probes.removeAll()
    }

    private func shutDown() {
        generation += 1
        pathMonitor?.cancel()
        pathMonitor = nil
        state.address = ""
        watchdog?.cancel()
        watchdog = nil
        listeners.forEach { $0.cancel() }
        listeners.removeAll()
        ready.removeAll()
        disconnectAll()
    }

    private func tick() {
        let now = hostNanoseconds()
        for item in Array(candidates.values) where now - item.lastReceive > (item === peer ? 15 : 8) * 1_000_000_000 {
            item.close()
        }
        for item in Array(downloads.values) where now - item.lastActivity > 20_000_000_000 { item.close() }
        let address = wifiAddress(on: pathMonitor?.currentPath)
        if address != state.address { state.address = address; emit() }
    }

    private func listen(_ port: UInt16) throws {
        let config: NWParameters
        if port == Wire.discovery {
            config = .udp
        } else {
            let tcp = NWProtocolTCP.Options()
            tcp.noDelay = true
            config = NWParameters(tls: nil, tcp: tcp)
        }
        #if !targetEnvironment(simulator)
        config.requiredInterfaceType = .wifi
        #endif
        config.allowLocalEndpointReuse = true
        let listener = try NWListener(using: config, on: NWEndpoint.Port(rawValue: port)!)
        if port == Wire.control {
            listener.service = NWListener.Service(name: name, type: Wire.service)
        }
        let epoch = generation
        listener.stateUpdateHandler = { [weak self] status in
            guard let self, self.generation == epoch else { return }
            switch status {
            case .ready:
                self.ready.insert(port)
                if self.ready.contains(Wire.control) && self.ready.contains(Wire.http) { self.state.message = "" }
            case .waiting:
                self.ready.remove(port)
                if port != Wire.discovery { self.state.message = "等待 Wi-Fi 和本地网络权限" }
            case .failed:
                self.ready.remove(port)
                if port != Wire.discovery {
                    self.shutDown()
                    self.state.message = "局域网服务中断，请检查本地网络权限后重新启动"
                }
            default: return
            }
            self.emit()
        }
        listener.newConnectionHandler = { [weak self] connection in
            guard let self, self.generation == epoch else { connection.cancel(); return }
            if port == Wire.control { self.control(connection) }
            else if port == Wire.http { self.transfer(connection) }
            else { self.discover(connection) }
        }
        listeners.append(listener)
        listener.start(queue: io)
    }

    private func control(_ connection: NWConnection) {
        guard candidates.count < 6 else { connection.cancel(); return }
        let client = ControlPeer(connection)
        let id = client.id
        candidates[id] = client
        client.onClose = { [weak self] in
            guard let self else { return }
            self.candidates.removeValue(forKey: id)
            if self.peer?.id == id { self.peer = nil; self.emit() }
        }
        client.onMessage = { [weak self, weak client] message in
            guard let self, let client else { return }
            self.handle(message, from: client)
        }
        client.start(on: io)
    }

    private func handle(_ message: Message, from client: ControlPeer) {
        let now = hostNanoseconds()
        if peer !== client {
            var next = pairing
            do {
                let token = try next.authorize(message, now: now)
                if next.tokens != pairing.tokens { try save(next) }
                peer?.end(["type": "bye", "message": "另一台电脑已连接"])
                peer = client
                client.send(Wire.welcome(name: name, system: system, id: sourceID, token: token,
                                         monoNs: hostNanoseconds(), state: snapshot))
                onKeyFrame?()
                emit()
            } catch let e as CameraFault {
                pairing = next // include rate-limit counters
                client.end(e.event)
            } catch {
                client.end(CameraFault("pair", "无法保存配对信息").event)
            }
            return
        }
        switch message["type"] as? String {
        case "ping": client.send(Wire.pong(message, received: now, now: hostNanoseconds()))
        case "keyframe": onKeyFrame?()
        default: onCommand?(message)
        }
    }

    private func transfer(_ connection: NWConnection) {
        guard downloads.count < 5 else { connection.cancel(); return }
        let filePeer = FilePeer(connection)
        let id = filePeer.id
        downloads[id] = filePeer
        filePeer.onClose = { [weak self] in self?.downloads.removeValue(forKey: id) }
        filePeer.respond = { [weak self] request in
            guard let self else { return .empty(403) }
            return try self.store.respond(to: request, authorized: self.pairing.tokens.contains(request.token))
        }
        filePeer.start(on: io)
    }

    private func discover(_ connection: NWConnection) {
        guard probes.count < 8 else { connection.cancel(); return }
        let id = UUID()
        probes[id] = connection
        let close: () -> Void = { [weak self, weak connection] in
            self?.probes.removeValue(forKey: id)
            connection?.cancel()
        }
        io.asyncAfter(deadline: .now() + 3, execute: close)
        connection.start(queue: io)
        connection.receiveMessage { [weak self] data, _, _, error in
            guard let self, let connection = self.probes[id], error == nil,
                  data == Data("WCAM_DISCOVER".utf8),
                  let body = try? Wire.encode(Wire.announce(name: self.name)) else { close(); return }
            connection.send(content: body, completion: .contentProcessed { _ in close() })
        }
    }
}
