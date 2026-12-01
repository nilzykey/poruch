#include "poruch.h"
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <opus.h>
extern "C" {
#include "monocypher.h"
#include "rnnoise.h"
}
#include "own_voice.h"

using namespace pr;
namespace {

constexpr int kFrame = 480;           // 10 ms, RNNoise frame
constexpr int kPacket = 960;          // 20 ms, one Opus packet
constexpr int kLookahead = 3;         // frames kept back so the gate does not clip word onsets
constexpr int kHeader = 1 + 8 + 4, kMac = 16;
constexpr uint8_t kMagic = 0x51;

uint32_t nowMs() {
    using namespace std::chrono;
    return uint32_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> (8 * i)); }
uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

}  // namespace

struct PrEngine {
    // ---- shared settings
    std::atomic<bool> muted{false}, denoise{true};
    std::atomic<float> sensitivity{0.6f}, volume{1.f};
    uint8_t key[32], session[8];

    // ---- capture side
    std::mutex capM;
    Resampler rs;
    HighPass hp{90, PR_RATE};
    DenoiseState *rnn = nullptr;
    OpusEncoder *enc = nullptr;
    std::vector<float> inFrame;
    std::deque<std::vector<float>> look;
    std::vector<float> pcm;             // pending 20 ms packet
    bool gateOpen = false, pcmVoiced = false, sendTail = false;
    int hang = 0, onset = 0;
    float gateGain = 0, agcDb = 12, speechDb = -34, peakDb = -90;
    uint32_t frameNo = 0;
    std::atomic<float> micDb{-90};
    std::atomic<bool> speaking{false};

    // ---- outgoing packets
    std::mutex outM;
    std::deque<std::vector<uint8_t>> outQ;
    uint32_t seq = 0;

    // ---- receive / render side
    std::mutex rxM;
    OpusDecoder *dec = nullptr;
    struct Pkt { std::vector<uint8_t> d; bool last; };
    std::map<uint32_t, Pkt> jb;
    std::deque<uint32_t> concealed;     // frames recently concealed, to recognise late arrivals
    bool playing = false;
    uint32_t next = 0, lastPlayed = 0;
    bool hasPlayed = false;
    int wait = 0, misses = 0, cleanFrames = 0, deepFrames = 0;
    float targetMs = 60;
    uint8_t peerSession[8] = {};
    bool hasPeer = false;
    uint32_t peerSeen = 0, peerSeq = 0;
    uint32_t peerClock = 0, peerClockAt = 0;
    bool hasPeerClock = false;
    std::string peerText;
    std::vector<float> rfifo;
    size_t rpos = 0;
    OwnVoice own;
    std::atomic<float> outDb{-90};
    std::atomic<int> duckHold{0}, lost{0}, received{0}, rejected{0}, rtt{-1};

    explicit PrEngine(const char *code) {
        deriveKey(code);
        std::random_device rd;
        for (auto &b : session) b = uint8_t(rd());
        rnn = rnnoise_create(nullptr);
        int err;
        enc = opus_encoder_create(PR_RATE, 1, OPUS_APPLICATION_VOIP, &err);
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(28000));
        opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(6));
        opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(8));
        dec = opus_decoder_create(PR_RATE, 1, &err);
    }
    ~PrEngine() {
        rnnoise_destroy(rnn);
        opus_encoder_destroy(enc);
        opus_decoder_destroy(dec);
        crypto_wipe(key, sizeof key);
    }

    void deriveKey(const char *code) {
        static const char salt[] = "poruch-voice-v1!";   // fixed: both phones must agree
        crypto_argon2_config c{CRYPTO_ARGON2_I, 4096, 3, 1};
        crypto_argon2_inputs in{reinterpret_cast<const uint8_t *>(code),
                                reinterpret_cast<const uint8_t *>(salt), uint32_t(std::strlen(code)), 16};
        std::vector<uint64_t> work(4096 * 128);
        crypto_argon2(key, 32, work.data(), c, in, crypto_argon2_no_extras);
    }

    // ---------------------------------------------------------------- packets

    void seal(const uint8_t *plain, size_t n) {
        std::vector<uint8_t> p(kHeader + n + kMac);
        std::lock_guard<std::mutex> g(outM);
        p[0] = kMagic;
        std::memcpy(&p[1], session, 8);
        put32(&p[9], seq++);
        uint8_t nonce[24] = {};
        std::memcpy(nonce, &p[1], 12);
        crypto_aead_lock(&p[kHeader], &p[kHeader + n], key, nonce, p.data(), kHeader, plain, n);
        outQ.push_back(std::move(p));
        while (outQ.size() > 50) outQ.pop_front();
    }

    int receive(const uint8_t *d, int len) {
        if (len <= kHeader + kMac || len > PR_MAX_PACKET || d[0] != kMagic) { rejected++; return 0; }
        if (!std::memcmp(d + 1, session, 8)) return 0;   // our own packet reflected back
        size_t n = size_t(len - kHeader - kMac);
        std::vector<uint8_t> plain(n);
        uint8_t nonce[24] = {};
        std::memcpy(nonce, d + 1, 12);
        if (crypto_aead_unlock(plain.data(), d + kHeader + n, key, nonce, d, kHeader, d + kHeader, n)) {
            rejected++;
            return 0;
        }
        std::lock_guard<std::mutex> g(rxM);
        uint32_t t = nowMs(), sq = get32(d + 9);
        if (!hasPeer || std::memcmp(peerSession, d + 1, 8)) {
            if (hasPeer && t - peerSeen < 1500) return 0;   // stale packets of an old session
            std::memcpy(peerSession, d + 1, 8);
            hasPeer = true; hasPlayed = playing = hasPeerClock = false;
            jb.clear(); concealed.clear(); peerSeq = 0;
            opus_decoder_ctl(dec, OPUS_RESET_STATE);
        }
        peerSeen = t;
        if (plain[0] == 2 && n >= 13) {
            if (sq < peerSeq) return 2;                     // reordered or duplicated on a second link
            peerSeq = sq + 1;
            peerClock = get32(&plain[1]); peerClockAt = t; hasPeerClock = true;
            uint32_t echo = get32(&plain[5]), held = get32(&plain[9]);
            if (echo) {
                int r = int(t - echo - held);
                if (r >= 0 && r < 5000) rtt = rtt < 0 ? r : (3 * rtt + r) / 4;
            }
            peerText.assign(reinterpret_cast<char *>(plain.data() + 13), n - 13);
            return 2;
        }
        if (plain[0] == 1 && n > 6) {
            uint32_t f = get32(&plain[2]);
            if (hasPlayed && int32_t(f - lastPlayed) <= 0) {
                // Late or a duplicate. A late frame that was concealed means the buffer is too short.
                auto it = std::find(concealed.begin(), concealed.end(), f);
                if (it != concealed.end()) {
                    concealed.erase(it);
                    targetMs = std::min(260.f, targetMs + 20);
                    cleanFrames = 0;
                }
                return 1;
            }
            if (jb.emplace(f, Pkt{{plain.begin() + 6, plain.end()}, (plain[1] & 1) != 0}).second) received++;
            while (jb.size() > 60) jb.erase(jb.begin());
            return 1;
        }
        return 0;
    }

    void hello(const char *text) {
        std::vector<uint8_t> p(13);
        p[0] = 2;
        uint32_t t = nowMs();
        put32(&p[1], t ? t : 1);
        {
            std::lock_guard<std::mutex> g(rxM);
            put32(&p[5], hasPeerClock ? peerClock : 0);
            put32(&p[9], hasPeerClock ? t - peerClockAt : 0);
        }
        size_t n = std::min<size_t>(std::strlen(text), 300);
        p.insert(p.end(), text, text + n);
        seal(p.data(), p.size());
    }

    // ---------------------------------------------------------------- capture

    void capture(const float *in, int n, int rate) {
        std::lock_guard<std::mutex> g(capM);
        auto push = [&](float v) {
            inFrame.push_back(v);
            if (int(inFrame.size()) == kFrame) { frame(inFrame.data()); inFrame.clear(); }
        };
        if (rate == PR_RATE) for (int i = 0; i < n; i++) push(in[i]);
        else for (int i = 0; i < n; i++) rs.push(in[i], rate, PR_RATE, push);
    }

    void frame(const float *in) {
        float x[kFrame], y[kFrame];
        for (int i = 0; i < kFrame; i++) x[i] = hp(in[i]) * 32768.f;
        float vad = rnnoise_process_frame(rnn, y, x);
        const float *src = denoise ? y : x;
        std::vector<float> f(kFrame);
        for (int i = 0; i < kFrame; i++) f[i] = src[i] / 32768.f;
        for (int i = 0; i < kFrame; i++) y[i] /= 32768.f;

        float lvl = db(rms(y, kFrame));
        micDb = lvl;

        // ---- gate. Sensitivity sets an absolute floor; the relative test rejects people who are
        // clearly further from the microphone than its owner (passers-by and the partner).
        float floorDb = -30.f - 35.f * sensitivity;
        // While the partner is being played here, what my microphone hears may be the partner through
        // the air, so nothing is learned from it.
        bool peerTalks = duckHold > 0;
        if (!peerTalks) peakDb = std::max(peakDb - 0.005f, -60.f);   // falls 0.5 dB per second
        bool loud = lvl > floorDb && lvl > peakDb - (peerTalks ? 14.f : 17.f);
        if (vad > 0.6f && loud) onset++; else onset = 0;
        if (onset >= 2) {
            gateOpen = true; hang = 35;
            if (vad > 0.8f && !peerTalks) {
                if (lvl > peakDb) peakDb += 0.2f * (lvl - peakDb);
                speechDb += 0.02f * (lvl - speechDb);
            }
        } else if (hang > 0 && vad > 0.25f && lvl > floorDb - 10 && lvl > peakDb - 28.f) {
            hang = std::max(hang - 1, 12);
        } else if (hang > 0) hang--;
        if (hang == 0) gateOpen = false;
        bool mute = muted;
        speaking = gateOpen && !mute;

        float want = std::clamp(-20.f - speechDb, -6.f, 26.f);
        agcDb += 0.03f * (want - agcDb);

        look.push_back(std::move(f));
        if (int(look.size()) <= kLookahead) return;
        std::vector<float> d = std::move(look.front());
        look.pop_front();

        // Reference for own-voice removal: what I transmit (or would, if I were not muted).
        float tgt = gateOpen ? 1.f : 0.f, gain = undb(agcDb);
        float step = gateOpen ? 1.f / 240 : 1.f / 2400;  // 5 ms attack, 50 ms release
        for (float &s : d) {
            gateGain += std::clamp(tgt - gateGain, -step, step);
            float v = s * gain * gateGain;
            float a = std::fabs(v);                       // soft limiter above -6 dBFS
            if (a > 0.5f) v = std::copysign(0.5f + 0.48f * std::tanh((a - 0.5f) / 0.48f), v);
            s = v;
            pcm.push_back(mute ? 0.f : v);
        }
        own.pushReference(d.data(), kFrame);
        if (!mute && gateGain > 0) pcmVoiced = true;
        if (int(pcm.size()) < kPacket) return;
        frameNo++;
        if (pcmVoiced || sendTail) {
            bool last = !pcmVoiced;
            uint8_t p[6 + 400];
            p[0] = 1; p[1] = last ? 1 : 0;
            put32(p + 2, frameNo);
            int len = opus_encode_float(enc, pcm.data(), kPacket, p + 6, 400);
            if (len > 0) seal(p, size_t(6 + len));
            sendTail = !last;
        }
        pcmVoiced = false;
        pcm.clear();
    }

    // ---------------------------------------------------------------- render

    // Produces one 20 ms frame. Returns false for silence.
    bool decodeFrame(float *out) {
        std::memset(out, 0, sizeof(float) * kPacket);
        if (!playing) {
            if (jb.empty()) { wait = 0; return false; }
            wait += 20;
            int depth = int(jb.rbegin()->first - jb.begin()->first + 1) * 20;
            bool ended = jb.rbegin()->second.last;
            if (wait < targetMs && depth < targetMs && !ended) return false;
            playing = true; next = jb.begin()->first; misses = 0; wait = 0; deepFrames = 0;
        }
        while (!jb.empty() && int32_t(jb.begin()->first - next) < 0) jb.erase(jb.begin());
        auto it = jb.find(next);
        if (it != jb.end()) {
            bool last = it->second.last;
            (void)!opus_decode_float(dec, it->second.d.data(), int(it->second.d.size()), out, kPacket, 0);
            jb.erase(it);
            played(); misses = 0;
            if (last) { playing = false; return true; }
            if (++cleanFrames > 250) { cleanFrames = 0; targetMs = std::max(40.f, targetMs - 10); }
            catchUp(out);
            return true;
        }
        lost++; misses++;
        if (jb.empty()) {                       // stall: stretch, do not skip
            if (misses > 5) { playing = false; opus_decoder_ctl(dec, OPUS_RESET_STATE); return false; }
            if (misses == 1) { targetMs = std::min(260.f, targetMs + 10); cleanFrames = 0; }
            (void)!opus_decode_float(dec, nullptr, 0, out, kPacket, 0);
            return true;
        }
        auto nx = jb.find(next + 1);            // real loss: use FEC from the next packet if present
        if (nx != jb.end()) (void)!opus_decode_float(dec, nx->second.d.data(), int(nx->second.d.size()), out, kPacket, 1);
        else if (misses > 5) { next = jb.begin()->first; misses = 0; return decodeFrame(out); }
        else (void)!opus_decode_float(dec, nullptr, 0, out, kPacket, 0);
        concealed.push_back(next);
        if (concealed.size() > 20) concealed.pop_front();
        played();
        return true;
    }
    void played() { lastPlayed = next; hasPlayed = true; next++; }

    // If audio piles up (network hiccup or clock drift), drop 20 ms with a crossfade.
    void catchUp(float *out) {
        int depth = jb.empty() ? 0 : int(jb.rbegin()->first - next + 1) * 20;
        if (depth > targetMs + 40) deepFrames++; else deepFrames = 0;
        if (deepFrames < (depth > targetMs + 160 ? 2 : 15)) return;
        auto it = jb.find(next);
        if (it == jb.end() || it->second.last) return;
        float b[kPacket];
        (void)!opus_decode_float(dec, it->second.d.data(), int(it->second.d.size()), b, kPacket, 0);
        jb.erase(it);
        played();
        for (int i = 0; i < kPacket; i++) {
            float w = float(i) / kPacket;
            out[i] = out[i] * (1 - w) + b[i] * w;
        }
        deepFrames = depth > targetMs + 160 ? 1 : 0;
    }

    void render(float *out, int n) {
        int done = 0;
        float vol = volume;
        while (done < n) {
            if (rpos == rfifo.size()) {
                rfifo.assign(kPacket, 0);
                rpos = 0;
                {
                    std::lock_guard<std::mutex> g(rxM);
                    decodeFrame(rfifo.data());
                }
                own.process(rfifo.data(), kPacket);
                float lvl = db(rms(rfifo.data(), kPacket));
                outDb = lvl;
                if (lvl > -42) duckHold = 60;      // 1.2 s
                else if (duckHold > 0) duckHold--;
            }
            int k = std::min<int>(n - done, int(rfifo.size() - rpos));
            for (int i = 0; i < k; i++) {
                float v = rfifo[rpos + i] * vol, a = std::fabs(v);
                if (a > 0.7f) v = std::copysign(0.7f + 0.29f * std::tanh((a - 0.7f) / 0.29f), v);
                out[done + i] = v;
            }
            rpos += k; done += k;
        }
    }
};

extern "C" {
PrEngine *pr_create(const char *code) { return new PrEngine(code ? code : ""); }
void pr_destroy(PrEngine *e) { delete e; }
void pr_set_muted(PrEngine *e, int on) { e->muted = on != 0; }
void pr_set_denoise(PrEngine *e, int on) { e->denoise = on != 0; }
void pr_set_own_voice_suppression(PrEngine *e, int on) { e->own.enabled = on != 0; }
void pr_set_sensitivity(PrEngine *e, float v) { e->sensitivity = std::clamp(v, 0.f, 1.f); }
void pr_set_volume(PrEngine *e, float g) { e->volume = std::clamp(g, 0.f, 8.f); }
void pr_capture(PrEngine *e, const float *in, int n, int rate) { if (rate > 0) e->capture(in, n, rate); }
void pr_render(PrEngine *e, float *out, int n) { e->render(out, n); }
int pr_next_packet(PrEngine *e, uint8_t *buf, int cap) {
    std::lock_guard<std::mutex> g(e->outM);
    while (!e->outQ.empty()) {
        auto p = std::move(e->outQ.front());
        e->outQ.pop_front();
        if (int(p.size()) > cap) continue;
        std::memcpy(buf, p.data(), p.size());
        return int(p.size());
    }
    return 0;
}
int pr_receive(PrEngine *e, const uint8_t *d, int len) { return e->receive(d, len); }
void pr_send_hello(PrEngine *e, const char *t) { e->hello(t ? t : ""); }
int pr_peer_text(PrEngine *e, char *buf, int cap) {
    if (cap <= 0) return 0;
    std::lock_guard<std::mutex> g(e->rxM);
    int n = std::min<int>(cap - 1, int(e->peerText.size()));
    std::memcpy(buf, e->peerText.data(), size_t(n));
    buf[n] = 0;
    return n;
}
void pr_get_stats(PrEngine *e, PrStats *s) {
    s->mic_db = e->micDb; s->out_db = e->outDb;
    s->speaking = e->speaking; s->peer_speaking = e->duckHold > 0;
    { std::lock_guard<std::mutex> g(e->rxM); s->jitter_ms = int(e->targetMs); }
    s->rtt_ms = e->rtt; s->echo_lag_ms = e->own.lagMs;
    s->lost = e->lost; s->received = e->received; s->rejected = e->rejected;
}
}
