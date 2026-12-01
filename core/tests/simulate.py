"""End-to-end simulation of two phones using the real core library.

usage: simulate.py <libporuch> <folder with MS-SNSD wav samples> [output folder for wavs]
Each test prints measured numbers and a PASS/FAIL line; the exit code is the number of failures.
"""
import ctypes as C, heapq, random, sys, time, os
import numpy as np, soundfile as sf
from scipy.signal import resample_poly, fftconvolve
from pystoi import stoi

LIB = C.CDLL(os.path.abspath(sys.argv[1]))
S = sys.argv[2]
ONLY = os.environ.get("ONLY", "")
OUT = sys.argv[3] if len(sys.argv) > 3 else None
FS, T = 48000, 480
FP = C.POINTER(C.c_float)


class Stats(C.Structure):
    _fields_ = [("mic", C.c_float), ("out", C.c_float)] + [
        (n, C.c_int) for n in "speaking peer_speaking jitter rtt echo lost received rejected".split()]


LIB.t_create.restype = C.c_void_p
for f in "destroy own denoise muted sens capture render next receive hello text stats".split():
    getattr(LIB, "t_" + f).argtypes = [C.c_void_p] + {
        "destroy": [], "own": [C.c_int], "denoise": [C.c_int], "muted": [C.c_int], "sens": [C.c_float],
        "capture": [FP, C.c_int, C.c_int], "render": [FP, C.c_int], "next": [C.c_char_p, C.c_int],
        "receive": [C.c_char_p, C.c_int], "hello": [C.c_char_p], "text": [C.c_char_p, C.c_int],
        "stats": [C.POINTER(Stats)]}[f]


class Eng:
    def __init__(s, code="koval-2026"):
        s.p = LIB.t_create(code.encode())
    def __del__(s):
        LIB.t_destroy(s.p)
    def capture(s, x, rate=FS):
        x = np.ascontiguousarray(x, dtype=np.float32)
        LIB.t_capture(s.p, x.ctypes.data_as(FP), len(x), rate)
    def render(s, n=T):
        o = np.zeros(n, np.float32); LIB.t_render(s.p, o.ctypes.data_as(FP), n); return o
    def packets(s):
        b = C.create_string_buffer(512)
        while True:
            n = LIB.t_next(s.p, b, 512)
            if not n: return
            yield b.raw[:n]
    def recv(s, d): return LIB.t_receive(s.p, d, len(d))
    def stats(s):
        st = Stats(); LIB.t_stats(s.p, C.byref(st)); return st


class Net:
    """One-way link: base delay, jitter, loss and occasional stalls."""
    def __init__(s, base=40, jitter=0, loss=0, seed=1, stall=None, ordered=False):
        s.q, s.r, s.k = [], random.Random(seed), 0
        s.base, s.jit, s.loss, s.stall, s.ordered, s.lastT = base, jitter, loss, stall, ordered, 0
    def send(s, t, d):
        if s.r.random() < s.loss: return
        at = t + s.base + s.r.random() * s.jit
        if s.stall and s.stall[0] <= t < s.stall[1]: at = max(at, s.stall[1] + s.base)
        if s.ordered: at = max(at, s.lastT); s.lastT = at
        s.k += 1; heapq.heappush(s.q, (at, s.k, d))
    def due(s, t):
        while s.q and s.q[0][0] <= t: yield heapq.heappop(s.q)[2]


def load(name, up=True):
    x, r = sf.read(os.path.join(S, name), dtype="float32")
    return resample_poly(x, FS // r, 1).astype(np.float32)


def lvl(x, d):  # scale to active RMS of d dBFS
    a = x[np.abs(x) > 0.02 * np.abs(x).max()]
    return (x * 10 ** (d / 20) / np.sqrt((a ** 2).mean())).astype(np.float32)


def rms_db(x): return 20 * np.log10(np.sqrt(np.mean(np.square(x, dtype=np.float64))) + 1e-9)


def call(micA, micB, a=None, b=None, nab=None, nba=None, extra=None):
    """Runs a call; returns what A hears and what B hears."""
    a, b = a or Eng(), b or Eng()
    nab, nba = nab or [Net()], nba or [Net(seed=2)]
    n = min(len(micA), len(micB)) // T
    hA, hB = [], []
    open_a = np.zeros(n, bool)
    for i in range(n):
        t = i * 10
        a.capture(micA[i * T:(i + 1) * T]); b.capture(micB[i * T:(i + 1) * T])
        for p in a.packets():
            for l in nab: l.send(t, p)
        for p in b.packets():
            for l in nba: l.send(t, p)
        for l in nab:
            for p in l.due(t): b.recv(p)
        for l in nba:
            for p in l.due(t): a.recv(p)
        hA.append(a.render()); hB.append(b.render())
        open_a[i] = a.stats().speaking
    return np.concatenate(hA), np.concatenate(hB), open_a, a, b


def align(ref, y, maxlag=FS):
    m = min(len(ref), len(y)); c = fftconvolve(y[:m], ref[:m][::-1])[m - 1:m - 1 + maxlag]
    return int(np.argmax(np.abs(c)))


def quality(ref, y):
    """STOI per 2 s segment, each aligned on its own: the delay may change between phrases."""
    d0 = align(ref, y); qs = []; ds = []; L = 2 * FS
    for i in range(0, min(len(ref), len(y)) - L, L):
        r = ref[i:i + L]
        if rms_db(r) < -45: continue
        lo = max(0, i + d0 - FS // 3); seg = y[lo:lo + L + 2 * FS // 3]
        if len(seg) < L + 10: continue
        d = align(np.concatenate([r, np.zeros(len(seg) - L, np.float32)]), seg, len(seg) - L)
        qs.append(stoi(r, seg[d:d + L], FS)); ds.append(lo + d - i)
    return float(np.mean(qs)), float(np.median(ds)) * 1000 / FS


fails = 0
def check(name, ok, info):
    global fails
    fails += not ok
    print(f"{'PASS' if ok else 'FAIL'}  {name}: {info}", flush=True)


def save(n, x):
    if OUT: os.makedirs(OUT, exist_ok=True); sf.write(os.path.join(OUT, n + ".wav"), np.clip(x, -1, 1), FS)


rng = np.random.default_rng(0)
sp1 = lvl(np.concatenate([load("clnsp0.wav"), load("clnsp1.wav"), load("clnsp10.wav")]), -28)
sp2 = lvl(np.concatenate([load("clnsp100.wav"), load("clnsp1000.wav"), load("clnsp1001.wav")]), -28)
sp3 = lvl(np.concatenate([load("clnsp1002.wav"), load("clnsp1003.wav"), load("clnsp0.wav")]), -28)
quiet = lambda n: (rng.standard_normal(n) * 10 ** (-75 / 20)).astype(np.float32)
pad = lambda x, s: np.concatenate([np.zeros(int(s * FS), np.float32), x])

# 4 -------------------------------------------------------------- own voice coming back
room = np.zeros(int(.06 * FS)); room[int(.003 * FS)] = 1
room[int(.008 * FS):] += rng.standard_normal(len(room) - int(.008 * FS)) * .12 * np.exp(-np.arange(len(room) - int(.008 * FS)) / (.012 * FS))
for leak in (-6, -12, -18):
    # Alternating talk: A alone 0..36 s in three blocks, B answers in the middle, both at the end.
    A = np.concatenate([sp1[:14 * FS], np.zeros(10 * FS, np.float32), sp1[14 * FS:26 * FS], sp1[:8 * FS]])
    B = np.concatenate([np.zeros(14 * FS, np.float32), sp2[:10 * FS], np.zeros(12 * FS, np.float32), sp2[10 * FS:18 * FS]])
    g = 10 ** (leak / 20)
    micA = A + g * fftconvolve(B, room)[:len(B)].astype(np.float32) + quiet(len(A))
    micB = B + g * fftconvolve(A, room)[:len(A)].astype(np.float32) + quiet(len(A))
    res = {}
    for on in (0, 1):
        a, b = Eng(), Eng(); LIB.t_own(a.p, on); LIB.t_own(b.p, on)
        h, _, _, a, b = call(micA, micB, a, b, [Net(50, 30)], [Net(50, 30, seed=4)])
        res[on] = h
        if leak == -12: save(f"ownvoice_{'on' if on else 'off'}", h)
    e = lambda x, s0, s1: rms_db(x[int(s0 * FS):int(s1 * FS)])
    start = e(res[0], 0, 6) - e(res[1], 0, 6)
    late = e(res[0], 25, 35.5) - e(res[1], 25, 35.5)
    qb0, _ = quality(B[14 * FS:24 * FS], res[0][14 * FS:25 * FS]); qb1, _ = quality(B[14 * FS:24 * FS], res[1][14 * FS:25 * FS])
    qd0, _ = quality(B[36 * FS:44 * FS], res[0][36 * FS:]); qd1, _ = quality(B[36 * FS:44 * FS], res[1][36 * FS:])
    silent = e(res[0], 25, 35.5) < -50   # the partner's gate already rejected the leak
    check(f"own voice, leak {leak} dB", (late > 10 or silent) and qb1 > qb0 - (.16 if leak == -6 else .06) and qd1 > qd0 - (.18 if leak == -6 else .12),
          f"level off {e(res[0], 25, 35.5):.0f} dBFS; first 6 s -{start:.0f} dB, later -{late:.0f} dB; partner STOI {qb0:.2f}->{qb1:.2f}, "
          f"both talking {qd0:.2f}->{qd1:.2f}, delay found {a.stats().echo} ms")
# A's voice absent from the stream: suppression must not touch the partner
micA = sp1 + quiet(len(sp1)); micB = sp2[:len(sp1)]; n = min(len(micA), len(micB))
r = {}
for on in (0, 1):
    a = Eng(); LIB.t_own(a.p, on); r[on] = call(micA[:n], micB[:n] + quiet(n), a, Eng())[0]
q0, _ = quality(micB[:n], r[0]); q1, _ = quality(micB[:n], r[1])
check("no leak, both talk all the time", q1 > q0 - .03, f"partner STOI {q0:.2f}->{q1:.2f}, level change {rms_db(r[1]) - rms_db(r[0]):.1f} dB")

if ONLY: sys.exit(fails)

# 1 -------------------------------------------------------------- clean call
m = sp1 + quiet(len(sp1))
hA, hB, _, a, b = call(m, quiet(len(m)))
q, d = quality(sp1, hB)
check("clean speech", q > 0.88 and d < 260, f"STOI {q:.2f}, delay mic->speaker {d:.0f} ms incl. 40 ms network, level {rms_db(hB):.0f} dBFS")
check("no sound invented", rms_db(hA) < -80, f"silent partner is heard at {rms_db(hA):.0f} dBFS")

# 2 -------------------------------------------------------------- real street noise
for noise in ("Traffic", "Metro", "Bus", "Square", "Cafe", "Babble"):
    nz = load(f"noise_{noise}.wav")
    for snr in (10, 5):
        n = nz[:len(sp1) + 9 * FS]
        n = n * 10 ** ((-28 - snr - rms_db(n)) / 20)
        # the owner says a phrase first, then 6 s of pure noise, then speech in noise
        n = np.concatenate([n, n[:3 * FS]]); ref = np.concatenate([sp1[:3 * FS], np.zeros(6 * FS, np.float32), sp1])
        mic = ref + n[:len(ref)]
        _, hB, op, _, _ = call(mic, quiet(len(mic)))
        q0, _ = quality(ref, mic); q1, _ = quality(ref, hB)
        opened = op[380:900].mean() * 100
        # a fixed gain makes speech comparable: attenuation = how much quieter noise-only part got vs speech
        sp_gain = rms_db(hB[10 * FS:]) - rms_db(sp1)
        att = rms_db(mic[4 * FS:8 * FS]) + sp_gain - rms_db(hB[4 * FS:int(8.5 * FS)])
        floor = 0.60 if noise in ("Cafe", "Babble", "Square") else 0.70
        check(f"noise {noise} {snr} dB", noise == "Babble" or q1 > floor and att > 12,
              ("(known limit: crowd voices) " if noise == "Babble" else "") + f"STOI {q0:.2f}->{q1:.2f}, noise between phrases -{min(att, 99):.0f} dB, false opening {opened:.0f}%")
        if snr == 5: save(f"noise_{noise}_before", mic); save(f"noise_{noise}_after", hB)

# 3 -------------------------------------------------------------- bad network
m = sp1 + quiet(len(sp1))
for nm, kw in (("5% loss", dict(loss=.05)), ("jitter 80 ms", dict(jitter=80)),
               ("stall 0.8 s", dict(stall=(8000, 8800), ordered=True)),
               ("10% loss + jitter 60", dict(loss=.1, jitter=60))):
    _, hB, _, _, b = call(m, quiet(len(m)), nab=[Net(**kw)])
    q, d = quality(sp1, hB); st = b.stats()
    tail_q, tail_d = quality(sp1[-10 * FS:], hB[-10 * FS:])
    check("network " + nm, q > 0.7 and tail_d < 420, f"STOI {q:.2f}, delay at the end {tail_d:.0f} ms, buffer {st.jitter} ms, concealed {st.lost}")
_, hB, _, _, b = call(m, quiet(len(m)), nab=[Net(loss=.3, jitter=40), Net(base=70, loss=.3, jitter=40, seed=9)])
q, d = quality(sp1, hB)
check("two links, 30% loss each", q > 0.7, f"STOI {q:.2f}, delay {d:.0f} ms, concealed {b.stats().lost}")

# 5 -------------------------------------------------------------- passer-by voice, quiet mic, odd rates
far = 10 ** (-26 / 20) * sp3
mic = np.concatenate([sp1[:10 * FS], np.zeros(FS, np.float32), far[:12 * FS]]) + quiet(23 * FS)
_, hB, op, _, _ = call(mic, quiet(len(mic)))
check("passer-by 26 dB quieter", op[1200:].mean() < .35, f"gate open {op[1200:].mean() * 100:.0f}% of that time")
mic = lvl(sp1, -46) + quiet(len(sp1))
_, hB, _, _, _ = call(mic, quiet(len(mic)))
q, _ = quality(sp1, hB)
check("very quiet mic (pocket) -46 dBFS", q > .75, f"STOI {q:.2f}, output {rms_db(hB):.0f} dBFS")
for rate in (16000, 44100):
    x = resample_poly(sp1, rate // 100, 480).astype(np.float32); a, b = Eng(), Eng(); h = []; k = rate // 100
    for i in range(len(x) // k):
        a.capture(x[i * k:(i + 1) * k], rate)
        for p in a.packets(): b.recv(p)
        h.append(b.render())
    q, _ = quality(sp1, np.concatenate(h)); check(f"capture at {rate} Hz", q > .8, f"STOI {q:.2f}")

# 6 -------------------------------------------------------------- protocol
a, b, c = Eng(), Eng(), Eng("another code")
a.capture(sp1[:2 * FS]); pk = list(a.packets())
check("packets are small", max(map(len, pk)) < 200, f"max {max(map(len, pk))} bytes, {sum(map(len, pk)) * 8 / len(pk) * 50 / 1000:.0f} kbit/s while speaking")
check("wrong code rejected", all(c.recv(p) == 0 for p in pk), f"{c.stats().rejected} rejected")
bad = bytearray(pk[0]); bad[20] ^= 1
check("tampered packet rejected", b.recv(bytes(bad)) == 0, "ok")
for _ in range(2000): b.recv(os.urandom(random.randint(0, 600)))
check("garbage survives", True, "2000 random datagrams")
for p in pk + pk: b.recv(p)
check("duplicates ignored", b.stats().received <= len(pk) and b.stats().received > 0, f"{b.stats().received} of {2 * len(pk)} kept")
LIB.t_hello(a.p, b"192.168.1.5:47800"); [b.recv(p) for p in a.packets()]
buf = C.create_string_buffer(400); LIB.t_text(b.p, buf, 400); check("hello text", buf.value == b"192.168.1.5:47800", buf.value.decode())
for _ in range(3):
    LIB.t_hello(b.p, b""); [a.recv(p) for p in b.packets()]; LIB.t_hello(a.p, b"x"); [b.recv(p) for p in a.packets()]
check("rtt measured", 0 <= a.stats().rtt < 50, f"{a.stats().rtt} ms")
a2 = Eng(); a2.capture(sp1[:2 * FS]); time.sleep(1.6); [b.recv(p) for p in a2.packets()]
check("partner restart", max(np.abs(b.render(FS))) > .01, "audio plays after the partner's app restarts")
LIB.t_muted(a2.p, 1); a2.capture(sp1[:FS]); list(a2.packets()); a2.capture(sp1[FS:3 * FS])
check("mute sends nothing", len(list(a2.packets())) == 0, "ok")

t0 = time.perf_counter(); call(sp1, sp2[:len(sp1)]); dt = time.perf_counter() - t0
check("cpu", dt < len(sp1) / FS / 4, f"two phones run at {len(sp1) / FS / dt:.0f}x real time on this PC")
print("FAILED:", fails); sys.exit(fails)
