"""Regenerates app.ico, logo.png and glyph.png from docs/assets/readme/logo.png.

    python make_assets.py            (needs Pillow + numpy; run from anywhere)

The README logo is neon on pure black. Black is keyed to transparency by un-premultiplying
(alpha = brightest channel), which keeps the glow intact on any background.
"""
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
SRC = HERE.parents[1] / "docs" / "assets" / "readme" / "logo.png"


def key_black(img: Image.Image, floor: float = 0.04) -> Image.Image:
    a = np.asarray(img.convert("RGB")).astype(np.float32) / 255.0
    peak = a.max(axis=2, keepdims=True)
    alpha = np.clip((peak[..., 0] - floor) / (1 - floor), 0, 1)
    rgb = np.clip(a / np.maximum(peak, 1e-3), 0, 1)
    return Image.fromarray((np.dstack([rgb, alpha]) * 255).astype(np.uint8), "RGBA")


def main() -> None:
    src = Image.open(SRC).convert("RGB")
    w, h = src.size

    # face glyph + scan brackets only (no wordmark): centre (835,322), half-size 262 on the 1672x941 original
    sx, sy = w / 1672, h / 941
    cx, cy, half = 835 * sx, 322 * sy, 262 * sx
    glyph = key_black(src.crop((int(cx - half), int(cy - half), int(cx + half), int(cy + half)))).resize((256, 256), Image.LANCZOS)
    glyph.save(HERE / "glyph.png", optimize=True)

    # app.ico: glyph on a dark rounded tile so it reads on light and dark taskbars
    sizes = [16, 24, 32, 48, 64, 256]

    def tile(n: int) -> Image.Image:
        s = n * 4
        t = Image.new("RGBA", (s, s), (0, 0, 0, 0))
        ImageDraw.Draw(t).rounded_rectangle((0, 0, s - 1, s - 1), radius=int(s * 0.22), fill=(7, 7, 11, 255))
        pad = int(s * 0.08) if n >= 32 else int(s * 0.04)
        t.alpha_composite(glyph.resize((s - 2 * pad, s - 2 * pad), Image.LANCZOS), (pad, pad))
        return t.resize((n, n), Image.LANCZOS)

    imgs = [tile(n) for n in sizes]
    imgs[-1].save(HERE / "app.ico", sizes=[(n, n) for n in sizes], append_images=imgs[:-1])

    # Welcome-page logo: glyph + wordmark, transparent background
    logo = key_black(src.crop((int(w * 0.17), int(h * 0.05), int(w * 0.83), int(h * 0.93))), floor=0.03)
    logo.resize((logo.width * 2 // 3, logo.height * 2 // 3), Image.LANCZOS).save(HERE / "logo.png", optimize=True)


if __name__ == "__main__":
    main()
