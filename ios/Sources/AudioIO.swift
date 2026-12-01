import AVFoundation

/// Microphone and playback. Two modes:
///  - phone microphone + A2DP: the music of other apps keeps full stereo quality;
///  - headset microphone (hands-free profile): iOS switches the headphones to call quality.
final class AudioIO {
    private let core: Core
    private let onCapture: () -> Void
    private var engine: AVAudioEngine?
    private var headsetMic = false
    private var wantRunning = false
    private var observers: [NSObjectProtocol] = []
    private var pending: DispatchWorkItem?
    private let allowSpeaker: Bool
    // Read from the audio thread; a plain Bool box is enough for a mute flag.
    private final class Flag: @unchecked Sendable { var on = false }
    private let audible = Flag()

    private(set) var error = ""
    private(set) var micName = "-"
    var headphones: Bool { audible.on }

    init(core: Core, allowSpeaker: Bool, onCapture: @escaping () -> Void) {
        self.core = core; self.allowSpeaker = allowSpeaker; self.onCapture = onCapture
    }

    func start(headsetMic: Bool) {
        self.headsetMic = headsetMic
        wantRunning = true
        if observers.isEmpty { observe() }
        restart()
    }

    func stop() {
        wantRunning = false
        pending?.cancel()
        observers.forEach { NotificationCenter.default.removeObserver($0) }
        observers = []
        engine?.stop(); engine = nil
        try? AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
    }

    private var options: AVAudioSession.CategoryOptions {
        headsetMic ? [.mixWithOthers, .allowBluetooth] : [.mixWithOthers, .allowBluetoothA2DP]
    }

    /// Lowers other apps while the partner speaks, without deactivating the session.
    func duck(_ on: Bool) {
        guard wantRunning else { return }
        var o = options
        if on { o.insert(.duckOthers) }
        try? AVAudioSession.sharedInstance().setCategory(.playAndRecord, mode: .default, options: o)
    }

    private func restart() {
        guard wantRunning else { return }
        engine?.stop(); engine = nil
        do {
            let s = AVAudioSession.sharedInstance()
            try s.setCategory(.playAndRecord, mode: .default, options: options)
            try? s.setPreferredSampleRate(48000)
            try? s.setPreferredIOBufferDuration(0.02)
            try s.setActive(true)
            if headsetMic {
                if let hfp = s.availableInputs?.first(where: { $0.portType == .bluetoothHFP || $0.portType == .bluetoothLE }) { try? s.setPreferredInput(hfp) }
            } else if let mic = s.availableInputs?.first(where: { $0.portType == .builtInMic }) { try? s.setPreferredInput(mic) }

            let outs = s.currentRoute.outputs.map(\.portType)
            let ear: Set<AVAudioSession.Port> = [.bluetoothA2DP, .bluetoothHFP, .bluetoothLE, .headphones, .usbAudio]
            audible.on = allowSpeaker || outs.contains(where: ear.contains)   // never on the loudspeaker: it would howl

            let eng = AVAudioEngine()
            let inFmt = eng.inputNode.outputFormat(forBus: 0)
            guard inFmt.sampleRate > 0, inFmt.channelCount > 0 else { throw NSError(domain: "мікрофон недоступний", code: 1) }
            let rate = Int(inFmt.sampleRate)
            let core = self.core, flush = onCapture, audible = self.audible
            let sink = AVAudioSinkNode { _, frames, abl in
                if let p = abl.pointee.mBuffers.mData?.assumingMemoryBound(to: Float.self) {
                    core.capture(p, Int(frames), rate: rate)
                    flush()
                }
                return noErr
            }
            let outFmt = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 48000, channels: 1, interleaved: false)!
            let src = AVAudioSourceNode(format: outFmt) { _, _, frames, abl in
                let b = UnsafeMutableAudioBufferListPointer(abl)
                guard let p = b[0].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
                core.render(p, Int(frames))
                if !audible.on { memset(p, 0, Int(frames) * 4) }
                return noErr
            }
            eng.attach(sink); eng.attach(src)
            eng.connect(eng.inputNode, to: sink, format: inFmt)
            eng.connect(src, to: eng.mainMixerNode, format: outFmt)
            eng.prepare()
            try eng.start()
            engine = eng
            error = ""
            micName = s.currentRoute.inputs.first?.portName ?? "-"
        } catch {
            self.error = (error as NSError).domain + " " + String((error as NSError).code)
            schedule(after: 2)
        }
    }

    private func schedule(after t: Double) {
        pending?.cancel()
        let w = DispatchWorkItem { [weak self] in self?.restart() }
        pending = w
        DispatchQueue.main.asyncAfter(deadline: .now() + t, execute: w)
    }

    private func observe() {
        let c = NotificationCenter.default
        func on(_ n: Notification.Name, _ f: @escaping (Notification) -> Void) {
            observers.append(c.addObserver(forName: n, object: nil, queue: .main, using: f))
        }
        on(AVAudioSession.interruptionNotification) { [weak self] n in
            let t = n.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt
            if t == AVAudioSession.InterruptionType.ended.rawValue { self?.schedule(after: 0.5) }
        }
        on(AVAudioSession.routeChangeNotification) { [weak self] n in
            let r = (n.userInfo?[AVAudioSessionRouteChangeReasonKey] as? UInt).flatMap(AVAudioSession.RouteChangeReason.init)
            if r == .newDeviceAvailable || r == .oldDeviceUnavailable { self?.schedule(after: 0.7) }
        }
        on(.AVAudioEngineConfigurationChange) { [weak self] _ in self?.schedule(after: 0.5) }
        on(AVAudioSession.mediaServicesWereResetNotification) { [weak self] _ in self?.schedule(after: 0.5) }
    }

    /// Called periodically: revives the engine if the system stopped it (for example after a phone call).
    func watchdog() {
        if wantRunning, let e = engine, !e.isRunning { schedule(after: 0.2) }
    }
}
