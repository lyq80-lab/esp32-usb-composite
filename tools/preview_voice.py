# -*- coding: utf-8 -*-
"""倾听遮罩预览：三个瞬间合在一张图里"""
from PIL import Image, ImageDraw, ImageFont

S = 3
W, H = 160, 128
CN = r"C:\Windows\Fonts\simhei.ttf"


def frame(ring_sizes, text, sub=""):
    img = Image.new("RGB", (W * S, H * S), (0x10, 0x10, 0x18))
    d = ImageDraw.Draw(img, "RGBA")
    # 背景界面（示意：被遮罩压暗的待机页）
    d.rectangle([0, 0, W * S, H * S], fill=(0, 0, 0, 180))

    cx, cy = W // 2, 42
    # 同心圆：由大到小，越大越透明
    for r in sorted(ring_sizes, reverse=True):
        opa = int(200 - (r - 18) * 200 / 24)
        opa = max(0, min(200, opa))
        d.ellipse([(cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S],
                  outline=(0x00, 0xCC, 0xFF, opa), width=2 * S)
    # 中心点
    d.ellipse([(cx - 5) * S, (cy - 5) * S, (cx + 5) * S, (cy + 5) * S],
              fill=(0x00, 0xCC, 0xFF, 255))

    f = ImageFont.truetype(CN, 16 * S)
    tw = d.textlength(text, font=f) / S
    d.text(((W - tw) / 2 * S, (100) * S), text, font=f, fill=(0xFF, 0xFF, 0xFF))

    if sub:
        fs = ImageFont.truetype(CN, 11 * S)
        tw = d.textlength(sub, font=fs) / S
        d.text(((W - tw) / 2 * S, (118) * S), sub, font=fs, fill=(0x8A, 0x93, 0xA3))
    return img


f1 = frame([18, 30, 42], "正在倾听…")
f2 = frame([18, 22, 40], "正在倾听…")
f3 = frame([18], "识别中…")

out = Image.new("RGB", (W * S * 3 + 80, H * S + 90), (245, 246, 248))
tf = ImageFont.truetype(CN, 15)
sf = ImageFont.truetype(CN, 12)
d = ImageDraw.Draw(out)
d.text((16, 10), "倾听遮罩（三个瞬间，放大 3 倍）", font=tf, fill=(30, 30, 34))
for i, (img, cap) in enumerate([(f1, "圆环扩散 ①"), (f2, "圆环扩散 ②"), (f3, "松开后：识别中")]):
    x = 16 + i * (W * S + 24)
    out.paste(img, (x, 44))
    d.rectangle([x - 1, 43, x + W * S, 44 + H * S], outline=(200, 203, 210))
    d.text((x, 44 + H * S + 8), cap, font=sf, fill=(90, 94, 102))
out.save("开发记录/图片/03-语音倾听遮罩设计.png", "PNG")
print("saved 开发记录/图片/03-语音倾听遮罩设计.png", out.size)
