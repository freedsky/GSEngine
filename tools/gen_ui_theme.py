"""Generate the neutral, tintable nine-slice UI theme set in assets/textures/gui/.

All images are drawn procedurally (no third-party source art, CC0 / public domain).
Deterministic: running the script produces byte-identical PNG files.
"""
from __future__ import annotations

import os
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "assets", "textures", "gui")
SS = 4  # supersampling factor for smooth corners


def rounded_rect_mask(size: int, radius: float) -> Image.Image:
    big = size * SS
    mask = Image.new("L", (big, big), 0)
    draw = ImageDraw.Draw(mask)
    r = int(round(radius * SS))
    draw.rounded_rectangle([0, 0, big - 1, big - 1], radius=r, fill=255)
    return mask.resize((size, size), Image.Resampling.LANCZOS)


def make_rounded_image(size: int, radius: float, fill: tuple[int, int, int],
                       border: tuple[int, int, int], border_width: int) -> Image.Image:
    mask = rounded_rect_mask(size, radius)
    image = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    if border_width <= 0:
        base = Image.new("RGBA", (size, size), fill + (255,))
    else:
        # Outer border color, then inner fill inset by border_width.
        base = Image.new("RGBA", (size, size), border + (255,))
        inner_mask = rounded_rect_mask(size - border_width * 2, max(0.0, radius - border_width))
        inner = Image.new("RGBA", (size - border_width * 2, size - border_width * 2), fill + (255,))
        base.paste(inner, (border_width, border_width), inner_mask)
    image.paste(base, (0, 0), mask)
    return image


def save(image: Image.Image, name: str) -> None:
    os.makedirs(OUT_DIR, exist_ok=True)
    path = os.path.join(OUT_DIR, name)
    image.save(path, format="PNG", optimize=False)


def main() -> None:
    # Button background: 64x64, border [16,16,16,16]. White body + subtle darker outline
    # so a UIImage.color tint gives a flat themed button without baking a color in.
    button = make_rounded_image(64, 10.0, (255, 255, 255), (222, 222, 222), 2)
    draw = ImageDraw.Draw(button)
    draw.line([(12, 2), (51, 2)], fill=(255, 255, 255, 255), width=1)
    save(button, "button9.png")

    # Panel background: 64x64, border [16,16,16,16]. Keep the existing M1 asset untouched
    # if present; only synthesize a white rounded panel when the file is missing.
    panel_path = os.path.join(OUT_DIR, "panel9.png")
    if not os.path.exists(panel_path):
        panel = make_rounded_image(64, 10.0, (255, 255, 255), (255, 255, 255), 0)
        save(panel, "panel9.png")

    # Slider track: 32x32, border [8,8,8,8]. Rounded pill, white body + soft outline.
    slider = make_rounded_image(32, 8.0, (255, 255, 255), (210, 210, 210), 2)
    save(slider, "slider9.png")
    print("generated UI theme assets in", OUT_DIR)


if __name__ == "__main__":
    main()
