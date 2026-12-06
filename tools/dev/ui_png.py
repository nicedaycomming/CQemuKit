#!/usr/bin/env python3
"""把 cqemukit 的界面抓成 PNG：pty 起程序 -> pyte 回放 -> PIL 按真彩渲染。

用法：python3 tools/ui_png.py <可执行文件> <输出.png> [按键序列...]
按键用 \x1b[B 这类转义写，方便直接对照键盘。
"""
import os, pty, select, sys, time, fcntl, termios, struct
import pyte
from PIL import Image, ImageDraw, ImageFont

import os
COLS = int(os.environ.get("UI_COLS", "100"))
LINES = int(os.environ.get("UI_LINES", "30"))
FONT = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
BG = (24, 24, 28)
FG = (214, 218, 224)

NAMED = {
    "black": (70, 72, 80), "red": (226, 92, 92), "green": (110, 200, 140),
    "brown": (222, 190, 110), "yellow": (222, 190, 110), "blue": (108, 166, 230),
    "magenta": (190, 130, 220), "cyan": (110, 200, 200),
    "white": (236, 238, 242), "default": FG,
    # pyte 对 16 色写的是名字，亮色单独一套
    "brightblack": (128, 130, 138), "brightred": (240, 116, 116),
    "brightgreen": (126, 214, 156), "brightyellow": (238, 206, 128),
    "brightblue": (126, 182, 246), "brightmagenta": (206, 146, 236),
    "brightcyan": (126, 214, 214), "brightwhite": (250, 252, 255),
}

def color_of(name, bold):
    if name is None:
        return FG
    s = str(name)
    if s in NAMED:
        c = NAMED[s]
        return tuple(min(255, v + 18) for v in c) if bold else c
    if s.isdigit():                       # 256 色：只认 0-15 和 8（浅灰）
        i = int(s)
        if i == 8:
            return (128, 130, 138)
        if i == 7:
            return (200, 202, 208)
        if i == 15:
            return (248, 250, 252)
        if i < 16:
            order = ["black", "red", "green", "brown", "blue", "magenta", "cyan", "white"]
            base = NAMED[order[i % 8]]
            return tuple(min(255, v + 40) for v in base) if i >= 8 else base
    return FG

def capture(exe, keys):
    pid, fd = pty.fork()
    if pid == 0:
        os.environ.update(TERM="xterm-256color", LANG="C.UTF-8", LC_ALL="C.UTF-8")
        os.execv(exe, [exe])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", LINES, COLS, 0, 0))
    scr = pyte.Screen(COLS, LINES)
    st = pyte.ByteStream(scr)

    def drain(t):
        end = time.time() + t
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if fd in r:
                try:
                    d = os.read(fd, 65536)
                except OSError:
                    return
                if not d:
                    return
                st.feed(d)

    drain(1.4)
    for k in keys:
        os.write(fd, k)
        drain(0.55)
    os.close(fd)
    os.waitpid(pid, 0)
    return scr

def render(scr, path, title):
    f = ImageFont.truetype(FONT, 16, index=7)     # 等宽 CJK，格子才对得上
    cw, ch, pad, top = 9, 20, 16, 30
    W, H = COLS * cw + pad * 2, LINES * ch + top + pad
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)
    d.text((pad, 8), title, font=ImageFont.truetype(FONT, 13, index=7), fill=(122, 126, 136))

    # pyte 不认 ACS 字符集，整行连续的 q 其实是横线
    fixed = {}
    for y in range(LINES):
        row = [scr.buffer[y][x].data or " " for x in range(COLS)]
        x = 0
        while x < COLS:
            if row[x] == "q":
                j = x
                while j < COLS and row[j] == "q":
                    j += 1
                if j - x >= 20:
                    for k in range(x, j):
                        fixed[(y, k)] = "─"
                x = j
            else:
                x += 1

    def cell_bg(c):
        if c.bg not in (None, "default"):
            return color_of(c.bg, False)
        return BG

    # 先铺一遍底色，再统一写字：否则后一格的底色会盖掉前一个汉字的右半边
    for y in range(LINES):
        for x in range(COLS):
            c = scr.buffer[y][x]
            bg = cell_bg(c)
            if bg != BG:
                x0, y0 = pad + x * cw, top + y * ch
                d.rectangle([x0, y0, x0 + cw + cw - 1, y0 + ch - 1], fill=bg)

    for y in range(LINES):
        for x in range(COLS):
            c = scr.buffer[y][x]
            s = fixed.get((y, x), c.data or " ")
            if s == " ":
                continue
            fg, bg = color_of(c.fg, c.bold), cell_bg(c)
            if c.reverse:
                fg, bg = bg, fg
            if abs(fg[0] - bg[0]) < 40 and abs(fg[1] - bg[1]) < 40:
                fg = (24, 24, 28)
            x0, y0 = pad + x * cw, top + y * ch
            d.text((x0, y0), s, font=f, fill=fg)

    img.save(path)
    print("saved", path)

if __name__ == "__main__":
    exe = sys.argv[1] if len(sys.argv) > 1 else "./cqemukit"
    out = sys.argv[2] if len(sys.argv) > 2 else "/tmp/ui.png"
    keys = [k.encode("latin1").decode("unicode_escape").encode("latin1") for k in sys.argv[3:]]
    render(capture(exe, keys), out, "CQemuKit v1.82")
