"""Original 30 s launch soundtrack for Aura Edge (synthesised from scratch, no samples).
Sections follow the edit:
  0.0  intro swell          3.2  heartbeat (75 BPM lub-dub)
  8.0  storm + thunder      13.2 northern lights (airy arps)
 17.4  fireflies -> build   20.6 drop (124 BPM)        26.0 impact + outro
Writes launch/score.wav (48 kHz stereo) and launch/cues.json (hit times for the edit)."""
import os, json
import numpy as np
from scipy.signal import butter, sosfilt, fftconvolve

SR = 48000; DUR = 30.0; N = int(SR * DUR)
HERE = os.path.dirname(os.path.abspath(__file__))
rng = np.random.default_rng(21)
L = np.zeros(N); R = np.zeros(N)
cues = {"heart": [], "thunder": [], "drop_kicks": [], "impact": 26.0}


def t_(n): return np.arange(n) / SR


def lp(x, f, o=2): return sosfilt(butter(o, f, "low", fs=SR, output="sos"), x)
def hp(x, f, o=2): return sosfilt(butter(o, f, "high", fs=SR, output="sos"), x)
def bp(x, f1, f2, o=2): return sosfilt(butter(o, [f1, f2], "band", fs=SR, output="sos"), x)


def add(x, at, g=1.0, pan=0.0):
    i = int(at * SR)
    if i >= N or i + len(x) <= 0: return
    if i < 0: x = x[-i:]; i = 0
    n = min(len(x), N - i)
    L[i:i + n] += x[:n] * g * np.sqrt(0.5 * (1 - pan)); R[i:i + n] += x[:n] * g * np.sqrt(0.5 * (1 + pan))


def sweep(x, fn, kind="low", blk=1024):
    """filter with a cutoff that moves over time: fn(t_seconds) -> cutoff (or (lo, hi) for band)"""
    y = np.zeros_like(x); zi = None
    for i in range(0, len(x), blk):
        f = fn((i + blk / 2) / SR)
        sos = butter(2, f, kind, fs=SR, output="sos")
        if zi is None: zi = np.zeros((sos.shape[0], 2))
        y[i:i + blk], zi = sosfilt(sos, x[i:i + blk], zi=zi)
    return y


def env(n, a, d):  # attack/decay seconds
    t = t_(n); return np.minimum(1, t / max(a, 1e-4)) * np.exp(-t / d)


def kick(f0=48, f1=160, dec=0.35, click=0.3, dur=0.7):
    n = int(SR * dur); t = t_(n)
    f = f0 + (f1 - f0) * np.exp(-t * 35)
    body = np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t / dec)
    c = hp(rng.standard_normal(n), 2500) * np.exp(-t * 300) * click
    return np.tanh((body + c) * 1.6)


def saw(f, n, det=0.0):
    t = t_(n); ph = (f * (1 + det) * t) % 1.0
    return 2 * ph - 1


def chord(freqs, dur, cutoff, voices=5, spread=0.012, amp=0.08):
    n = int(SR * dur); l = np.zeros(n); r = np.zeros(n)
    for f in freqs:
        for v in range(voices):
            d = (v - (voices - 1) / 2) / ((voices - 1) / 2 + 1e-9) * spread
            s = saw(f, n, d)
            p = (v / max(voices - 1, 1)) * 2 - 1
            l += s * (1 - p) * 0.5; r += s * (1 + p) * 0.5
    return lp(l, cutoff, 2) * amp, lp(r, cutoff, 2) * amp


def add_st(lr, at, g=1.0):
    l, r = lr; i = int(at * SR); n = min(len(l), N - i)
    if n > 0: L[i:i + n] += l[:n] * g; R[i:i + n] += r[:n] * g


def noise(n): return rng.standard_normal(n)


# ---------------- harmony: D minor, Bb, F, C (i - VI - III - VII) ----------------
D, Bb, F_, C = [146.8, 174.6, 220.0], [116.5, 146.8, 174.6], [174.6, 220.0, 261.6], [130.8, 164.8, 196.0]

# pad bed across intro..build (slow cutoff swells), fades for the drop
pad_secs = [(0.0, D, 5.2), (5.2, Bb, 4.0), (9.2, F_, 4.0), (13.2, C, 4.2), (17.4, D, 3.3)]
for at, ch, dur in pad_secs:
    n = int(SR * (dur + 1.5)); fade = np.minimum(1, t_(n) / 0.8) * np.minimum(1, (len(t_(n)) - np.arange(n)) / (0.9 * SR))
    l, r = chord([f / 2 for f in ch] + ch, dur + 1.5, 900 + 700 * (at > 12), voices=4, amp=0.05)
    add_st((l * fade, r * fade), at)

# intro: rising shimmer + reversed swell into the first heartbeat
n = int(SR * 3.2); t = t_(n)
sh = bp(noise(n), 3000, 9000) * (t / 3.2) ** 2 * 0.08
add(sh, 0.0, 1, -0.3); add(bp(noise(n), 3500, 10000) * (t / 3.2) ** 2 * 0.08, 0.0, 1, 0.3)
sw = sweep(noise(n), lambda s: 400 + 3000 * (s / 3.2) ** 2) * (t / 3.2) ** 3 * 0.25
add(sw, 0.0)
add(kick(40, 120, 0.9, 0.1, 2.0) * 0.9, 3.2)            # first low boom

# heartbeat 75 BPM: lub (strong) + dub (softer) pairs
for i in range(6):
    tb = 3.2 + 0.1 + i * 0.8
    if tb > 7.9: break
    add(lp(kick(44, 110, 0.18, 0.05, 0.5), 300) * 1.0, tb); cues["heart"].append(round(tb, 3))
    add(lp(kick(50, 100, 0.14, 0.03, 0.4), 260) * 0.6, tb + 0.26)
# subtle heartbeat-synced filtered pulse
for i in range(6):
    tb = 3.3 + i * 0.8
    if tb > 7.9: break
    m = int(SR * 0.5); add(lp(noise(m), 180) * env(m, 0.01, 0.12) * 0.3, tb)

# storm: rain bed + thunder cracks with deep booms
n = int(SR * 5.6); t = t_(n)
rain = hp(lp(noise(n), 7000), 1200) * 0.035 * np.minimum(1, t / 0.6) * np.minimum(1, (5.6 - t) / 0.8)
add(rain, 7.8, 1, -0.4); add(hp(lp(noise(n), 6500), 1400) * 0.035 * np.minimum(1, t / 0.6) * np.minimum(1, (5.6 - t) / 0.8), 7.8, 1, 0.4)
for k, tc in enumerate([8.2, 9.5, 10.4, 11.7, 12.5]):
    m = int(SR * 3.0); tt = t_(m)
    crack = hp(noise(m), 900) * np.exp(-tt * 9) * (1 + 0.6 * np.sign(np.sin(tt * 2 * np.pi * 13))) * 0.22
    rumble = sweep(noise(m), lambda s: 120 + 80 * np.exp(-s * 3)) * env(m, 0.02, 0.9) * 1.6
    pan = [-0.5, 0.4, 0.0, 0.6, -0.3][k]
    add(crack, tc, 1, pan); add(rumble, tc, 1, -pan * 0.5)
    add(kick(36, 90, 0.6, 0.15, 1.2) * 0.85, tc); cues["thunder"].append(tc)

# northern lights: airy plucked arpeggio (90 BPM 8ths) over C pad
arp = [261.6, 329.6, 392.0, 523.3, 392.0, 329.6, 293.7, 440.0]
for i in range(int(4.2 / (60 / 90 / 2))):
    tn = 13.2 + i * (60 / 90 / 2)
    m = int(SR * 1.4); tt = t_(m); f = arp[i % len(arp)]
    p = (np.sin(2 * np.pi * f * tt) + 0.35 * np.sin(2 * np.pi * 2 * f * tt) + 0.12 * np.sin(2 * np.pi * 3 * f * tt)) * env(m, 0.004, 0.35) * 0.09
    add(p, tn, 1, np.sin(i * 1.3) * 0.6)
add(kick(40, 100, 0.5, 0.05, 1.0) * 0.6, 13.2)

# fireflies + build: glassy blips, riser, snare roll accelerating, cut to silence before the drop
for i in range(14):
    tn = 17.4 + rng.uniform(0, 2.6); m = int(SR * 0.5); tt = t_(m); f = rng.choice([1046, 1318, 1568, 2093])
    add(np.sin(2 * np.pi * f * tt) * env(m, 0.002, 0.12) * 0.05, tn, 1, rng.uniform(-0.8, 0.8))
n = int(SR * 3.1); t = t_(n)
riser = sweep(noise(n), lambda s: [300 + 4000 * (s / 3.1) ** 2, 800 + 9000 * (s / 3.1) ** 2], "band") * (t / 3.1) ** 2 * 0.35
add(riser, 17.4)
tt0 = 18.4; rate = 4.0
while tt0 < 20.35:
    m = int(SR * 0.18); x = bp(noise(m), 1200, 6000) * env(m, 0.001, 0.05) * (0.06 + 0.12 * (tt0 - 18.4) / 2)
    add(x, tt0, 1, 0.1); tt0 += 1 / rate; rate *= 1.09

# drop 124 BPM: kick, sub, hats, clap, supersaw stabs
beat = 60 / 124; t0 = 20.6; nb = int((26.0 - t0) / beat)
prog = [D, D, Bb, Bb, F_, F_, C, C, D, D, D]
for b in range(nb):
    tb = t0 + b * beat
    add(kick(46, 170, 0.28, 0.35) * 1.0, tb); cues["drop_kicks"].append(round(tb, 3))
    m = int(SR * beat); tt = t_(m)
    root = prog[(b // 2) % len(prog)][0] / 2
    duck = np.minimum(1, tt / 0.12) ** 2
    sub = np.sin(2 * np.pi * (root / 2) * tt) * 0.35 * duck + np.tanh(3 * saw(root, m)) * 0.05 * duck
    add(lp(sub, 400), tb)
    add(hp(noise(int(SR * 0.06)), 7000) * env(int(SR * 0.06), 0.001, 0.02) * 0.12, tb + beat / 2, 1, 0.35)
    if b % 2 == 1:
        m2 = int(SR * 0.3); clap = bp(noise(m2), 900, 4000) * (env(m2, 0.001, 0.07) + 0.4 * env(m2, 0.012, 0.03)) * 0.3
        add(clap, tb, 1, -0.1)
    if b % 2 == 0:
        l, r = chord([f * 2 for f in prog[(b // 2) % len(prog)]], beat * 1.6, 3500, voices=5, spread=0.015, amp=0.06)
        e = env(len(l), 0.005, 0.35); add_st((l * e, r * e), tb + beat * 0.02)

# impact + outro
add(kick(34, 140, 1.4, 0.5, 3.5) * 1.1, 26.0)
m = int(SR * 4.0); tt = t_(m)
add(hp(noise(m), 3000) * np.exp(-tt * 1.6) * 0.18, 26.0, 1, -0.3); add(hp(noise(m), 3200) * np.exp(-tt * 1.6) * 0.18, 26.0, 1, 0.3)
l, r = chord([73.4] + D + [293.7], 4.0, 1400, voices=5, amp=0.06)
fade = np.minimum(1, tt / 0.05) * np.exp(-tt / 1.8)
add_st((l * fade, r * fade), 26.0)

# reverb (stereo decaying noise IR) + gentle master
ir_n = int(SR * 2.6); irt = t_(ir_n)
irL = lp(noise(ir_n), 6000) * np.exp(-irt * 2.6); irR = lp(noise(ir_n), 6000) * np.exp(-irt * 2.6)
wetL = fftconvolve(L, irL)[:N]; wetR = fftconvolve(R, irR)[:N]
wetL *= 0.22 / (np.abs(wetL).max() + 1e-9) * np.abs(L).max(); wetR *= 0.22 / (np.abs(wetR).max() + 1e-9) * np.abs(R).max()
mixL = L + wetL; mixR = R + wetR
fadeout = np.ones(N); k = int(SR * 1.2); fadeout[-k:] = np.linspace(1, 0, k) ** 2
mixL *= fadeout; mixR *= fadeout
st = np.stack([mixL, mixR], 1)
st = np.tanh(st / (np.abs(st).max() + 1e-9) * 1.8) / np.tanh(1.8)   # soft saturation
rms = np.sqrt((st ** 2).mean()); st *= min(0.2 / rms, 0.97 / np.abs(st).max())  # about -14 dBFS RMS
import wave
with wave.open(os.path.join(HERE, "score.wav"), "wb") as w:
    w.setnchannels(2); w.setsampwidth(2); w.setframerate(SR)
    w.writeframes((np.clip(st, -1, 1) * 32767).astype("<i2").tobytes())
json.dump(cues, open(os.path.join(HERE, "cues.json"), "w"), indent=1)
print("score.wav written; peak %.2f rms %.3f" % (np.abs(st).max(), np.sqrt((st ** 2).mean())))
