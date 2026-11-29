# -*- coding: utf-8 -*-
"""用 build/compile_commands.json 里现成的参数，单独编译新组件的 .c，快速查语法/类型错误。"""
import json
import os
import re
import subprocess
import sys

try:
    sys.stdout.reconfigure(errors="replace")
except Exception:
    pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
IDF = r"D:\Study\.espressif\v5.3.5\esp-idf"

# 模板文件自身依赖不全，这里补上 mqtt/json/mbedtls 和本项目各组件的头文件路径
EXTRA_INC = [
    os.path.join(IDF, "components", "mbedtls", "mbedtls", "include"),
    os.path.join(IDF, "components", "mbedtls", "port", "include"),
    os.path.join(IDF, "components", "json", "cJSON"),
    os.path.join(IDF, "components", "mqtt", "esp-mqtt", "include"),
    os.path.join(ROOT, "components", "onenet_mqtt", "include"),
    os.path.join(ROOT, "components", "net_bridge", "include"),
    os.path.join(ROOT, "components", "MP3", "include"),
    os.path.join(ROOT, "components", "recoder", "include"),
    os.path.join(ROOT, "components", "app_settings", "include"),
]

# 每个目标优先用它自己在 compile_commands.json 里的那条命令（宏定义/依赖完全一致）；
# 新加的组件还没进数据库时，退回模板 + 全量 include
TARGETS = [
    "LCD/ui/ui.c",
    "LCD/ui/ui_common.c",
    "LCD/ui/ui_standby.c",
    "LCD/ui/ui_menu.c",
    "LCD/ui/ui_settings.c",
    "LCD/ui/ui_music.c",
    "LCD/ui/ui_record.c",
    "LCD/ui/ui_file.c",
    "LCD/ui/ui_voice.c",
    "LCD/font/ui_icons.c",
    "LCD/font/ui_file_icons.c",
    "LCD/font/lv_font_cn_16.c",
    "key_button/button.c",
    "net_bridge/usb_ncm_bridge.c",
    "app_settings/app_settings.c",
    "main/main.c",
    "onenet_mqtt/onenet_mqtt.c",
    "onenet_mqtt/player.c",
    "MP3/mp3_player.c",
    "recoder/recoder.c",
]

with open(os.path.join(BUILD, "compile_commands.json"), encoding="utf-8") as f:
    db = json.load(f)

tpl = next((e for e in db
            if e["file"].replace("\\", "/").endswith("components/MP3/mp3_player.c")), None)
if tpl is None:
    print("没找到模板条目")
    sys.exit(2)

cmd = tpl["command"]

missing = [p for p in EXTRA_INC if not os.path.isdir(p)]
for p in EXTRA_INC:
    print(("OK   " if os.path.isdir(p) else "MISS ") + p)

# 再把整个工程里出现过的所有 -I 路径取并集，保证任何头文件都能找到
all_inc = set(p for p in EXTRA_INC if os.path.isdir(p))
for e in db:
    for m in re.finditer(r'-I\s*("[^"]+"|\S+)', e["command"]):
        p = m.group(1).strip('"')
        if not os.path.isabs(p):
            p = os.path.normpath(os.path.join(e["directory"], p))
        all_inc.add(p)
print("include 路径总数:", len(all_inc))

inc_flags = "".join(' -I"%s"' % p for p in sorted(all_inc))
# Windows 命令行有长度上限，include 路径太多，改成 gcc 的响应文件（@file）
RSP = os.path.join(BUILD, "tmp_inc.rsp")
with open(RSP, "w", encoding="ascii", errors="ignore") as f:
    for p in sorted(all_inc):
        f.write("-I%s\n" % p.replace("\\", "/"))
inc_flags = " @" + RSP.replace("\\", "/")

def find_entry(target):
    """在 compile_commands.json 里找这个源文件自己的编译命令（宏/依赖最准）。"""
    want = os.path.normcase(os.path.abspath(target))
    for e in db:
        if os.path.normcase(os.path.abspath(e["file"])) == want:
            return e
    return None


fail = 0
for name in TARGETS:
    if name.startswith("main/"):
        target = os.path.join(ROOT, *name.split("/"))
    else:
        target = os.path.join(ROOT, "components", *name.split("/"))

    if not os.path.exists(target):
        print("=" * 70)
        print("SKIP", name, "（文件不存在）")
        continue

    e = find_entry(target)
    if e is not None:
        # 用它自己的命令（宏定义/语言标准与真实构建一致），但把冗长的 -I 去掉，
        # 统一改用响应文件，否则单条命令行会超过 Windows 的 8191 字符上限。
        c = e["command"]
        c = re.sub(r'\s-I\s*("[^"]+"|\S+)', "", c)
        c = c + inc_flags
    else:
        # 新组件还没进数据库：拿模板命令 + 全量 include
        c = re.sub(r"-c\s+(\S+?mp3_player\.c)", lambda m: "-c " + target, cmd, count=1)
        c = c + inc_flags

    c = re.sub(r"-o\s+(\S+?\.obj)",
               lambda m: "-o " + os.path.join(BUILD, "tmp_chk.obj"),
               c, count=1)

    print("=" * 70)
    print("compiling", name, "" if e else "(模板命令)")
    r = subprocess.run(c, cwd=BUILD, shell=True, capture_output=True, text=True,
                       errors="replace")
    if r.returncode == 0:
        print("OK")
    else:
        fail += 1
        print("FAILED")
        print((r.stderr or r.stdout)[-4000:])
sys.exit(1 if fail else 0)
