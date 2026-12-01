"""A fake second phone: talks to a real app over UDP with the real core library.
usage: peer.py <libporuch> <host> <code> <speech.wav|-> <seconds>
Prints statistics; exits non-zero if the app did not answer with authenticated packets."""
import ctypes as C, os, socket, sys, time
import numpy as np

L = C.CDLL(os.path.abspath(sys.argv[1]))
host, code, wav, secs = sys.argv[2], sys.argv[3], sys.argv[4], float(sys.argv[5])
V, I, B = C.c_void_p, C.c_int, C.c_char_p
L.t_create.restype = V
L.t_capture.argtypes = [V, V, I, I]; L.t_render.argtypes = [V, V, I]
L.t_next.argtypes = [V, B, I]; L.t_receive.argtypes = [V, B, I]; L.t_hello.argtypes = [V, B]; L.t_text.argtypes = [V, B, I]
e = L.t_create(code.encode())
if wav == "-":  # synthetic voiced sound
    t = np.arange(48000 * 3) / 48000.
    ph = 2 * np.pi * np.cumsum(130 + 25 * np.sin(2 * np.pi * 2.3 * t)) / 48000
    x = sum(np.sin(k * ph) * (np.exp(-((k * 130 - 600) / 500.) ** 2) + .6 * np.exp(-((k * 130 - 1500) / 400.) ** 2))
            for k in range(1, 25))
    x = (x * (.5 + .5 * np.sin(2 * np.pi * 4 * t)) * .06).astype(np.float32)
else:
    import soundfile as sf
    from scipy.signal import resample_poly
    x, r = sf.read(wav, dtype="float32")
    x = resample_poly(x, 48000 // r, 1).astype(np.float32) * 3
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setblocking(False); s.bind(("0.0.0.0", 0))
buf = C.create_string_buffer(512); out = np.zeros(480, np.float32)
t0 = time.time(); i = 0; got = {0: 0, 1: 0, 2: 0}; loud = 0; sent = 0
while time.time() - t0 < secs:
    k = (i * 480) % (len(x) - 480)
    f = np.ascontiguousarray(x[k:k + 480])
    L.t_capture(e, f.ctypes.data, 480, 48000)
    if i % 50 == 0: L.t_hello(e, b"")
    while True:
        n = L.t_next(e, buf, 512)
        if not n: break
        try: s.sendto(buf.raw[:n], (host, 47800)); sent += 1
        except OSError: pass
    while True:
        try: d = s.recv(600)
        except OSError: break
        got[L.t_receive(e, d, len(d))] += 1
    L.t_render(e, out.ctypes.data, 480); loud = max(loud, float(np.abs(out).max()))
    i += 1; time.sleep(max(0, t0 + i * .01 - time.time()))
L.t_text(e, buf, 512)
print(f"sent {sent}; hello packets {got[2]}, audio packets {got[1]}, rejected {got[0]}, "
      f"peak heard {loud:.3f}, peer addresses '{buf.value.decode()}'")
sys.exit(0 if got[2] > 3 else 1)
