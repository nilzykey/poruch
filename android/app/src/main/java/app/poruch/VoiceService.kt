package app.poruch

import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.SharedPreferences
import android.content.pm.ServiceInfo
import android.media.*
import android.net.wifi.WifiManager
import android.os.*
import java.util.concurrent.locks.ReentrantReadWriteLock
import kotlin.concurrent.read
import kotlin.concurrent.write

/** Keeps the conversation alive with the screen off: microphone, playback, both links. */
@SuppressLint("MissingPermission")
class VoiceService : Service(), SharedPreferences.OnSharedPreferenceChangeListener {

    companion object {
        @Volatile var instance: VoiceService? = null
        fun prefs(c: Context): SharedPreferences = c.getSharedPreferences("poruch", MODE_PRIVATE)
        private const val STOP = "app.poruch.STOP"
    }

    class Status(val text: String, val detail: String, val linked: Boolean, val me: Boolean, val peer: Boolean)

    private var h = 0L
    private val lock = ReentrantReadWriteLock()        // guards `h` against use after destroy
    @Volatile private var run = false
    @Volatile private var audioGen = 0
    @Volatile private var headphones = false
    @Volatile private var micName = "-"
    @Volatile private var headsetActive = false
    @Volatile private var audioError = ""
    private var ble: BleLink? = null
    private var udp: UdpLink? = null
    private lateinit var am: AudioManager
    private lateinit var p: SharedPreferences
    private var wake: PowerManager.WakeLock? = null
    private var wifi: WifiManager.WifiLock? = null
    private var focus: AudioFocusRequest? = null
    private var ducking = false
    private val ui = Handler(Looper.getMainLooper())

    override fun onBind(i: Intent?) = null

    override fun onStartCommand(i: Intent?, flags: Int, id: Int): Int {
        if (i?.action == STOP) { stopSelf(); return START_NOT_STICKY }
        if (run) return START_STICKY
        am = getSystemService(AudioManager::class.java)
        p = prefs(this)
        try { goForeground() } catch (e: Exception) { stopSelf(); return START_NOT_STICKY }
        run = true
        instance = this
        Thread({ begin() }, "begin").start()           // key derivation takes a moment
        return START_STICKY
    }

    private fun goForeground() {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel("voice", "Розмова", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val stop = PendingIntent.getService(this, 1, Intent(this, VoiceService::class.java).setAction(STOP), PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(this, "voice").setSmallIcon(R.drawable.ic_fg).setContentTitle("Поруч працює")
            .setContentText("Мікрофон увімкнено, чуєте одне одного").setContentIntent(open).setOngoing(true)
            .addAction(Notification.Action.Builder(null, "Вимкнути", stop).build()).build()
        startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE or ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
    }

    private fun begin() {
        val handle = Core.create((p.getString("code", "") ?: "").trim().toByteArray())
        lock.write { h = handle }
        if (!run) return
        onSharedPreferenceChanged(p, null)
        p.registerOnSharedPreferenceChangeListener(this)
        val rx = { d: ByteArray, n: Int -> lock.read { if (h != 0L) Core.receive(h, d, n) else 0 } }
        udp = try { UdpLink(rx) } catch (e: Exception) { null }
        udp?.setHints(p.getString("lastPeer", "") ?: "")
        ble = BleLink(this, rx)
        wake = getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "poruch:voice").apply { acquire() }
        wifi = getSystemService(WifiManager::class.java).createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "poruch").apply { acquire() }
        am.registerAudioDeviceCallback(devices, ui)
        registerReceiver(btState, IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED))
        ui.post { restartAudio() }
        Thread({ pump() }, "pump").start()
    }

    private val btState = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) { ble?.restart() }
    }
    private val devices = object : AudioDeviceCallback() {
        override fun onAudioDevicesAdded(a: Array<AudioDeviceInfo>) = later()
        override fun onAudioDevicesRemoved(a: Array<AudioDeviceInfo>) = later()
        private fun later() { ui.removeCallbacks(restart); ui.postDelayed(restart, 700) }
    }
    private val restart = Runnable { restartAudio() }

    override fun onSharedPreferenceChanged(sp: SharedPreferences, key: String?) {
        lock.read {
            if (h == 0L) return
            Core.set(h, Core.MUTED, if (p.getBoolean("muted", false)) 1f else 0f)
            Core.set(h, Core.DENOISE, if (p.getBoolean("denoise", true)) 1f else 0f)
            Core.set(h, Core.OWN_VOICE, if (p.getBoolean("own", true)) 1f else 0f)
            Core.set(h, Core.SENSITIVITY, p.getInt("sens", 60) / 100f)
            Core.set(h, Core.VOLUME, p.getInt("vol", 50) / 50f * (p.getInt("vol", 50) / 50f))
        }
        if (key == "headset") ui.post { restartAudio() }
    }

    // ---------------------------------------------------------------- audio

    private val OUT_TYPES = setOf(AudioDeviceInfo.TYPE_BLUETOOTH_A2DP, AudioDeviceInfo.TYPE_BLUETOOTH_SCO, AudioDeviceInfo.TYPE_BLE_HEADSET,
        AudioDeviceInfo.TYPE_WIRED_HEADPHONES, AudioDeviceInfo.TYPE_WIRED_HEADSET, AudioDeviceInfo.TYPE_USB_HEADSET)

    /** Picks the route and starts fresh capture and playback threads; the old ones see a new generation and exit. */
    private fun restartAudio() {
        if (!run) return
        val gen = ++audioGen
        val outs = am.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
        headphones = outs.any { it.type in OUT_TYPES } || p.getBoolean("allowSpeaker", false)
        headsetActive = false
        if (p.getBoolean("headset", false)) {
            // Headset microphone: LE Audio if phone and headphones support it, else classic hands-free.
            val dev = am.availableCommunicationDevices.let { l ->
                l.firstOrNull { it.type == AudioDeviceInfo.TYPE_BLE_HEADSET } ?: l.firstOrNull { it.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO }
            }
            if (dev != null) {
                am.mode = AudioManager.MODE_IN_COMMUNICATION
                headsetActive = am.setCommunicationDevice(dev)
            }
        }
        if (!headsetActive) { am.clearCommunicationDevice(); am.mode = AudioManager.MODE_NORMAL }
        Thread({ captureLoop(gen) }, "mic").start()
        Thread({ renderLoop(gen) }, "ear").start()
    }

    private fun captureLoop(gen: Int) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO)
        val rate = 48000
        val buf = FloatArray(480)
        while (run && gen == audioGen) {
            var rec: AudioRecord? = null
            try {
                val min = AudioRecord.getMinBufferSize(rate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_FLOAT)
                // VOICE_RECOGNITION: no vendor noise gate or gain riding, our own processing does that.
                val src = if (headsetActive) MediaRecorder.AudioSource.VOICE_COMMUNICATION else MediaRecorder.AudioSource.VOICE_RECOGNITION
                rec = AudioRecord.Builder().setAudioSource(src)
                    .setAudioFormat(AudioFormat.Builder().setSampleRate(rate).setChannelMask(AudioFormat.CHANNEL_IN_MONO)
                        .setEncoding(AudioFormat.ENCODING_PCM_FLOAT).build())
                    .setBufferSizeInBytes(maxOf(min, 480 * 4 * 4)).build()
                if (!headsetActive) am.getDevices(AudioManager.GET_DEVICES_INPUTS)
                    .firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_MIC }?.let { rec.preferredDevice = it }
                rec.startRecording()
                if (rec.recordingState != AudioRecord.RECORDSTATE_RECORDING) throw IllegalStateException("мікрофон зайнятий")
                audioError = ""
                micName = if (headsetActive) "навушники" else "телефон"
                while (run && gen == audioGen) {
                    val n = rec.read(buf, 0, buf.size, AudioRecord.READ_BLOCKING)
                    if (n < 0) throw IllegalStateException("мікрофон: $n")
                    lock.read { if (h != 0L) Core.capture(h, buf, n, rate) }
                    flush()
                }
            } catch (e: Exception) {
                audioError = e.message ?: "помилка мікрофона"
                SystemClock.sleep(1000)
            } finally { try { rec?.release() } catch (_: Exception) {} }
        }
    }

    private fun renderLoop(gen: Int) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO)
        val buf = FloatArray(480)
        while (run && gen == audioGen) {
            var t: AudioTrack? = null
            try {
                val min = AudioTrack.getMinBufferSize(48000, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_FLOAT)
                t = AudioTrack.Builder()
                    .setAudioAttributes(AudioAttributes.Builder()
                        .setUsage(if (headsetActive) AudioAttributes.USAGE_VOICE_COMMUNICATION else AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build())
                    .setAudioFormat(AudioFormat.Builder().setSampleRate(48000).setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                        .setEncoding(AudioFormat.ENCODING_PCM_FLOAT).build())
                    .setBufferSizeInBytes(maxOf(min, 480 * 4 * 2)).setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY).build()
                t.play()
                while (run && gen == audioGen) {
                    lock.read { if (h != 0L) Core.render(h, buf, buf.size) else buf.fill(0f) }
                    if (!headphones) buf.fill(0f)      // never on the loudspeaker: it would howl
                    val n = t.write(buf, 0, buf.size, AudioTrack.WRITE_BLOCKING)
                    if (n < 0) throw IllegalStateException("звук: $n")
                }
            } catch (e: Exception) {
                audioError = e.message ?: "помилка звуку"
                SystemClock.sleep(500)
            } finally { try { t?.release() } catch (_: Exception) {} }
        }
    }

    // ---------------------------------------------------------------- network

    private fun flush(hello: Boolean = false) {
        while (true) {
            val d = lock.read { if (h != 0L) Core.nextPacket(h) else null } ?: return
            ble?.send(d)
            udp?.send(d, hello)
        }
    }

    private fun pump() {
        var tick = 0
        while (run) {
            SystemClock.sleep(50)
            if (tick++ % 10 == 0) {
                val mine = UdpLink.localAddresses().joinToString(",") { it.second }
                lock.read { if (h != 0L) Core.hello(h, mine.toByteArray()) }
                flush(true)
                val peer = lock.read { if (h != 0L) String(Core.peerText(h)) else "" }
                if (peer.isNotEmpty()) {
                    udp?.setHints(peer)
                    if (peer != p.getString("lastPeer", "")) p.edit().putString("lastPeer", peer).apply()
                }
            }
            val talking = lock.read { h != 0L && Core.stats(h)[3] > 0.5f }
            duck(talking && headphones && p.getBoolean("duck", true))
        }
    }

    /** Asks the system to lower other apps while the partner speaks. */
    private fun duck(on: Boolean) {
        if (on == ducking) return
        ducking = on
        if (on) {
            val f = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK)
                .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ASSISTANCE_NAVIGATION_GUIDANCE)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build()).build()
            focus = f
            am.requestAudioFocus(f)
        } else focus?.let { am.abandonAudioFocusRequest(it); focus = null }
    }

    fun status(): Status {
        val s = lock.read { if (h != 0L) Core.stats(h) else null } ?: return Status("Запускаюсь…", "", false, false, false)
        val b = ble?.connected == true
        val u = udp?.connected == true
        val text = when {
            !headphones -> "Підключіть навушники"
            b && u -> "На зв'язку: Bluetooth + Wi-Fi"
            b -> "На зв'язку: Bluetooth"
            u -> "На зв'язку: Wi-Fi"
            s[9] > 5 && s[8] == 0f -> "Перевірте кодове слово"
            else -> "Шукаю другий телефон…"
        }
        val d = buildString {
            append("Мікрофон: $micName, ${s[0].toInt()} дБ\n")
            append("Bluetooth: ${ble?.state ?: "-"}\n")
            append("Затримка мережі: ${if (s[5] >= 0) "${s[5].toInt() / 2} мс" else "-"}, буфер ${s[4].toInt()} мс\n")
            append("Власний голос повертається: ${if (s[6] >= 0) "так, ${s[6].toInt()} мс" else "ні"}\n")
            append("Пакетів: ${s[8].toInt()}, замасковано: ${s[7].toInt()}, чужих: ${s[9].toInt()}")
            if (audioError.isNotEmpty()) append("\nПомилка: $audioError")
        }
        return Status(text, d, b || u, s[2] > 0.5f, s[3] > 0.5f)
    }

    override fun onDestroy() {
        run = false
        audioGen++
        instance = null
        ui.removeCallbacksAndMessages(null)
        try { p.unregisterOnSharedPreferenceChangeListener(this) } catch (_: Exception) {}
        try { am.unregisterAudioDeviceCallback(devices) } catch (_: Exception) {}
        try { unregisterReceiver(btState) } catch (_: Exception) {}
        try { am.clearCommunicationDevice(); am.mode = AudioManager.MODE_NORMAL; focus?.let { am.abandonAudioFocusRequest(it) } } catch (_: Exception) {}
        ble?.close(); udp?.close()
        try { wake?.release(); wifi?.release() } catch (_: Exception) {}
        val old = lock.write { val o = h; h = 0L; o }
        if (old != 0L) Core.destroy(old)
        super.onDestroy()
    }
}
