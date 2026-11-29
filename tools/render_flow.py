# -*- coding: utf-8 -*-
"""画 ESP32 ↔ OneNET ↔ 网页 的时序图。"""
import os
from PIL import Image, ImageDraw, ImageFont

W, H = 1720, 1400
BG = (255, 255, 255)
TEXT = (30, 30, 34)
DIM = (120, 120, 130)
LANE_BG = (48, 65, 86)
UP = (64, 130, 235)      # 上行：设备 → 云
POLL = (52, 168, 83)     # 轮询：网页 ← 代理 ← 云
DOWN = (224, 132, 40)    # 下行：网页 → 云 → 设备
LINE = (210, 214, 222)

FONT = {
    "bold": r"C:\Windows\Fonts\msyhbd.ttc",
    "reg": r"C:\Windows\Fonts\msyh.ttc",
}


def font(kind, size):
    p = FONT[kind]
    if not os.path.exists(p):
        p = FONT["reg"]
    return ImageFont.truetype(p, size, index=0)


F_TITLE = font("bold", 34)
F_SUB = font("reg", 19)
F_LANE = font("bold", 22)
F_LANE_SUB = font("reg", 15)
F_LABEL = font("reg", 19)
F_LABEL_B = font("bold", 19)
F_NOTE = font("reg", 17)
F_LEGEND = font("reg", 18)

img = Image.new("RGB", (W, H), BG)
d = ImageDraw.Draw(img)

LANES = [
    (210, "ESP32-S3", "onenet_mqtt + player"),
    (680, "OneNET 云平台", "设备接入 · 物模型存储"),
    (1140, "server.js", "本机代理 :8080"),
    (1560, "浏览器", "网页 :8080 / :5173"),
]


def header(x, title, sub, y, w=250, h=62):
    d.rounded_rectangle([x - w // 2, y, x + w // 2, y + h], radius=10, fill=LANE_BG)
    tw = d.textlength(title, font=F_LANE)
    d.text((x - tw / 2, y + 8), title, font=F_LANE, fill=(255, 255, 255))
    sw = d.textlength(sub, font=F_LANE_SUB)
    d.text((x - sw / 2, y + 36), sub, font=F_LANE_SUB, fill=(190, 200, 215))


def lifeline(x, y0, y1):
    y = y0
    while y < y1:
        d.line([(x, y), (x, min(y + 8, y1))], fill=LINE, width=2)
        y += 16


def label(text, xc, y, color, bold=False):
    f = F_LABEL_B if bold else F_LABEL
    w = d.textlength(text, font=f)
    d.rectangle([xc - w / 2 - 6, y - 3, xc + w / 2 + 6, y + 24], fill=BG)
    d.text((xc - w / 2, y), text, font=f, fill=color)


def arrow(x1, x2, y, color, text, dashed=False, bg=True):
    s = 1 if x2 > x1 else -1
    if dashed:
        x = x1
        while (x2 - x) * s > 14:
            d.line([(x, y), (min(x + 10, x2 - 14 * s) if s > 0 else max(x - 10, x2 - 14 * s), y)],
                   fill=color, width=3)
            x += 18 * s
    else:
        d.line([(x1, y), (x2 - 13 * s, y)], fill=color, width=3)
    d.polygon([(x2, y), (x2 - 14 * s, y - 8), (x2 - 14 * s, y + 8)], fill=color)
    if bg:
        label(text, (x1 + x2) / 2, y - 28, color)


def note(x, y, text, color, w=300):
    """在生命线上放一个说明框（比如"设备本地执行"）"""
    f = F_NOTE
    tw = d.textlength(text, font=f)
    w = max(w, tw + 28)
    d.rounded_rectangle([x - w / 2, y - 18, x + w / 2, y + 18], radius=8,
                        fill=(255, 255, 255), outline=color, width=2)
    d.text((x - tw / 2, y - 11), text, font=f, fill=color)


def panel(title, sub, y0, y1, color):
    d.rounded_rectangle([40, y0, W - 40, y1], radius=14, outline=(228, 231, 237), width=2)
    d.rectangle([40, y0, 48, y1], fill=color)
    d.text((72, y0 + 16), title, font=F_TITLE, fill=TEXT)
    d.text((72 + d.textlength(title, font=F_TITLE) + 16, y0 + 30), sub, font=F_SUB, fill=DIM)


# ---------------- 标题 ----------------
d.text((52, 26), "ESP32-S3 → OneNET → 网页：数据流与控制流", font=F_TITLE, fill=TEXT)
d.text((54, 72), "MQTT over TLS 长连接（设备侧） + HTTPS 轮询（网页侧）", font=F_SUB, fill=DIM)

# ---------------- 面板 A：上行 ----------------
A0, A1 = 108, 762
panel("① 数据上行", "设备把状态推给云端，网页周期性拉取", A0, A1, UP)

hy = A0 + 70
for x, t, s in LANES:
    header(x, t, s, hy)
for x, _, _ in LANES:
    lifeline(x, hy + 66, A1 - 18)

y = hy + 108
arrow(210, 680, y, UP, "MQTT CONNECT（TLS 8883，token 鉴权）")
y += 62
arrow(680, 210, y, UP, "CONNACK 200 已连接")
y += 62
arrow(210, 680, y, UP, "属性上报 post：整包 30 秒 / 进度 1 秒")
y += 62
arrow(680, 210, y, UP, "post/reply  code=200", dashed=False)
y += 62
arrow(1140, 680, y, POLL, "定时查询 GET query-device-property")
y += 62
arrow(680, 1140, y, POLL, "JSON：各属性最新值 + 时间戳")
y += 62
arrow(1560, 1140, y, POLL, "GET /api/state（每 2 秒轮询）", dashed=True)
y += 62
arrow(1140, 1560, y, POLL, "props / times / latest", dashed=True)

# ---------------- 面板 B：下行 ----------------
B0, B1 = 792, 1330
panel("② 控制下行", "网页发指令，云端下发到设备，设备执行后回报", B0, B1, DOWN)

hy = B0 + 70
for x, t, s in LANES:
    header(x, t, s, hy)
for x, _, _ in LANES:
    lifeline(x, hy + 66, B1 - 18)

y = hy + 108
arrow(1560, 1140, y, DOWN, "POST /api/set {volume, player_cmd, ...}")
y += 62
arrow(1140, 680, y, DOWN, "POST set-device-property（HTTPS + token）")
y += 62
arrow(680, 210, y, DOWN, "MQTT property/set 消息")
y += 62
note(250, y, "设备执行：切挂载点 / 播放 / 暂停 / 收音", DOWN, w=340)
y += 62
arrow(210, 680, y, DOWN, "上报新状态 post  +  set_reply")
y += 62
arrow(680, 1140, y, POLL, "下次轮询就能读到新值", dashed=True)

# ---------------- 图例 ----------------
ly = 1358
for i, (c, t) in enumerate([(UP, "上行上报"), (DOWN, "下行控制"), (POLL, "HTTPS 轮询/代理")]):
    x = 60 + i * 300
    d.line([(x, ly + 10), (x + 34, ly + 10)], fill=c, width=4)
    d.polygon([(x + 34, ly + 10), (x + 22, ly + 3), (x + 22, ly + 17)], fill=c)
    d.text((x + 46, ly), t, font=F_LEGEND, fill=DIM)

d.text((1180, ly), "网页不直连 OneNET：CORS + 密钥都在 server.js 这一层", font=F_LEGEND, fill=DIM)

img.save("mqtt_flow.png", "PNG", optimize=True)
print("saved", img.size)
