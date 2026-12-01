#pragma once
// Removes the user's own voice from the stream that comes back from the partner's phone.
//
// When two people stand together, the partner's microphone also hears me, and I would hear
// myself again 100..400 ms later. My phone knows what I said, so it can look for it in the
// incoming stream. Waveform cancellation does not survive two noise suppressors, two clocks and
// a lossy codec, so this works on band energies: find the delay by correlating the energy
// patterns, learn how loudly my voice leaks in each band, then attenuate (Wiener-like) the part
// of the incoming spectrum that my voice explains. The partner's own speech stays.
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include "dsp.h"

namespace pr {

class OwnVoice {
public:
    static constexpr int kLags = 64;   // 64 * 10.7 ms = 680 ms
    static constexpr int kSmear = 2;   // tolerance for callback jitter, hops
    static constexpr float kPartner = 10.f;
    static constexpr int kRefs = kLags + kSmear + 1;
    using Bands = std::array<float, kBands>;
    using Refs = std::array<Bands, kRefs>;

    std::atomic<bool> enabled{true};
    std::atomic<int> lagMs{-1};

    OwnVoice() {
        for (int b = 0; b < kBands; b++) { gain_[b] = 1; leak_[b] = 0; mean_[b] = refMean_[b] = -9; }
        for (auto &r : ring_) r.fill(1e-9f);
    }

    void pushReference(const float *x, int n) {
        for (int i = 0; i < n; i++) {
            refBuf_[kFft - kHop + refFill_++] = x[i];
            if (refFill_ < kHop) continue;
            refFill_ = 0;
            std::complex<float> X[kFft];
            for (int k = 0; k < kFft; k++) X[k] = refBuf_[k] * win_.w[k];
            fft_.run(X, false);
            Bands e;
            bandEnergies(X, e.data());
            std::memmove(refBuf_, refBuf_ + kHop, sizeof(float) * (kFft - kHop));
            std::lock_guard<std::mutex> g(m_);
            ring_[head_ % kRing] = e;
            head_++;
        }
    }

    // In place, adds kHop samples of buffering plus the window overlap.
    void process(float *x, int n) {
        for (int i = 0; i < n; i++) {
            float in = x[i];
            x[i] = outBuf_[fill_];
            inBuf_[kFft - kHop + fill_] = in;
            if (++fill_ == kHop) { fill_ = 0; hop(); }
        }
    }

private:
    static constexpr int kRing = 128;
    Window win_; Fft fft_;
    float refBuf_[kFft] = {}; int refFill_ = 0;
    std::mutex m_;
    std::array<Bands, kRing> ring_{};
    long head_ = 0;

    float inBuf_[kFft] = {}, ola_[kFft] = {}, outBuf_[kHop] = {};
    int fill_ = 0;
    float gain_[kBands], leak_[kBands], mean_[kBands], refMean_[kBands];
    double sxy_[kLags] = {}, syy_[kLags] = {}, sxx_[kLags] = {};
    int lag_ = -1;
    float conf_ = 0;
    int misses_ = 0, creep_ = 0;

    // Log energy above a floor: silence is 0, so the pattern is sparse and speech-shaped.
    static float feat(float e) { return std::max(0.f, std::log10(e) + 4.f); }

    void hop() {
        std::complex<float> X[kFft];
        float e[kBands], total = 0;
        for (int k = 0; k < kFft; k++) { X[k] = inBuf_[k] * win_.w[k]; total += std::fabs(inBuf_[k]); }
        std::memmove(inBuf_, inBuf_ + kHop, sizeof(float) * (kFft - kHop));
        fft_.run(X, false);
        bandEnergies(X, e);

        Refs ref;
        {
            std::lock_guard<std::mutex> g(m_);
            for (int l = 0; l < kRefs; l++) {
                long idx = head_ - 1 - l;
                if (idx >= 0) ref[l] = ring_[idx % kRing]; else ref[l].fill(1e-9f);
            }
        }
        updateDelay(e, ref, total);

        bool active = lag_ >= 0 && conf_ > 0.45f;
        float refE[kBands] = {}, strength = 0;
        if (lag_ >= 0)
            for (int b = 0; b < kBands; b++)
                for (int d = -kSmear; d <= kSmear; d++) {
                    int l = lag_ + d;
                    if (l >= 0 && l < kRefs) refE[b] = std::max(refE[b], ref[l][b]);
                }
        for (int b = 0; b < kBands; b++) strength = std::max(strength, refE[b]);

        // Partner talking: broadband ratio far above what the leak explains.
        float sumE = 0, sumLeak = 0, sumRef = 0;
        for (int b = 0; b < kBands; b++) { sumE += e[b]; sumLeak += leak_[b] * refE[b]; sumRef += refE[b]; }
        bool partner = active && sumLeak > 0 && sumE > kPartner * sumLeak;
        if (active && partner && sumE < 0.7f * sumRef) creep_ = std::min(creep_ + 1, 400);
        else creep_ = std::max(creep_ - 1, 0);
        if (creep_ > 150) {              // steadily louder for 1.6 s: the leak itself has grown
            for (float &v : leak_) v = std::min(0.6f, v * 1.03f);
        }

        float target[kBands];
        for (int b = 0; b < kBands; b++) {
            target[b] = 1;
            if (!active || strength < 1e-3f || refE[b] < 1e-5f) continue;
            float r = e[b] / refE[b];
            // The leak is the median ratio while only I speak, tracked in the log domain. Both streams
            // are levelled to the same loudness, so my voice in the partner's microphone cannot be
            // louder than the partner: that bounds it. Silence (partner's gate closed) and frames
            // far above the estimate (the partner is talking) are not evidence.
            bool usable = e[b] > 1e-4f && r > 0.01f * leak_[b] && !partner;
            if (usable) {
                if (leak_[b] <= 0) leak_[b] = std::min(r, 0.1f);
                else if (r < leak_[b]) leak_[b] *= 0.97f;
                else if (r < 16 * leak_[b]) leak_[b] = std::min(0.6f, leak_[b] * 1.03f);
            }
            float over = 6.f * leak_[b] * refE[b];
            target[b] = std::max(0.f, 1.f - over / e[b]);
        }
        // Smooth across neighbouring bands and time (fast attack, slower release).
        float g[kBands];
        for (int b = 0; b < kBands; b++) {
            float t = target[b], w = 1;
            if (b) { t += 0.5f * target[b - 1]; w += 0.5f; }
            if (b + 1 < kBands) { t += 0.5f * target[b + 1]; w += 0.5f; }
            t = t / w;
            gain_[b] += (t < gain_[b] ? 0.7f : 0.45f) * (t - gain_[b]);
            g[b] = std::max(0.04f, gain_[b]);
        }
        if (enabled.load(std::memory_order_relaxed)) {
            int b = 0;
            for (int k = 0; k < kBins; k++) {
                while (b < kBands - 1 && k >= kEdge[b + 1]) b++;
                X[k] *= g[b];
                if (k && k < kBins - 1) X[kFft - k] = std::conj(X[k]);
            }
        }
        fft_.run(X, true);
        for (int k = 0; k < kFft; k++) ola_[k] += X[k].real() * win_.w[k] / kFft;
        std::memcpy(outBuf_, ola_, sizeof(outBuf_));
        std::memmove(ola_, ola_ + kHop, sizeof(float) * (kFft - kHop));
        std::memset(ola_ + kFft - kHop, 0, sizeof(float) * kHop);
    }

    void updateDelay(const float *e, const Refs &ref, float total) {
        if (total < 1e-2f) return;               // nothing is being played
        float fx[kBands], any = 0;
        for (int b = 0; b < kBands; b++) {
            fx[b] = feat(e[b]);
            any = std::max(any, fx[b]);
            mean_[b] = mean_[b] < -8 ? fx[b] : mean_[b] + 0.02f * (fx[b] - mean_[b]);
            float r = feat(ref[0][b]);
            refMean_[b] = refMean_[b] < -8 ? r : refMean_[b] + 0.02f * (r - refMean_[b]);
        }
        if (any <= 0) return;
        double best = 0; int bi = -1;
        for (int l = 0; l < kLags; l++) {
            double xy = 0, xx = 0, yy = 0;
            for (int b = 0; b < kBands; b++) {
                double y = feat(ref[l][b]) - refMean_[b], x = fx[b] - mean_[b];
                xy += x * y; xx += x * x; yy += y * y;
            }
            const double k = 0.985;              // about 0.7 s of active signal
            sxy_[l] = sxy_[l] * k + xy; sxx_[l] = sxx_[l] * k + xx; syy_[l] = syy_[l] * k + yy;
            double c = syy_[l] > 1 && sxx_[l] > 1 ? sxy_[l] / std::sqrt(sxx_[l] * syy_[l]) : 0;
            if (c > best) { best = c; bi = l; }
        }
        // Confident match: adopt it. A match in the old place needs less evidence.
        bool near = lag_ >= 0 && std::abs(bi - lag_) <= 1;
        if (best > 0.55 || (near && best > 0.35)) {
            if (!near && lag_ >= 0 && std::abs(bi - lag_) > 3)
                for (float &v : leak_) v = 0;
            lag_ = bi; conf_ += 0.1f * (float(best) + 0.2f - conf_);
            if (best > 0.55) conf_ = std::max(conf_, 0.5f);
            misses_ = 0;
        } else if (++misses_ > 300) {            // 3 s of sound without a match: not our voice
            conf_ = 0; lag_ = -1;
            for (float &v : leak_) v = 0;
        }
        lagMs.store(lag_ >= 0 && conf_ > 0.45f ? int(lag_ * kHop * 1000L / 48000) : -1, std::memory_order_relaxed);
    }
};

}  // namespace pr
