"""Makes the installer art from YOUR OWN screenshots of Pumpkin Days.

The output (installer/art/) is game artwork, so it is listed in .gitignore and must
never be committed or uploaded. Without it the installer still builds and draws its
own plain wood + title instead.

Usage (Windows cmd):
  python installer\\tools\\make_art.py <pause_menu.png> <logo.png> <taskbar_icon.png>
    pause_menu.png   full-screen screenshot of the pause menu (wood background, panel in the middle)
    logo.png         screenshot of the Pumpkin Days title logo
    taskbar_icon.png small screenshot of the game's taskbar icon (24x24 icon inside, dark margin)
"""
import colorsys
import os
import sys

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.normpath(os.path.join(HERE, "..", "art"))


def make_wood(src):
    im = Image.open(src).convert("RGB")
    # The left 780 px of a 1920 px screenshot are plain wood (the panel starts at ~800).
    w = min(780, im.width * 780 // 1920)
    left = im.crop((0, 0, w, im.height))
    wide = Image.new("RGB", (w * 2, im.height))
    wide.paste(left, (0, 0))
    wide.paste(left.transpose(Image.Transpose.FLIP_LEFT_RIGHT), (w, 0))  # mirrored = no seam
    wide.save(os.path.join(OUT, "wood.jpg"), quality=90)


def make_logo(src):
    Image.open(src).convert("RGB").save(os.path.join(OUT, "logo.jpg"), quality=92)


def find_icon_box(im):
    """The icon is the non-margin square; the margin is the taskbar's dark brown."""
    bg = im.getpixel((0, 0))
    xs, ys = [], []
    for y in range(im.height):
        for x in range(im.width):
            p = im.getpixel((x, y))
            if max(abs(p[i] - bg[i]) for i in range(3)) > 6:
                xs.append(x)
                ys.append(y)
    return min(xs), min(ys), max(xs) + 1, max(ys) + 1


def to_yellow(im):
    """Orange pumpkin -> yellow pumpkin; its red underside -> golden orange. Rest untouched."""
    px = im.load()
    for y in range(im.height):
        for x in range(im.width):
            r, g, b, a = px[x, y]
            h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
            deg = h * 360
            if s < 0.45 or v < 0.45:
                continue
            if 12 <= deg <= 38:            # orange body
                nh, ns, nv = 50 / 360, s * 0.95, min(1.0, v * 1.02)
            elif deg >= 340 or deg < 12:   # red shading at the bottom of the pumpkin
                nh, ns, nv = 36 / 360, s, v
            else:
                continue
            nr, ng, nb = colorsys.hsv_to_rgb(nh, ns, nv)
            px[x, y] = (round(nr * 255), round(ng * 255), round(nb * 255), a)
    return im


def make_icon(src):
    im = Image.open(src).convert("RGBA")
    icon = to_yellow(im.crop(find_icon_box(im)))
    n = icon.width
    frames = []
    for size in (256, 64, 48, 32, 16):
        k = size // n
        if k >= 1:
            big = icon.resize((n * k, n * k), Image.Resampling.NEAREST)  # crisp pixel art
            f = Image.new("RGBA", (size, size), (0, 0, 0, 0))
            f.paste(big, ((size - big.width) // 2, (size - big.height) // 2))
        else:
            f = icon.resize((size, size), Image.Resampling.LANCZOS)
        frames.append(f)
    frames[0].save(os.path.join(OUT, "icon.ico"), sizes=[f.size for f in frames],
                   append_images=frames[1:])
    frames[0].save(os.path.join(OUT, "icon.png"))


if __name__ == "__main__":
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(1)
    os.makedirs(OUT, exist_ok=True)
    make_wood(sys.argv[1])
    make_logo(sys.argv[2])
    make_icon(sys.argv[3])
    print("[OK] art written to", OUT)
