# -*- coding: utf-8 -*-
"""渲染 "LAME vs Shine" 对比表为 PNG（带少量实测数据）。"""
import os
import sys
from PIL import Image, ImageDraw, ImageFont

COLS = [240, 430, 430, 530]
PAGE_PAD = 20
PAD_X = 18
PAD_Y = 16
LINE_GAP = 1.40

BLACK = (17, 17, 17)
GRAY = (108, 108, 108)
RED = (196, 24, 24)
BORDER = (32, 32, 32)
FOOT_GRAY = (130, 130, 130)

F_CANDS = {
    "bold": [r"C:\Windows\Fonts\msyhbd.ttc",
             r"C:\Windows\Fonts\msyh.ttc",
             r"C:\Windows\Fonts\simhei.ttf"],
    "reg": [r"C:\Windows\Fonts\msyh.ttc",
            r"C:\Windows\Fonts\simhei.ttf"],
}

F_HDR, F_MAIN, F_SMALL, F_FOOT = 30, 26, 20, 17

HEADER = ["关键对比维度", "LAME 编码器", "Shine 编码器", "核心差异说明"]

ROWS = [
    dict(dim=("运算方式", ""),
         lame=("浮点（依赖 FPU）", "S3 仅单精度，须定义 FLOAT=float"),
         shine=("纯定点（16 bit）", "零浮点依赖，无精度转换开销"),
         note="Shine 天生适合弱浮点 MCU；S3 上浮点可用，但要多付周期"),
    dict(dim=("编码速度", "44.1 kHz 立体声"),
         lame=("≈0.4–0.5× 实时", "按 240 MHz / -O3 口径；本项目 160 MHz / -Og 下约 0.2×，1 分钟要 2–5 分钟"),
         shine=("≈1.8× 实时", "78 900 samples/s 实测；现每帧 delay 10 ms 后 ≈1.0×，1 分钟约 55 s"),
         note="Shine 能边压边刷 LVGL；LAME 压缩期间界面明显卡顿"),
    dict(dim=("内存占用", ""),
         lame=("数百 KB ~ 1 MB", "单次 calloc 就 85 KB，需连续大块；任务栈 ≥32 KB"),
         shine=("≈100 KB", "单次 calloc 分配完毕；12 KB 任务栈即可"),
         note="板内可用 RAM 仅 ≈4.5 KB，两者都落 8 MB PSRAM，LAME 更吃 cache"),
    dict(dim=("音质表现", ""),
         lame=("高（高保真）", "完整心理声学模型，支持 VBR；同码率约高 Shine 2–3 档"),
         shine=("一般（够日常听）", "无心理声学模型（xmin 恒为 0），仅 CBR"),
         note="LAME 用算力换音质，Shine 用音质保系统存活"),
    dict(dim=("集成成本", ""),
         lame=("需移植 + 打补丁", "内存拆分、栈上大数组外移，已有 ESP32 移植可参考"),
         shine=("0（已集成）", "components/recoder 里就是现成组件"),
         note="换 LAME 的工程量以人天计，Shine 现成可用"),
    dict(dim=("许可证", ""),
         lame=("LGPL 2.1", "商用需可替换 / 可重链接"),
         shine=("LGPL 2.0", "义务与 LAME 同级"),
         note="同一档义务，不构成选型差异"),
]

FOOTER = ("数据口径：Shine 速度取 ESP32-S3 / 44.1 kHz 立体声实测（78 900 samples/s）；LAME 由 16 kHz 立体声 1.38× 实时实测按采样率外推；"
          "主频、优化档、内存、码率取自本项目 sdkconfig 与 map 文件，属工程估算而非逐台实测。")

NO_LINE_START = "）】》，。、；：!?%)"


def load_font(kind, size):
    for p in F_CANDS[kind]:
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size, index=0)
            except Exception:
                continue
    return ImageFont.load_default()


def wrap(text, font, draw, max_w):
    if not text:
        return []
    tokens, buf = [], ""
    for ch in text:
        if ord(ch) < 128 and ch != " ":
            buf += ch
        else:
            if buf:
                tokens.append(buf)
                buf = ""
            tokens.append(ch)
    if buf:
        tokens.append(buf)

    lines, cur = [], ""
    for tok in tokens:
        trial = cur + tok
        if cur and draw.textlength(trial, font=font) > max_w:
            lines.append(cur)
            cur = "" if tok == " " else tok
        else:
            cur = trial
    lines.append(cur)

    # 避免行首出现标点/右括号
    out = []
    for ln in lines:
        ln = ln.rstrip()
        if out and ln and ln[0] in NO_LINE_START:
            out[-1] = out[-1] + ln[0]
            ln = ln[1:]
        out.append(ln)
    return [l for l in out if l != ""]


def build():
    f_hdr = load_font("bold", F_HDR)
    f_bold = load_font("bold", F_MAIN)
    f_reg = load_font("reg", F_MAIN)
    f_small = load_font("reg", F_SMALL)
    f_smallb = load_font("bold", F_SMALL)
    f_foot = load_font("reg", F_FOOT)

    total_w = sum(COLS) + 2 * PAGE_PAD
    probe = ImageDraw.Draw(Image.new("RGB", (8, 8)))

    def layout_cell(main, small, bold_main=True, dim=False):
        width = None  # 占位，实际在循环里按列宽
        return main, small

    def lines_for(col_idx, main, small, bold_main, header=False):
        usable = COLS[col_idx] - 2 * PAD_X
        res = []
        if header:
            for ln in wrap(main, f_hdr, probe, usable):
                res.append((ln, f_hdr, BLACK, F_HDR * LINE_GAP))
            return res
        if main:
            fm = f_bold if bold_main else f_reg
            for ln in wrap(main, fm, probe, usable):
                res.append((ln, fm, BLACK, F_MAIN * LINE_GAP))
        if small:
            for ln in wrap(small, f_small, probe, usable):
                res.append((ln, f_small, GRAY, F_SMALL * LINE_GAP))
        return res

    head_layout = [lines_for(i, h, None, True, header=True) for i, h in enumerate(HEADER)]

    body_layout = []
    for r in ROWS:
        dim_main, dim_sub = r["dim"]
        body_layout.append([
            lines_for(0, dim_main, dim_sub, True),
            lines_for(1, r["lame"][0], r["lame"][1], True),
            lines_for(2, r["shine"][0], r["shine"][1], True),
            lines_for(3, r["note"], None, False),
        ])

    def h_of(lines):
        if not lines:
            return F_MAIN * LINE_GAP + 2 * PAD_Y
        return sum(h for _, _, _, h in lines) + 2 * PAD_Y

    head_h = max(h_of(c) for c in head_layout)
    rows_h = [max(h_of(c) for c in row) for row in body_layout]

    foot_lines = wrap(FOOTER, f_foot, probe, total_w - 2 * PAGE_PAD)
    foot_h = len(foot_lines) * F_FOOT * LINE_GAP + 24

    total_h = int(PAGE_PAD * 2 + head_h + sum(rows_h) + foot_h)
    img = Image.new("RGB", (total_w, total_h), (255, 255, 255))
    draw = ImageDraw.Draw(img)

    xs = [PAGE_PAD]
    for w in COLS:
        xs.append(xs[-1] + w)

    def paint(layout, top, h, header=False):
        for ci, lines in enumerate(layout):
            cx = xs[ci]
            draw.rectangle([cx, top, cx + COLS[ci], top + h], outline=BORDER, width=2)
            ty = top + PAD_Y
            for text, font, color, lh in lines:
                if header and ci == 2:
                    color = RED
                draw.text((cx + PAD_X, ty), text, font=font, fill=color)
                ty += lh

    y = PAGE_PAD
    paint(head_layout, y, head_h, header=True)
    y += head_h
    for layout, h in zip(body_layout, rows_h):
        paint(layout, y, h)
        y += h

    draw.rectangle([xs[0], PAGE_PAD, xs[-1], y], outline=BORDER, width=3)

    ty = y + 16
    for ln in foot_lines:
        draw.text((PAGE_PAD, ty), ln, font=f_foot, fill=FOOT_GRAY)
        ty += F_FOOT * LINE_GAP

    return img


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "encoder_compare.png"
    im = build()
    im.save(out, "PNG", optimize=True)
    print("size:", im.size, "->", out)
