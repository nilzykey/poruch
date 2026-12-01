#include <jni.h>
#include "poruch.h"
#define F(ret, name) extern "C" JNIEXPORT ret JNICALL Java_app_poruch_Core_##name
static PrEngine *E(jlong h) { return reinterpret_cast<PrEngine *>(h); }

F(jlong, create)(JNIEnv *env, jobject, jbyteArray code) {
    char b[256] = {};
    jsize n = env->GetArrayLength(code);
    env->GetByteArrayRegion(code, 0, n > 255 ? 255 : n, reinterpret_cast<jbyte *>(b));
    return reinterpret_cast<jlong>(pr_create(b));
}
F(void, destroy)(JNIEnv *, jobject, jlong h) { pr_destroy(E(h)); }
F(void, set)(JNIEnv *, jobject, jlong h, jint what, jfloat v) {
    switch (what) {
        case 0: pr_set_muted(E(h), v > 0.5f); break;
        case 1: pr_set_denoise(E(h), v > 0.5f); break;
        case 2: pr_set_own_voice_suppression(E(h), v > 0.5f); break;
        case 3: pr_set_sensitivity(E(h), v); break;
        case 4: pr_set_volume(E(h), v); break;
    }
}
F(void, capture)(JNIEnv *env, jobject, jlong h, jfloatArray a, jint n, jint rate) {
    float b[4800];
    if (n > 4800) n = 4800;
    env->GetFloatArrayRegion(a, 0, n, b);
    pr_capture(E(h), b, n, rate);
}
F(void, render)(JNIEnv *env, jobject, jlong h, jfloatArray a, jint n) {
    float b[4800];
    if (n > 4800) n = 4800;
    pr_render(E(h), b, n);
    env->SetFloatArrayRegion(a, 0, n, b);
}
F(jbyteArray, nextPacket)(JNIEnv *env, jobject, jlong h) {
    uint8_t b[PR_MAX_PACKET];
    int n = pr_next_packet(E(h), b, sizeof b);
    if (!n) return nullptr;
    jbyteArray r = env->NewByteArray(n);
    env->SetByteArrayRegion(r, 0, n, reinterpret_cast<jbyte *>(b));
    return r;
}
F(jint, receive)(JNIEnv *env, jobject, jlong h, jbyteArray a, jint n) {
    uint8_t b[PR_MAX_PACKET];
    if (n <= 0 || n > PR_MAX_PACKET) return 0;
    env->GetByteArrayRegion(a, 0, n, reinterpret_cast<jbyte *>(b));
    return pr_receive(E(h), b, n);
}
F(void, hello)(JNIEnv *env, jobject, jlong h, jbyteArray t) {
    char b[301] = {};
    jsize n = env->GetArrayLength(t);
    env->GetByteArrayRegion(t, 0, n > 300 ? 300 : n, reinterpret_cast<jbyte *>(b));
    pr_send_hello(E(h), b);
}
F(jbyteArray, peerText)(JNIEnv *env, jobject, jlong h) {
    char b[320];
    int n = pr_peer_text(E(h), b, sizeof b);
    jbyteArray r = env->NewByteArray(n);
    env->SetByteArrayRegion(r, 0, n, reinterpret_cast<jbyte *>(b));
    return r;
}
F(jfloatArray, stats)(JNIEnv *env, jobject, jlong h) {
    PrStats s;
    pr_get_stats(E(h), &s);
    float v[10] = {s.mic_db, s.out_db, float(s.speaking), float(s.peer_speaking), float(s.jitter_ms),
                   float(s.rtt_ms), float(s.echo_lag_ms), float(s.lost), float(s.received), float(s.rejected)};
    jfloatArray r = env->NewFloatArray(10);
    env->SetFloatArrayRegion(r, 0, 10, v);
    return r;
}
