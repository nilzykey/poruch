import Foundation

/// Swift owner of the shared C++ core. Reference counted, so audio and network callbacks that still
/// hold it can never touch a destroyed engine.
final class Core: @unchecked Sendable {
    private let e: OpaquePointer
    init(code: String) { e = pr_create(code) }
    deinit { pr_destroy(e) }

    func setMuted(_ v: Bool) { pr_set_muted(e, v ? 1 : 0) }
    func setDenoise(_ v: Bool) { pr_set_denoise(e, v ? 1 : 0) }
    func setOwnVoice(_ v: Bool) { pr_set_own_voice_suppression(e, v ? 1 : 0) }
    func setSensitivity(_ v: Double) { pr_set_sensitivity(e, Float(v)) }
    func setVolume(_ v: Double) { pr_set_volume(e, Float(v)) }
    func capture(_ p: UnsafePointer<Float>, _ n: Int, rate: Int) { pr_capture(e, p, Int32(n), Int32(rate)) }
    func render(_ p: UnsafeMutablePointer<Float>, _ n: Int) { pr_render(e, p, Int32(n)) }
    func hello(_ text: String) { pr_send_hello(e, text) }

    func receive(_ d: [UInt8]) -> Int32 { d.withUnsafeBufferPointer { pr_receive(e, $0.baseAddress, Int32(d.count)) } }

    func nextPacket() -> [UInt8]? {
        var b = [UInt8](repeating: 0, count: Int(PR_MAX_PACKET))
        let n = pr_next_packet(e, &b, Int32(b.count))
        return n > 0 ? Array(b[0..<Int(n)]) : nil
    }
    func peerText() -> String {
        var b = [CChar](repeating: 0, count: 320)
        pr_peer_text(e, &b, Int32(b.count))
        return String(cString: b)
    }
    func stats() -> PrStats { var s = PrStats(); pr_get_stats(e, &s); return s }
}
