// Poruch audio core: plain C API shared by Android (JNI) and iOS (Swift).
// Audio in and out is mono float in [-1, 1]. The core does all signal processing,
// coding and encryption; the platform only moves audio buffers and opaque packets.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define PR_RATE 48000
#define PR_MAX_PACKET 512

typedef struct PrEngine PrEngine;

typedef struct {
    float mic_db;        // cleaned microphone level, dBFS
    float out_db;        // level of the partner's voice being played, dBFS
    int   speaking;      // my gate is open
    int   peer_speaking; // partner is audible (use it for ducking), with hangover
    int   jitter_ms;     // current jitter buffer target
    int   rtt_ms;        // network round trip, -1 if unknown
    int   echo_lag_ms;   // delay at which my own voice comes back, -1 if not detected
    int   lost;          // frames concealed
    int   received;      // audio packets accepted
    int   rejected;      // packets that failed authentication
} PrStats;

// `code` is the shared secret phrase (UTF-8).
PrEngine *pr_create(const char *code);
void pr_destroy(PrEngine *);

// Settings, callable from any thread.
void pr_set_muted(PrEngine *, int on);
void pr_set_denoise(PrEngine *, int on);
void pr_set_own_voice_suppression(PrEngine *, int on);
void pr_set_sensitivity(PrEngine *, float v);   // 0..1, higher opens on quieter speech
void pr_set_volume(PrEngine *, float gain);     // partner voice gain, 1 = unity

// Audio threads. `rate` is the real capture rate; it is resampled to 48 kHz.
void pr_capture(PrEngine *, const float *in, int n, int rate);
void pr_render(PrEngine *, float *out, int n);  // 48 kHz

// Network. pr_next_packet returns the packet length or 0 when there is nothing to send.
int  pr_next_packet(PrEngine *, uint8_t *buf, int cap);
// Returns 0 = rejected, 1 = audio, 2 = hello (see pr_peer_text).
int  pr_receive(PrEngine *, const uint8_t *data, int len);
// Queue a keepalive carrying a short text (own "ip:port" list).
void pr_send_hello(PrEngine *, const char *text);
int  pr_peer_text(PrEngine *, char *buf, int cap);
void pr_get_stats(PrEngine *, PrStats *);

#ifdef __cplusplus
}
#endif
