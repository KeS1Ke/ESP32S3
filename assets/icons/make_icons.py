# -*- coding: utf-8 -*-
"""Build the six menu icons: Antigravity OS v2 sculptural two-tone geometric icons.

Each output is a ICON_EDGE x ICON_EDGE (66x66) blob stored the way LVGL expects
LV_COLOR_FORMAT_RGB565A8: the whole little-endian RGB565 colour plane first, then
the whole 8-bit alpha plane. A 46x46 px sculptural glyph sits optically centered
inside the 66x66 canvas (10 px transparent margin for subtle baked glow/shadow),
so ui_menu.c renders it 1:1 on Bento tiles without runtime scaling.

Usage:
    python make_icons.py            # regenerate icon-*.rgb565a8
    python make_icons.py --check    # verify the committed blobs are current
    python make_icons.py --preview  # also render a 3x2 grid preview
"""
import math
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
SOURCE = HERE / "source"
BACKGROUND = HERE.parent / "menu-bg-320x240.rgb565"

ICON_EDGE = 66
GLYPH_SIZE = 46
MARGIN = (ICON_EDGE - GLYPH_SIZE) // 2
SUPERSAMPLE = 4
SHADOW_ALPHA = 96
SHADOW_BLUR = 2.5

ICONS = ("settings", "gallery", "video", "audio", "camera", "modules")
BLOB_BYTES = ICON_EDGE * ICON_EDGE * 3

INK_DARK = (0x09, 0x09, 0x0B, 255)
INK_WHITE = (0xFA, 0xFA, 0xFA, 255)


def _draw_audio(draw: ImageDraw.ImageDraw, c: int, r: int) -> None:
    blue = (0x3B, 0x82, 0xF6, 255)
    volt = (0xCC, 0xFF, 0x00, 255)
    ice = (0x93, 0xC5, 0xFD, 255)
    draw.ellipse([c - r, c - r, c + r, c + r], fill=blue)
    ri = round(r * 0.42)
    draw.ellipse([c - ri, c - ri, c + ri, c + ri], fill=INK_DARK)
    rc = round(r * 0.18)
    draw.ellipse([c - rc, c - rc, c + rc, c + rc], fill=volt)
    ra = round(r * 0.78)
    w = max(2, round(r * 0.14))
    draw.arc([c - ra, c - ra, c + ra, c + ra], start=210, end=325, fill=volt, width=w)
    draw.arc([c - ra, c - ra, c + ra, c + ra], start=30, end=145, fill=ice, width=max(2, w - 1))


def _draw_video(draw: ImageDraw.ImageDraw, c: int, r: int) -> None:
    orange = (0xFF, 0x4D, 0x00, 255)
    x0, y0 = c - r, round(c - r * 0.84)
    x1, y1 = c + r, round(c + r * 0.84)
    rad = round(r * 0.30)
    draw.rounded_rectangle([x0, y0, x1, y1], radius=rad, fill=orange)
    bar_y = round(y0 + (y1 - y0) * 0.28)
    stroke = max(2, round(r * 0.16))
    draw.line([x0, bar_y, x1, bar_y], fill=INK_DARK, width=stroke)
    for frac in (0.25, 0.52, 0.78):
        sx = round(x0 + (x1 - x0) * frac)
        draw.line([sx - round(r * 0.14), y0, sx + round(r * 0.06), bar_y], fill=INK_DARK, width=stroke)
    # Centered play triangle inside lower body
    body_cy = (bar_y + y1) // 2 + round(r * 0.02)
    tw = round(r * 0.56)
    th = round(r * 0.34)
    left = c - round(tw * 0.42)
    draw.polygon([(left, body_cy - th), (left + tw, body_cy), (left, body_cy + th)], fill=INK_WHITE)


def _draw_gallery(draw: ImageDraw.ImageDraw, c: int, r: int) -> None:
    volt = (0xCC, 0xFF, 0x00, 255)
    orange = (0xFF, 0x4D, 0x00, 255)
    x0, y0 = c - r, round(c - r * 0.84)
    x1, y1 = c + r, round(c + r * 0.84)
    rad = round(r * 0.28)
    draw.rounded_rectangle([x0, y0, x1, y1], radius=rad, fill=volt)
    sx = round(x0 + (x1 - x0) * 0.28)
    sy = round(y0 + (y1 - y0) * 0.32)
    sr = round(r * 0.20)
    draw.ellipse([sx - sr, sy - sr, sx + sr, sy + sr], fill=orange)
    pad = round(r * 0.16)
    by = y1 - pad
    draw.polygon([
        (x0 + pad, by),
        (round(x0 + (x1 - x0) * 0.42), round(y0 + (y1 - y0) * 0.46)),
        (round(x0 + (x1 - x0) * 0.60), round(y0 + (y1 - y0) * 0.66)),
        (round(x0 + (x1 - x0) * 0.74), round(y0 + (y1 - y0) * 0.52)),
        (x1 - pad, by),
    ], fill=INK_DARK)


def _draw_camera(draw: ImageDraw.ImageDraw, c: int, r: int) -> None:
    mint = (0x10, 0xB9, 0x81, 255)
    amber = (0xFA, 0xCC, 0x15, 255)
    orange = (0xFF, 0x4D, 0x00, 255)
    x0, y0 = c - r, round(c - r * 0.66)
    x1, y1 = c + r, round(c + r * 0.80)
    rad = round(r * 0.28)
    # Top prism hump
    pw = round(r * 0.72)
    draw.rounded_rectangle([c - pw // 2, round(c - r * 0.92), c + pw // 2, y0 + rad], radius=round(r * 0.16), fill=mint)
    draw.rounded_rectangle([x0, y0, x1, y1], radius=rad, fill=mint)
    ly = (y0 + y1) // 2
    lr = round(r * 0.46)
    draw.ellipse([c - lr, ly - lr, c + lr, ly + lr], fill=INK_DARK)
    pr = round(r * 0.20)
    draw.ellipse([c - pr, ly - pr, c + pr, ly + pr], fill=amber)
    dr = max(2, round(r * 0.11))
    dx = round(x1 - r * 0.34)
    dy = round(y0 + r * 0.30)
    draw.ellipse([dx - dr, dy - dr, dx + dr, dy + dr], fill=orange)


def _draw_settings(draw: ImageDraw.ImageDraw, c: int, r: int) -> None:
    violet = (0xA8, 0x55, 0xF7, 255)
    pts = []
    for k in range(6):
        ang = math.radians(-90 + k * 60)
        pts.append((c + r * math.cos(ang), c + r * math.sin(ang)))
    draw.polygon(pts, fill=violet)
    ri = round(r * 0.44)
    draw.ellipse([c - ri, c - ri, c + ri, c + ri], fill=INK_DARK)
    rc = round(r * 0.20)
    draw.ellipse([c - rc, c - rc, c + rc, c + rc], fill=INK_WHITE)


def _draw_modules(draw: ImageDraw.ImageDraw, c: int, r: int) -> None:
    rose = (0xF4, 0x3F, 0x5E, 255)
    yellow = (0xFD, 0xE0, 0x47, 255)
    gap = round(r * 0.18)
    cell = round((r * 2 - gap) / 2)
    rad = round(cell * 0.26)
    x0, y0 = c - r, c - r
    draw.rounded_rectangle([x0, y0, x0 + cell, y0 + cell], radius=rad, fill=rose)
    draw.rounded_rectangle([x0 + cell + gap, y0, x0 + 2 * cell + gap, y0 + cell], radius=rad, fill=yellow)
    draw.rounded_rectangle([x0, y0 + cell + gap, x0 + cell, y0 + 2 * cell + gap], radius=rad, fill=INK_WHITE)
    draw.rounded_rectangle([x0 + cell + gap, y0 + cell + gap, x0 + 2 * cell + gap, y0 + 2 * cell + gap], radius=rad, fill=rose)


PAINTERS = {
    "audio": _draw_audio,
    "video": _draw_video,
    "gallery": _draw_gallery,
    "camera": _draw_camera,
    "settings": _draw_settings,
    "modules": _draw_modules,
}


def compose(name: str) -> Image.Image:
    ss = SUPERSAMPLE
    edge = ICON_EDGE * ss
    fg = Image.new("RGBA", (edge, edge), (0, 0, 0, 0))
    draw = ImageDraw.Draw(fg)
    c = edge // 2
    r = (GLYPH_SIZE * ss) // 2
    PAINTERS[name](draw, c, r)

    # Subtle ambient drop shadow derived directly from the glyph silhouette.
    alpha = fg.getchannel("A")
    shadow_alpha = alpha.point(lambda p: round(p * SHADOW_ALPHA / 255))
    shadow_layer = Image.new("RGBA", (edge, edge), (0, 0, 0, 0))
    shadow_layer.paste((0, 0, 0, 255), (0, 2 * ss), shadow_alpha)
    shadow_layer = shadow_layer.filter(ImageFilter.GaussianBlur(SHADOW_BLUR * ss))

    canvas = Image.alpha_composite(shadow_layer, fg)
    return canvas.resize((ICON_EDGE, ICON_EDGE), Image.LANCZOS)


def to_blob(image: Image.Image) -> bytes:
    raw = image.tobytes()
    color = bytearray()
    alpha = bytearray()
    for i in range(ICON_EDGE * ICON_EDGE):
        r, g, b, a = raw[i * 4 : i * 4 + 4]
        color += struct.pack("<H", ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
        alpha.append(a)
    assert len(color) == ICON_EDGE * ICON_EDGE * 2 and len(alpha) == ICON_EDGE * ICON_EDGE
    return bytes(color + alpha)


def rgb565_at(data: bytes, offset: int) -> tuple:
    value = data[offset] | (data[offset + 1] << 8)
    return (((value >> 11) & 0x1F) << 3, ((value >> 5) & 0x3F) << 2, (value & 0x1F) << 3)


def write_preview(blobs: dict, out: Path) -> None:
    background = Image.new("RGBA", (320, 240), (0, 0, 0, 255))
    pos = [(8 + col * 103 + 48, 36 + row * 99 + 46) for row in range(2) for col in range(3)]
    for index, name in enumerate(ICONS):
        blob = blobs[name]
        color = blob[: ICON_EDGE * ICON_EDGE * 2]
        alpha = blob[ICON_EDGE * ICON_EDGE * 2 :]
        icon = Image.new("RGBA", (ICON_EDGE, ICON_EDGE))
        for i in range(ICON_EDGE * ICON_EDGE):
            r, g, b = rgb565_at(color, i * 2)
            icon.putpixel((i % ICON_EDGE, i // ICON_EDGE), (r, g, b, alpha[i]))
        cx, cy = pos[index]
        background.alpha_composite(icon, (cx - ICON_EDGE // 2, cy - ICON_EDGE // 2))
    background.convert("RGB").resize((640, 480), Image.NEAREST).save(out)
    print(f"preview: {out}")


def main() -> int:
    args = sys.argv[1:]
    blobs = {}
    for name in ICONS:
        glyph = SOURCE / f"{name}.png"
        if not glyph.exists():
            print(f"ERROR: {glyph} is missing", file=sys.stderr)
            return 1
        blobs[name] = to_blob(compose(name))

    if "--check" in args:
        stale = [n for n, blob in blobs.items() if (HERE / f"icon-{n}.rgb565a8").read_bytes() != blob]
        for name in ICONS:
            print(f"icon-{name}.rgb565a8: {'stale' if name in stale else 'current'}")
        return 1 if stale else 0

    for name, blob in blobs.items():
        out = HERE / f"icon-{name}.rgb565a8"
        out.write_bytes(blob)
        print(f"{out.name}: {len(blob)} bytes ({ICON_EDGE}x{ICON_EDGE} RGB565A8)")
    if "--preview" in args:
        write_preview(blobs, HERE / "preview.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
