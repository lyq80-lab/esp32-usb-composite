# -*- coding: utf-8 -*-
"""文件浏览器界面预览（160x128，3 倍放大）"""
from PIL import Image, ImageDraw, ImageFont

S = 3
W, H = 160, 128
BG = (0x10, 0x10, 0x18)
SEL = (0x22, 0x55, 0xCC)
WHITE, DIM = (0xFF, 0xFF, 0xFF), (0x8A, 0x93, 0xA3)
FOLDER, AUDIO, TEXT, IMAGE, OTHER = (0xFF, 0xC0, 0x00), (0x4C, 0xD1, 0x37), (0x4F, 0xC3, 0xF7), (0xB3, 0x88, 0xFF), (0x8A, 0x93, 0xA3)
CN = r"C:\Windows\Fonts\simhei.ttf"

def px(v, s=S): return int(round(v * s))

img = Image.new("RGB", (W * S, H * S), BG)
d = ImageDraw.Draw(img)
F16 = ImageFont.truetype(CN, 16 * S)
F12 = ImageFont.truetype(CN, 12 * S)

def p(v): return int(round(v * S))

# 标题：当前路径
d.text((p(4), p(1)), "/udisk/music", font=F16, fill=(0x4F, 0xC3, 0xF7))

def icon(kind, x, y):
    c = {"dir": FOLDER, "audio": AUDIO, "text": TEXT, "image": IMAGE, "other": OTHER}[kind]
    if kind == "dir":
        d.rounded_rectangle([p(x + 0.8), p(y + 2.0), p(x + 5.6), p(y + 4.2)], radius=p(0.8), fill=c)
        d.rounded_rectangle([p(x + 0.8), p(y + 3.4), p(x + 8.2), p(y + 10.4)], radius=p(1.2), fill=c)
    elif kind == "audio":
        d.rectangle([p(x + 5.4), p(y + 1.4), p(x + 6.6), p(y + 8.4)], fill=c)
        d.rectangle([p(x + 2.2), p(y + 3.0), p(x + 6.6), p(y + 4.2)], fill=c)
        d.ellipse([p(x + 0.8), p(y + 6.6), p(x + 3.4), p(y + 9.6)], fill=c)
    elif kind == "text":
        d.rounded_rectangle([p(x + 1.8), p(y + 0.8), p(x + 8.4), p(y + 11.2)], radius=p(0.9), fill=c)
        for yy in (3.4, 5.4, 7.4):
            d.rectangle([p(x + 3.0), p(y + yy), p(x + 7.2), p(y + yy + 1.0)], fill=BG)
    elif kind == "image":
        d.rounded_rectangle([p(x + 0.8), p(y + 1.4), p(x + 8.4), p(y + 10.6)], radius=p(0.9), fill=c)
        d.polygon([(p(x + 2.4), p(y + 9.4)), (p(x + 4.8), p(y + 5.0)), (p(x + 7.2), p(y + 9.4))], fill=BG)
    else:
        d.polygon([(p(x + 2.0), p(y + 0.8)), (p(x + 5.6), p(y + 0.8)), (p(x + 7.6), p(y + 2.8)),
                   (p(x + 7.6), p(y + 11.0)), (p(x + 2.0), p(y + 11.0))], fill=c)

rows = [
    ("dir",   "周杰伦",    "DIR"),
    ("dir",   "老歌",      "DIR"),
    ("audio", "晴天.mp3",  "4.1M"),
    ("audio", "稻香.mp3",  "3.8M"),
    ("text",  "歌词.txt",  "2.1K"),
]

for i, (kind, name, size) in enumerate(rows):
    y = 24 + i * 20
    if i == 2:
        d.rounded_rectangle([p(4), p(y), p(W - 4), p(y + 19)], radius=p(3), fill=SEL)
    icon(kind, 6, y + 2)
    d.text((p(26), p(y + 1)), name, font=F16, fill=WHITE)
    tw = d.textlength(size, font=F12) / S
    d.text((p(150 - tw), p(y + 3)), size, font=F12, fill=DIM)

# 右侧标注
out = Image.new("RGB", (W * S + 250, H * S + 70), (245, 246, 248))
out.paste(img, (24, 46))
d2 = ImageDraw.Draw(out)
tf = ImageFont.truetype(CN, 15)
sf = ImageFont.truetype(CN, 12)
d2.text((24, 12), "文件浏览器（3 倍放大）", font=tf, fill=(30, 30, 34))
notes = [
    "标题 = 当前路径",
    "行 = 类型图标 + 文件名(含后缀) + 大小",
    "选中行蓝底",
    "KEY2 进入目录 / 播放 mp3",
    "KEY0 上一级（根目录再按退出）",
    "空目录显示「（空目录）」",
]
for i, t in enumerate(notes):
    d2.text((24 + W * S + 16, 50 + i * 22), t, font=sf, fill=(60, 64, 72))
d2.rectangle([23, 45, 24 + W * S, 46 + H * S], outline=(200, 203, 210))
out.save("开发记录/图片/02-文件浏览器设计.png", "PNG")
print("saved 开发记录/图片/02-文件浏览器设计.png", out.size)
