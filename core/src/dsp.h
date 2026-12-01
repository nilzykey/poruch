#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace pr {

constexpr float kPi = 3.14159265358979f;

inline float db(float rms) { return 20.f * std::log10(rms + 1e-9f); }
inline float undb(float d) { return std::pow(10.f, d / 20.f); }
inline float rms(const float *x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += double(x[i]) * x[i];
    return float(std::sqrt(s / n));
}

// Second-order high-pass: removes rumble, wind thumps and cloth handling below speech.
struct HighPass {
    float b0, b1, b2, a1, a2, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    HighPass(float fc, float fs) {
        float w = 2 * kPi * fc / fs, c = std::cos(w), alpha = std::sin(w) / 1.4142f, a0 = 1 + alpha;
        b0 = b2 = (1 + c) / 2 / a0; b1 = -(1 + c) / a0; a1 = -2 * c / a0; a2 = (1 - alpha) / a0;
    }
    float operator()(float x) {
        float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        return y;
    }
};

// Streaming resampler (4-point cubic) for capture devices that do not run at 48 kHz.
struct Resampler {
    float h[4] = {0, 0, 0, 0};
    double pos = 0;
    template <class F> void push(float x, int rate, int outRate, F &&emit) {
        h[0] = h[1]; h[1] = h[2]; h[2] = h[3]; h[3] = x;
        double step = double(rate) / outRate;
        while (pos < 1.0) {
            float t = float(pos), a = h[0], b = h[1], c = h[2], d = h[3];
            emit(b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a))));
            pos += step;
        }
        pos -= 1.0;
    }
};

constexpr int kFft = 1024, kHop = 512, kBins = kFft / 2 + 1, kBands = 20;

struct Fft {
    std::vector<std::complex<float>> tw;
    std::vector<int> rev;
    Fft() : tw(kFft / 2), rev(kFft) {
        for (int i = 0; i < kFft / 2; i++) tw[i] = std::polar(1.f, -2 * kPi * i / kFft);
        for (int i = 0, b = 10; i < kFft; i++) {
            int r = 0;
            for (int k = 0; k < b; k++) if (i >> k & 1) r |= 1 << (b - 1 - k);
            rev[i] = r;
        }
    }
    void run(std::complex<float> *x, bool inv) const {
        for (int i = 0; i < kFft; i++) if (i < rev[i]) std::swap(x[i], x[rev[i]]);
        for (int len = 2; len <= kFft; len <<= 1)
            for (int i = 0, st = kFft / len; i < kFft; i += len)
                for (int j = 0; j < len / 2; j++) {
                    auto w = tw[j * st];
                    if (inv) w = std::conj(w);
                    auto u = x[i + j], v = x[i + j + len / 2] * w;
                    x[i + j] = u + v; x[i + j + len / 2] = u - v;
                }
    }
};

struct Window {
    float w[kFft];
    Window() { for (int i = 0; i < kFft; i++) w[i] = std::sin(kPi * (i + 0.5f) / kFft); }
};

// Band edges in bins (46.9 Hz each), roughly Bark spaced, 100 Hz .. 9 kHz.
constexpr int kEdge[kBands + 1] = {2, 4, 6, 8, 10, 12, 14, 17, 20, 24, 28, 33, 39, 46, 54, 64, 77, 93, 115, 145, 192};

inline void bandEnergies(const std::complex<float> *X, float *e) {
    for (int b = 0; b < kBands; b++) {
        float s = 0;
        for (int k = kEdge[b]; k < kEdge[b + 1]; k++) s += std::norm(X[k]);
        e[b] = s / (kEdge[b + 1] - kEdge[b]) + 1e-9f;
    }
}

}  // namespace pr
