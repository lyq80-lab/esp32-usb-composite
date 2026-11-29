# -*- coding: utf-8 -*-
"""生成文件浏览器的类型图标：16x16 ARGB8888 -> LVGL lv_image_dsc_t

输出 components/LCD/font/ui_file_icons.c + include/ui_file_icons.h
"""
from PIL import Image, ImageDraw

K = 8          # 超采样倍数
SZ = 16        # 输出尺寸（文件列表行高 20px，图标 16px 合适）

FOLDER = (0xFF, 0xC0, 0x00)
AUDIO = (0x4C, 0xD1, 0x37)
TEXT = (0x4F, 0xC3, 0xF7)
IMAGE = (0xB3, 0x88, 0xFF)
OTHER = (0x8A, 0x93, 0xA3)


def canvas():
    img = Image.new("RGBA", (SZ * K, SZ * K), (0, 0, 0, 0))
    return img, ImageDraw.Draw(img)


def p(v):
    return int(round(v * K))


def folder_icon():
    img, d = canvas()
    # 文件夹：上方标签 + 主体
    d.rounded_rectangle([p(1.5), p(3.5), p(7.0), p(6.0)], radius=p(1.0), fill=FOLDER)
    d.rounded_rectangle([p(1.5), p(5.0), p(14.5), p(13.0)], radius=p(1.5), fill=FOLDER)
    return img


def audio_icon():
    img, d = canvas()
    # 音符：符干 + 符头 + 旗帜
    d.rectangle([p(9.0), p(2.5), p(10.6), p(11.0)], fill=AUDIO)
    d.rectangle([p(4.0), p(4.5), p(10.6), p(6.0)], fill=AUDIO)
    d.ellipse([p(1.6), p(9.4), p(6.2), p(13.4)], fill=AUDIO)
    return img


def text_icon():
    img, d = canvas()
    # 纸张 + 文字线
    d.rounded_rectangle([p(3.0), p(1.5), p(13.0), p(14.5)], radius=p(1.2), fill=TEXT)
    for y in (5.0, 7.5, 10.0):
        d.rectangle([p(5.0), p(y), p(11.0), p(y + 1.2)], fill=(0, 0, 0, 0))
    return img


def image_icon():
    img, d = canvas()
    # 相框 + 山 + 太阳
    d.rounded_rectangle([p(1.5), p(2.5), p(14.5), p(13.5)], radius=p(1.2), fill=IMAGE)
    d.rectangle([p(2.5), p(11.5), p(13.5), p(12.5)], fill=(0, 0, 0, 0))
    d.polygon([(p(4.0), p(11.0)), (p(7.5), p(6.5)), (p(11.0), p(11.0))], fill=(0, 0, 0, 0))
    d.ellipse([p(9.5), p(4.0), p(12.2), p(6.7)], fill=(0, 0, 0, 0))
    return img


def other_icon():
    img, d = canvas()
    # 通用文件：纸张折角
    d.polygon([(p(3.5), p(1.5)), (p(9.5), p(1.5)), (p(12.5), p(4.5)),
               (p(12.5), p(14.5)), (p(3.5), p(14.5))], fill=OTHER)
    d.polygon([(p(9.5), p(1.5)), (p(12.5), p(4.5)), (p(9.5), p(4.5))],
              fill=(0x5C, 0x64, 0x72))
    return img


ICONS = [
    ("folder", folder_icon(), FOLDER),
    ("audio", audio_icon(), AUDIO),
    ("text", text_icon(), TEXT),
    ("image", image_icon(), IMAGE),
    ("other", other_icon(), OTHER),
]

lines = [
    "// 文件浏览器类型图标（16x16 ARGB8888）",
    "// 由 tools/gen_file_icons.py 生成，不要手改",
    "",
    '#include "lvgl.h"',
    '#include "ui.h"',
    "",
]

for var, img, _ in ICONS:
    img = img.resize((SZ, SZ), Image.LANCZOS)
    data = img.tobytes("raw", "BGRA")     # LVGL ARGB8888 内存序：B G R A
    name = "ui_ficon_%s" % var
    lines.append("static const uint8_t %s_map[%d] = {" % (name, len(data)))
    row = []
    for i, b in enumerate(data):
        row.append("0x%02x," % b)
        if (i + 1) % 16 == 0:
            lines.append("    " + " ".join(row))
            row = []
    if row:
        lines.append("    " + " ".join(row))
    lines += [
        "};",
        "",
        "const lv_image_dsc_t %s = {" % name,
        "    .header = {",
        "        .magic = LV_IMAGE_HEADER_MAGIC,",
        "        .cf = LV_COLOR_FORMAT_ARGB8888,",
        "        .flags = 0,",
        "        .w = %d," % SZ,
        "        .h = %d," % SZ,
        "        .stride = %d," % (SZ * 4),
        "    },",
        "    .data_size = sizeof(%s_map)," % name,
        "    .data = %s_map," % name,
        "};",
        "",
    ]

open("components/LCD/font/ui_file_icons.c", "w", encoding="utf-8", newline="\n").write("\n".join(lines))


# 对照图
sheet = Image.new("RGB", (len(ICONS) * (SZ * 8 + 12), SZ * 8 + SZ * 2 + 20), (0x14, 0x16, 0x20))
for i, (nm, img, _) in enumerate(ICONS):
    img = img.resize((SZ, SZ), Image.LANCZOS)
    big = img.resize((SZ * 8, SZ * 8), Image.NEAREST)
    sheet.paste(big, (i * (SZ * 8 + 12) + 6, 6), big)
    one = img.resize((SZ * 2, SZ * 2), Image.LANCZOS)
    sheet.paste(one, (i * (SZ * 8 + 12) + 6, SZ * 8 + 14), one)
sheet.save("开发记录/图片/05-文件类型图标.png")
print("生成 %d 个文件类型图标，每个 %d B" % (len(ICONS), SZ * SZ * 4))
