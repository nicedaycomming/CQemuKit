#include "cqemukit.h"

static char c_last_vm[64];   /* 上一次进控制台的是哪台，换机器必须清屏 */

/* ---- 控制台：qemu 串口挂到 pty，ncurses 里显示并可输入；Ctrl+] 退回界面 ---- */
#define CGRID 400
#define CCOL  512
#define CAT_DEF 0x99                 /* fg=9/bg=9 表示“终端默认色” */
static char cgrid_main[CGRID][CCOL];
static char cgrid_alt[CGRID][CCOL];
static unsigned short catt_main[CGRID][CCOL];
static unsigned short catt_alt[CGRID][CCOL];
static char (*cgrid)[CCOL] = cgrid_main;
static unsigned short (*catt)[CCOL] = catt_main;
static int  c_alt, alt_cy, alt_cx;
static int  ccy, ccx;
static int  c_top;           /* 当前“一屏”的起始行，BIOS 里 ESC[H 回到这里 */
static int  c_disp_top;      /* 上一次 console_draw 实际画出来的首行 */
static int  c_rows = 24;     /* 控制台可见行数，绘制时更新 */
static int  c_save_y = -1, c_save_x;
static int  c_have_screen;   /* 这一屏是否已经定过起点 */
static unsigned short cur_attr = CAT_DEF;

static volatile sig_atomic_t c_winch;

void sig_winch(int sig) { (void)sig; c_winch = 1; }

unsigned short mkatt(int fg, int bg, int bold, int rev) {
    return (unsigned short)((fg & 0xF) | ((bg & 0xF) << 4) | (bold ? 0x100 : 0) | (rev ? 0x200 : 0));
}

/* 属性 -> ncurses：8 种前景 × 8 种背景，配对号 8 + fg*8 + bg */
int nattr(unsigned short a) {
    int fg = a & 0xF, bg = (a >> 4) & 0xF, at = 0;
    if (a & 0x100) at |= A_BOLD;
    if (a & 0x200) at |= A_REVERSE;
    if (fg < 8 || bg < 8) {
        int fi = (fg == 9) ? 0 : fg + 1;      /* 0 = 默认色 */
        int bi = (bg == 9) ? 0 : bg + 1;
        at |= COLOR_PAIR(8 + fi * 9 + bi);
    }
    return at;
}

void att_fill_row(unsigned short (*tab)[CCOL], int r, int from) {
    int i;
    for (i = from; i < CCOL; i++) tab[r][i] = CAT_DEF;
}

/* 当前显示的“这一屏”的顶行：正常情况下 ccy 不会跑出 c_top..c_top+rows-1。
   以前回话给客机（ESC[6n）时临时拿 ccy-(rows-1) 当顶，客机停在屏幕上方时
   它会以为光标在最底行，bash/readline 就每敲一个键往下挤一行——看着像“跳格”。 */
void ctop_fix(void) {
    if (c_rows < 1) c_rows = 1;
    if (ccy < c_top) c_top = ccy;
    if (ccy - c_top > c_rows - 1) c_top = ccy - (c_rows - 1);
    if (c_top < 0) c_top = 0;
    if (c_top >= CGRID) c_top = CGRID - 1;
}

void console_scroll(void) {
    if (c_top > 0) c_top--;
    if (c_save_y > 0) c_save_y--;
    memmove(cgrid[0], cgrid[1], sizeof(cgrid_main[0]) * (CGRID - 1));
    memmove(catt[0], catt[1], sizeof(catt_main[0]) * (CGRID - 1));
    memset(cgrid[CGRID - 1], 0, CCOL);
    att_fill_row(catt, CGRID - 1, 0);
    ccy = CGRID - 1;
}

static int  cesc;            /* 0 普通 1 收到 ESC 2 CSI 3 OSC */
static int  c_off;           /* 回看行数（0 = 贴着最新输出） */
static int  c_mfd = -1;      /* 串口主端，回复终端查询用 */
static int  c_show = 1;      /* 光标可见 */
static int  cnum, chas;
static int  csi_np, csi_p[16], csi_priv, csi_seen;

void console_clr_eol(int mode) {
    int i;
    if (mode == 0) {
        for (i = ccx; i < CCOL; i++) { cgrid[ccy][i] = '\0'; catt[ccy][i] = CAT_DEF; }
        if (ccx < CCOL) cgrid[ccy][ccx] = '\0';
    } else if (mode == 1) {
        for (i = 0; i <= ccx && i < CCOL; i++) { cgrid[ccy][i] = ' '; catt[ccy][i] = CAT_DEF; }
    } else {
        memset(cgrid[ccy], 0, CCOL);
        att_fill_row(catt, ccy, 0);
    }
}

void console_move(int dr, int dc) {
    int i;
    if (dr > 0) {
        for (i = 0; i < dr; i++) { if (++ccy >= CGRID) { console_scroll(); } }
    } else if (dr < 0) {
        ccy += dr; if (ccy < 0) ccy = 0;
    }
    if (dc > 0) { ccx += dc; if (ccx > CCOL - 2) ccx = CCOL - 2; }
    else if (dc < 0) { ccx += dc; if (ccx < 0) ccx = 0; }
    ctop_fix();
}

/* SGR：只认 8 色 + 粗体 + 反显，256 色按 38;5;n 跳过 */
void console_sgr(void) {
    int i;
    if (!csi_seen && csi_np == 0) { cur_attr = CAT_DEF; return; }
    for (i = 0; i <= csi_np; i++) {
        int v = csi_p[i];
        int fg = cur_attr & 0xF, bg = (cur_attr >> 4) & 0xF;
        int b = (cur_attr & 0x100) != 0, r = (cur_attr & 0x200) != 0;
        if (v == 0) { cur_attr = CAT_DEF; continue; }
        if (v == 1) { cur_attr = mkatt(fg, bg, 1, r); continue; }
        if (v == 22) { cur_attr = mkatt(fg, bg, 0, r); continue; }
        if (v == 7) { cur_attr = mkatt(fg, bg, b, 1); continue; }
        if (v == 27) { cur_attr = mkatt(fg, bg, b, 0); continue; }
        if (v >= 30 && v <= 37) { cur_attr = mkatt(v - 30, bg, b, r); continue; }
        if (v == 39) { cur_attr = mkatt(9, bg, b, r); continue; }
        if (v >= 40 && v <= 47) { cur_attr = mkatt(fg, v - 40, b, r); continue; }
        if (v == 49) { cur_attr = mkatt(fg, 9, b, r); continue; }
        if (v >= 90 && v <= 97) { cur_attr = mkatt(v - 90, bg, 1, r); continue; }
        if (v >= 100 && v <= 107) { cur_attr = mkatt(fg, v - 100, b, r); continue; }
        if (v == 38 || v == 48) {
            int skip = (i + 1 <= csi_np && csi_p[i + 1] == 5) ? 3 : 1;
            i += skip - 1;
            continue;
        }
    }
}


/* 串口写入：非阻塞 socket 遇到 EAGAIN 就等一小会再写，不能把按键丢了 */
int serial_write_all(int fd, const unsigned char *p, int n) {
    int off = 0;
    while (off < n) {
        ssize_t r = write(fd, p + off, (size_t)(n - off));
        if (r > 0) { off += (int)r; continue; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            fd_set wf;
            struct timeval tv2;
            FD_ZERO(&wf);
            FD_SET(fd, &wf);
            tv2.tv_sec = 0; tv2.tv_usec = 50000;
            if (select(fd + 1, NULL, &wf, NULL, &tv2) <= 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}
void console_feed(const unsigned char *p, int n) {
    int i;
    for (i = 0; i < n; i++) {
        unsigned char c = p[i];

        if (cesc == 1) {                       /* ESC 之后 */
            if (c == '[') { cesc = 2; cnum = 0; chas = 0; csi_np = 0; csi_p[0] = 0; csi_priv = 0; csi_seen = 0; }
            else if (c == ']') { cesc = 3; }
            else if (c == '7') { c_save_y = ccy; c_save_x = ccx; }        /* DECSC */
            else if (c == '8') { if (c_save_y >= 0) { ccy = c_save_y; ccx = c_save_x; } }
            else if (c == '(' || c == ')' || c == '#') { cesc = 4; }      /* 字符集/对齐，吃一个参数 */
            else cesc = 0;
            continue;
        }
        if (cesc == 4) { cesc = 0; continue; }
        if (cesc == 2) {                       /* CSI 参数与终结符 */
            if (c >= '0' && c <= '9') {
                csi_p[csi_np] = csi_p[csi_np] * 10 + (c - '0');
                if (csi_p[csi_np] > 9999) csi_p[csi_np] = 9999;
                csi_seen = 1; chas = 1;
                cnum = csi_p[0];
                continue;
            }
            if (c == ';') { if (csi_np < 15) { csi_np++; csi_p[csi_np] = 0; } continue; }
            if (c == '?') { csi_priv = 1; continue; }
            if (c >= 0x20 && c <= 0x2f) { continue; }
            {
                int nn = chas ? csi_p[0] : 1;
                switch (c) {
                case 'K': console_clr_eol(chas ? csi_p[0] : 0); break;
                case 'm': console_sgr(); break;
                case 'h':
                case 'l':
                    if (!chas || csi_p[0] == 25) {
                        if (c == 'h') c_show = 1; else if (chas && csi_p[0] == 25) c_show = 0;
                        break;
                    }
                    if (chas && (csi_p[0] == 1049 || csi_p[0] == 47 || csi_p[0] == 1047)) {
                        if (c == 'h') {                 /* 进全屏程序：换备用屏，别毁掉开机日志 */
                            if (!c_alt) { alt_cy = ccy; alt_cx = ccx; }
                            c_alt = 1;
                            cgrid = cgrid_alt;
                            catt = catt_alt;
                            memset(cgrid_alt, 0, sizeof cgrid_alt);
                            {
                                int rr;
                                for (rr = 0; rr < CGRID; rr++) att_fill_row(catt_alt, rr, 0);
                            }
                            ccy = 0; ccx = 0; c_top = 0; c_have_screen = 0;
                        } else {                        /* 退出全屏：回主屏，历史还在 */
                            if (c_alt) { c_alt = 0; cgrid = cgrid_main; catt = catt_main; ccy = alt_cy; ccx = alt_cx; }
                        }
                    }
                    break;
                case 'J':
                    if (chas && csi_p[0] == 2) {
                        if (c_alt) {
                            int rr;
                            memset(cgrid_alt, 0, sizeof cgrid_alt);
                            for (rr = 0; rr < CGRID; rr++) att_fill_row(catt_alt, rr, 0);
                            ccy = 0; ccx = 0;
                        }
                        else {
                            /* 主屏清屏：只擦当前可见的这一屏，滚过去的开机日志保留。
                               起点每次按光标位置重算，不能只在第一次算——否则 GRUB
                               留下的菜单底纹会一直留在屏幕上，变成一块块白底。 */
                            int rr, topv, lim2;
                            topv = ccy - (c_rows - 1);
                            if (topv < 0) topv = 0;
                            c_top = topv;
                            c_have_screen = 1;
                            lim2 = topv + c_rows;
                            if (lim2 > CGRID) lim2 = CGRID;
                            for (rr = topv; rr < lim2; rr++) {
                                memset(cgrid[rr], 0, CCOL);
                                att_fill_row(catt, rr, 0);
                            }
                            ccx = 0;
                            ccy = topv;
                        }
                    }
                    else {
                        int r;
                        console_clr_eol(0);
                        for (r = ccy + 1; r < CGRID; r++) {
                            memset(cgrid[r], 0, CCOL);
                            att_fill_row(catt, r, 0);
                        }
                    }
                    break;
                case 'A': console_move(-nn, 0); break;
                case 'B': console_move(nn, 0); break;
                case 'C': console_move(0, nn); break;
                case 'D': console_move(0, -nn); break;
                case 'G': ccx = (chas ? csi_p[0] : 1) - 1; if (ccx < 0) ccx = 0; if (ccx > CCOL - 2) ccx = CCOL - 2; break;
                case 'n':                                  /* ESC[6n：你在哪 */
                    if (chas && csi_p[0] == 6 && c_mfd >= 0) {
                        char rep[32];
                        int vr, start;
                        /* 只能回答“屏幕上第几行”，不能把 400 行的内部网格泄漏给客机，
                           否则 UEFI Shell 会以为终端有几百行，光标定位全乱、画面被反复覆盖 */
                        start = c_disp_top;
                        if (start < 0) start = 0;
                        vr = ccy - start + 1;
                        if (vr < 1) vr = 1;
                        if (vr > c_rows) vr = c_rows;
                        fmt_to(rep, sizeof rep, "\x1b[%d;%dR", vr, ccx + 1);
                        if (write(c_mfd, rep, strlen(rep)) < 0) { }
                    }
                    break;
                case 't':                                  /* ESC[18t：报一下窗口有多少行多少列 */
                    if (c_mfd >= 0 && chas && csi_p[0] == 18) {
                        char rep[32];
                        int cols = COLS - 1;
                        fmt_to(rep, sizeof rep, "\x1b[8;%d;%dt", c_rows, cols > 0 ? cols : 80);
                        if (write(c_mfd, rep, strlen(rep)) < 0) { }
                    }
                    break;
                case 'c':                                  /* ESC[c：你是什么终端 */
                    if (c_mfd >= 0 && write(c_mfd, "\x1b[?6c", 6) < 0) { }
                    break;
                case 'H':
                case 'f': {
                    int row = (csi_seen && csi_p[0] > 0) ? csi_p[0] : 1;
                    int col = (csi_np >= 1 && csi_p[1] > 0) ? csi_p[1] : 1;
                    /* 回到"第 1 行"要落在当前看得见的这一屏顶上：
                       以前用早先 ESC[2J 记下的 c_top，输出滚过几屏后它就过期了，
                       UEFI Shell 一回家就回到屏幕上方几十行，提示符和列表互相压，字就花了 */
                    int base;
                    if (c_alt) base = 0;
                    else base = c_disp_top;
                    ccy = base + row - 1;
                    if (ccy >= CGRID) ccy = CGRID - 1;
                    if (ccy < 0) ccy = 0;
                    ccx = col - 1;
                    if (ccx < 0) ccx = 0;
                    if (ccx > CCOL - 2) ccx = CCOL - 2;
                    break;
                }
                default: break;
                }
            }
            cesc = 0;
            continue;
        }
        if (cesc == 3) { if (c == 7) cesc = 0; continue; }
        if (c == 0x1b) { cesc = 1; continue; }

        if (c == '\r') { ccx = 0; continue; }
        if (c == '\n') { ccy++; ccx = 0; if (ccy >= CGRID) console_scroll(); continue; }
        if (c == '\b') { if (ccx > 0) ccx--; continue; }   /* 退格只移光标，不擦字符 */
        if (c == '\t') {
            do { if (ccx < CCOL - 1) ccx++; } while ((ccx % 8) && ccx < CCOL - 1);   /* 制表符也只移光标 */
            continue;
        }
        if (c < 0x20 || c == 0x7f) continue;
        if (ccx >= CCOL - 1) { ccy++; ccx = 0; if (ccy >= CGRID) console_scroll(); }
        catt[ccy][ccx] = cur_attr;
        cgrid[ccy][ccx] = (char)c;
        ctop_fix();
        if (ccx < CCOL - 2) ccx++;      /* 只前进，不要在后面补 NUL，否则会擦掉右边已有的字 */
    }
}

/* 从 .log 里把开机那几屏灌回网格，接已有虚拟机时也能看到历史 */
/* 旧实现会把上次日志末段铺进控制台，重连时看到的全是过期内容，已废弃。 */

void console_draw(WINDOW *w, const char *title) {
    int rows = getmaxy(w) - 1, i, start, wid = getmaxx(w);
    if (rows < 1) rows = 1;
    c_rows = rows;
    if (c_off > ccy) c_off = ccy;
    if (c_off < 0) c_off = 0;
    start = ccy - rows + 1 - c_off;
    if (start < 0) start = 0;
    c_disp_top = start;
    for (i = 0; i < rows; i++) {
        int r = start + i;
        wmove(w, i, 0);
        wclrtoeol(w);
        if (r > ccy || r >= CGRID || r < 0) continue;
        {
            int x = 0, lim = wid - 1, last = -1;   /* 留一列，写满会触发自动换行把行推乱 */
            for (x = 0; x < CCOL; x++) if (cgrid[r][x]) last = x;
            x = 0;
            while (x <= last && x < lim) {
                char tmp[CCOL];
                int tl = 0, j = x;
                unsigned short a = catt[r][x];
                while (j <= last && j < lim && catt[r][j] == a) {
                    tmp[tl++] = cgrid[r][j] ? cgrid[r][j] : ' ';  /* 中间空列补空格，别断行 */
                    j++;
                }
                wattrset(w, nattr(a));
                waddnstr(w, tmp, tl);
                x = j;
            }
            wattrset(w, A_NORMAL);
        }
    }
    {
        /* 串口一个字节都没收到时，别让用户对着一块黑屏猜 */
        int any = 0, r2, x2;
        for (r2 = 0; r2 <= ccy && r2 < CGRID && !any; r2++)
            for (x2 = 0; x2 < CCOL; x2++) if (cgrid[r2][x2]) { any = 1; break; }
        if (!any) {
            const char *lines[4] = {
                "串口没有收到任何字节输出",
                "按回车键重绘一次 [部分系统开机日志不经过串口]",
                "控制台不自动刷新",
                "VNC 画面可能正常，退出控制台后可切到 VNC 查看"
            };
            int y0, i2, maxw = dwidth("[INFO]"), bx;
            for (i2 = 0; i2 < 4; i2++) if (dwidth(lines[i2]) > maxw) maxw = dwidth(lines[i2]);
            y0 = rows / 2 - 3;
            if (y0 < 1) y0 = 1;
            bx = (wid - maxw) / 2;              /* 整块按最宽那行居中 */
            if (bx < 1) bx = 1;
            /* 整块居中，块内一律左对齐（[INFO] 也贴块的左边） */
            put_u8(w, y0, bx, "[INFO]", wid, COLOR_PAIR(95) | A_BOLD);
            for (i2 = 0; i2 < 4; i2++)
                put_u8(w, y0 + 1 + i2, bx, lines[i2], wid, g_grey);
        }
    }
    wattron(w, COLOR_PAIR(6));
    mvwhline(w, getmaxy(w) - 1, 0, ' ', wid);
    {
        char full[320];
        if (c_off > 0) fmt_to(full, sizeof full, " 上翻 %d 行   Ctrl+ALT+Q 退出控制台 ", c_off);
        else fmt_to(full, sizeof full, "%s", title);
        waddnstr(w, full, wid - 2);
    }
    wattroff(w, COLOR_PAIR(6));
    {
        int cx = ccx;
        int cy = ccy - start;              /* 光标跟文字走，不能钉在窗口底行 */
        if (cx > wid - 2) cx = wid - 2;
        if (cx < 0) cx = 0;
        if (cy < 0) cy = 0;
        if (cy >= rows) cy = rows - 1;
        if (c_off > 0) wmove(w, rows - 1, 0);
        else wmove(w, cy, cx);
    }
    {
        static int last_show = -1;
        if (c_show != last_show) { curs_set(c_show ? 1 : 0); last_show = c_show; }
    }
    wrefresh(w);
}
/* 从 /proc/<pid>/cmdline 里找这台 qemu 的串口 socket 路径：
   -chardev socket,id=vser0,path=/x.sock  或  -serial unix:/x.sock 两种写法都认 */
static int serial_path_from_pid(int pid, char *out, int n) {
    char p[PATHBUF], buf[8192];
    FILE *f;
    size_t rd, i;
    out[0] = '\0';
    fmt_to(p, sizeof p, "/proc/%d/cmdline", pid);
    f = fopen(p, "r");
    if (!f) return 0;
    rd = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[rd] = '\0';
    for (i = 0; i + 1 < rd; i++) {
        const char *arg = buf + i;
        const char *v = NULL;
        size_t len = strlen(arg);
        if (!strcmp(arg, "-serial") && i + len + 1 < rd) {
            const char *nx = arg + len + 1;
            if (!strncmp(nx, "unix:", 5)) v = nx + 5;
        } else if (!strncmp(arg, "-chardev", 8)) {
            const char *pp = strstr(arg, ",path=");
            if (pp) v = pp + 6;
        }
        if (v) {
            size_t k = 0;
            while (v[k] && v[k] != ',' && k < (size_t)n - 1) { out[k] = v[k]; k++; }
            out[k] = '\0';
            if (out[0]) return 1;
        }
        i += len;
    }
    return 0;
}

/* 串口到底挂在哪：给不出 socket 时，把真实参数写进提示 */
static void serial_arg_desc(int pid, char *out, int n) {
    char p[PATHBUF], buf[8192];
    FILE *f;
    size_t rd, i;
    out[0] = '\0';
    fmt_to(p, sizeof p, "/proc/%d/cmdline", pid);
    f = fopen(p, "r");
    if (!f) { fmt_to(out, n, "读不到进程参数"); return; }
    rd = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[rd] = '\0';
    for (i = 0; i + 1 < rd; i++) {
        const char *arg = buf + i;
        size_t len = strlen(arg);
        if (!strcmp(arg, "-serial") && i + len + 1 < rd) {
            fmt_to(out, n, "%s", arg + len + 1);
            return;
        }
        i += len;
    }
    fmt_to(out, n, "未设置 -serial");
}

void vm_start_foreground(VM *v) {
    char sockpath[PATHBUF], spec[PATHBUF];
    char *argv[MAXARGV];
    char pool[MAXARGV][PATHBUF];
    struct termios old_t, raw_t;
    WINDOW *w;
    fd_set fds;
    struct timeval tv;
    char esc_buf[8] = { 0 };
    int esc_len = 0;
    int master = -1, n;
    int dead = 0, knew = 1;
    char name_copy[64];
    pid_t pid;

    fmt_to(name_copy, sizeof name_copy, "%s", v->name);
    serial_sock_path(v->name, sockpath, sizeof sockpath);
    fmt_to(spec, sizeof spec, "auto");

    /* 只要串口 socket 能连上，就直接接控制台——不信 pid 文件，也不先起新 qemu。
       有些机器 pid 文件丢了、名字对应不上，但 qemu 明明在跑；先连 socket 最稳。 */
    pid = vm_live_pid(v);
    master = sock_connect_retry(sockpath, 0, 0);
    if (master >= 0) {
        if (pid <= 0) { int fp = 0; if (v->hda[0] && find_qemu_on_disk(v->hda, 0, &fp) && fp > 0) pid = fp; }
    } else if (pid > 0) {
        /* 进程在跑但默认路径连不上：它可能由较早的版本启动，socket 名不一样。
           先从它的命令行里把真实串口路径捞出来再试一次 */
        char alt[PATHBUF];
        if (serial_path_from_pid(pid, alt, sizeof alt) && strcmp(alt, sockpath) != 0) {
            master = sock_connect_retry(alt, 0, 0);
            if (master >= 0) fmt_to(name_copy, sizeof name_copy, "%s", v->name);
        }
        if (master < 0) {
            char bind[PATHBUF], pp[PATHBUF];
            serial_arg_desc(pid, bind, sizeof bind);
            short_path(sockpath, pp, sizeof pp, COLS - 8);
            ui_msg("虚拟机在运行 [pid %d]，串口未接入本程序\n该进程的串口参数：%s\n本程序要连接的 socket：%s\n文本控制台需要该进程由本版本启动，正常关机后重新启动即可\n图形界面用 VNC:%s:%d",
                   pid, bind, pp, v->vnc_addr, v->vnc_port);
            return;
        }
    } else {
        int pfd[2] = { -1, -1 };
        char got[32];
        pid_t mid;
        vm_fix_ports(v);
        { char pp[PATHBUF]; paused_path_for(v->name, pp, sizeof pp); unlink(pp); }
        got[0] = '\0';
        unlink(sockpath);
        vm_build_argv(v, argv, MAXARGV, pool, MAXARGV, 2, spec);
        if (pipe(pfd) != 0) { ui_msg("[启动失败] pipe"); return; }
        mid = fork();
        if (mid == 0) {
            pid_t g;
            close(pfd[0]);
            setsid();
            g = fork();
            if (g == 0) {
                char b[32];
                fmt_to(b, sizeof b, "%d\n", (int)getpid());
                if (write(pfd[1], b, strlen(b)) < 0) { }
                close(pfd[1]);
                {
                    char qlog[PATHBUF];
                    int efd;
                    { char d[PATHBUF]; runtime_dir_for(name_copy, d, sizeof d); fmt_to(qlog, sizeof qlog, "%s/%s.qemu.log", d, name_copy); }
                    efd = open(qlog, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (efd >= 0) { dup2(efd, STDERR_FILENO); close(efd); }
                }
                execvp(argv[0], argv);
                _exit(127);
            }
            _exit(0);
        }
        close(pfd[1]);
        if (mid < 0) { close(pfd[0]); ui_msg("[启动失败] 无法 fork"); return; }
        if (read(pfd[0], got, sizeof got - 1) <= 0) got[0] = '\0';
        close(pfd[0]);
        waitpid(mid, NULL, 0);
        pid = atoi(got);
        if (pid <= 0) { ui_msg("[启动失败] qemu 没起来"); return; }

        /* pid 先落盘：串口连不上也得让人知道这台在跑，
           否则下次又会起第二台 qemu 来抢同一块磁盘 */
        {
            char pidp[PATHBUF], sm[PATHBUF];
            int fd;
            pid_path_for(v->name, pidp, sizeof pidp);
            fd = open(pidp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) {
                char buf[32];
                fmt_to(buf, sizeof buf, "%d\n", (int)pid);
                if (write(fd, buf, strlen(buf)) < 0) { }
                close(fd);
            }
            suspend_path_for(v->name, sm, sizeof sm);
            unlink(sm);
        }

        master = sock_connect_retry(sockpath, 2500, pid);
        if (master < 0) {
            char eline[512];
            qemu_err_brief(name_copy, eline, sizeof eline);
            if (eline[0]) ui_msg("%s", eline);
            else ui_msg("控制台无法连接到串口，使用VNC控制");
            return;
        }
    }

    fcntl(master, F_SETFL, O_NONBLOCK);
    /* 同一台重连保留屏上历史，换了虚拟机才清，别一进去就把日志擦光 */
    if (strcmp(c_last_vm, name_copy) != 0) {
        int rr;
        ccy = 0; ccx = 0;
        memset(cgrid_main, 0, sizeof cgrid_main);
        memset(cgrid_alt, 0, sizeof cgrid_alt);
        for (rr = 0; rr < CGRID; rr++) { att_fill_row(catt_main, rr, 0); att_fill_row(catt_alt, rr, 0); }
        cgrid = cgrid_main; catt = catt_main;
        c_alt = 0;
        cur_attr = CAT_DEF;
        c_top = 0;
        c_have_screen = 0;
        c_save_y = -1;
    }

    fmt_to(c_last_vm, sizeof c_last_vm, "%s", name_copy);
    c_off = 0;
    c_show = 1;
    c_mfd = master;
    c_winch = 0;
    signal(SIGWINCH, sig_winch);

    w = newwin(LINES, COLS, 0, 0);
    g_top = w;
    keypad(w, FALSE);
    curs_set(1);
    tcgetattr(STDIN_FILENO, &old_t);
    raw_t = old_t;
    cfmakeraw(&raw_t);
    tcsetattr(STDIN_FILENO, TCSANOW, &raw_t);

    {
        char title[256];
        fmt_to(title, sizeof title, " %s - %s   Ctrl+ALT+Q / Ctrl+] 退出   VNC:%s:%d SSH:%d ",
                 v->name, v->arch, v->vnc_addr, v->vnc_port, v->ssh_port);
        while (!dead) {
            FD_ZERO(&fds);
            FD_SET(STDIN_FILENO, &fds);
            FD_SET(master, &fds);
            tv.tv_sec = 0; tv.tv_usec = 60000;
            if (select((master > STDIN_FILENO ? master : STDIN_FILENO) + 1, &fds, NULL, NULL, &tv) > 0) {
                if (FD_ISSET(master, &fds)) {
                    unsigned char buf[4096];
                    n = (int)read(master, buf, sizeof buf);
                    if (n > 0) { console_feed(buf, n); c_off = 0; knew = 1; }
                    else if (n == 0) dead = 1;      /* socket 被对端关掉 = qemu 没了 */
                }
                if (FD_ISSET(STDIN_FILENO, &fds)) {
                    unsigned char k[64];
                    n = (int)read(STDIN_FILENO, k, sizeof k);
                    if (n > 0) {
                        int i, rows_now = getmaxy(w) - 1;
                        for (i = 0; i < n; i++) {
                            unsigned char b = k[i];
                            if (b == 0x1d) { dead = 2; break; }   /* Ctrl+] 退出；Ctrl+Q 留给客机软件 */
                            if (esc_len || b == 0x1b) {
                                if (esc_len < (int)sizeof esc_buf) esc_buf[esc_len++] = b;
                                else { esc_len = 0; }
                                esc_buf[esc_len] = 0;
                                /* Ctrl+Alt+Q：终端发 ESC + 0x11，这里认作退出，普通 Ctrl+Q 不受影响 */
                                if (esc_len == 2 && esc_buf[0] == 0x1b && esc_buf[1] == 0x11) {
                                    dead = 2; esc_len = 0; break;
                                }
                                /* PgUp / PgDn：回看历史，不发给 guest */
                                if (esc_len == 4 && esc_buf[0] == 0x1b && esc_buf[1] == '[' &&
                                    esc_buf[3] == '~' && (esc_buf[2] == '5' || esc_buf[2] == '6')) {
                                    if (esc_buf[2] == '5') {
                                        c_off += rows_now - 1;
                                        if (c_off > ccy) c_off = ccy;
                                    } else {
                                        c_off -= rows_now - 1;
                                        if (c_off < 0) c_off = 0;
                                    }
                                    esc_len = 0;
                                    knew = 1;
                                    continue;
                                }
                                /* 序列结束就整段转发：ESC O x 是 3 字节；CSI 以 @..~ 收尾 */
                                if (esc_len >= 2 && esc_buf[1] == 'O') {
                                    if (esc_len == 3) {
                                        if (serial_write_all(master, (const unsigned char *)esc_buf, esc_len) < 0) break;
                                        esc_len = 0;
                                    }
                                } else if (esc_len >= 2 && b >= 0x40 && b <= 0x7e) {
                                    if (serial_write_all(master, (const unsigned char *)esc_buf, esc_len) < 0) break;
                                    esc_len = 0;
                                }
                                if (esc_len > 7) { esc_len = 0; }
                                continue;
                            }
                            if (c_off) { c_off = 0; knew = 1; }   /* 一打字就回到最新输出 */
                            {
                                /* 手机键盘的退格是 DEL(0x7F)，串口那边（UEFI Shell、多数
                                   Linux 控制台）认的是 BS(0x08)，转一下，否则删不掉字 */
                                unsigned char sb = (b == 0x7f) ? 0x08 : b;
                                if (serial_write_all(master, &sb, 1) < 0) break;
                            }
                        }
                    }
                }
            }
            /* 单独一个 Esc 不要一直攥着：超时就发给客机，别让它显得「延迟」 */
            if (esc_len == 1 && !FD_ISSET(STDIN_FILENO, &fds)) {
                unsigned char e = 0x1b;
                if (serial_write_all(master, &e, 1) < 0) break;
                esc_len = 0;
            }
            if (c_winch) {
                struct winsize nw;
                c_winch = 0;
                if (ioctl(STDIN_FILENO, TIOCGWINSZ, &nw) == 0 && nw.ws_row > 0 && nw.ws_col > 0) {
                    resizeterm(nw.ws_row, nw.ws_col);
                    close_win(w);
                    w = newwin(LINES, COLS, 0, 0);
    g_top = w;
                    if (!w) w = stdscr;
                    keypad(w, FALSE);
                    clearok(w, TRUE);
                    knew = 1;
                }
            }
            if (pid > 0 && !pid_alive(pid)) dead = 1;   /* 别用 waitpid：SIGCHLD 回收器会先把它收掉 */
            /* pid 未知（纯靠 socket 接进来的）就不看 pid，交给 socket 的 EOF 判断 */
            if (knew || dead) { console_draw(w, title); knew = 0; }
        }
        if (dead == 1) {
            char pidp[PATHBUF];
            pid_path_for(v->name, pidp, sizeof pidp);
            if (pid > 0) unlink(pidp);
            {
                char eline[512];
                qemu_err_brief(name_copy, eline, sizeof eline);
                if (eline[0]) fmt_to(title, sizeof title, " 已退出：%s ： 任意键返回 ", eline);
                else fmt_to(title, sizeof title, " 虚拟机已退出，按任意键返回 ");
            }
            console_draw(w, title);
            {
                int k;
                for (k = 0; k < 120; k++) {          /* 最多等 6 秒，也可提前按键 */
                    unsigned char t;
                    FD_ZERO(&fds);
                    FD_SET(STDIN_FILENO, &fds);
                    tv.tv_sec = 0; tv.tv_usec = 50000;
                    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0) {
                        if (read(STDIN_FILENO, &t, 1) >= 0) break;
                    }
                }
            }
        }
    }

    signal(SIGWINCH, SIG_DFL);
    c_mfd = -1;
    curs_set(0);
    tcsetattr(STDIN_FILENO, TCSANOW, &old_t);
    close_win(w);
    close(master);                 /* 串口是 qemu 自己的 socket，断开不影响它 */
    clear();
    refresh();
    if (dead == 2 && pid > 0 && pid_alive(pid)) status_set(0, "已退出控制台，虚拟机仍在运行");
    else if (dead == 2) status_set(0, "已退出控制台");
}
