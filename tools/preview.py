"""Rough mock-up of Capsule's pages (not pixel-exact: the MPC draws text and widgets itself)."""
import os, sys, random
sys.path.insert(0, os.path.dirname(__file__))
import make_skin as M
from PIL import Image, ImageDraw, ImageFont
SK = M.OUT
def get(o, k):
    for kk, v in o.pairs:
        if kk == k: return v
FAKE = {"Value": "Capsule Plate", "Name": "PARAM"}
def draw_comp(img, comp, ox, oy, defs, param=None, rnd=random.Random(1)):
    for e in get(comp, "componentsData"):
        cd = get(e, "componentData"); typ = get(cd, "type"); data = get(cd, "data")
        x, y, w, h = [float(v) for v in get(get(e, "bounds"), "bounds").split()]
        X, Y = int(ox + x), int(oy + y)
        remap = get(e, "handle remapping"); mp = get(remap, "map")
        prm = get(mp[0], "value") if mp else param
        if get(get(e, "bounds"), "whenVisible") == "WhenFocussed": continue
        if typ in defs: draw_comp(img, defs[typ], X, Y, defs, prm); continue
        d = ImageDraw.Draw(img)
        if typ == "Image":
            im = Image.open(os.path.join(SK, get(data, "image"))).convert("RGBA")
            if get(data, "imageType") == "FilmStrip":
                n = get(data, "numFrames"); fh = im.size[1] // n
                k = rnd.randint(n // 3, n - 1) if "Parameter" in str(get(data, "handleName")) else 0
                im = im.crop((0, k * fh, im.size[0], (k + 1) * fh))
            img.alpha_composite(im.resize((int(w), int(h))), (X, Y))
        elif typ == "XYPad":
            im = Image.open(os.path.join(SK, get(data, "image"))).convert("RGBA")
            img.alpha_composite(im, (int(X + w * 0.62 - im.size[0] / 2), int(Y + h * 0.4 - im.size[1] / 2)))
        elif typ == "Knob" and get(data, "knobType") == "FilmStrip":
            im = Image.open(os.path.join(SK, get(data, "filmStrip"))).convert("RGBA"); n = get(data, "numFrames"); fh = im.size[1] // n
            k = rnd.randint(10, n - 5); img.alpha_composite(im.crop((0, k * fh, im.size[0], (k + 1) * fh)), (X, Y))
        elif typ == "Knob":
            ts = get(data, "textStyle"); f = get(ts, "font")
            d.text((X, Y + h / 2), "Capsule Plate", font=M.lfont(int(get(f, "height") * 0.8)), fill="#" + get(ts, "colour")[2:], anchor="lm")
        elif typ == "Label":
            ts = get(data, "textStyle"); f = get(ts, "font"); kind = get(data, "type")
            txt = get(data, "text") if kind == "Text" else ("A DECAY" if kind == "Name" else "112 %")
            col = get(ts, "colour"); a = int(col[:2], 16)
            if a < 40: continue
            d.text((X, Y + h / 2), txt, font=M.lfont(max(8, int(get(f, "height") * 0.8))), fill=(int(col[2:4], 16), int(col[4:6], 16), int(col[6:], 16), a), anchor="lm")
        elif typ == "Button":
            im = Image.open(os.path.join(SK, get(data, "onImage"))).convert("RGBA"); img.alpha_composite(im, (X, Y))
        elif typ == "Slider":
            im = Image.open(os.path.join(SK, get(data, "thumbImage"))).convert("RGBA")
            img.alpha_composite(im, (int(X + w * (0.1 if "att" in get(data, "thumbImage") else 0.75)), Y))
def main():
    defs = {}
    M.main()
    import json
    # rebuild structures (same as main) for preview
    defs_list = [("knobBig", M.knob_comp("knob_big.png", 64, 88, 296, 108, 15, 22)), ("knobBigBi", M.knob_comp("knob_big_bi.png", 64, 88, 296, 108, 15, 22)),
        ("knobSmall", M.knob_comp("knob_small.png", 64, 52, 290, 64, 13, 18)), ("knobSmallBi", M.knob_comp("knob_small_bi.png", 64, 52, 290, 64, 13, 18)),
        ("knobRow", M.knob_comp("knob_small.png", 64, 52, 230, 56, 12, 17)), ("knobTiny", M.knob_comp("knob_tiny.png", 64, 44, 112, 64, 10, 14)),
        ("browse", M.browse_comp(268, 130, "knob overlay")), ("browseCat", M.browse_comp(268, 130, "menu overlay")),
        ("browseRow", M.comp([]))]
    defs = dict(defs_list)
    for name, page in [("matrix", M.matrix_page()), ("slot", M.slot_page(0)), ("tone", M.tone_page(0))]:
        img = Image.new("RGBA", (1280, 628 + 110), (0, 0, 0, 255))
        sub = Image.new("RGBA", (1280, 628), (0, 0, 0, 255))
        draw_comp(sub, page, 0, 0, defs)
        img.alpha_composite(sub, (0, 110))
        d = ImageDraw.Draw(img); d.text((20, 55), "[MPC header area]  Capsule - " + name, font=M.lfont(20), fill=(140, 140, 140))
        img.convert("RGB").save("/tmp/preview_%s.png" % name)
main()
