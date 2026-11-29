# -*- coding: utf-8 -*-
"""生成待机页图标：16x16 ARGB8888 -> LVGL lv_image_dsc_t"""
from PIL import Image, ImageDraw

K = 8                  # 先按 8 倍画，再缩到 SZ，边缘更平滑
SZ = 24                # 输出图标尺寸（卡片里显示的像素）
BASE = 16              # 绘制用的基准坐标系


def canvas():
    img = Image.new("RGBA", (BASE * K, BASE * K), (0, 0, 0, 0))
    return img, ImageDraw.Draw(img)


def p(v):
    return int(round(v * K))


def save(img, name):
    img = img.resize((SZ, SZ), Image.LANCZOS)
    return name, img


# ---------------- 图标（坐标都是 16x16 基准） ----------------

def thermo(color):
    img, d = canvas()
    cx = 8.0
    # 实心温度计：底部球 + 细柱
    d.rounded_rectangle([p(cx - 1.35), p(2.2), p(cx + 1.35), p(12.4)],
                        radius=p(1.35), fill=color)
    r = 3.3
    d.ellipse([p(cx - r), p(15.2 - 2 * r), p(cx + r), p(15.2)], fill=color)
    # 中间挖空一点，像温度计管
    d.rounded_rectangle([p(cx - 0.45), p(4.4), p(cx + 0.45), p(9.6)],
                        radius=p(0.45), fill=(0, 0, 0, 0))
    return save(img, "thermo")


def drop(color):
    img, d = canvas()
    cx = 8
    d.polygon([(p(cx), p(1.5)), (p(cx - 4.4), p(10.6)), (p(cx + 4.4), p(10.6))],
              fill=color)
    d.ellipse([p(cx - 4.4), p(6.2), p(cx + 4.4), p(15.0)], fill=color)
    return save(img, "drop")


def bars(color):
    img, d = canvas()
    w, gap, base = 2.6, 1.3, 15.0
    for i in range(4):
        bh = 15.0 * (0.30 + 0.233 * i)
        x = 1.0 + i * (w + gap)
        d.rectangle([p(x), p(base - bh), p(x + w), p(base)], fill=color)
    return save(img, "bars")


def usb(color):
    img, d = canvas()
    # U 盘：宽一点的实心身体 + 插头 + 两条缝
    d.rounded_rectangle([p(4.2), p(6.0), p(11.8), p(15.0)], radius=p(1.8), fill=color)
    d.rectangle([p(5.8), p(2.6), p(10.2), p(6.0)], fill=color)
    d.rectangle([p(6.6), p(2.9), p(7.4), p(4.8)], fill=(0, 0, 0, 0))
    d.rectangle([p(8.6), p(2.9), p(9.4), p(4.8)], fill=(0, 0, 0, 0))
    return save(img, "usb")


def wifi(color):
    img, d = canvas()
    cx, cy = 8, 13.6
    for rr in (7.6, 5.2, 2.8):
        d.arc([p(cx - rr), p(cy - rr), p(cx + rr), p(cy + rr)],
              start=214, end=326, fill=color, width=p(1.4))
    d.ellipse([p(cx - 1.1), p(cy - 1.1), p(cx + 1.1), p(cy + 1.1)], fill=color)
    return save(img, "wifi")


ORANGE = (0xFF, 0x8A, 0x50, 255)
BLUE = (0x4F, 0xC3, 0xF7, 255)
GREEN = (0x4C, 0xD1, 0x37, 255)
MID = (0xFF, 0xC0, 0x00, 255)
BAD = (0xFF, 0x45, 0x45, 255)
GRAY = (0x8A, 0x93, 0xA3, 255)

icons = [
    thermo(ORANGE),
    drop(BLUE),
    bars(GREEN),
    bars(MID),
    bars(BAD),
    usb(GRAY),
    wifi(GRAY),
]
names = ["thermo", "drop", "bars_good", "bars_mid", "bars_bad", "usb", "wifi"]

lines = [
    "// 待机页图标（16x16 ARGB8888，由 tools 脚本生成，勿手改）",
    '#include "lvgl.h"',
    '#include "ui.h"',
    "",
]

for (nm, img), var in zip(icons, names):
    px = img.load()
    data = []
    for y in range(SZ):
        for x in range(SZ):
            r, g, b, a = px[x, y]
            data.append("%d,%d,%d,%d" % (b, g, r, a))    # LVGL ARGB8888 内存序：B G R A
    lines.append("static const uint8_t %s_map[%d] = {" % (var, SZ * SZ * 4))
    for i in range(0, len(data), 8):
        lines.append("    " + ",".join(data[i:i + 8]) + ",")
    lines.append("};")
    lines.append("")
    lines.append("const lv_image_dsc_t ui_icon_%s = {" % var)
    lines.append("    .header = {")
    lines.append("        .magic = LV_IMAGE_HEADER_MAGIC,")
    lines.append("        .cf = LV_COLOR_FORMAT_ARGB8888,")
    lines.append("        .flags = 0,")
    lines.append("        .w = %d," % SZ)
    lines.append("        .h = %d," % SZ)
    lines.append("        .stride = %d," % (SZ * 4))
    lines.append("    },")
    lines.append("    .data_size = sizeof(%s_map)," % var)
    lines.append("    .data = %s_map," % var)
    lines.append("};")
    lines.append("")

open("components/LCD/font/ui_icons.c", "w", encoding="utf-8", newline="\n").write("\n".join(lines))


# 顺便导出一张对照图，方便肉眼检查
sheet = Image.new("RGB", (len(icons) * (SZ * 8 + 12), SZ * 8 + SZ * 2 + 20), (0x14, 0x16, 0x20))
for i, (nm, img) in enumerate(icons):
    big = img.resize((SZ * 8, SZ * 8), Image.NEAREST)
    sheet.paste(big, (i * (SZ * 8 + 12) + 6, 6), big)
    one = img.resize((SZ * 2, SZ * 2), Image.LANCZOS)
    sheet.paste(one, (i * (SZ * 8 + 12) + 6, SZ * 8 + 14), one)
sheet.save("开发记录/图片/04-待机页图标.png")
print("icons ->", len(icons), "| 每个", SZ * SZ * 4, "B")
