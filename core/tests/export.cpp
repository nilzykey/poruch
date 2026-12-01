// Re-exports the C API from a shared library so the Python tests can drive the core.
#include "poruch.h"
#ifdef _WIN32
#define X extern "C" __declspec(dllexport)
#else
#define X extern "C" __attribute__((visibility("default")))
#endif
X PrEngine *t_create(const char *c) { return pr_create(c); }
X void t_destroy(PrEngine *e) { pr_destroy(e); }
X void t_own(PrEngine *e, int v) { pr_set_own_voice_suppression(e, v); }
X void t_denoise(PrEngine *e, int v) { pr_set_denoise(e, v); }
X void t_muted(PrEngine *e, int v) { pr_set_muted(e, v); }
X void t_sens(PrEngine *e, float v) { pr_set_sensitivity(e, v); }
X void t_capture(PrEngine *e, const float *x, int n, int r) { pr_capture(e, x, n, r); }
X void t_render(PrEngine *e, float *x, int n) { pr_render(e, x, n); }
X int t_next(PrEngine *e, uint8_t *b, int n) { return pr_next_packet(e, b, n); }
X int t_receive(PrEngine *e, const uint8_t *b, int n) { return pr_receive(e, b, n); }
X void t_hello(PrEngine *e, const char *t) { pr_send_hello(e, t); }
X int t_text(PrEngine *e, char *b, int n) { return pr_peer_text(e, b, n); }
X void t_stats(PrEngine *e, PrStats *s) { pr_get_stats(e, s); }
