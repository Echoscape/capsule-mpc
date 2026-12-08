#!/usr/bin/env python3
"""make_skin.py - draws Capsule's artwork and writes its hand-made MPC skin.

Run from anywhere:  python3 plugins/Capsule/tools/make_skin.py
Writes plugins/Capsule/skins/ (TUI.json, Q-Links.json and every PNG). build.py copies that
folder verbatim into "Plugin Skins/".

Look: Neo-Tokyo night. Black lacquer panels, Kaneda-red capsules, white psychic shockwave
rings, motorbike light trails, katakana signage and lab stencils. All artwork is original,
generated here with Pillow (no film imagery, logos or fonts are copied).

Parameter indices MUST match src/Capsule.cpp (globals 0..4, 24 per slot from 5, bins from 101).
"""
import json, math, os, random
from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageChops

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "skins")
os.makedirs(OUT, exist_ok=True)

# ---------------------------------------------------------------- parameter map
G_MASTER, G_MIX, G_X, G_Y, G_WIDTH = 0, 1, 2, 3, 4
SLOT_KEYS = ["cat", "type", "pack", "ir", "on", "level", "pan", "attack", "decaypt", "length", "decay",
             "tone", "pitch", "predelay", "preverb", "hp", "lp", "lsgain", "lsfreq", "hsgain", "hsfreq",
             "eqgain", "eqfreq", "eqq"]
BINS = 24
def sp(s, key): return 5 + s * 24 + SLOT_KEYS.index(key)
def bp(s, b): return 101 + s * BINS + b
LET = "ABCD"
CATS = ["Built-in", "Reverb", "Delay", "FX", "Instrument", "Drone", "Places", "Speakers", "Microphone", "Amplifiers", "Misc"]

# ---------------------------------------------------------------- palette
BLACK = (7, 6, 10); INK = (16, 13, 18); PANEL = (24, 18, 24)
RED = (222, 20, 30); HOT = (255, 52, 60); DEEP = (120, 8, 16)
BONE = (242, 233, 220); GREY = (120, 112, 116); CYAN = (60, 240, 255)
def hexc(rgb, a=255): return "%02x%02x%02x%02x" % (a, rgb[0], rgb[1], rgb[2])

FONT_JP = "/usr/share/fonts/opentype/noto/NotoSansCJK-Black.ttc"
def jfont(size):
    try: return ImageFont.truetype(FONT_JP, size)
    except Exception: return ImageFont.load_default()
def lfont(size):
    for f in ["/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", FONT_JP]:
        try: return ImageFont.truetype(f, size)
        except Exception: pass
    return ImageFont.load_default()

SS = 3  # supersampling for clean edges

def save(img, name):
    img.save(os.path.join(OUT, name), optimize=True)
    return name

# ---------------------------------------------------------------- art helpers
def glow(layer, radius, strength=1.0):
    g = layer.filter(ImageFilter.GaussianBlur(radius))
    if strength != 1.0:
        a = g.split()[3].point(lambda v: min(255, int(v * strength)))
        g.putalpha(a)
    return g

def scanlines(img, alpha=26, step=3):
    d = ImageDraw.Draw(img, "RGBA")
    for y in range(0, img.size[1], step):
        d.line([(0, y), (img.size[0], y)], fill=(0, 0, 0, alpha))

def halftone(img, box, color, maxr=3.2, step=9, fade="right"):
    d = ImageDraw.Draw(img, "RGBA")
    x0, y0, x1, y1 = box
    for y in range(y0, y1, step):
        for x in range(x0, x1, step):
            t = (x - x0) / max(1, x1 - x0) if fade == "right" else (y - y0) / max(1, y1 - y0)
            r = maxr * (1 - t)
            if r > 0.4: d.ellipse([x - r, y - r, x + r, y + r], fill=color)

def light_trails(img, y, n=5, seed=1, length=900, x0=-50, color=HOT):
    rnd = random.Random(seed)
    lay = Image.new("RGBA", img.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(lay)
    for i in range(n):
        yy = y + rnd.randint(-14, 14)
        L = rnd.randint(int(length * 0.5), length)
        xs = x0 + rnd.randint(0, 200)
        w = rnd.choice([1, 2, 2, 3])
        for k in range(24):   # tapering streak
            a = int(230 * (1 - k / 24) ** 1.6)
            seg0 = xs + L * k / 24; seg1 = xs + L * (k + 1) / 24
            d.line([(seg0, yy), (seg1, yy)], fill=color + (a,), width=w)
    img.alpha_composite(glow(lay, 6, 1.6)); img.alpha_composite(lay)

def city(img, base_y, seed=3, color=(30, 18, 26), lights=True):
    rnd = random.Random(seed)
    d = ImageDraw.Draw(img, "RGBA")
    x = 0
    while x < img.size[0]:
        w = rnd.randint(28, 90); h = rnd.randint(40, 190)
        d.rectangle([x, base_y - h, x + w, base_y], fill=color + (255,))
        if rnd.random() < 0.25:   # antenna
            d.line([(x + w // 2, base_y - h), (x + w // 2, base_y - h - rnd.randint(12, 40))], fill=color + (255,), width=2)
        if lights:
            for wy in range(base_y - h + 8, base_y - 6, 9):
                for wx in range(x + 5, x + w - 4, 8):
                    if rnd.random() < 0.18:
                        c = rnd.choice([(255, 60, 60), (255, 200, 140), (120, 230, 255)])
                        d.rectangle([wx, wy, wx + 2, wy + 3], fill=c + (rnd.randint(60, 160),))
        x += w + rnd.randint(0, 6)

def hazard(img, box, color=RED, alpha=200, w=14):
    lay = Image.new("RGBA", img.size, (0, 0, 0, 0)); d = ImageDraw.Draw(lay)
    x0, y0, x1, y1 = box
    for x in range(x0 - (y1 - y0), x1, w * 2):
        d.polygon([(x, y1), (x + w, y1), (x + w + (y1 - y0), y0), (x + (y1 - y0), y0)], fill=color + (alpha,))
    mask = Image.new("L", img.size, 0); ImageDraw.Draw(mask).rectangle(box, fill=255)
    img.paste(lay, (0, 0), ImageChops.multiply(mask, lay.split()[3]))

def stencil(d, xy, text, size, color, anchor="la"):
    d.text(xy, text, font=lfont(size), fill=color, anchor=anchor)

def capsule_shape(d, box, left, right, outline=None):
    x0, y0, x1, y1 = box; r = (y1 - y0) / 2; mid = (x0 + x1) / 2
    d.rounded_rectangle(box, radius=r, fill=right)
    d.pieslice([x0, y0, x0 + 2 * r, y1], 90, 270, fill=left)
    d.rectangle([x0 + r, y0, mid, y1], fill=left)
    if outline: d.rounded_rectangle(box, radius=r, outline=outline, width=max(1, int(r / 8)))

# ---------------------------------------------------------------- backgrounds
def panel_frame(img, box, label=None, accent=RED):
    d = ImageDraw.Draw(img, "RGBA")
    x0, y0, x1, y1 = box
    d.rectangle(box, fill=(12, 8, 13, 150))
    d.rectangle(box, outline=(70, 26, 32, 255), width=2)
    c = 16   # corner brackets
    for (cx, cy, sx, sy) in [(x0, y0, 1, 1), (x1, y0, -1, 1), (x0, y1, 1, -1), (x1, y1, -1, -1)]:
        d.line([(cx, cy), (cx + c * sx, cy)], fill=accent + (255,), width=3)
        d.line([(cx, cy), (cx, cy + c * sy)], fill=accent + (255,), width=3)
    if label:
        f = jfont(13) if any(ord(ch) > 0x2E80 for ch in label) else lfont(13)
        tw = f.getlength(label) + 18
        d.rectangle([x0 + 22, y0 - 9, x0 + 22 + tw, y0 + 9], fill=accent + (255,))
        d.text((x0 + 31, y0), label, font=f, fill=BLACK + (255,), anchor="lm")

def base_bg(seed, kanji, big_letter=None):
    W, H = 1280, 628
    img = Image.new("RGBA", (W, H), BLACK + (255,))
    # deep red sky gradient at the bottom
    grad = Image.new("RGBA", (W, H), (0, 0, 0, 0)); gd = ImageDraw.Draw(grad)
    for y in range(H):
        t = max(0.0, (y - 300) / 328)
        gd.line([(0, y), (W, y)], fill=(90, 4, 14, int(150 * t ** 1.5)))
    img.alpha_composite(grad)
    # giant katakana watermark
    lay = Image.new("RGBA", (W, H), (0, 0, 0, 0)); d = ImageDraw.Draw(lay)
    d.text((W - 30, H // 2 + 10), kanji, font=jfont(250), fill=(200, 14, 28, 34), anchor="rm")
    img.alpha_composite(lay)
    if big_letter:
        lay = Image.new("RGBA", (W, H), (0, 0, 0, 0)); d = ImageDraw.Draw(lay)
        d.text((W - 40, 330), big_letter, font=lfont(380), fill=(255, 255, 255, 14), anchor="rm")
        img.alpha_composite(lay)
    dome = Image.new("RGBA", (W, H), (0, 0, 0, 0)); dd = ImageDraw.Draw(dome)
    dd.ellipse([W * 0.45, H * 0.35, W * 1.15, H * 1.6], fill=(255, 30, 40, 70))
    dd.ellipse([W * 0.62, H * 0.62, W * 0.98, H * 1.3], fill=(255, 235, 220, 40))
    img.alpha_composite(dome.filter(ImageFilter.GaussianBlur(60)))
    city(img, H, seed=seed, color=(26, 14, 22))
    light_trails(img, 120, n=4, seed=seed + 3, length=1400, color=(255, 40, 50))
    light_trails(img, 330, n=3, seed=seed + 5, length=1200, x0=200, color=(255, 220, 200))
    light_trails(img, H - 26, n=6, seed=seed + 9, length=1100)
    halftone(img, (0, 26, 300, 628), (255, 40, 50, 30), maxr=2.2, step=12)
    scanlines(img, 24)
    return img

def finish(img, kanji, seed):
    lay = Image.new("RGBA", img.size, (0, 0, 0, 0)); d = ImageDraw.Draw(lay)
    d.text((img.size[0] - 24, img.size[1] - 8), kanji, font=jfont(150), fill=(230, 20, 34, 46), anchor="rd")
    img.alpha_composite(lay)
    light_trails(img, 600, n=5, seed=seed + 11, length=1300)
    return img

def bg_matrix():
    img = base_bg(11, "カプセル")
    d = ImageDraw.Draw(img, "RGBA")
    # header strip
    d.rectangle([0, 0, 1280, 26], fill=(0, 0, 0, 200))
    hazard(img, (0, 0, 120, 26))
    stencil(d, (132, 13), "ECHOSCAPE // CAPSULE  ·  4-CHANNEL IMPULSE MORPHING UNIT  ·  ESP RESEARCH DIV. NEO-TKY 2026", 13, BONE + (220,), "lm")
    hazard(img, (1160, 0, 1280, 26))
    panel_frame(img, (22, 46, 498, 470), "MORPH FIELD  X/Y")
    panel_frame(img, (22, 488, 498, 618), "CORE")
    for s in range(4):
        y = 46 + s * 145
        panel_frame(img, (514, y, 1262, y + 128), "SLOT %s  //  %s" % (LET[s], ["壱", "弐", "参", "肆"][s]))
    return finish(img, "超能力", 11)

def bg_slot():
    img = base_bg(23, "衝撃波")
    d = ImageDraw.Draw(img, "RGBA")
    d.rectangle([0, 0, 1280, 26], fill=(0, 0, 0, 200))
    hazard(img, (1150, 0, 1280, 26))
    panel_frame(img, (14, 46, 296, 618), "SELECT")
    panel_frame(img, (310, 46, 1266, 330), "IMPULSE  WAVEFORM / ENVELOPE")
    panel_frame(img, (310, 344, 626, 618), "ENVELOPE")
    panel_frame(img, (636, 344, 952, 618), "SPACE")
    panel_frame(img, (962, 344, 1266, 618), "FILTER / OUT")
    return finish(img, "波形", 23)

def bg_tone():
    img = base_bg(37, "周波数")
    d = ImageDraw.Draw(img, "RGBA")
    d.rectangle([0, 0, 1280, 26], fill=(0, 0, 0, 200))
    hazard(img, (1150, 0, 1280, 26))
    panel_frame(img, (14, 46, 1266, 150), "IMPULSE")
    names = ["SHELVES", "PEAK / TILT", "FILTER / OUT", "TIME"]
    for c in range(4):
        x = 14 + c * 316
        panel_frame(img, (x, 166, x + 304, 618), names[c])
    return finish(img, "音色", 37)

def wave_grid():
    """Transparent grid that sits behind the waveform bars (960 x 270)."""
    W, H = 952, 270
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    for x in range(0, W, 40): d.line([(x, 0), (x, H)], fill=(255, 40, 50, 30))
    for y in range(0, H, 27): d.line([(0, y), (W, y)], fill=(255, 40, 50, 22))
    d.line([(0, H // 2), (W, H // 2)], fill=(255, 80, 80, 90), width=1)
    return img

# ---------------------------------------------------------------- XY field
def xy_field(size=400):
    S = size * SS
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    c = S / 2
    # shockwave: concentric rings brightening towards a white core
    for i in range(26, 0, -1):
        r = c * i / 26 * 1.05
        a = int(10 + 80 * (1 - i / 26) ** 2)
        col = (255, 245, 235, a) if i < 6 else (240, 30, 40, int(a * 0.8))
        d.ellipse([c - r, c - r, c + r, c + r], outline=col, width=SS * (2 if i % 4 == 0 else 1))
    core = Image.new("RGBA", (S, S), (0, 0, 0, 0)); cd = ImageDraw.Draw(core)
    cd.ellipse([c - S * 0.07, c - S * 0.07, c + S * 0.07, c + S * 0.07], fill=(255, 250, 245, 150))
    img.alpha_composite(core.filter(ImageFilter.GaussianBlur(S * 0.04)))
    # grid + crosshair
    for k in range(1, 8):
        p = S * k / 8
        d.line([(p, 0), (p, S)], fill=(255, 60, 70, 34), width=SS)
        d.line([(0, p), (S, p)], fill=(255, 60, 70, 34), width=SS)
    d.line([(c, 0), (c, S)], fill=(255, 90, 90, 90), width=SS)
    d.line([(0, c), (S, c)], fill=(255, 90, 90, 90), width=SS)
    d.rectangle([0, 0, S - 1, S - 1], outline=(222, 20, 30, 255), width=SS * 2)
    # corner capsules
    f = lfont(int(30 * SS))
    for (lx, ly, L) in [(0, 0, "A"), (1, 0, "B"), (0, 1, "C"), (1, 1, "D")]:
        x = 14 * SS if lx == 0 else S - 14 * SS - 46 * SS
        y = 14 * SS if ly == 0 else S - 14 * SS - 46 * SS
        d.ellipse([x, y, x + 46 * SS, y + 46 * SS], fill=(222, 20, 30, 235), outline=(255, 240, 230, 255), width=SS * 2)
        d.text((x + 23 * SS, y + 24 * SS), L, font=f, fill=(255, 245, 235, 255), anchor="mm")
    return img.resize((size, size), Image.LANCZOS)

def puck(size=58):
    S = size * SS
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    halo = Image.new("RGBA", (S, S), (0, 0, 0, 0)); hd = ImageDraw.Draw(halo)
    hd.ellipse([S * 0.12, S * 0.12, S * 0.88, S * 0.88], fill=(255, 40, 50, 200))
    img.alpha_composite(halo.filter(ImageFilter.GaussianBlur(S * 0.08)))
    # tilted capsule pill
    pill = Image.new("RGBA", (S, S), (0, 0, 0, 0)); pd = ImageDraw.Draw(pill)
    capsule_shape(pd, (S * 0.18, S * 0.36, S * 0.82, S * 0.64), (255, 245, 235, 255), (226, 20, 32, 255), outline=(20, 8, 10, 255))
    pill = pill.rotate(35, resample=Image.BICUBIC)
    img.alpha_composite(pill)
    d.ellipse([S * 0.47, S * 0.47, S * 0.53, S * 0.53], fill=(20, 8, 10, 255))
    return img.resize((size, size), Image.LANCZOS)

# ---------------------------------------------------------------- controls
def knob_strip(size, frames, bipolar):
    S = size * SS
    strip = Image.new("RGBA", (size, size * frames), (0, 0, 0, 0))
    start, end = 135, 405   # degrees (PIL: 0 = 3 o'clock, clockwise)
    for f in range(frames):
        t = f / (frames - 1)
        img = Image.new("RGBA", (S, S), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
        c = S / 2; R = S * 0.46
        # track
        d.arc([c - R, c - R, c + R, c + R], start, end, fill=(60, 22, 28, 255), width=int(S * 0.07))
        a_val = start + (end - start) * t
        if bipolar:
            a0, a1 = sorted([270, a_val])
        else:
            a0, a1 = start, a_val
        if a1 - a0 > 0.5:
            arc = Image.new("RGBA", (S, S), (0, 0, 0, 0)); ad = ImageDraw.Draw(arc)
            ad.arc([c - R, c - R, c + R, c + R], a0, a1, fill=HOT + (255,), width=int(S * 0.07))
            img.alpha_composite(arc.filter(ImageFilter.GaussianBlur(S * 0.03)))
            img.alpha_composite(arc)
        # body: black lacquer disc with a red rim
        r2 = S * 0.34
        d.ellipse([c - r2, c - r2, c + r2, c + r2], fill=(22, 16, 20, 255), outline=(150, 14, 24, 255), width=int(S * 0.02))
        r3 = S * 0.26
        d.ellipse([c - r3, c - r3, c + r3, c + r3], fill=(34, 26, 30, 255))
        # pointer
        ang = math.radians(a_val)
        d.line([(c + math.cos(ang) * S * 0.08, c + math.sin(ang) * S * 0.08),
                (c + math.cos(ang) * S * 0.31, c + math.sin(ang) * S * 0.31)], fill=BONE + (255,), width=int(S * 0.045))
        strip.paste(img.resize((size, size), Image.LANCZOS), (0, f * size))
    return strip

def bar_strip(w, h, frames, bright=True):
    """Symmetric waveform bar, frame k = height k/(frames-1)."""
    strip = Image.new("RGBA", (w, h * frames), (0, 0, 0, 0))
    for f in range(frames):
        t = f / (frames - 1)
        img = Image.new("RGBA", (w, h), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
        half = (h / 2 - 2) * t
        if half >= 1:
            core = Image.new("RGBA", (w, h), (0, 0, 0, 0)); cd = ImageDraw.Draw(core)
            for yy in range(int(h / 2 - half), int(h / 2 + half) + 1):
                k = abs(yy - h / 2) / max(1.0, half)          # 0 centre .. 1 tip
                col = (255, int(240 - 180 * k), int(230 - 200 * k)) if bright else (255, int(80 - 40 * k), int(80 - 40 * k))
                cd.line([(w * 0.16, yy), (w * 0.84, yy)], fill=col + (255,))
            img.alpha_composite(core.filter(ImageFilter.GaussianBlur(max(1, w * 0.12))))
            img.alpha_composite(core)
        strip.paste(img, (0, f * h))
    return strip

def marker(w, h, color, label, top):
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    cx = w // 2
    lay = Image.new("RGBA", (w, h), (0, 0, 0, 0)); ld = ImageDraw.Draw(lay)
    ld.line([(cx, 0), (cx, h)], fill=color + (255,), width=3)
    img.alpha_composite(glow(lay, 3, 1.5)); img.alpha_composite(lay)
    fy = 2 if top else h - 24
    d.polygon([(cx, fy), (cx + 22, fy), (cx + 22, fy + 22), (cx, fy + 22)], fill=color + (255,))
    d.text((cx + 11, fy + 11), label, font=lfont(15), fill=BLACK + (255,), anchor="mm")
    return img

def toggle(on, w=110, h=40):
    S = SS
    img = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    box = (2 * S, 2 * S, (w - 2) * S, (h - 2) * S)
    if on:
        capsule_shape(d, box, BONE + (255,), RED + (255,), outline=(255, 255, 255, 255))
        d.text((w * S * 0.27, h * S / 2), "ON", font=lfont(15 * S), fill=RED + (255,), anchor="mm")
        d.text((w * S * 0.73, h * S / 2), "ESP", font=lfont(13 * S), fill=BONE + (255,), anchor="mm")
    else:
        capsule_shape(d, box, (50, 44, 46, 255), (40, 16, 20, 255), outline=(90, 40, 46, 255))
        d.text((w * S * 0.27, h * S / 2), "OFF", font=lfont(14 * S), fill=GREY + (255,), anchor="mm")
        d.text((w * S * 0.73, h * S / 2), "ESP", font=lfont(13 * S), fill=(110, 50, 56, 255), anchor="mm")
    return img.resize((w, h), Image.LANCZOS)

def pill_label(letter, w=150, h=46):
    S = SS
    img = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
    capsule_shape(d, (2 * S, 2 * S, (w - 2) * S, (h - 2) * S), BONE + (255,), RED + (255,), outline=(10, 6, 8, 255))
    d.text((w * S * 0.27, h * S / 2 + S), letter, font=lfont(28 * S), fill=RED + (255,), anchor="mm")
    d.text((w * S * 0.72, h * S / 2 + S), "SLOT", font=lfont(15 * S), fill=BONE + (255,), anchor="mm")
    return img.resize((w, h), Image.LANCZOS)

def anim_logo(frames=12, w=330, h=60):
    """Glitching katakana logo, animated (frames cycle on their own)."""
    strip = Image.new("RGBA", (w, h * frames), (0, 0, 0, 0))
    rnd = random.Random(5)
    for f in range(frames):
        img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        txt = Image.new("RGBA", (w, h), (0, 0, 0, 0)); td = ImageDraw.Draw(txt)
        td.text((4, h // 2), "カプセル", font=jfont(42), fill=RED + (255,), anchor="lm")
        td.text((196, h // 2 - 9), "CAPSULE", font=lfont(22), fill=BONE + (255,), anchor="lm")
        td.text((198, h // 2 + 14), "IR MORPH", font=lfont(12), fill=(255, 90, 90, 255), anchor="lm")
        img.alpha_composite(glow(txt, 5, 1.2))
        glitch = f in (2, 3, 7, 10)
        if glitch:   # slice offsets + chromatic split
            out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
            y = 0
            while y < h:
                hh = rnd.randint(3, 12); dx = rnd.randint(-12, 12)
                out.paste(txt.crop((0, y, w, min(h, y + hh))), (dx, y))
                y += hh
            cyan = Image.new("RGBA", (w, h), CYAN + (0,)); cyan.putalpha(out.split()[3].point(lambda v: v // 3))
            img.alpha_composite(cyan, (3, 0)); img.alpha_composite(out)
        else:
            img.alpha_composite(txt)
        strip.paste(img, (0, f * h))
    return strip

def anim_radar(frames=16, size=84):
    strip = Image.new("RGBA", (size, size * frames), (0, 0, 0, 0))
    for f in range(frames):
        S = size * SS
        img = Image.new("RGBA", (S, S), (0, 0, 0, 0)); d = ImageDraw.Draw(img)
        c = S / 2
        for r in (0.46, 0.32, 0.18):
            d.ellipse([c - S * r, c - S * r, c + S * r, c + S * r], outline=(255, 50, 60, 120), width=SS)
        a = f / frames * 360
        sweep = Image.new("RGBA", (S, S), (0, 0, 0, 0)); sd = ImageDraw.Draw(sweep)
        for k in range(30):
            sd.pieslice([c - S * 0.46, c - S * 0.46, c + S * 0.46, c + S * 0.46], a - k * 2 - 2, a - k * 2, fill=(255, 40, 50, int(180 * (1 - k / 30))))
        img.alpha_composite(sweep)
        rr = S * 0.05 * (1 + 0.5 * math.sin(f / frames * 2 * math.pi))
        d.ellipse([c - rr, c - rr, c + rr, c + rr], fill=BONE + (255,))
        strip.paste(img.resize((size, size), Image.LANCZOS), (0, f * size))
    return strip

# ---------------------------------------------------------------- JSON with ordered/duplicate keys
class O:
    """Ordered object that may contain duplicate keys (needed by the overlay widgets)."""
    def __init__(self, *pairs): self.pairs = list(pairs)

def dumps(v, ind=0):
    sp_ = "  " * ind
    if isinstance(v, O):
        if not v.pairs: return "{}"
        inner = ",\n".join("%s  %s: %s" % (sp_, json.dumps(k), dumps(x, ind + 1)) for k, x in v.pairs)
        return "{\n%s\n%s}" % (inner, sp_)
    if isinstance(v, list):
        if not v: return "[]"
        if all(not isinstance(x, (O, list)) for x in v): return "[" + ", ".join(dumps(x) for x in v) + "]"
        return "[\n" + ",\n".join(sp_ + "  " + dumps(x, ind + 1) for x in v) + "\n" + sp_ + "]"
    if isinstance(v, float): return repr(v)
    return json.dumps(v)

def bg_data(colour="0", image=""):
    return O(("version", 1), ("focussed", O(("version", 1), ("colour", colour), ("image", image))),
             ("unfocussed", O(("version", 1), ("colour", colour), ("image", image))))

def bounds(rect, focus="No", show="Show", when="Always", inval=None):
    pairs = [("version", 2 if inval else 1), ("acceptsHWFocus", focus), ("showWhenDataModelInvalid", show),
             ("whenVisible", when), ("boundsType", "Absolute"), ("bounds", rect)]
    if inval: pairs.append(("additionalInvalidatingHandles", inval))
    return O(*pairs)

def entry(name, typ, data, rect, remap=None, focus="No", show="Show", when="Always", inval=None):
    return O(("version", 2),
             ("componentData", O(("version", 1), ("name", name), ("type", typ), ("data", data))),
             ("handle remapping", O(("version", 1), ("map", [O(("key", k), ("value", v)) for k, v in (remap or [])]))),
             ("bounds", bounds(rect, focus, show, when, inval)))

def comp(children, actions=None, bg=None, ignore=False, version=2):
    return O(("version", version), ("actions", actions or []), ("backgroundData", bg or bg_data()),
             ("ignoreMousePresses", ignore), ("disableCoarseDataWheel", False), ("componentsData", children))

def action(on, handler, handle="Data", extra=""):
    return O(("version", 1), ("onAction", on), ("handler", handler), ("handleName", handle), ("additionalData", extra))

def tstyle(size, colour, just="left verticallyCentred", font="Nexa", style="Bold", case="Original"):
    return O(("version", 1), ("font", O(("version", 1), ("name", font), ("style", style), ("height", float(size)))),
             ("colour", colour), ("justification", just), ("case", case))

def label(kind, size, colour, just="left verticallyCentred", text=None, handle="Data", font="Nexa", style="Bold", case="Original"):
    pairs = [("version", 1), ("textStyle", tstyle(size, colour, just, font, style, case)), ("type", kind), ("handleName", handle)]
    if kind == "Text": pairs.append(("text", text))
    return O(*pairs)

def image(img):
    return O(("version", 2), ("imageType", "Regular"), ("colour", "0"), ("image", img))

def film(img, frames, handle, animated=False):
    p = [("version", 2), ("imageType", "FilmStrip"), ("colour", "0"), ("image", img), ("numFrames", frames), ("handleName", handle)]
    if animated: p.append(("animated", True))
    return O(*p)

FOCUS = O(("version", 1), ("backgroundColour", "1aff2a36"), ("outlineColour", hexc(HOT)), ("backgroundInset", 2.0), ("outlineThickness", 2.0))
STD_ACTIONS = lambda overlay: [action("Mouse Down", "Q-Link"), action("Double Click", "Show Overlay", "Data", overlay),
                               action("Enter Pressed", "Show Overlay", "Data", overlay)]

# ---------------------------------------------------------------- reusable slot components
def knob_comp(strip, frames, ksize, w, h, name_size, value_size, overlay="knob overlay"):
    ky = (h - ksize) // 2
    kids = [
        entry("focus", "Focus", FOCUS, "0 0 %d %d" % (w, h), when="WhenFocussed"),
        entry("knob", "Knob", O(("version", 4), ("knobType", "FilmStrip"), ("filmStrip", strip), ("numFrames", frames),
                                ("invert", False), ("dragOrientation", "Vertical"), ("handleName", "Data")),
              "6 %d %d %d" % (ky, ksize, ksize)),
        entry("name", "Label", label("Name", name_size, hexc(BONE, 200), case="Upper Case", style="Bold"),
              "%d %d %d %d" % (ksize + 14, h // 2 - name_size - 4, w - ksize - 18, name_size + 4)),
        entry("value", "Label", label("Value", value_size, hexc(HOT), font="Titillium Web", style="SemiBold"),
              "%d %d %d %d" % (ksize + 14, h // 2, w - ksize - 18, value_size + 6)),
    ]
    return comp(kids, STD_ACTIONS(overlay))

def browse_comp(w, h, overlay):
    """Text 'knob': drag up/down on the name to browse; shows the value big."""
    kids = [
        entry("focus", "Focus", FOCUS, "0 0 %d %d" % (w, h), when="WhenFocussed"),
        entry("name", "Label", label("Name", 14, hexc(RED), case="Upper Case"), "12 6 %d 18" % (w - 24)),
        entry("val", "Knob", O(("version", 4), ("knobType", "ValueSlider"),
                               ("textStyle", tstyle(22, hexc(BONE), "left verticallyCentred", "Titillium Web", "SemiBold")),
                               ("dragOrientation", "Vertical"), ("handleName", "Data")), "12 26 %d %d" % (w - 24, h - 32)),
    ]
    return comp(kids, STD_ACTIONS(overlay))

def overlay_knob():
    data = O(("version", 2), ("version", 1),
             ("actions", [O(("version", 1), ("onAction", "Focus Lost"), ("handler", "Focus Lost"), ("handleName", "Focus Lost"), ("additionalData", ""))]),
             ("overlayType", "Knob With Header"), ("scaleType", "Linear"), ("polarityType", "Unipolar"),
             ("showMinusSign", True), ("handleName", "Data"))
    return comp([entry("overlay", "KnobOverlay", data, "0 0 1280 800", focus="Yes")], ignore=True)

def overlay_menu():
    data = O(("version", 1), ("version", 1),
             ("actions", [O(("version", 1), ("onAction", "Focus Lost"), ("handler", "Focus Lost"), ("handleName", "Focus Lost"), ("additionalData", ""))]),
             ("withNumbers", False), ("handleName", "Data"))
    return comp([entry("overlay", "MenuOverlay", data, "0 0 1280 800", focus="Yes")], ignore=True)

def P(i): return "Parameter %d" % i

def slot_ref(name, comp_name, rect, param):
    return entry(name, comp_name, O(("version", 1), ("handleName", "Data")), rect, remap=[("Data", P(param))], focus="Yes", show="Hide")

# ---------------------------------------------------------------- pages
def matrix_page():
    kids = [entry("bg", "Image", image("bg_matrix.png"), "0 0 1280 628")]
    kids.append(entry("logo", "Image", film("anim_logo.png", 12, "Invalid", animated=True), "124 492 250 46"))
    # XY field
    kids.append(entry("field", "Image", image("xy_field.png"), "60 62 400 400"))
    kids.append(entry("xy", "XYPad", O(("version", 1), ("xPositionHandle", P(G_X)), ("yPositionHandle", P(G_Y)), ("image", "puck.png")),
                      "60 62 400 400", focus="Yes"))
    kids.append(entry("radar", "Image", film("anim_radar.png", 16, "Invalid", animated=True), "34 500 84 84"))
    # core knobs (X, Y, Mix, Master) and width
    for i, (prm, x) in enumerate([(G_X, 30), (G_Y, 148), (G_MIX, 266), (G_MASTER, 384)]):
        kids.append(slot_ref("core%d" % i, "knobTiny", "%d 548 112 64" % x, prm))
    kids.append(slot_ref("width", "knobTiny", "384 486 112 60", G_WIDTH))
    # slot rows
    for s in range(4):
        y = 46 + s * 145
        kids.append(entry("pill%d" % s, "Image", image("pill_%s.png" % LET[s]), "530 %d 150 46" % (y + 10)))
        kids.append(slot_ref("lvl%d" % s, "knobRow", "526 %d 170 56" % (y + 66), sp(s, "level")))
        kids.append(entry("irname%d" % s, "Label", label("Value", 22, hexc(BONE), handle=P(sp(s, "ir")), font="Titillium Web", style="SemiBold"),
                          "712 %d 300 30" % (y + 14)))
        kids.append(entry("type%d" % s, "Label", label("Value", 14, hexc(RED), handle=P(sp(s, "type")), case="Upper Case"),
                          "712 %d 300 18" % (y + 44)))
        for b in range(BINS):
            kids.append(entry("mb%d_%d" % (s, b), "Image", film("minibar.png", 16, P(bp(s, b))), "%d %d 12 56" % (712 + b * 12, y + 64)))
        kids.append(slot_ref("irsel%d" % s, "browseRow", "706 %d 304 120" % (y + 4), sp(s, "ir")))
        kids.append(slot_ref("dec%d" % s, "knobRow", "1024 %d 230 56" % (y + 14), sp(s, "decay")))
        kids.append(entry("on%d" % s, "Button", O(("version", 2), ("onImage", "on_on.png"), ("offImage", "on_off.png"), ("buttonId", 1),
                                                   ("numButtonsInGroup", 1), ("handleName", P(sp(s, "on"))), ("gestureBehaviour", "Instant")),
                          "1034 %d 110 40" % (y + 78), focus="Yes"))
    return comp(kids, bg=bg_data(hexc(BLACK)))

def slot_page(s):
    kids = [entry("bg", "Image", image("bg_slot.png"), "0 0 1280 628")]
    d = kids.append
    d(entry("pill", "Image", image("pill_%s.png" % LET[s]), "16 0 150 26"))
    d(entry("hdr", "Label", label("Value", 18, hexc(BONE), handle=P(sp(s, "ir")), font="Titillium Web", style="SemiBold"), "180 0 760 26"))
    d(entry("on", "Button", O(("version", 2), ("onImage", "on_on.png"), ("offImage", "on_off.png"), ("buttonId", 1),
                               ("numButtonsInGroup", 1), ("handleName", P(sp(s, "on"))), ("gestureBehaviour", "Instant")), "1030 0 110 40", focus="Yes"))
    # browser column (Q-Link group 1: Cat, Type, Pack, IR)
    for i, key in enumerate(["cat", "type", "pack", "ir"]):
        d(slot_ref(key, "browseCat" if key == "cat" else "browse", "22 %d 268 130" % (60 + i * 138), sp(s, key)))
    # waveform display
    d(entry("grid", "Image", image("wave_grid.png"), "312 56 952 270"))
    for b in range(BINS):
        d(entry("bar%d" % b, "Image", film("bar.png", 32, P(bp(s, b))), "%d 60 39 262" % (316 + b * 39)))
    # draggable attack / decay-point markers (upper half moves Attack, lower half Decay Pt)
    for key, img, y in [("attack", "marker_att.png", 58), ("decaypt", "marker_dec.png", 192)]:
        d(entry("mk_" + key, "Slider", O(("version", 4), ("sliderType", "TrackAndThumb"), ("direction", "Horizontal"),
                                          ("thumbImage", img), ("thumbTrackVisible", False), ("revealedImage", ""),
                                          ("revealType", "Normal"), ("handleName", P(sp(s, key)))),
                "316 %d 936 134" % y, focus="Yes"))
    # three knob columns (Q-Link groups 2-4)
    cols = [["attack", "decaypt", "length", "decay"], ["pitch", "predelay", "preverb", "tone"], ["hp", "lp", "level", "pan"]]
    xs = [318, 644, 970]
    bip = {"pitch", "tone", "pan"}
    for c, keys in enumerate(cols):
        for r, key in enumerate(keys):
            d(slot_ref(key, "knobSmallBi" if key in bip else "knobSmall", "%d %d %d 64" % (xs[c], 358 + r * 64, 290 if c < 2 else 288), sp(s, key)))
    return comp(kids, bg=bg_data(hexc(BLACK)))

def tone_page(s):
    kids = [entry("bg", "Image", image("bg_tone.png"), "0 0 1280 628")]
    d = kids.append
    d(entry("pill", "Image", image("pill_%s.png" % LET[s]), "16 0 150 26"))
    d(entry("hdr", "Label", label("Value", 18, hexc(BONE), handle=P(sp(s, "ir")), font="Titillium Web", style="SemiBold"), "180 0 760 26"))
    for b in range(BINS):
        d(entry("bar%d" % b, "Image", film("barwide.png", 16, P(bp(s, b))), "%d 58 50 86" % (40 + b * 50)))
    cols = [["lsgain", "lsfreq", "hsgain", "hsfreq"], ["eqgain", "eqfreq", "eqq", "tone"],
            ["hp", "lp", "level", "pan"], ["pitch", "predelay", "preverb", "decay"]]
    bip = {"lsgain", "hsgain", "eqgain", "tone", "pan", "pitch"}
    for c, keys in enumerate(cols):
        for r, key in enumerate(keys):
            d(slot_ref(key, "knobBigBi" if key in bip else "knobBig", "%d %d 296 108" % (18 + c * 316, 180 + r * 108), sp(s, key)))
    return comp(kids, bg=bg_data(hexc(BLACK)))

# ---------------------------------------------------------------- Q-Links
def qmap(cols):
    """cols: 4 lists of 4 params, each list = one physical knob column top->bottom."""
    q = {}
    for c in range(4):
        for r in range(4):
            q["Q-Link %d" % (13 + c - 4 * r)] = cols[c][r]
    return O(*[("Q-Link %d" % n, q["Q-Link %d" % n]) for n in range(1, 17)])

def main():
    # ---- artwork
    save(bg_matrix().convert("RGB"), "bg_matrix.png")
    save(bg_slot().convert("RGB"), "bg_slot.png")
    save(bg_tone().convert("RGB"), "bg_tone.png")
    save(wave_grid(), "wave_grid.png")
    save(xy_field(), "xy_field.png")
    save(puck(), "puck.png")
    for name, size, bip in [("knob_big", 88, False), ("knob_big_bi", 88, True), ("knob_small", 52, False),
                            ("knob_small_bi", 52, True), ("knob_tiny", 44, False)]:
        save(knob_strip(size, 64, bip), name + ".png")
    save(bar_strip(39, 262, 32), "bar.png")
    save(bar_strip(50, 86, 16), "barwide.png")
    save(bar_strip(12, 56, 16, bright=False), "minibar.png")
    save(marker(40, 134, HOT, "A", True), "marker_att.png")
    save(marker(40, 134, BONE, "D", False), "marker_dec.png")
    save(toggle(True), "on_on.png"); save(toggle(False), "on_off.png")
    for L in LET: save(pill_label(L), "pill_%s.png" % L)
    save(anim_logo(), "anim_logo.png")
    save(anim_radar(), "anim_radar.png")

    # ---- components
    defs = [
        ("knob overlay", overlay_knob()),
        ("menu overlay", overlay_menu()),
        ("knobBig", knob_comp("knob_big.png", 64, 88, 296, 108, 15, 22)),
        ("knobBigBi", knob_comp("knob_big_bi.png", 64, 88, 296, 108, 15, 22)),
        ("knobSmall", knob_comp("knob_small.png", 64, 52, 290, 64, 13, 18)),
        ("knobSmallBi", knob_comp("knob_small_bi.png", 64, 52, 290, 64, 13, 18)),
        ("knobRow", knob_comp("knob_small.png", 64, 52, 230, 56, 12, 17)),
        ("knobTiny", knob_comp("knob_tiny.png", 64, 44, 112, 64, 10, 14)),
        ("browse", browse_comp(268, 130, "knob overlay")),
        ("browseCat", browse_comp(268, 130, "menu overlay")),
        ("browseRow", comp([entry("focus", "Focus", FOCUS, "0 0 304 120", when="WhenFocussed")], STD_ACTIONS("knob overlay"))),
    ]

    tabs = [O(("version", 1), ("tabName", "MATRIX"), ("fnKeyIndex", 0), ("fnKeySubIndex", 0),
              ("componentDefinition", matrix_page()),
              ("qlinkBoundsData", ["14 38 492 586", "518 104 186 507", "702 38 314 576", "1016 38 252 576"]))]
    for s in range(4):
        tabs.append(O(("version", 1), ("tabName", "SLOT " + LET[s]), ("fnKeyIndex", s + 1), ("fnKeySubIndex", 0),
                      ("componentDefinition", slot_page(s)),
                      ("qlinkBoundsData", ["14 50 282 566", "310 348 316 268", "636 348 316 268", "962 348 304 268"])))
        tabs.append(O(("version", 1), ("tabName", LET[s] + " TONE"), ("fnKeyIndex", s + 1), ("fnKeySubIndex", 1),
                      ("componentDefinition", tone_page(s)),
                      ("qlinkBoundsData", ["14 170 304 446", "330 170 304 446", "646 170 304 446", "962 170 304 446"])))

    repl = [O(("key", P(sp(s, "cat"))), ("value", CATS)) for s in range(4)]
    repl += [O(("key", P(sp(s, "on"))), ("value", ["Off", "On"])) for s in range(4)]

    tui = O(("pageData", O(("version", 1),
        ("componentDefinitions", O(("version", 2), ("importFiles", []),
                                   ("localComponentDefinitions", [O(("key", k), ("value", v)) for k, v in defs]))),
        ("replacementStrings", repl),
        ("info", O(("version", 1), ("type", "CompleteDescription"))),
        ("tabs", tabs))))
    with open(os.path.join(OUT, "TUI.json"), "w") as f: f.write(dumps(tui) + "\n")

    # ---- Q-Links (bank direction Column: each group of four = one knob column)
    maps = [O(("Tab", 1), ("SubTab", 1), ("Bank Direction", "Column"),
              ("Q-Links", qmap([[G_X, G_Y, G_MIX, G_MASTER],
                                [sp(s, "level") for s in range(4)],
                                [sp(s, "ir") for s in range(4)],
                                [sp(s, "decay") for s in range(4)]])))]
    for s in range(4):
        maps.append(O(("Tab", s + 2), ("SubTab", 1), ("Bank Direction", "Column"),
                      ("Q-Links", qmap([[sp(s, k) for k in ["cat", "type", "pack", "ir"]],
                                        [sp(s, k) for k in ["attack", "decaypt", "length", "decay"]],
                                        [sp(s, k) for k in ["pitch", "predelay", "preverb", "tone"]],
                                        [sp(s, k) for k in ["hp", "lp", "level", "pan"]]]))))
        maps.append(O(("Tab", s + 2), ("SubTab", 2), ("Bank Direction", "Column"),
                      ("Q-Links", qmap([[sp(s, k) for k in ["lsgain", "lsfreq", "hsgain", "hsfreq"]],
                                        [sp(s, k) for k in ["eqgain", "eqfreq", "eqq", "tone"]],
                                        [sp(s, k) for k in ["hp", "lp", "level", "pan"]],
                                        [sp(s, k) for k in ["pitch", "predelay", "preverb", "decay"]]]))))
    prog = [G_X, G_Y, G_MIX, G_MASTER] + [sp(s, "level") for s in range(4)] + [sp(s, "ir") for s in range(4)] + [sp(s, "decay") for s in range(4)]
    ql = O(("version", 4), ("info", O(("version", 1), ("type", "CompleteDescription"))),
           ("Screen Mode Q-Links", O(("version", 4), ("map", maps))),
           ("Program Mode Q-Links", O(*[("Q-Link %d" % (n + 1), prog[n]) for n in range(16)])))
    with open(os.path.join(OUT, "Q-Links.json"), "w") as f: f.write(dumps(ql) + "\n")
    print("skin written to", os.path.normpath(OUT))

if __name__ == "__main__":
    main()
