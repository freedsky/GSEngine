#!/usr/bin/env python3
"""把开源字体离线烘焙成引擎的 BMFont（.fnt + 单页 .png 图集）。

引擎运行时不依赖任何字体库：它只读 BMFont 文本描述 + 图集纹理。
本脚本是资源流水线工具（开发机执行），与引擎分层无关——输出文件入库，
引擎/编辑器在运行时通过 ResourceManager 加载。

默认字符集：
  - ASCII 可打印字符（0x20..0x7E）
  - GB2312 第 1~9 区符号（全角标点/字母/数字/罗马数字/制表符等）
  - GB2312 一级汉字（3755 字，常用简体字）
  - U+25A1 □（缺字占位符，见 framework/gui/UIText.cpp）

用法示例：
  python tools/bake_bmfont.py \
      --font assets/fonts/NotoSansSC-Regular.otf \
      --size 16 \
      --fnt assets/fonts/gui/noto16.fnt \
      --png assets/fonts/gui/noto16.png \
      --face "Noto Sans SC"

依赖：Python 3 + Pillow（仅离线烘焙用，不进引擎）。
"""
from __future__ import annotations

import argparse
import math
import os
import struct
import sys

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError as exc:  # pragma: no cover - 开发机提示
    raise SystemExit("需要 Pillow：python -m pip install Pillow") from exc


def gb2312_chars(cp_range: range) -> set[int]:
    out: set[int] = set()
    for hi in cp_range:
        for lo in range(0xA1, 0xFF):
            try:
                s = bytes([hi, lo]).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(s) == 1:
                out.add(ord(s))
    return out


def default_charset() -> list[int]:
    chars: set[int] = set(range(0x20, 0x7F))
    chars |= gb2312_chars(range(0xA1, 0xAA))  # 第 1~9 区：符号 / 全角
    chars |= gb2312_chars(range(0xB0, 0xD8))  # 第 16~55 区：一级汉字
    # Python 的 gb2312 编解码器把 A1A4/A1AA 映射成 U+30FB/U+2015，
    # 而现代中文文本普遍用 U+00B7（·）/ U+2014（—）；补一份常用标点/符号，
    # 避免通用 UI 字体里这些高频字符缺字。
    chars |= {
        0x00B0, # °
        0x00B1, # ±
        0x00B7, # ·
        0x00D7, # ×
        0x00F7, # ÷
        0x2013, # –
        0x2014, # —
        0x2015, # ―
        0x2022, # •
        0x2190, # ←
        0x2191, # ↑
        0x2192, # →
        0x2193, # ↓
        0x30FB, # ・
        0x25A1, # □（缺字占位符，见 framework/gui/UIText.cpp）
    }
    return sorted(chars)


def next_pow2(value: int, minimum: int = 256) -> int:
    result = minimum
    while result < value:
        result *= 2
    return result


class GlyphRecord:
    __slots__ = ("cp", "w", "h", "off_x", "off_y", "advance", "x", "y", "left", "top")

    def __init__(self, cp: int, w: int, h: int, off_x: int, off_y: int, advance: int,
                 left: int, top: int) -> None:
        self.cp = cp
        self.w = w
        self.h = h
        self.off_x = off_x
        self.off_y = off_y
        self.advance = advance
        self.x = 0
        self.y = 0
        self.left = left
        self.top = top


def bake(font_path: str, size: int, fnt_path: str, png_path: str, face: str,
         atlas_width: int) -> None:
    font = ImageFont.truetype(font_path, size)
    ascent, descent = font.getmetrics()
    line_height = ascent + descent
    if line_height <= 0:
        raise SystemExit("字体度量异常：lineHeight <= 0")

    codepoints = default_charset()
    records: list[GlyphRecord] = []
    missing: list[int] = []

    for cp in codepoints:
        ch = chr(cp)
        try:
            advance = int(round(font.getlength(ch)))
            bbox = font.getbbox(ch, anchor="la")
        except Exception:
            missing.append(cp)
            continue
        left, top, right, bottom = bbox
        w = max(0, right - left)
        h = max(0, bottom - top)
        if w == 0 or h == 0:
            # 空格 / 无墨迹字形：保留 advance，不占图集。
            records.append(GlyphRecord(cp, 0, 0, 0, 0, advance, 0, 0))
            continue
        records.append(GlyphRecord(cp, w, h, left, top, advance, left, top))

    if missing:
        print(f"warning: {len(missing)} chars failed to measure, skipped", file=sys.stderr)

    # 货架打包：高的先放，减少行内碎片；同一高度按码位升序保证确定性。
    packable = [r for r in records if r.w > 0 and r.h > 0]
    packable.sort(key=lambda r: (-r.h, -r.w, r.cp))

    padding = 1
    x = padding
    y = padding
    row_h = 0
    for rec in packable:
        if x + rec.w + padding > atlas_width:
            x = padding
            y += row_h + padding
            row_h = 0
        rec.x = x
        rec.y = y
        x += rec.w + padding
        row_h = max(row_h, rec.h)

    needed_height = y + row_h + padding
    atlas_height = next_pow2(needed_height)
    if atlas_height > 4096:
        raise SystemExit(f"图集过大：{atlas_width}x{atlas_height}（请缩小字符集或增大 --atlas-width）")

    mask = Image.new("L", (atlas_width, atlas_height), 0)
    draw = ImageDraw.Draw(mask)
    for rec in packable:
        # anchor='la'：以 (left, ascender top) 为原点；把字形墨迹左上角对到 (x, y)。
        draw.text((rec.x - rec.left, rec.y - rec.top), chr(rec.cp), font=font, fill=255,
                  anchor="la")

    white = Image.new("L", mask.size, 255)
    rgba = Image.merge("RGBA", (white, white, white, mask))

    os.makedirs(os.path.dirname(os.path.abspath(fnt_path)), exist_ok=True)
    os.makedirs(os.path.dirname(os.path.abspath(png_path)), exist_ok=True)
    rgba.save(png_path, format="PNG", optimize=False)

    page_name = os.path.basename(png_path)
    records.sort(key=lambda r: r.cp)

    lines: list[str] = []
    lines.append(
        f'info face="{face}" size={size} bold=0 italic=0 charset="" unicode=1 stretchH=100 '
        f'smooth=1 aa=1 padding=0,0,0,0 spacing={padding},{padding} outline=0')
    lines.append(
        f"common lineHeight={line_height} base={ascent} scaleW={atlas_width} scaleH={atlas_height} "
        f"pages=1 packed=0 alphaChnl=0 redChnl=0 greenChnl=0 blueChnl=0")
    lines.append(f'page id=0 file="{page_name}"')
    lines.append(f"chars count={len(records)}")
    for rec in records:
        lines.append(
            f"char id={rec.cp} x={rec.x} y={rec.y} width={rec.w} height={rec.h} "
            f"xoffset={rec.off_x} yoffset={rec.off_y} xadvance={rec.advance} page=0 chnl=15")

    with open(fnt_path, "w", encoding="utf-8", newline="\n") as fp:
        fp.write("\n".join(lines) + "\n")

    packed_area = sum(r.w * r.h for r in packable)
    print(f"baked {len(records)} glyphs ({len(packable)} bitmaps) -> {fnt_path}")
    print(f"atlas {atlas_width}x{atlas_height}, filled {packed_area / (atlas_width * atlas_height):.1%}, "
          f"lineHeight={line_height} base={ascent}")
    print(f"otf bytes={os.path.getsize(font_path)}, png bytes={os.path.getsize(png_path)}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font", required=True, help="源字体 .otf/.ttf 路径")
    parser.add_argument("--size", type=int, default=16, help="像素字号（同时写入 BMFont size）")
    parser.add_argument("--fnt", required=True, help="输出 .fnt 路径")
    parser.add_argument("--png", required=True, help="输出图集 .png 路径")
    parser.add_argument("--face", default="Noto Sans SC", help="BMFont face 名称")
    parser.add_argument("--atlas-width", type=int, default=2048, help="图集宽度（2 的幂）")
    args = parser.parse_args()

    if args.size <= 0:
        raise SystemExit("--size 必须为正整数")

    # 让图集打包稳定：固定 Pillow/FreeType 设置即可复现；此处的 struct/math 仅占位避免误删。
    _ = struct, math
    bake(args.font, args.size, args.fnt, args.png, args.face, args.atlas_width)


if __name__ == "__main__":
    main()
