#!/usr/bin/env python3
"""在真 pty 里跑 cqemukit，用 pyte 把屏幕还原成文本，用来肉眼验证界面排布。"""
import os, pty, select, sys, time, fcntl, termios, struct
import pyte

BIN = sys.argv[1] if len(sys.argv) > 1 else "./cqemukit"
COLS, LINES = 100, 30


def run(steps):
    pid, fd = pty.fork()
    if pid == 0:
        os.environ["TERM"] = "xterm-256color"
        os.environ["LANG"] = "C.UTF-8"
        os.environ["LC_ALL"] = "C.UTF-8"
        os.execv(BIN, [BIN])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", LINES, COLS, 0, 0))
    screen = pyte.Screen(COLS, LINES)
    stream = pyte.ByteStream(screen)

    def drain(t=0.6):
        end = time.time() + t
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if fd in r:
                try:
                    data = os.read(fd, 65536)
                except OSError:
                    return
                if not data:
                    return
                stream.feed(data)

    def snap(title):
        print("\n" + "=" * COLS)
        print("# " + title)
        print("=" * COLS)
        try:
            lines_out = screen.display
        except IndexError:          # pyte 在宽字符边界上会索引越界，自己拼一遍
            lines_out = ["".join(screen.buffer[y][x].data or " "
                                 for x in range(screen.columns))
                         for y in range(screen.lines)]
        for line in lines_out:
            print(line.rstrip())
        print("-" * COLS)

    drain(1.2)
    snap("启动")
    for keys, title, wait in steps:
        for k in keys:
            os.write(fd, k)
            drain(0.35)          # 一次一个键，中间让它把这一帧画完
        drain(wait)
        snap(title)
    os.write(fd, b"\x1b")
    drain(0.4)
    try:
        os.close(fd)
    except OSError:
        pass
    os.waitpid(pid, 0)


run([
    ([b"\x1b"], "Esc 跳过环境检查 → 主页", 0.8),
    ([b"\r"], "Enter 打开第一张卡", 0.8),
    ([b"\x1b"], "Esc 回主页", 0.6),
    ([b"c"], "c 进配置页", 0.8),
    ([b"\x1b"], "Esc 回虚拟机页", 0.6),
    ([b"\x1b"], "Esc 回主页", 0.6),
    ([b"\x1b[B", b"\x1b[B"], "下移到系统固件", 0.4),
    ([b"\r"], "Enter 进固件页", 0.8),
    ([b"\x1b"], "Esc 回主页", 0.6),
])