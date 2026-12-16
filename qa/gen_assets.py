"""Generate QA test assets: 6 short music styles (WAV) and 7 desktop-like backgrounds (PNG).
Everything is synthetic, so no personal screen content is used in tests."""
import os, numpy as np
from PIL import Image, ImageDraw, ImageFont

OUT = os.path.join(os.path.dirname(__file__), "assets")
os.makedirs(OUT, exist_ok=True)
SR = 48000
rng = np.random.default_rng(7)


def env_exp(n, k):
    return np.exp(-np.arange(n) / SR * k)


def write_wav(name, x):
    x = x / (np.max(np.abs(x)) + 1e-9) * 0.7
    s = (np.clip(x, -1, 1) * 32767).astype("<i2")
    import wave
    with wave.open(os.path.join(OUT, name), "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(SR); w.writeframes(s.tobytes())


def kick(dur=0.4, f0=55, f1=140, k=7):
    n = int(SR * dur); t = np.arange(n) / SR
    f = f0 + (f1 - f0) * np.exp(-t * 30)
    return np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * k)


def noise_hit(dur, k, hp=True):
    n = int(SR * dur); x = rng.standard_normal(n)
    if hp: x = np.diff(np.concatenate([[0], x]))
    return x * env_exp(n, k)


def tone(freqs, dur, k=1.5, harm=(1, .5, .25), detune=0.0):
    n = int(SR * dur); t = np.arange(n) / SR; y = np.zeros(n)
    for f in freqs:
        for i, a in enumerate(harm):
            y += a * np.sin(2 * np.pi * f * (i + 1) * (1 + detune * rng.uniform(-1, 1)) * t)
    return y * env_exp(n, k)


def place(buf, x, at, gain=1.0, pan=0.0):
    i = int(at * SR)
    if i >= buf.shape[0]: return
    n = min(len(x), buf.shape[0] - i)
    buf[i:i + n, 0] += x[:n] * gain * (1 - max(pan, 0))
    buf[i:i + n, 1] += x[:n] * gain * (1 + min(pan, 0))


def lowpass(x, a=0.05):
    y = np.zeros_like(x); acc = 0.0
    for i in range(len(x)):
        acc += a * (x[i] - acc); y[i] = acc
    return y


def song(name, dur=12.0):
    n = int(SR * dur); b = np.zeros((n, 2))
    if name == "lofi":
        spb = 60 / 80
        for i in range(int(dur / spb)):
            t = i * spb
            place(b, kick(0.35, 50, 110, 9), t, .8)
            if i % 2 == 1: place(b, noise_hit(.2, 18), t, .25)
            for s in (0, .5): place(b, noise_hit(.05, 80), t + s + (0.06 if s else 0), .08, pan=.3)
        for c in range(int(dur / (spb * 4))):
            ch = [220, 277, 330, 415] if c % 2 == 0 else [196, 247, 294, 370]
            place(b, tone(ch, spb * 4, 0.6, (1, .3, .1)), c * spb * 4, .12)
        b += rng.standard_normal((n, 1)) * 0.004
    elif name == "classical":
        notes = [261.6, 329.6, 392, 523.3, 392, 329.6, 293.7, 349.2, 440, 587.3, 440, 349.2]
        for i in range(int(dur / 0.25)):
            t = i * 0.25; f = notes[i % len(notes)] * (0.5 if (i // 24) % 2 else 1)
            dyn = 0.35 + 0.65 * (0.5 + 0.5 * np.sin(t / dur * 2 * np.pi))
            place(b, tone([f], 1.2, 3.0, (1, .4, .2, .1)), t, .25 * dyn, pan=np.sin(i) * .4)
    elif name == "ambient":
        t = np.arange(n) / SR
        for f, ph in ((110, 0), (164.8, 1), (220, 2), (277, 3)):
            b[:, 0] += np.sin(2 * np.pi * f * t + ph) * (0.5 + 0.5 * np.sin(t * 0.3 + ph)) * 0.1
            b[:, 1] += np.sin(2 * np.pi * f * 1.003 * t + ph) * (0.5 + 0.5 * np.sin(t * 0.27 + ph)) * 0.1
        b += lowpass(rng.standard_normal(n), 0.02)[:, None] * 0.05
    elif name == "electronic":
        spb = 60 / 124
        for i in range(int(dur / spb)):
            t = i * spb; drop = t >= 6.0; build = 4.0 <= t < 6.0
            if not build: place(b, kick(0.35, 50, 160, 8), t, 1.0)
            place(b, noise_hit(.06, 60), t + spb / 2, .15 if drop else .08, pan=.4)
            bass_f = [55, 55, 65.4, 49][(i // 4) % 4]
            if drop: place(b, tone([bass_f], spb * .9, 4, (1, .6, .4, .3)), t + spb / 2, .35)
            if build: place(b, noise_hit(spb, 3, hp=True), t, .05 + .1 * (t - 4) / 2)
        for c in range(int(dur / (spb * 4))):
            place(b, tone([440, 554, 659], spb * 4, .8, (1, .5, .3), 0.004), c * spb * 4, .1 if c * spb * 4 >= 6 else .05)
    elif name == "rock":
        spb = 60 / 120
        for i in range(int(dur / spb)):
            t = i * spb
            if i % 2 == 0: place(b, kick(0.3, 60, 130, 10), t, .9)
            else: place(b, noise_hit(.25, 14, hp=False), t, .45)
            for s in (0, .5): place(b, noise_hit(.08, 40), t + s * spb, .1, pan=-.3)
            f = [82.4, 82.4, 110, 98][(i // 4) % 4]
            g = np.tanh(tone([f, f * 1.5, f * 2], spb, .6, (1, .8, .6, .5)) * 6) * .5
            place(b, g, t, .3)
        place(b, noise_hit(2.0, 1.5), 0.0, .2); place(b, noise_hit(2.0, 1.5), 8.0, .2)
    elif name == "bassheavy":
        spb = 60 / 140
        for i in range(int(dur / spb)):
            t = i * spb
            if i % 4 == 0 or i % 8 == 3:
                m = int(SR * 1.2); tt = np.arange(m) / SR
                f = 45 + 15 * np.exp(-tt * 20)
                place(b, np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-tt * 1.6), t, 1.0)
            if i % 4 == 2: place(b, noise_hit(.2, 16, hp=False), t, .35)
            for s in range(4 if i % 2 else 2): place(b, noise_hit(.03, 120), t + s * spb / 4, .07, pan=.5)
    write_wav(name + ".wav", b)


def font(sz, bold=False):
    for f in (("segoeuib.ttf" if bold else "segoeui.ttf"), "arial.ttf"):
        try: return ImageFont.truetype(os.path.join("C:/Windows/Fonts", f), sz)
        except OSError: pass
    return ImageFont.load_default()


def backgrounds():
    W, H = 1920, 1080
    words = "the quick ambient light should never cover what you are reading so every line keeps its clarity".split()
    # 1 white document: text runs close to the edges on purpose
    im = Image.new("RGB", (W, H), (255, 255, 255)); d = ImageDraw.Draw(im); f = font(20)
    d.rectangle([0, 0, W, 40], fill=(243, 243, 243)); d.text((12, 9), "Document - Word processor", fill=(40, 40, 40), font=f)
    y = 60
    while y < H - 10:
        line = " ".join(rng.choice(words, 22)); d.text((6, y), line, fill=(30, 30, 30), font=f); y += 30
    im.save(os.path.join(OUT, "bg_document.png"))
    # 2 dark code editor
    im = Image.new("RGB", (W, H), (30, 30, 30)); d = ImageDraw.Draw(im); f = font(18)
    d.rectangle([0, 0, 48, H], fill=(37, 37, 38)); d.rectangle([0, 0, W, 34], fill=(50, 50, 52))
    cols = [(86, 156, 214), (206, 145, 120), (220, 220, 170), (78, 201, 176), (212, 212, 212), (106, 153, 85)]
    for i, y in enumerate(range(44, H, 24)):
        d.text((8, y), f"{i + 1:3d}", fill=(110, 110, 110), font=f)
        x = 60 + 24 * (i % 5)
        for k in range(rng.integers(3, 9)):
            w = " ".join(rng.choice(["const", "light", "=", "glow(", "edge,", "alpha);", "return", "if", "audio.bass", "// keep text crisp"], 1))
            d.text((x, y), w, fill=cols[rng.integers(len(cols))], font=f); x += d.textlength(w, font=f) + 10
    d.text((W - 260, H - 22), "Ln 42, Col 7  UTF-8  C++", fill=(200, 200, 200), font=font(16))
    im.save(os.path.join(OUT, "bg_code.png"))
    # 3 file explorer (light)
    im = Image.new("RGB", (W, H), (255, 255, 255)); d = ImageDraw.Draw(im); f = font(18)
    d.rectangle([0, 0, W, 90], fill=(245, 246, 247)); d.rectangle([0, 90, 260, H], fill=(250, 250, 250))
    for i, nm in enumerate(["Quick access", "Desktop", "Downloads", "Documents", "Pictures", "Music", "This PC", "Network"]):
        d.text((24, 110 + i * 34), nm, fill=(30, 30, 30), font=f)
    for r in range(28):
        y = 110 + r * 34
        if y > H - 30: break
        d.rectangle([280, y + 4, 300, y + 22], fill=(255, 200, 70))
        d.text((312, y + 2), f"Project file {r:02d}.docx", fill=(20, 20, 20), font=f)
        d.text((900, y + 2), "12/15/2026 1:%02d AM" % r, fill=(90, 90, 90), font=f)
        d.text((1400, y + 2), f"{(r * 37) % 900 + 12} KB", fill=(90, 90, 90), font=f)
    im.save(os.path.join(OUT, "bg_explorer.png"))
    # 4 terminal
    im = Image.new("RGB", (W, H), (12, 12, 12)); d = ImageDraw.Draw(im); f = font(18)
    for i, y in enumerate(range(8, H, 23)):
        txt = ["PS C:\\Users\\me> git status", "On branch main", "  modified:   src/light.cpp", "Build succeeded. 0 warnings",
               "[ok] tests passed (128/128)", "PS C:\\Users\\me> npm run dev"][i % 6]
        d.text((6, y), txt, fill=(204, 204, 204) if i % 6 != 4 else (22, 198, 12), font=f)
    im.save(os.path.join(OUT, "bg_terminal.png"))
    # 5 video page (dark with colourful thumbnails)
    im = Image.new("RGB", (W, H), (15, 15, 15)); d = ImageDraw.Draw(im); f = font(17)
    d.rectangle([0, 0, W, 56], fill=(20, 20, 20)); d.text((20, 16), "VideoSite", fill=(255, 255, 255), font=font(22, True))
    for r in range(3):
        for c in range(4):
            x, y = 40 + c * 465, 80 + r * 330
            hue = rng.integers(0, 255, 3)
            grad = np.linspace(0, 1, 420)[None, :, None] * hue[None, None, :] + (1 - np.linspace(0, 1, 236))[:, None, None] * 60
            im.paste(Image.fromarray(np.clip(grad, 0, 255).astype(np.uint8)), (x, y))
            d.text((x, y + 245), "A calm video title that wraps", fill=(240, 240, 240), font=f)
            d.text((x, y + 270), "Channel name  -  12K views", fill=(170, 170, 170), font=f)
    im.save(os.path.join(OUT, "bg_video.png"))
    # 6 bright wallpaper / 7 dark wallpaper
    y = np.linspace(0, 1, H)[:, None, None]; x = np.linspace(0, 1, W)[None, :, None]
    bright = (np.array([150, 200, 245]) * (1 - y) + np.array([250, 235, 215]) * y) * (0.9 + 0.1 * x)
    Image.fromarray(np.clip(bright, 0, 255).astype(np.uint8)).save(os.path.join(OUT, "bg_wall_bright.png"))
    dark = (np.array([10, 14, 30]) * (1 - y) + np.array([30, 18, 40]) * y) * (0.8 + 0.4 * x)
    Image.fromarray(np.clip(dark, 0, 255).astype(np.uint8)).save(os.path.join(OUT, "bg_wall_dark.png"))


if __name__ == "__main__":
    for s in ("lofi", "classical", "ambient", "electronic", "rock", "bassheavy"):
        song(s); print("music", s)
    backgrounds(); print("backgrounds done")
