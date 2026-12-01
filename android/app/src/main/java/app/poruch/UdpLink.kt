package app.poruch

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.util.concurrent.ConcurrentHashMap

/** Voice over any common IP network (hotspot or Wi-Fi). Addresses are learned from the BLE link,
 *  from the partner's packets, and by probing the phones joined to our own hotspot. */
class UdpLink(private val onPacket: (ByteArray, Int) -> Int) {
    companion object {
        const val PORT = 47800
        private val AP_NAMES = Regex("^(ap|swlan|softap|wlan[1-9]).*")
        fun localAddresses(): List<Pair<String, String>> = try {
            NetworkInterface.getNetworkInterfaces().toList().filter { it.isUp && !it.isLoopback }.flatMap { i ->
                i.inetAddresses.toList().filterIsInstance<Inet4Address>().filter { it.isSiteLocalAddress }
                    .map { i.name to it.hostAddress!! }
            }.filter { !it.first.startsWith("rmnet") && !it.first.startsWith("ccmni") && !it.first.startsWith("tun") }
        } catch (e: Exception) { emptyList() }
    }

    @Volatile private var run = true
    private val socket = DatagramSocket(null).apply { reuseAddress = true; bind(InetSocketAddress(PORT)) }
    private val heard = ConcurrentHashMap<InetSocketAddress, Long>()
    @Volatile private var hints: List<InetSocketAddress> = emptyList()
    private var lastSweep = 0L

    val connected get() = heard.values.any { now() - it < 2000 }
    private fun now() = System.currentTimeMillis()

    private val rx = Thread({
        val buf = ByteArray(600)
        while (run) try {
            val p = DatagramPacket(buf, buf.size)
            socket.receive(p)
            // Only a packet that passes authentication makes its sender our partner.
            if (onPacket(buf, p.length) > 0) heard[InetSocketAddress(p.address, p.port)] = now()
        } catch (e: Exception) { if (run) Thread.sleep(100) }
    }, "udp-rx").apply { start() }

    fun setHints(text: String) {
        hints = text.split(",").mapNotNull { s ->
            val t = s.trim()
            if (t.matches(Regex("[0-9.]{7,15}"))) try { InetSocketAddress(InetAddress.getByName(t), PORT) } catch (e: Exception) { null } else null
        }.filter { it.address.isSiteLocalAddress }.take(6)
    }

    fun send(d: ByteArray, isHello: Boolean) {
        val t = now()
        val live = heard.filterValues { t - it < 2000 }.maxByOrNull { it.value }?.key
        if (live != null) sendTo(d, live)
        else if (isHello) {
            hints.forEach { sendTo(d, it) }
            heard.keys.forEach { sendTo(d, it) }
            if (t - lastSweep > 8000) { lastSweep = t; sweepHotspot(d) }
        }
        heard.entries.removeIf { t - it.value > 600_000 }
    }

    private fun sweepHotspot(d: ByteArray) {
        for ((name, ip) in localAddresses()) {
            if (!AP_NAMES.matches(name)) continue
            val base = ip.substringBeforeLast('.')
            for (i in 1..254) if ("$base.$i" != ip) sendTo(d, InetSocketAddress(InetAddress.getByName("$base.$i"), PORT))
        }
    }

    private fun sendTo(d: ByteArray, a: InetSocketAddress) {
        try { socket.send(DatagramPacket(d, d.size, a)) } catch (_: Exception) {}
    }

    fun close() { run = false; socket.close() }
}
