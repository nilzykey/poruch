import AVFoundation
import SwiftUI

@MainActor
final class Session: ObservableObject {
    @AppStorage("code") var code = ""
    @AppStorage("muted") var muted = false { didSet { apply() } }
    @AppStorage("headset") var headset = false { didSet { audio?.start(headsetMic: headset) } }
    @AppStorage("duck") var duck = false { didSet { if !duck { audio?.duck(false) } } }
    @AppStorage("denoise") var denoise = true { didSet { apply() } }
    @AppStorage("own") var own = true { didSet { apply() } }
    @AppStorage("vol") var vol = 0.5 { didSet { apply() } }
    @AppStorage("sens") var sens = 0.6 { didSet { apply() } }
    @AppStorage("lastPeer") var lastPeer = ""

    @Published var on = false
    @Published var linked = false
    @Published var status = "Вимкнено"
    @Published var who = ""
    @Published var detail = "Діагностика з'явиться після запуску."

    private var core: Core?, audio: AudioIO?, ble: BleLink?, udp: UdpLink?
    private var timer: Timer?
    private var tick = 0, ducking = false, starting = false
    private var testing = false

    var codeOk: Bool { code.trimmingCharacters(in: .whitespaces).count >= 6 }

    /// Nothing to press: opening the app is enough.
    func autoStart() {
        if let t = ProcessInfo.processInfo.environment["PORUCH_TEST_CODE"] { code = t; testing = true }
        if codeOk, !on { start() }
    }

    func start() {
        guard codeOk, !starting, !on else { return }
        starting = true
        AVAudioApplication.requestRecordPermission { ok in
            DispatchQueue.main.async { if ok { self.begin() } else { self.starting = false; self.status = "Дозвольте мікрофон у Параметрах" } }
        }
    }

    private func begin() {
        let secret = code.trimmingCharacters(in: .whitespaces)
        status = "Запускаюсь…"
        DispatchQueue.global().async {
            let c = Core(code: secret)                 // key derivation takes a moment
            DispatchQueue.main.async { self.run(c) }
        }
    }

    private func run(_ c: Core) {
        starting = false
        core = c
        apply()
        let b = BleLink { c.receive($0) }
        let u = UdpLink { c.receive($0) }
        u.setHints(lastPeer)
        ble = b; udp = u
        let a = AudioIO(core: c, allowSpeaker: testing) { Self.flush(c, b, u, hello: false) }
        audio = a
        a.start(headsetMic: headset)
        on = true
        timer = Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.step() }
        }
        RunLoop.main.add(timer!, forMode: .common)
    }

    func stop() {
        timer?.invalidate(); timer = nil
        audio?.stop(); ble?.close(); udp?.close()
        audio = nil; ble = nil; udp = nil; core = nil
        on = false; linked = false; ducking = false
        status = "Вимкнено"; who = ""
    }

    func codeChanged() { if on { stop(); if codeOk { start() } } }

    private func apply() {
        core?.setMuted(muted); core?.setDenoise(denoise); core?.setOwnVoice(own)
        core?.setSensitivity(sens); core?.setVolume(vol * vol * 4)
    }

    private nonisolated static func flush(_ c: Core, _ b: BleLink, _ u: UdpLink, hello: Bool) {
        while let p = c.nextPacket() { b.send(p); u.send(p, hello: hello) }
    }

    private func step() {
        guard let c = core, let b = ble, let u = udp, let a = audio else { return }
        tick += 1
        let s = c.stats()
        if tick % 10 == 0 {
            c.hello(UdpLink.localAddresses().joined(separator: ","))
            Self.flush(c, b, u, hello: true)
            let peer = c.peerText()
            if !peer.isEmpty { u.setHints(peer); if peer != lastPeer { lastPeer = peer } }
            b.watchdog(); a.watchdog()
        }
        let d = duck && a.headphones && s.peer_speaking != 0
        if d != ducking { ducking = d; a.duck(d) }
        if tick % 4 == 0 { show(s, b, u, a) }
    }

    private func show(_ s: PrStats, _ b: BleLink, _ u: UdpLink, _ a: AudioIO) {
        let bl = b.connected, ul = u.connected
        linked = bl || ul
        status = !a.headphones ? "Підключіть навушники"
            : bl && ul ? "На зв'язку: Bluetooth + Wi-Fi" : bl ? "На зв'язку: Bluetooth" : ul ? "На зв'язку: Wi-Fi"
            : s.rejected > 5 && s.received == 0 ? "Перевірте кодове слово" : "Шукаю другий телефон…"
        let me = s.speaking != 0, peer = s.peer_speaking != 0
        who = me && peer ? "говорите обоє" : me ? "вас чути" : peer ? "говорить партнер" : "тиша"
        detail = """
        Мікрофон: \(a.micName), \(Int(s.mic_db)) дБ
        Bluetooth: \(b.state)
        Затримка мережі: \(s.rtt_ms >= 0 ? "\(s.rtt_ms / 2) мс" : "-"), буфер \(s.jitter_ms) мс
        Власний голос повертається: \(s.echo_lag_ms >= 0 ? "так, \(s.echo_lag_ms) мс" : "ні")
        Пакетів: \(s.received), замасковано: \(s.lost), чужих: \(s.rejected)
        """ + (a.error.isEmpty ? "" : "\nПомилка: \(a.error)")
    }
}

private let amber = Color(red: 1, green: 0.706, blue: 0.329)
private let ink = Color(red: 0.078, green: 0.086, blue: 0.106)
private let panel = Color(red: 0.118, green: 0.133, blue: 0.165)

struct ContentView: View {
    @StateObject private var s = Session()
    @FocusState private var editing: Bool

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                Text("Поруч").font(.largeTitle.bold())
                card {
                    VStack(spacing: 12) {
                        Text(s.status).font(.title3.weight(.semibold)).multilineTextAlignment(.center)
                            .foregroundStyle(s.linked ? Color(red: 0.36, green: 0.79, blue: 0.545) : .white)
                        Text(s.on ? s.who : " ").foregroundStyle(.secondary)
                        Button { editing = false; s.on ? s.stop() : s.start() } label: {
                            Text(s.on ? "Вимкнути" : "Увімкнути").font(.headline).frame(maxWidth: .infinity, minHeight: 54)
                        }
                        .foregroundStyle(ink).background(amber.opacity(s.codeOk ? 1 : 0.4), in: Capsule()).disabled(!s.codeOk)
                    }.frame(maxWidth: .infinity)
                }
                card {
                    Text("Спільне кодове слово")
                    hint("Однакове на обох телефонах, від 6 символів. Розмова ним шифрується.")
                    TextField("наприклад, кавова-зима-27", text: $s.code)
                        .textInputAutocapitalization(.never).autocorrectionDisabled().focused($editing)
                        .padding(12).background(ink, in: RoundedRectangle(cornerRadius: 10))
                        .submitLabel(.done).onSubmit { editing = false }
                        .onChange(of: editing) { _, now in if !now { s.codeChanged() } }
                }
                card {
                    Toggle("Не передавати мій голос", isOn: $s.muted)
                    Toggle("Мікрофон навушників", isOn: $s.headset)
                    hint("Вимкнено: мікрофон телефона, музика в повному стерео. Увімкнено: телефон може бути в кишені, але Bluetooth погіршує музику.")
                    Toggle("Приглушувати музику, коли говорять", isOn: $s.duck)
                    hint("Якщо музика після фрази не повертає гучність, вимкніть.")
                    Toggle("Шумодав", isOn: $s.denoise)
                    Toggle("Прибирати мій голос із навушників", isOn: $s.own)
                    hint("Коли стоїте поруч, ви не чуєте себе через мікрофон іншого телефона.")
                }
                card {
                    Text("Гучність голосу партнера"); Slider(value: $s.vol)
                    Text("Чутливість мікрофона"); Slider(value: $s.sens)
                }
                card { Text(s.detail).font(.footnote).foregroundStyle(.secondary) }
            }.padding(20)
        }
        .scrollDismissesKeyboard(.interactively)
        .background(ink.ignoresSafeArea()).tint(amber).preferredColorScheme(.dark)
        .task { s.autoStart() }
    }

    private func card<V: View>(@ViewBuilder _ v: () -> V) -> some View {
        VStack(alignment: .leading, spacing: 10, content: v).padding(16).frame(maxWidth: .infinity, alignment: .leading)
            .background(panel, in: RoundedRectangle(cornerRadius: 18))
    }
    private func hint(_ t: String) -> some View { Text(t).font(.footnote).foregroundStyle(.secondary) }
}

@main
struct PoruchApp: App {
    var body: some Scene { WindowGroup { ContentView() } }
}
