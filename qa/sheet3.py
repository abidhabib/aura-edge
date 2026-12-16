"""Contact sheet of all 24 effects (real GPU renders) + a short preview video.
  python sheet3.py sheet   -> out/effects_all.png (full screens) + out/effects_corners.png
  python sheet3.py video   -> out/Aura Edge 3 - all effects.mp4
  python sheet3.py stats   -> live alpha/depth numbers per effect"""
import os, sys, subprocess, wave
import numpy as np
from concurrent.futures import ThreadPoolExecutor
from PIL import Image, ImageDraw
import qa

NAMES = ["Aurora Drift", "Lo-fi Breath", "Neon Pulse", "Bass Shockwave", "Spark Rush", "Comet Chase",
         "Velvet Night", "Ember Hearth", "Ocean Tide", "Heartbeat", "Liquid Plasma", "Starlight",
         "Northern Lights", "Golden Hour", "Thunder", "Zen Focus", "Surround Stage", "Corner Bloom",
         "Fireflies", "Rainy Window", "Liquid Silk", "Candlelight", "Euphoria", "Deep Space"]
MUSIC = {9: "bassheavy", 14: "rock", 3: "electronic", 22: "electronic", 2: "electronic", 18: "ambient", 19: "classical",
         21: "lofi", 1: "lofi", 15: "ambient", 23: "ambient", 6: "lofi", 13: "lofi"}
OUT = qa.OUT


def music(i): return MUSIC.get(i, "lofi")


def grab(i, W=1920, H=1080, at=6.0):
    raw = qa.render(music(i), i, at + 0.05, W, H, 30, at, "seed=4")
    return qa.frames(raw, W, H)[-1]


def sheet():
    bg = np.array(Image.open(os.path.join(qa.A, "bg_wall_dark.png")).convert("RGB"))
    with ThreadPoolExecutor(4) as ex:
        fr = list(ex.map(grab, range(24)))
    cols, tw, th = 4, 480, 270
    g = Image.new("RGB", (cols * tw, 6 * (th + 26)), (10, 10, 12)); d = ImageDraw.Draw(g)
    for i, f in enumerate(fr):
        x, y = (i % cols) * tw, (i // cols) * (th + 26)
        g.paste(Image.fromarray(qa.composite(bg, f)).resize((tw, th), Image.LANCZOS), (x, y + 26))
        d.text((x + 8, y + 5), f"{i + 1}. {NAMES[i]}", fill=(225, 225, 230), font=qa.font(15))
    g.save(os.path.join(OUT, "effects_all.png"))
    # corner close-ups on a code editor, 1:1 pixels
    code = np.array(Image.open(os.path.join(qa.A, "bg_code.png")).convert("RGB"))
    cw, chh = 320, 180
    c = Image.new("RGB", (6 * cw, 4 * (chh + 22)), (10, 10, 12)); d = ImageDraw.Draw(c)
    for i, f in enumerate(fr):
        x, y = (i % 6) * cw, (i // 6) * (chh + 22)
        im = qa.composite(code, f)[1080 - chh:, :cw]
        c.paste(Image.fromarray(im), (x, y + 22)); d.text((x + 6, y + 3), NAMES[i], fill=(225, 225, 230), font=qa.font(13))
    c.save(os.path.join(OUT, "effects_corners.png"))
    print("written", OUT)


def stats():
    def run(i):
        raw = qa.render(music(i), i, 12, 960, 540, 15, 2.0, "stats", "seed=4").decode().split()
        v = np.array(raw, float).reshape(-1, 6)
        return i, np.percentile(v[:, 1], 50), v[:, 1].max(), v[:, 2].max(), int(v[-1, 5])
    with ThreadPoolExecutor(4) as ex:
        for i, med, mx, dep, beats in ex.map(run, range(24)):
            print(f"{NAMES[i]:16s} alpha median {med:.2f}  max {mx:.2f}  depth {dep:5.0f}px  beats {beats}")


def video():
    W, H, FPS, SEG = 1280, 720, 30, 4.0
    bg = np.array(Image.open(os.path.join(qa.A, "bg_wall_dark.png")).convert("RGB").resize((W, H), Image.LANCZOS))
    vid = os.path.join(OUT, "_v.mp4"); aud = os.path.join(OUT, "_a.wav"); final = os.path.join(OUT, "Aura Edge 3 - all effects.mp4")
    ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
                           "-c:v", "libx264", "-crf", "17", "-pix_fmt", "yuv420p", vid], stdin=subprocess.PIPE)
    audio = []
    def rend(i): return qa.frames(qa.render(music(i), i, 2.0 + SEG, W, H, FPS, 2.0, "seed=11"), W, H)
    with ThreadPoolExecutor(3) as ex:
        for i, frs in enumerate(ex.map(rend, range(24))):
            for f in frs:
                im = Image.fromarray(qa.composite(bg, f)); d = ImageDraw.Draw(im)
                d.text((W // 2 - 90, H // 2 - 14), f"{i + 1}. {NAMES[i]}", fill=(200, 200, 210), font=qa.font(24))
                ff.stdin.write(np.asarray(im).tobytes())
            with wave.open(os.path.join(qa.A, music(i) + ".wav")) as w:
                sr = w.getframerate(); x = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, 2)
                seg = x[int(2.0 * sr): int((2.0 + SEG) * sr)].astype(np.float32)
                fade = np.minimum(1, np.minimum(np.arange(len(seg)), np.arange(len(seg))[::-1]) / (0.1 * sr))[:, None]
                audio.append((seg * fade).astype("<i2"))
    ff.stdin.close(); ff.wait()
    with wave.open(aud, "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); w.writeframes(np.concatenate(audio).tobytes())
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", vid, "-i", aud, "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-shortest", final], check=True)
    os.remove(vid); os.remove(aud)
    print("video:", final)


if __name__ == "__main__":
    {"sheet": sheet, "stats": stats, "video": video}[sys.argv[1]]()
