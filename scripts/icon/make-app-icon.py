"""Veyra app icon: bright orange->pink rounded square with a white play triangle."""
import sys
from PIL import Image, ImageDraw, ImageFilter

def lerp(a, b, t): return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(len(a)))

def render(size):
    S = 1024                      # supersampled canvas
    small = size <= 24
    margin = int(S * (0.03 if small else 0.06))
    radius = int(S * (0.20 if small else 0.22))
    # diagonal gradient: warm orange (top-left) -> hot pink (bottom-right)
    top, bottom = (255, 150, 40), (255, 46, 120)
    grad = Image.new("RGBA", (S, S))
    px = grad.load()
    for y in range(S):
        for x in range(S):
            px[x, y] = lerp(top, bottom, (x + y) / (2 * S - 2)) + (255,)
    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle([margin, margin, S - margin, S - margin], radius, fill=255)
    icon = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    icon.paste(grad, (0, 0), mask)
    if not small:
        # soft top highlight for depth
        hl = Image.new("L", (S, S), 0)
        ImageDraw.Draw(hl).ellipse([-S * 0.2, -S * 0.75, S * 1.2, S * 0.42], fill=60)
        hl = hl.filter(ImageFilter.GaussianBlur(S * 0.04))
        hl = Image.composite(hl, Image.new("L", (S, S), 0), mask)
        icon = Image.alpha_composite(icon, Image.merge("RGBA", (Image.new("L", (S, S), 255),) * 3 + (hl,)))
    # play triangle, optically centred (shifted right a little)
    scale = 0.60 if small else 0.50
    h = S * scale
    w = h * 0.92
    cx, cy = S / 2 + w * 0.08, S / 2
    tri = [(cx - w / 2, cy - h / 2), (cx - w / 2, cy + h / 2), (cx + w / 2, cy)]
    if not small:
        shadow = Image.new("L", (S, S), 0)
        ImageDraw.Draw(shadow).polygon([(x, y + S * 0.02) for x, y in tri], fill=110)
        shadow = shadow.filter(ImageFilter.GaussianBlur(S * 0.025))
        shadow = Image.composite(shadow, Image.new("L", (S, S), 0), mask)
        icon = Image.alpha_composite(icon, Image.merge("RGBA", (Image.new("L", (S, S), 120), Image.new("L", (S, S), 20), Image.new("L", (S, S), 40), shadow)))
    layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(layer).polygon(tri, fill=(255, 255, 255, 255))
    # round the triangle corners a touch
    a = layer.getchannel("A").filter(ImageFilter.GaussianBlur(S * 0.012)).point(lambda v: 255 if v > 128 else 0)
    layer.putalpha(a)
    icon = Image.alpha_composite(icon, layer)
    return icon.resize((size, size), Image.Resampling.LANCZOS)

sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
frames = [render(s) for s in sizes]
out = sys.argv[1]
frames[-1].save(out, format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[:-1])
if len(sys.argv) > 2:
    frames[-1].save(sys.argv[2])
    # preview sheet on light and dark backgrounds
    show = [256, 128, 64, 48, 32, 24, 16]
    width = sum(show) + 10 * (len(show) + 1)
    sheet = Image.new("RGBA", (width, 2 * 276), (240, 240, 240, 255))
    ImageDraw.Draw(sheet).rectangle([0, 276, width, 552], fill=(32, 32, 32, 255))
    for row in (0, 276):
        x = 10
        for s in show:
            sheet.alpha_composite(frames[sizes.index(s)], (x, row + 10)); x += s + 10
    sheet.save(sys.argv[3])
print("ok")
