# -*- coding: utf-8 -*-
"""待机页 v3：5 张卡片（温度/湿度/信号/USB/网卡）+ 外边框"""
from PIL import Image, ImageDraw, ImageFont

S = 3
W, H = 160, 128
CW, CH = W * S, H * S

BG = (0x0C, 0x0C, 0x14)
FRAME = (0x2A, 0x3A, 0x55)
CARD = (0x18, 0x1D, 0x2A)
CARD_BD = (0x2C, 0x38, 0x50)
WHITE, DIM = (0xFF, 0xFF, 0xFF), (0x8A, 0x93, 0xA3)
ORANGE, BLUE = (0xFF, 0x8A, 0x50), (0x4F, 0xC3, 0xF7)
GOOD, MID, BAD = (0x4C, 0xD1, 0x37), (0xFF, 0xC0, 0x00), (0xFF, 0x45, 0x45)

CN = r"C:\Windows\Fonts\msyh.ttc"
CNB = r"C:\Windows\Fonts\msyhbd.ttc"
DIG = r"C:\Windows\Fonts\seguisb.ttf"


def px(v, s=S):
    return int(round(v * s))


def F(p, n, s=S):
    return ImageFont.truetype(p, int(n * s))


def tw(t, font, s=S):
    return font.getbbox(t)[2] / s


# ---------------- 图标 ----------------

def ico_thermo(d, x, y, color, h, s):
    p = lambda v: px(v, s)
    cx = x + h * 0.20
    d.rounded_rectangle([p(cx - h * 0.085), p(y + h * 0.13), p(cx + h * 0.085), p(y + h * 0.78)],
                        radius=p(h * 0.085), fill=color)
    r = h * 0.21
    d.ellipse([p(cx - r), p(y + h - 2 * r), p(cx + r), p(y + h)], fill=color)
    d.rounded_rectangle([p(cx - h * 0.028), p(y + h * 0.27), p(cx + h * 0.028), p(y + h * 0.62)],
                        radius=p(h * 0.028), fill=(0, 0, 0, 0))


def ico_drop(d, x, y, color, h, s):
    p = lambda v: px(v, s)
    w = h * 0.70
    cx = x + w / 2
    d.polygon([(p(cx), p(y)), (p(cx - w * 0.60), p(y + h * 0.66)),
               (p(cx + w * 0.60), p(y + h * 0.66))], fill=color)
    r = w * 0.60
    d.ellipse([p(cx - r), p(y + h - 2 * r), p(cx + r), p(y + h)], fill=color)


def ico_bars(d, x, y, color, h, s):
    p = lambda v: px(v, s)
    w, gap = h * 0.1625, h * 0.1125
    for i in range(4):
        bh = h * (0.30 + 0.233 * i)
        d.rectangle([p(x + i * (w + gap)), p(y + h - bh),
                     p(x + i * (w + gap) + w), p(y + h)], fill=color)


def ico_usb(d, x, y, color, h, s):
    p = lambda v: px(v, s)
    w = h * 0.86
    d.rounded_rectangle([p(x), p(y + h * 0.38), p(x + w), p(y + h)], radius=p(h * 0.13), fill=color)
    d.rectangle([p(x + w * 0.17), p(y + h * 0.13), p(x + w * 0.83), p(y + h * 0.40)], fill=color)
    d.rectangle([p(x + w * 0.31), p(y + h * 0.16), p(x + w * 0.42), p(y + h * 0.32)], fill=(0, 0, 0, 0))
    d.rectangle([p(x + w * 0.58), p(y + h * 0.16), p(x + w * 0.69), p(y + h * 0.32)], fill=(0, 0, 0, 0))


def ico_wifi(d, x, y, color, h, r, s):
    p = lambda v: px(v, s)
    cx, cy = x + r, y + h
    for rr in (r, r * 0.65, r * 0.32):
        d.arc([p(cx - rr), p(cy - rr), p(cx + rr), p(cy + rr)], start=214, end=326,
              fill=color, width=max(1, p(1.3)))
    d.ellipse([p(cx - 1.0), p(cy - 1.0), p(cx + 1.0), p(cy + 1.0)], fill=color)


# ---------------- 画面 ----------------

def draw(temp="25.3", humi="60", rssi="-58",
         c_t=GOOD, c_h=GOOD, c_s=GOOD,
         usb_on=True, net_on=True, s=S):
    img = Image.new("RGB", (px(W, s), px(H, s)), BG)
    d = ImageDraw.Draw(img)
    p = lambda v: px(v, s)
    FV = F(DIG, 20, s)
    FS = F(CN, 12, s)
    FU = F(DIG, 9, s)

    def txt(xy, t, font, color):
        d.text((p(xy[0]), p(xy[1])), t, font=font, fill=color)

    def card(x, y, w, h, r=6):
        d.rounded_rectangle([p(x), p(y), p(x + w), p(y + h)], radius=p(r),
                            fill=CARD, outline=CARD_BD, width=max(1, p(1)))

    # 外边框
    d.rounded_rectangle([p(2), p(2), p(W - 3), p(H - 3)], radius=p(8),
                        outline=FRAME, width=max(1, p(1.5)))

    # --- 温度 ---
    card(8, 8, 71, 40)
    ico_thermo(d, 11, 10, ORANGE, 24, s)
    txt((36, 16), temp, FV, c_t)
    txt((13, 34), "C", FS, DIM)

    # --- 湿度 ---
    card(82, 8, 71, 40)
    ico_drop(d, 85, 10, BLUE, 24, s)
    txt((110, 16), humi, FV, c_h)
    txt((87, 34), "%", FS, DIM)

    # --- 信号 ---
    card(8, 52, 145, 29)
    ico_bars(d, 13, 54, c_s, 24, s)
    txt((41, 55), rssi, FV, c_s)
    txt((76, 62), "dBm", FS, DIM)

    # --- USB ---
    card(8, 85, 71, 32)
    ico_usb(d, 11, 88, DIM, 24, s)
    txt((38, 95), "USB", FS, DIM)
    txt((64, 95), "开" if usb_on else "关", FS, GOOD if usb_on else BAD)

    # --- 网卡 ---
    card(82, 85, 71, 32)
    ico_wifi(d, 85, 86, DIM, 16, 13, s)
    txt((112, 95), "网卡", FS, DIM)
    txt((139, 95), "开" if net_on else "关", FS, GOOD if net_on else BAD)

    return img


big = draw(s=3)
one = draw(s=1)
off = draw(usb_on=False, net_on=False, s=1)
warn = draw("30.2", "66", "-70", MID, MID, MID, s=1)

M, TH = 24, 30
OUT_W = max(CW + W + M * 3 + 20, M * 4 + W * 3 + 70)
OUT_H = CH + TH + M * 2 + H + 70
out = Image.new("RGB", (OUT_W, OUT_H), (245, 246, 248))
d = ImageDraw.Draw(out)
tf = ImageFont.truetype(CNB, 16)
sf = ImageFont.truetype(CN, 12)
cf = ImageFont.truetype(CN, 13)

d.text((M, 6), "待机页（24px 图标 + 5 张卡片）×3", font=tf, fill=(30, 30, 34))
out.paste(big, (M, TH + 4))
d.rectangle([M - 1, TH + 3, M + CW, TH + 4 + CH], outline=(200, 203, 210))

x2 = M * 2 + CW
d.text((x2, 6), "1:1 实际大小", font=tf, fill=(30, 30, 34))
out.paste(one, (x2, TH + 4))
d.rectangle([x2 - 1, TH + 3, x2 + W, TH + 4 + H], outline=(200, 203, 210))
d.text((x2, TH + H + 12), "160 × 128 px", font=sf, fill=(120, 120, 130))

y3 = TH + CH + 46
d.text((M, y3 - 26), "状态示例：模式关=红 / 数值降级=黄", font=tf, fill=(30, 30, 34))
for i, (img, cap, col) in enumerate([(one, "正常：全绿", GOOD),
                                     (warn, "一般：数值转黄", MID),
                                     (off, "模式关闭：开→关，红", BAD)]):
    x = M + i * (W + 30)
    out.paste(img, (x, y3))
    d.rectangle([x - 1, y3 - 1, x + W, y3 + H], outline=(200, 203, 210))
    d.text((x, y3 + H + 6), cap, font=cf, fill=col)

out.save("开发记录/图片/01-待机页设计.png", "PNG", optimize=True)
print("saved", out.size)
