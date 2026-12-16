"""Aura Edge visual QA.
  python qa.py stats   -> measures every mode x music style at 1920x1080 (alpha, depth, interior pixels)
  python qa.py sheets  -> composites real rendered frames over 7 test backgrounds (on/off comparisons)
  python qa.py video   -> short preview recording of every mode with its music
Frames come from the app's own GPU renderer (AuraEdge.exe --render), not a mock-up."""
import os, sys, subprocess, json, wave
import numpy as np
from concurrent.futures import ThreadPoolExecutor
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.path.join(HERE, "..", "AuraEdge.exe")
A = os.path.join(HERE, "assets")
OUT = os.path.join(HERE, "out")
os.makedirs(OUT, exist_ok=True)
MODES = ["Velvet Night", "Golden Hour", "Rainy Window", "Liquid Silk", "Heartbeat", "Aurora Whisper", "Ember", "Euphoria", "Deep Space", "Adaptive Atmosphere"]
MUSIC = ["lofi", "classical", "ambient", "electronic", "rock", "bassheavy"]
BGS = ["document", "code", "explorer", "terminal", "video", "wall_bright", "wall_dark"]
MODE_MUSIC = ["ambient", "lofi", "classical", "lofi", "bassheavy", "ambient", "lofi", "electronic", "ambient", "rock"]


def render(wav, mode, seconds, w, h, fps, out_from, *extra):
    cmd = [EXE, "--render", os.path.join(A, wav + ".wav"), str(mode), str(seconds), str(w), str(h), str(fps), str(out_from), *extra]
    return subprocess.run(cmd, capture_output=True, check=True).stdout


def frames(raw, w, h):
    n = len(raw) // (w * h * 4)
    return np.frombuffer(raw, np.uint8)[: n * w * h * 4].reshape(n, h, w, 4)


def composite(bg, f):  # f: premultiplied BGRA, same maths as Windows' compositor
    rgb = f[..., [2, 1, 0]].astype(np.float32); a = f[..., 3:4].astype(np.float32) / 255
    return np.clip(bg.astype(np.float32) * (1 - a) + rgb, 0, 255).astype(np.uint8)


def stats():
    jobs = [(m, s) for m in range(10) for s in MUSIC]
    def run(job):
        m, s = job
        raw = render(s, m, 16, 1920, 1080, 15, 1.5, "stats", "seed=3").decode().split()
        v = np.array(raw, float).reshape(-1, 9)
        t = 1.5 + np.arange(len(v)) / 15
        playing = v[t < 12]; tail = v[t >= 15]
        return dict(mode=MODES[m], music=s,
                    alpha_median_peak=float(np.median(playing[:, 1])), alpha_p95=float(np.percentile(playing[:, 1], 95)),
                    alpha_max=float(playing[:, 1].max()), depth_max_px=float(v[:, 2].max()),
                    interior_nonzero=int(v[:, 4].sum()), band_mean_alpha=float(playing[:, 3].mean()),
                    alpha_after_3s_silence=float(tail[:, 1].max()) if len(tail) else 0.0, bass_hits=int(v[-1, 8]))
    with ThreadPoolExecutor(4) as ex:
        res = list(ex.map(run, jobs))
    json.dump(res, open(os.path.join(OUT, "stats.json"), "w"), indent=1)
    print(f"{'mode':20s} {'music':10s} {'medPk':>6s} {'p95':>6s} {'max':>6s} {'depth':>6s} {'inside':>6s} {'silent':>6s} hits")
    for r in res:
        print(f"{r['mode']:20s} {r['music']:10s} {r['alpha_median_peak']:6.3f} {r['alpha_p95']:6.3f} {r['alpha_max']:6.3f} {r['depth_max_px']:6.1f} {r['interior_nonzero']:6d} {r['alpha_after_3s_silence']:6.3f} {r['bass_hits']}")
    print("WORST: alpha max %.3f  depth max %.1f px  interior pixels %d" % (max(r['alpha_max'] for r in res), max(r['depth_max_px'] for r in res), sum(r['interior_nonzero'] for r in res)))


def font(sz):
    try: return ImageFont.truetype("C:/Windows/Fonts/segoeui.ttf", sz)
    except OSError: return ImageFont.load_default()


def sheets():
    bgs = {b: np.array(Image.open(os.path.join(A, f"bg_{b}.png")).convert("RGB")) for b in BGS}
    W, H = 1920, 1080
    def grab(m):
        return frames(render(MODE_MUSIC[m], m, 7.0, W, H, 30, 6.9, "seed=5"), W, H)[-1]
    with ThreadPoolExecutor(4) as ex:
        fr = list(ex.map(grab, range(10)))
    # 1) corner close-ups: every mode on four backgrounds, 1:1 pixels (top-left 360x200 region)
    cw, ch = 360, 200; cols = ["document", "code", "video", "wall_dark"]
    sheet = Image.new("RGB", (190 + cw * len(cols), 30 + ch * 10), (24, 24, 24)); d = ImageDraw.Draw(sheet)
    for j, b in enumerate(cols): d.text((190 + j * cw + 8, 6), b, fill=(220, 220, 220), font=font(16))
    for i in range(10):
        d.text((10, 30 + i * ch + ch // 2 - 10), MODES[i], fill=(230, 230, 230), font=font(17))
        for j, b in enumerate(cols):
            im = composite(bgs[b], fr[i])[:ch, :cw]
            sheet.paste(Image.fromarray(im), (190 + j * cw, 30 + i * ch))
    sheet.save(os.path.join(OUT, "sheet_corners.png"))
    # 2) full screens, effect OFF vs ON, for every background (mode: Aurora Whisper)
    m = 5
    for b in BGS:
        on = composite(bgs[b], fr[m]); off = bgs[b]
        pair = Image.new("RGB", (W, H * 2 + 10), (0, 0, 0))
        pair.paste(Image.fromarray(off), (0, 0)); pair.paste(Image.fromarray(on), (0, H + 10))
        pair.resize((W // 2, (H * 2 + 10) // 2), Image.LANCZOS).save(os.path.join(OUT, f"ab_{b}.png"))
        # readability metrics: how much any pixel changes, inside and outside the glow band
        diff = np.abs(on.astype(int) - off.astype(int)).max(axis=2)
        yy, xx = np.mgrid[0:H, 0:W]; depth = np.minimum(np.minimum(xx, W - 1 - xx), np.minimum(yy, H - 1 - yy))
        print(f"{b:12s} max change in band {diff[depth < 40].max():3d}/255, mean {diff[depth < 40].mean():5.2f};  changed pixels beyond 40 px: {(diff[depth >= 40] > 0).sum()}")
    # 3) full-screen gallery of all modes on the dark wallpaper (downscaled)
    g = Image.new("RGB", (960 * 2, 540 * 5), (0, 0, 0)); d = ImageDraw.Draw(g)
    for i in range(10):
        im = Image.fromarray(composite(bgs["wall_dark"], fr[i])).resize((960, 540), Image.LANCZOS)
        g.paste(im, ((i % 2) * 960, (i // 2) * 540)); d.text(((i % 2) * 960 + 420, (i // 2) * 540 + 255), MODES[i], fill=(200, 200, 210), font=font(20))
    g.save(os.path.join(OUT, "gallery_dark.png"))
    print("sheets written to", OUT)


def video():
    W, H, FPS, SEG = 1280, 720, 30, 5.0
    bg = np.array(Image.open(os.path.join(A, "bg_code.png")).convert("RGB").resize((W, H), Image.LANCZOS))
    vid = os.path.join(OUT, "_video.mp4"); aud = os.path.join(OUT, "_audio.wav"); final = os.path.join(OUT, "Aura Edge - all modes.mp4")
    ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
                           "-c:v", "libx264", "-crf", "16", "-pix_fmt", "yuv420p", vid], stdin=subprocess.PIPE)
    audio = []
    for m in range(10):
        raw = render(MODE_MUSIC[m], m, 2.0 + SEG, W, H, FPS, 2.0, "seed=11")
        lab = Image.new("RGB", (W, H));
        for f in frames(raw, W, H):
            im = Image.fromarray(composite(bg, f)); d = ImageDraw.Draw(im)
            d.text((W // 2 - 110, H - 70), MODES[m], fill=(235, 235, 235), font=font(22))
            ff.stdin.write(np.asarray(im).tobytes())
        with wave.open(os.path.join(A, MODE_MUSIC[m] + ".wav")) as w:
            sr = w.getframerate(); x = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2)
            seg = x[int(2.0 * sr): int((2.0 + SEG) * sr)].astype(np.float32)
            fade = np.minimum(1, np.minimum(np.arange(len(seg)), np.arange(len(seg))[::-1]) / (0.15 * sr))[:, None]
            audio.append((seg * fade).astype("<i2"))
        print("video", MODES[m])
    ff.stdin.close(); ff.wait()
    with wave.open(aud, "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); w.writeframes(np.concatenate(audio).tobytes())
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", vid, "-i", aud, "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-shortest", final], check=True)
    os.remove(vid); os.remove(aud)
    print("video:", final)


if __name__ == "__main__":
    {"stats": stats, "sheets": sheets, "video": video}[sys.argv[1]]()
