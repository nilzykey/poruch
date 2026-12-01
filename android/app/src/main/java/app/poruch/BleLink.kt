package app.poruch

import android.annotation.SuppressLint
import android.bluetooth.*
import android.bluetooth.le.*
import android.content.Context
import android.os.ParcelUuid
import java.io.DataInputStream
import java.util.UUID
import java.util.concurrent.LinkedBlockingDeque
import java.util.concurrent.TimeUnit

/** Direct phone-to-phone voice over Bluetooth LE. This phone advertises; the iPhone connects, reads the
 *  L2CAP channel number (PSM) and opens a channel. Frames: 2-byte big-endian length + packet. */
@SuppressLint("MissingPermission")
class BleLink(private val ctx: Context, private val onPacket: (ByteArray, Int) -> Int) {
    companion object {
        val SERVICE: UUID = UUID.fromString("7d1c0001-6f4b-4b7e-9a35-706f72756368")
        val PSM_CHAR: UUID = UUID.fromString("7d1c0002-6f4b-4b7e-9a35-706f72756368")
    }

    @Volatile private var run = true
    @Volatile private var socket: BluetoothSocket? = null
    @Volatile private var lastRx = 0L
    @Volatile var state = "вимкнено"; private set
    private val out = LinkedBlockingDeque<ByteArray>(6)
    private val mgr = ctx.getSystemService(BluetoothManager::class.java)
    private var server: BluetoothServerSocket? = null
    private var gatt: BluetoothGattServer? = null
    private var advCb: AdvertiseCallback? = null

    val connected get() = socket != null && System.currentTimeMillis() - lastRx < 3000

    private val main = Thread({
        while (run) {
            try { session() } catch (e: Exception) { state = e.message ?: "помилка" }
            teardown()
            if (run) try { Thread.sleep(2000) } catch (_: InterruptedException) {}
        }
    }, "ble").apply { start() }

    private fun session() {
        val ad = mgr?.adapter
        if (ad == null || !ad.isEnabled) { state = "вимкнено"; return }
        val srv = ad.listenUsingInsecureL2capChannel()
        server = srv
        val psm = srv.psm
        val g = mgr.openGattServer(ctx, object : BluetoothGattServerCallback() {
            override fun onCharacteristicReadRequest(d: BluetoothDevice, id: Int, off: Int, c: BluetoothGattCharacteristic) {
                val v = byteArrayOf((psm and 255).toByte(), (psm shr 8).toByte())
                gatt?.sendResponse(d, id, BluetoothGatt.GATT_SUCCESS, off, if (off < 2) v.copyOfRange(off, 2) else ByteArray(0))
            }
        }) ?: throw IllegalStateException("GATT недоступний")
        gatt = g
        g.addService(BluetoothGattService(SERVICE, BluetoothGattService.SERVICE_TYPE_PRIMARY).apply {
            addCharacteristic(BluetoothGattCharacteristic(PSM_CHAR, BluetoothGattCharacteristic.PROPERTY_READ,
                BluetoothGattCharacteristic.PERMISSION_READ))
        })
        advertise(ad)
        while (run && ad.isEnabled) {
            if (socket == null) state = "чекаю на iPhone"
            val s = srv.accept()            // blocks; closed by teardown()
            val old = socket
            socket = s; lastRx = System.currentTimeMillis(); out.clear(); state = "з'єднано"
            try { old?.close() } catch (_: Exception) {}
            Thread({ read(s) }, "ble-rx").start()
            Thread({ write(s) }, "ble-tx").start()
        }
    }

    private fun advertise(ad: BluetoothAdapter) {
        val cb = object : AdvertiseCallback() {
            override fun onStartFailure(e: Int) { state = "реклама BLE: помилка $e" }
        }
        advCb = cb
        val adv = ad.bluetoothLeAdvertiser ?: throw IllegalStateException("телефон не вміє BLE-рекламу")
        adv.startAdvertising(
            AdvertiseSettings.Builder().setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_BALANCED)
                .setTxPowerLevel(AdvertiseSettings.ADVERTISE_TX_POWER_HIGH).setConnectable(true).setTimeout(0).build(),
            AdvertiseData.Builder().addServiceUuid(ParcelUuid(SERVICE)).setIncludeDeviceName(false).build(), cb)
    }

    private fun read(s: BluetoothSocket) {
        try {
            val i = DataInputStream(s.inputStream)
            val buf = ByteArray(512)
            while (run && socket === s) {
                val n = i.readUnsignedShort()
                if (n == 0 || n > buf.size) throw IllegalStateException("bad frame")
                i.readFully(buf, 0, n)
                if (onPacket(buf, n) > 0) lastRx = System.currentTimeMillis()
                // A stranger who cannot authenticate must not keep the channel.
                else if (System.currentTimeMillis() - lastRx > 6000) throw IllegalStateException("no auth")
            }
        } catch (_: Exception) {}
        drop(s)
    }

    private fun write(s: BluetoothSocket) {
        try {
            val o = s.outputStream
            while (run && socket === s) {
                val d = out.pollFirst(500, TimeUnit.MILLISECONDS) ?: continue
                val f = ByteArray(d.size + 2)
                f[0] = (d.size shr 8).toByte(); f[1] = d.size.toByte()
                d.copyInto(f, 2)
                o.write(f)
            }
        } catch (_: Exception) {}
        drop(s)
    }

    private fun drop(s: BluetoothSocket) {
        try { s.close() } catch (_: Exception) {}
        if (socket === s) { socket = null; state = "чекаю на iPhone" }
    }

    /** Never blocks: when the radio cannot keep up the oldest audio is dropped instead of growing the delay. */
    fun send(d: ByteArray) {
        if (socket == null) return
        while (!out.offerLast(d)) out.pollFirst()
    }

    /** Bluetooth was switched off or on: restart everything. */
    fun restart() { teardown(); main.interrupt() }

    private fun teardown() {
        try { advCb?.let { mgr?.adapter?.bluetoothLeAdvertiser?.stopAdvertising(it) } } catch (_: Exception) {}
        advCb = null
        try { gatt?.close() } catch (_: Exception) {}
        gatt = null
        try { server?.close() } catch (_: Exception) {}
        server = null
        socket?.let { drop(it) }
    }

    fun close() { run = false; restart() }
}
