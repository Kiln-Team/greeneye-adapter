#!/usr/bin/env python3
"""Makes mod-icon.png, the banner and GitHub's preview picture from the two paintings in art/source/.

usage: python3 art/compose.py    (needs Pillow and the Noto Serif Display font)
The paintings have no text; the lettering is put on here."""
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont, ImageOps

ART = Path(__file__).resolve().parent
BOLD = "/usr/share/fonts/noto/NotoSerifDisplay-Bold.ttf"
REGULAR = "/usr/share/fonts/noto/NotoSerif-Regular.ttf"
GOLD_TOP, GOLD_BOTTOM, CREAM, LINE = (255, 233, 176), (226, 160, 62), (240, 228, 204), (222, 170, 88)


def cut_out(path):
    """The painting without its magenta background, its edges freed of the magenta that shines into them."""
    image = Image.open(path).convert("RGB")
    r, g, b = image.split()
    pink = ImageChops.subtract(ImageChops.darker(r, b), g)  # how much of a pixel is magenta: 0 to 255
    alpha = pink.point(lambda v: 255 - min(255, max(0, v - 16) * 255 // 200))
    clean = Image.merge("RGB", (ImageChops.subtract(r, pink), g, ImageChops.subtract(b, pink)))
    out = clean.convert("RGBA")
    out.putalpha(alpha)
    return out


def icon():
    image = cut_out(ART / "source/icon.png")
    image = image.crop(image.getchannel("A").point(lambda v: 255 if v > 24 else 0).getbbox())
    image.thumbnail((248, 248), Image.Resampling.LANCZOS)
    out = Image.new("RGBA", (256, 256))
    out.alpha_composite(image, ((256 - image.width) // 2, (256 - image.height) // 2))
    out.save(ART.parent / "mod-icon.png", optimize=True)


def lettering(image, text, font, center_x, top, fill=None):
    """One line, centred on center_x; without a fill colour in gold. Returns its box."""
    left, up, right, down = font.getbbox(text)
    x, y = round(center_x - (right - left) / 2), top
    mask = Image.new("L", image.size)
    ImageDraw.Draw(mask).text((x - left, y - up), text, font=font, fill=255)
    shade = Image.new("RGBA", image.size, (0, 4, 6, 0))
    shade.putalpha(ImageChops.offset(mask, 0, 4).filter(ImageFilter.GaussianBlur(6)).point(lambda v: min(255, v * 2)))
    image.alpha_composite(shade)
    height = max(1, down - up)
    ink = Image.new("RGBA", image.size, (*(fill or GOLD_TOP), 255))
    if not fill:
        draw = ImageDraw.Draw(ink)
        for row in range(height + 1):
            t = row / height
            draw.line([(0, y + row), (image.width, y + row)],
                      fill=tuple(round(a + (b - a) * t) for a, b in zip(GOLD_TOP, GOLD_BOTTOM)) + (255,))
    ink.putalpha(mask)
    image.alpha_composite(ink)
    assert x >= 0 and x + right - left <= image.width and y + height <= image.height, f"{text!r} does not fit"
    return x, y, x + right - left, y + height


def divider(image, center_x, y, half):
    draw = ImageDraw.Draw(image)
    for side in (-1, 1):
        draw.line([(center_x + side * 16, y), (center_x + side * half, y)], fill=LINE, width=2)
    draw.polygon([(center_x, y - 9), (center_x + 7, y), (center_x, y + 9), (center_x - 7, y)], outline=LINE, width=2)


def picture(name, size, center, title_size, line_size, center_x, top):
    image = ImageOps.fit(Image.open(ART / "source/hero.png").convert("RGB"), size, Image.Resampling.LANCZOS, centering=center)
    image = image.convert("RGBA")
    fade = Image.linear_gradient("L").rotate(90).resize(size).point(lambda v: max(0, 175 - round(v * 1.5)))  # dark left
    if fade.getpixel((0, 0)) < fade.getpixel((size[0] - 1, 0)):
        fade = ImageOps.mirror(fade)
    dark = Image.new("RGBA", size, (4, 14, 16, 0))
    dark.putalpha(fade)
    image = Image.alpha_composite(image, dark)
    title, line = ImageFont.truetype(BOLD, title_size), ImageFont.truetype(REGULAR, line_size)
    y = top
    for word in ("GREENEYE", "ADAPTER"):
        y = lettering(image, word, title, center_x, y)[3] + title_size // 5
    y += title_size // 8
    divider(image, center_x, y, title_size * 2)
    lettering(image, "Greeneye’s mods, on Kiln", line, center_x, y + title_size // 4, CREAM)
    image.convert("RGB").save(ART / name, optimize=True)


if __name__ == "__main__":
    icon()
    picture("banner_1920x480.png", (1920, 480), (0.5, 0.45), 118, 40, 480, 88)
    picture("github_social_1280x640.png", (1280, 640), (0.7, 0.45), 96, 34, 330, 180)
