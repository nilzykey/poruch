import CoreBluetooth
import Foundation

/// Direct link over Bluetooth LE: finds the Android phone by service UUID, reads its L2CAP channel
/// number and opens a channel. Frames: 2-byte big-endian length + packet. Works in the background
/// (bluetooth-central mode) and does not need Wi-Fi.
final class BleLink: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate, StreamDelegate {
    static let service = CBUUID(string: "7D1C0001-6F4B-4B7E-9A35-706F72756368")
    static let psmChar = CBUUID(string: "7D1C0002-6F4B-4B7E-9A35-706F72756368")

    private let onPacket: ([UInt8]) -> Int32
    private let queue = DispatchQueue(label: "ble", qos: .userInitiated)
    private var central: CBCentralManager?
    private var peer: CBPeripheral?
    private var channel: CBL2CAPChannel?
    private var inbox: [UInt8] = []
    private var outbox: [[UInt8]] = []      // whole frames
    private var partial: [UInt8] = []       // rest of a frame already started
    private var lastRx = Date.distantPast
    private var since = Date()
    private var closed = false
    private(set) var state = "вимкнено"

    var connected: Bool { channel != nil && Date().timeIntervalSince(lastRx) < 3 }

    init(onPacket: @escaping ([UInt8]) -> Int32) {
        self.onPacket = onPacket
        super.init()
        central = CBCentralManager(delegate: self, queue: queue)
    }

    func close() {
        queue.async { [self] in
            closed = true
            central?.stopScan()
            drop()
        }
    }

    func send(_ d: [UInt8]) {
        queue.async { [self] in
            guard channel != nil else { return }
            outbox.append([UInt8(d.count >> 8), UInt8(d.count & 255)] + d)
            // When the radio cannot keep up, drop the oldest audio instead of growing the delay.
            while outbox.count > 6 { outbox.removeFirst() }
            pumpOut()
        }
    }

    /// Called about twice a second.
    func watchdog() {
        queue.async { [self] in
            guard !closed, let c = central, c.state == .poweredOn else { return }
            let idle = Date().timeIntervalSince(max(lastRx, since))
            if peer != nil, idle > 6 { drop() }
            if peer == nil, !c.isScanning { scan() }
        }
    }

    private func scan() {
        guard let c = central, c.state == .poweredOn, !closed else { return }
        state = "шукаю Android"
        c.scanForPeripherals(withServices: [Self.service])
    }

    private func drop() {
        if let ch = channel {
            ch.inputStream.delegate = nil; ch.outputStream.delegate = nil
            ch.inputStream.close(); ch.outputStream.close()
        }
        channel = nil
        inbox = []; outbox = []; partial = []
        if let p = peer { central?.cancelPeripheralConnection(p) }
        peer = nil
    }

    // MARK: central
    func centralManagerDidUpdateState(_ c: CBCentralManager) {
        switch c.state {
        case .poweredOn: scan()
        case .unauthorized: state = "немає дозволу"
        case .poweredOff: drop(); state = "вимкнено"
        default: drop(); state = "недоступний"
        }
    }
    func centralManager(_ c: CBCentralManager, didDiscover p: CBPeripheral, advertisementData: [String: Any], rssi: NSNumber) {
        guard peer == nil, !closed else { return }
        peer = p; since = Date(); state = "з'єднуюсь"
        p.delegate = self
        c.stopScan()
        c.connect(p)
    }
    func centralManager(_ c: CBCentralManager, didConnect p: CBPeripheral) { p.discoverServices([Self.service]) }
    func centralManager(_ c: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) { if p === peer { drop(); scan() } }
    func centralManager(_ c: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) { if p === peer { drop(); scan() } }

    // MARK: peripheral
    func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        guard let s = p.services?.first(where: { $0.uuid == Self.service }) else { drop(); return }
        p.discoverCharacteristics([Self.psmChar], for: s)
    }
    func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor s: CBService, error: Error?) {
        guard let c = s.characteristics?.first else { drop(); return }
        p.readValue(for: c)
    }
    func peripheral(_ p: CBPeripheral, didUpdateValueFor c: CBCharacteristic, error: Error?) {
        guard let v = c.value, v.count >= 2 else { drop(); return }
        p.openL2CAPChannel(CBL2CAPPSM(UInt16(v[v.startIndex]) | UInt16(v[v.startIndex + 1]) << 8))
    }
    func peripheral(_ p: CBPeripheral, didOpen ch: CBL2CAPChannel?, error: Error?) {
        guard let ch, p === peer else { drop(); return }
        channel = ch
        since = Date(); state = "з'єднано"
        for s in [ch.inputStream, ch.outputStream] as [Stream] {
            s.delegate = self
            CFStreamSetQueue(s)
            s.open()
        }
    }
    private func CFStreamSetQueue(_ s: Stream) {
        if let i = s as? InputStream { CFReadStreamSetDispatchQueue(i, queue) }
        if let o = s as? OutputStream { CFWriteStreamSetDispatchQueue(o, queue) }
    }

    // MARK: streams (delivered on `queue`)
    func stream(_ s: Stream, handle e: Stream.Event) {
        switch e {
        case .hasBytesAvailable: readIn()
        case .hasSpaceAvailable: pumpOut()
        case .errorOccurred, .endEncountered: drop(); scan()
        default: break
        }
    }

    private func readIn() {
        guard let i = channel?.inputStream else { return }
        var b = [UInt8](repeating: 0, count: 4096)
        while i.hasBytesAvailable {
            let n = i.read(&b, maxLength: b.count)
            if n <= 0 { break }
            inbox += b[0..<n]
        }
        var at = 0
        while inbox.count - at >= 2 {
            let len = Int(inbox[at]) << 8 | Int(inbox[at + 1])
            if len == 0 || len > 512 { drop(); return }
            if inbox.count - at - 2 < len { break }
            if onPacket(Array(inbox[(at + 2)..<(at + 2 + len)])) > 0 { lastRx = Date() }
            at += 2 + len
        }
        inbox.removeFirst(at)
    }

    private func pumpOut() {
        guard let o = channel?.outputStream else { return }
        while o.hasSpaceAvailable {
            if partial.isEmpty {
                if outbox.isEmpty { return }
                partial = outbox.removeFirst()
            }
            let n = o.write(partial, maxLength: partial.count)
            if n <= 0 { return }
            partial.removeFirst(n)
        }
    }
}

/// Voice over any common IP network: the Android hotspot or the same Wi-Fi.
final class UdpLink {
    static let port: UInt16 = 47800
    private let onPacket: ([UInt8]) -> Int32
    private let queue = DispatchQueue(label: "udp", qos: .userInitiated)
    private var fd: Int32 = -1
    private var source: DispatchSourceRead?
    private var hints: [UInt32] = []                   // network byte order
    private var heard: [UInt64: Date] = [:]            // address << 16 | port
    private var closed = false

    init(onPacket: @escaping ([UInt8]) -> Int32) {
        self.onPacket = onPacket
        queue.async { self.open() }
    }

    var connected: Bool { queue.sync { heard.values.contains { Date().timeIntervalSince($0) < 2 } } }

    func setHints(_ text: String) {
        let list = text.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter(Self.isPrivate).prefix(6).map { inet_addr($0) }
        queue.async { self.hints = Array(list) }
    }

    func send(_ d: [UInt8], hello: Bool) {
        queue.async { [self] in
            guard !closed else { return }
            if fd < 0 { open() }
            let now = Date()
            if let live = heard.filter({ now.timeIntervalSince($0.value) < 2 }).max(by: { $0.value < $1.value })?.key {
                sendTo(d, UInt32(live >> 16), UInt16(live & 0xffff))
            } else if hello {
                for a in hints { sendTo(d, a, Self.port.bigEndian) }
                for k in heard.keys { sendTo(d, UInt32(k >> 16), UInt16(k & 0xffff)) }
            }
            heard = heard.filter { now.timeIntervalSince($0.value) < 600 }
        }
    }

    func close() { queue.async { [self] in closed = true; shut() } }

    private func shut() {
        source?.cancel(); source = nil               // the cancel handler closes the descriptor
        fd = -1
    }

    private func open() {
        let s = socket(AF_INET, SOCK_DGRAM, 0)
        guard s >= 0 else { return }
        var one: Int32 = 1
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, 4)
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, 4)
        _ = fcntl(s, F_SETFL, O_NONBLOCK)
        var a = sockaddr_in()
        a.sin_family = sa_family_t(AF_INET); a.sin_port = Self.port.bigEndian
        let r = withUnsafePointer(to: &a) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(s, $0, 16) } }
        guard r == 0 else { Darwin.close(s); return }
        fd = s
        let src = DispatchSource.makeReadSource(fileDescriptor: s, queue: queue)
        src.setEventHandler { [weak self] in self?.receive(s) }
        src.setCancelHandler { Darwin.close(s) }
        src.resume()
        source = src
    }

    private func receive(_ s: Int32) {
        var b = [UInt8](repeating: 0, count: 600)
        while true {
            var a = sockaddr_in(), len = socklen_t(16)
            let n = withUnsafeMutablePointer(to: &a) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { recvfrom(s, &b, 600, 0, $0, &len) } }
            if n <= 0 { if n < 0, errno != EAGAIN, errno != EINTR { shut() }; return }
            // Only a packet that passes authentication makes its sender our partner.
            if onPacket(Array(b[0..<n])) > 0 { heard[UInt64(a.sin_addr.s_addr) << 16 | UInt64(a.sin_port)] = Date() }
        }
    }

    private func sendTo(_ d: [UInt8], _ addr: UInt32, _ port: UInt16) {
        guard fd >= 0 else { return }
        var a = sockaddr_in()
        a.sin_family = sa_family_t(AF_INET); a.sin_port = port; a.sin_addr.s_addr = addr
        let r = withUnsafePointer(to: &a) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { sendto(fd, d, d.count, 0, $0, 16) } }
        if r < 0, errno == EPIPE || errno == ENOTCONN || errno == EBADF { shut() }
    }

    static func isPrivate(_ s: String) -> Bool {
        let p = s.split(separator: ".").compactMap { UInt8($0) }
        guard p.count == 4 else { return false }
        return p[0] == 10 || (p[0] == 172 && p[1] & 0xf0 == 16) || (p[0] == 192 && p[1] == 168)
    }

    static func localAddresses() -> [String] {
        var out: [String] = [], list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0 else { return [] }
        defer { freeifaddrs(list) }
        var i = list
        while let p = i {
            let f = p.pointee
            i = f.ifa_next
            let name = String(cString: f.ifa_name)
            guard let sa = f.ifa_addr, sa.pointee.sa_family == UInt8(AF_INET), name.hasPrefix("en") || name.hasPrefix("bridge") else { continue }
            var h = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            if getnameinfo(sa, socklen_t(sa.pointee.sa_len), &h, socklen_t(h.count), nil, 0, NI_NUMERICHOST) == 0 {
                let s = String(cString: h)
                if isPrivate(s) { out.append(s) }
            }
        }
        return out
    }
}
