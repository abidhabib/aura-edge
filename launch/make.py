"""Aura Edge 30 s launch film (4K master + 1080p web copy).
Every light frame is the real app shader (AuraEdge.exe --render), driven by score.wav.
  python make.py preview   -> a few still frames to check the look
  python make.py           -> full film"""
import os, sys, json, wave, subprocess, threading
import numpy as np, cv2
from PIL import Image, ImageDraw, ImageFont, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.path.join(HERE, "..", "AuraEdge.exe")
OUT = os.path.join(HERE, "out"); TMP = os.path.join(HERE, "tmp")
os.makedirs(OUT, exist_ok=True); os.makedirs(TMP, exist_ok=True)
W, H, FPS = 3840, 2160, 30
SW, SH = 3072, 1728; SX, SY = (W - SW) // 2, 150           # monitor screen on the frame
REPO = sys.argv[2] if len(sys.argv) > 2 else "github.com/abidhabib/aura-edge"
cues = json.load(open(os.path.join(HERE, "cues.json")))
KICKS = cues["drop_kicks"]; BEAT = 60 / 124

FONT = "C:/Windows/Fonts/"
def font(name, sz): return ImageFont.truetype(FONT + name, sz)

# ------------------------------------------------------------------ shots
# (start, end, effect id, label, sub-label, camera)
DROP = [(22, "Euphoria"), (3, "Bass Shockwave"), (2, "Neon Pulse"), (7, "Ember Hearth"), (5, "Comet Chase"), (0, "Aurora Drift")]
SHOTS = [
    (0.0, 3.2, 6, None, None, "intro"),
    (3.2, 8.0, 9, "Heartbeat", "A soft lub-dub on every kick", "heart"),
    (8.0, 13.2, 14, "Thunder", "Forked lightning on the hits", "thunder"),
    (13.2, 17.4, 12, "Northern Lights", "Curtains of light that drift", "north"),
    (17.4, 20.6, 18, "Fireflies", "Tiny lights that wander and blink", "fire"),
]
t = 20.6
for i, (fx, name) in enumerate(DROP):
    e = min(26.0, t + 2 * BEAT) if i < len(DROP) - 1 else 26.0
    SHOTS.append((t, e, fx, name, None, f"drop{i}")); t = e
SHOTS.append((26.0, 30.0, 20, None, None, "outro"))


def ease(x): x = min(max(x, 0.0), 1.0); return x * x * (3 - 2 * x)


def camera(kind, u, tg):
    """u = 0..1 through the shot, tg = global time. Returns scale, focus x, focus y."""
    cx, cy = W / 2, H / 2
    if kind == "intro": return 0.84 + 0.06 * ease(u), cx, cy + 40
    if kind == "heart": return 1.0 + 0.07 * ease(u), cx, cy + 220 * ease(u)
    if kind == "thunder": return 1.08, cx - 260 + 520 * u, cy - 60
    if kind == "north": return 1.04 + 0.2 * ease(u), cx + (SX + SW - 520 - cx) * ease(u), cy + (SY + 430 - cy) * ease(u)
    if kind == "fire": return 1.38 + 0.06 * u, SX + 760, SY + 1000 - 300 * u
    if kind.startswith("drop"):
        i = int(kind[4:])
        # corner close-ups keep the corner about 250 px from the frame edge (no empty wall, no clash with labels)
        bl, tr, br = (SX + 1285, SY + SH - 638), (SX + SW - 1285, SY + 638), (SX + SW - 1285, SY + SH - 638)
        foci = [(cx, cy, 1.0), (bl[0], bl[1], 1.3), (cx, cy, 1.03), (tr[0], tr[1], 1.3), (cx, cy + 120, 1.06), (br[0], br[1], 1.3)]
        fx_, fy_, s = foci[i]
        last = max([k for k in KICKS if k <= tg] or [-9])
        s *= 1 + 0.014 * np.exp(-(tg - last) * 9)
        return s + 0.02 * u, fx_, fy_
    if kind == "outro": return 1.0 - 0.13 * ease(u * 1.3), cx, cy + 40
    return 1.0, cx, cy


# ------------------------------------------------------------------ static art
def soft_blob(img, xy, r, col, a):
    lay = Image.new("RGBA", img.size, (0, 0, 0, 0)); d = ImageDraw.Draw(lay)
    d.ellipse([xy[0] - r, xy[1] - r, xy[0] + r, xy[1] + r], fill=col + (a,))
    img.alpha_composite(lay.filter(ImageFilter.GaussianBlur(r * 0.6)))


def desktop(player=True):
    y = np.linspace(0, 1, SH)[:, None, None]; x = np.linspace(0, 1, SW)[None, :, None]
    base = np.array([10, 13, 28]) * (1 - y) + np.array([24, 14, 38]) * y
    base = base * (0.9 + 0.15 * x)
    img = Image.fromarray(np.clip(base, 0, 255).astype(np.uint8)).convert("RGBA")
    soft_blob(img, (int(SW * 0.28), int(SH * 0.36)), 520, (40, 70, 120), 70)
    soft_blob(img, (int(SW * 0.74), int(SH * 0.62)), 600, (90, 40, 120), 60)
    soft_blob(img, (int(SW * 0.55), int(SH * 0.2)), 360, (30, 90, 100), 45)
    d = ImageDraw.Draw(img)
    # taskbar
    tb = Image.new("RGBA", (SW, 84), (16, 18, 28, 200)); img.alpha_composite(tb, (0, SH - 84))
    cols = [(110, 140, 220), (200, 150, 110), (120, 190, 170), (180, 130, 200), (210, 200, 140), (140, 160, 180), (220, 120, 140)]
    x0 = SW // 2 - 7 * 70 // 2
    for i, c in enumerate(cols):
        d.rounded_rectangle([x0 + i * 70 + 10, SH - 66, x0 + i * 70 + 58, SH - 18], 12, fill=c + (230,))
    d.text((SW - 190, SH - 62), "9:41 PM", fill=(220, 222, 230, 255), font=font("segoeui.ttf", 30))
    if player:
        cw, ch = 1180, 440; cx, cy = (SW - cw) // 2, (SH - ch) // 2 - 40
        card = Image.new("RGBA", (cw, ch), (0, 0, 0, 0)); cd = ImageDraw.Draw(card)
        cd.rounded_rectangle([0, 0, cw - 1, ch - 1], 40, fill=(255, 255, 255, 18), outline=(255, 255, 255, 34), width=2)
        art = np.zeros((320, 320, 3)); yy, xx = np.mgrid[0:320, 0:320] / 320
        art[..., 0] = 60 + 150 * xx; art[..., 1] = 40 + 60 * yy; art[..., 2] = 120 + 110 * (1 - xx)
        am = Image.new("L", (320, 320), 0); ImageDraw.Draw(am).rounded_rectangle([0, 0, 319, 319], 28, fill=255)
        card.paste(Image.fromarray(art.astype(np.uint8)), (60, 60), am)
        cd.text((430, 92), "Midnight Signals", fill=(245, 246, 250, 255), font=font("seguisb.ttf", 64))
        cd.text((432, 180), "Aura Sessions", fill=(170, 175, 195, 255), font=font("segoeuisl.ttf", 40))
        cd.rounded_rectangle([432, 300, 1100, 310], 5, fill=(255, 255, 255, 40))
        cd.text((432, 330), "0:42", fill=(150, 155, 175, 255), font=font("segoeui.ttf", 28))
        cd.text((1040, 330), "3:18", fill=(150, 155, 175, 255), font=font("segoeui.ttf", 28))
        img.alpha_composite(card, (cx, cy))
    a = np.asarray(img.convert("RGB")).astype(np.float32)
    a += np.random.default_rng(3).normal(0, 1.6, a.shape)   # fine grain against banding
    return np.clip(a, 0, 255).astype(np.uint8), (SW - 1180) // 2 + 432, (SH - 440) // 2 - 40 + 300


DESK_P, PBX, PBY = desktop(True)
DESK_PLAIN, _, _ = desktop(False)

def backdrop():
    y = np.linspace(0, 1, H)[:, None, None]
    bg = np.array([6, 7, 11]) * (1 - y) + np.array([3, 3, 5]) * y
    yy, xx = np.mgrid[0:H, 0:W]
    v = np.exp(-(((xx - W / 2) / (W * 0.55)) ** 2 + ((yy - H * 0.45) / (H * 0.6)) ** 2))
    bg = bg + 10 * v[..., None] * np.array([0.7, 0.75, 1.0])
    # floor line where the desk begins
    return np.clip(bg, 0, 255).astype(np.float32)
BACK = backdrop()
RMASK = np.zeros((SH, SW), np.uint8); cv2.rectangle(RMASK, (0, 0), (SW, SH), 255, -1)
RMASK = cv2.GaussianBlur(RMASK, (5, 5), 0).astype(np.float32)[..., None] / 255


# ------------------------------------------------------------------ text layers
def text_layer(lines):
    """lines: (text, font, size, colour, y, tracking). Centred. Returns RGBA float32 + bbox."""
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    for txt, fn, sz, col, y, track in lines:
        f = font(fn, sz)
        widths = [d.textlength(ch, font=f) for ch in txt]
        total = sum(widths) + track * (len(txt) - 1); x = (W - total) / 2
        for ch, w_ in zip(txt, widths): d.text((x, y), ch, fill=col, font=f); x += w_ + track
    glow = img.filter(ImageFilter.GaussianBlur(18)); ga = np.asarray(glow).astype(np.float32); ga[..., 3] *= 0.35
    a = np.asarray(img).astype(np.float32)
    out = a.copy(); out[..., 3] = np.maximum(a[..., 3], ga[..., 3]);
    m = a[..., 3:4] / 255; out[..., :3] = a[..., :3] * m + ga[..., :3] * (1 - m)
    ys, xs = np.where(out[..., 3] > 1)
    return out, (ys.min(), ys.max() + 1, xs.min(), xs.max() + 1)


def label_layer(name, sub):
    img = Image.new("RGBA", (1800, 260), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    d.rectangle([0, 34, 6, 186 if sub else 120], fill=(235, 235, 245, 230))
    f = font("segoeuil.ttf", 92); x = 40
    for ch in name.upper():
        d.text((x, 14), ch, fill=(245, 245, 250, 255), font=f); x += d.textlength(ch, font=f) + 14
    if sub: d.text((44, 130), sub, fill=(190, 192, 205, 235), font=font("segoeuisl.ttf", 46))
    sh = img.filter(ImageFilter.GaussianBlur(14)); sha = np.asarray(sh).astype(np.float32)
    a = np.asarray(img).astype(np.float32)
    out = np.zeros_like(a); m = a[..., 3:4] / 255
    out[..., :3] = a[..., :3] * m; out[..., 3] = np.maximum(a[..., 3], sha[..., 3] * 0.5)
    return out  # rgb premultiplied (shadow is black)


def blend_layer(frame, lay, x, y, alpha, premult=False):
    h, w = lay.shape[:2]
    x0, y0 = max(x, 0), max(y, 0); x1, y1 = min(x + w, W), min(y + h, H)
    if x1 <= x0 or y1 <= y0 or alpha <= 0.002: return
    l = lay[y0 - y:y1 - y, x0 - x:x1 - x]; a = l[..., 3:4] / 255 * alpha
    reg = frame[y0:y1, x0:x1]
    if premult: reg[:] = reg * (1 - a) + l[..., :3] * alpha
    else: reg[:] = reg * (1 - a) + l[..., :3] * a


TITLE, TB = text_layer([("AURA EDGE", "segoeuil.ttf", 230, (248, 248, 252, 255), 760, 58),
                        ("Light that listens.", "segoeuisl.ttf", 78, (200, 202, 215, 255), 1060, 2)])
END, EB = text_layer([("AURA EDGE", "segoeuil.ttf", 210, (248, 248, 252, 255), 600, 52),
                      ("Ambient light that listens to your music.", "segoeuisl.ttf", 72, (210, 212, 222, 255), 880, 1),
                      ("24 effects      \u00b7      Dolby & surround aware      \u00b7      under 1% CPU", "segoeui.ttf", 54, (165, 168, 185, 255), 1060, 1),
                      ("Free & open source for Windows      " + REPO, "seguisb.ttf", 54, (196, 176, 255, 255), 1210, 1)])
TITLE_C = TITLE[TB[0]:TB[1], TB[2]:TB[3]].copy(); END_C = END[EB[0]:EB[1], EB[2]:EB[3]].copy()
LABELS = {s[3]: label_layer(s[3], s[4]) for s in SHOTS if s[3]}
_yy, _xx = np.mgrid[0:H, 0:W]
LABEL_SHADE = (0.55 * np.exp(-(((_xx - 700) / 1300.0) ** 2 + ((_yy - (H - 300)) / 520.0) ** 2))).astype(np.float32)[..., None]
del _yy, _xx


# ------------------------------------------------------------------ audio slices + light renders
def read_score():
    with wave.open(os.path.join(HERE, "score.wav")) as w:
        return w.getframerate(), np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2)
SR, SCORE = read_score()


def slice_wav(a, b, path):
    seg = SCORE[int(a * SR): int(b * SR)]
    with wave.open(path, "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(SR); w.writeframes(seg.tobytes())


BRIGHT = {9: 1.3, 14: 1.0, 12: 1.0, 18: 1.1}


def light_frames(shot_i, start, end, fx):
    pre = min(start, 4.0)
    path = os.path.join(TMP, f"s{shot_i}.wav"); slice_wav(start - pre, end, path)
    n = int(round((end - start) * FPS))
    cmd = [EXE, "--render", path, str(fx), f"{pre + n / FPS + 0.2:.3f}", str(SW), str(SH), str(FPS), f"{pre:.4f}", "seed=7", f"bright={BRIGHT.get(fx, 0.95)}"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, bufsize=SW * SH * 4)
    last = None
    for _ in range(n):
        buf = p.stdout.read(SW * SH * 4)
        if len(buf) == SW * SH * 4: last = np.frombuffer(buf, np.uint8).reshape(SH, SW, 4)
        yield last
    p.stdout.close(); p.kill()


# ------------------------------------------------------------------ compose one frame
def compose(tg, shot, u, light):
    start, end, fx, name, sub, kind = shot
    desk = DESK_PLAIN if kind in ("intro", "outro") else DESK_P
    scr = desk.astype(np.float32)
    if desk is DESK_P:  # playing progress
        pw = int(668 * (0.21 + 0.6 * tg / 30)); scr[PBY:PBY + 10, PBX:PBX + pw] = (215, 200, 255)
    la = light[..., 3:4].astype(np.float32) / 255; lrgb = light[..., [2, 1, 0]].astype(np.float32)
    scr = scr * (1 - la) + lrgb
    frame = BACK.copy()
    # light spilling onto the wall around the monitor
    small = cv2.resize(lrgb, (SW // 12, SH // 12), interpolation=cv2.INTER_AREA)
    pad = 70; big = cv2.copyMakeBorder(small, pad, pad, pad, pad, cv2.BORDER_CONSTANT, value=0)
    big = cv2.GaussianBlur(big, (0, 0), 22)
    spill = cv2.resize(big, ((SW // 12 + 2 * pad) * 12, (SH // 12 + 2 * pad) * 12), interpolation=cv2.INTER_LINEAR)
    ox, oy = SX - pad * 12, SY - pad * 12
    x0, y0, x1, y1 = max(ox, 0), max(oy, 0), min(ox + spill.shape[1], W), min(oy + spill.shape[0], H)
    frame[y0:y1, x0:x1] += spill[y0 - oy:y1 - oy, x0 - ox:x1 - ox] * 1.6
    # bezel + screen
    cv2.rectangle(frame, (SX - 14, SY - 14), (SX + SW + 13, SY + SH + 13), (14, 14, 18), -1)
    cv2.rectangle(frame, (SX - 14, SY - 14), (SX + SW + 13, SY + SH + 13), (46, 46, 54), 2)
    frame[SY:SY + SH, SX:SX + SW] = scr
    # glossy floor reflection
    ry = SY + SH + 30; rh = H - ry
    if rh > 0:
        ref = cv2.flip(scr[SH - rh * 2:], 0)
        ref = cv2.resize(ref, (SW, rh)); ref = cv2.GaussianBlur(ref, (0, 0), 6)
        g = np.linspace(0.16, 0.0, rh)[:, None, None]
        frame[ry:ry + rh, SX:SX + SW] = frame[ry:ry + rh, SX:SX + SW] * (1 - g) + ref * g
    # camera
    s, fx_, fy_ = camera(kind, u, tg)
    M = np.float32([[s, 0, W / 2 - s * fx_], [0, s, H / 2 - s * fy_]])
    frame = cv2.warpAffine(frame, M, (W, H), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
    # titles and labels
    if kind == "intro":
        a = ease((tg - 0.7) / 0.9) * (1 - ease((tg - 2.85) / 0.35))
        blend_layer(frame, TITLE_C, TB[2], TB[0] + int(18 * (1 - ease((tg - 0.7) / 1.2))), a)
    if kind == "outro":
        a = ease((tg - 26.5) / 0.9)
        blend_layer(frame, END_C, EB[2], EB[0] + int(16 * (1 - ease((tg - 26.5) / 1.2))), a)
    if name:
        dur = end - start; lt = tg - start
        a = ease(lt / 0.35) * (1 - ease((lt - (dur - 0.3)) / 0.3)) if dur > 1.5 else ease(lt / 0.12) * (1 - ease((lt - dur + 0.12) / 0.12))
        frame *= 1 - LABEL_SHADE * a
        blend_layer(frame, LABELS[name], 260, H - 420 + int(10 * (1 - ease(lt / 0.5))), a, premult=True)
    # exposure: fade in, dip into the drop, impact lift, fade out
    k = ease(tg / 0.6)
    if 20.3 < tg < 20.6: k *= 1 - ease((tg - 20.3) / 0.25) * 0.85
    if tg >= 26.0: k *= 1 + 0.12 * np.exp(-(tg - 26.0) * 3)
    k *= 1 - ease((tg - 29.0) / 0.95)
    return np.clip(frame * k, 0, 255).astype(np.uint8)


def run(preview=False):
    if preview:
        picks = [1.6, 4.0, 9.6, 16.5, 19.0, 21.0, 23.5, 28.5]
        for tg in picks:
            si = next(i for i, s in enumerate(SHOTS) if s[0] <= tg < s[1]); s = SHOTS[si]
            n = int(round((tg - s[0]) * FPS)); fr = None
            for j, f in enumerate(light_frames(si, s[0], s[1], s[2])):
                fr = f
                if j >= n: break
            img = compose(tg, s, (tg - s[0]) / (s[1] - s[0]), fr)
            Image.fromarray(img).resize((1920, 1080), Image.LANCZOS).save(os.path.join(OUT, f"preview_{tg:05.1f}.png"))
            print("preview", tg)
        return
    master = os.path.join(OUT, "_master_noaudio.mp4")
    ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
                           "-c:v", "libx264", "-preset", "medium", "-crf", "16", "-pix_fmt", "yuv420p", master], stdin=subprocess.PIPE)
    fi = 0
    for si, s in enumerate(SHOTS):
        n = int(round((s[1] - s[0]) * FPS))
        for j, light in enumerate(light_frames(si, s[0], s[1], s[2])):
            tg = s[0] + j / FPS
            ff.stdin.write(compose(tg, s, j / max(n - 1, 1), light).tobytes()); fi += 1
        print(f"shot {si} {s[3] or s[5]} done ({fi} frames)", flush=True)
    ff.stdin.close(); ff.wait()
    final = os.path.join(OUT, "Aura Edge - Launch 4K.mp4")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", master, "-i", os.path.join(HERE, "score.wav"), "-c:v", "copy", "-c:a", "aac", "-b:a", "256k",
                    "-movflags", "+faststart", "-shortest", final], check=True)
    web = os.path.join(OUT, "aura-edge-launch-1080p.mp4")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", final, "-vf", "scale=1920:1080:flags=lanczos", "-c:v", "libx264", "-preset", "slow", "-crf", "22",
                    "-c:a", "aac", "-b:a", "160k", "-movflags", "+faststart", web], check=True)
    gif = os.path.join(OUT, "aura-edge-launch.gif")
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-ss", "3.2", "-t", "17.4", "-i", final, "-vf",
                    "fps=12,scale=800:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=160[p];[b][p]paletteuse=dither=sierra2_4a", gif], check=True)
    os.remove(master)
    print("done:", final, web, gif)


if __name__ == "__main__":
    run(preview=len(sys.argv) > 1 and sys.argv[1] == "preview")
