#include "cqemukit.h"
#include <langinfo.h>
#include <locale.h>

/* ------------------------------------------------------------------
 * ncurses 基础组件
 * ------------------------------------------------------------------ */

unsigned g_grey = A_DIM; /* 浅灰：有 16 色时用 bright black，否则退化成 dim */
int g_utf8 = 1;          /* 终端是否 UTF-8；不是就把线框换成 ASCII */
                                /* 用 unsigned 存属性位，和 COLOR_PAIR() 的类型对齐 */

void force_palette(void) {
    /* 自己把 16 色调成固定值，换主题也不会变样；终端不支持改色就静默跳过 */
    static const int pal[16][3] = {
        {0x12,0x12,0x16}, {0xff,0x55,0x55}, {0x4e,0xc9,0x73}, {0xf2,0xc0,0x47},
        {0x42,0x85,0xf4}, {0xc7,0x61,0xd7}, {0x4c,0xd0,0xc0}, {0xd6,0xd9,0xe3},
        {0x62,0x66,0x72}, {0xcb,0x4b,0x16}, {0x66,0xdd,0x88}, {0xff,0xd0,0x60},
        {0x63,0x9f,0xff}, {0xd4,0x7d,0xe2}, {0x60,0xe0,0xd0}, {0xff,0xff,0xff}
    };
    int i;
    if (!can_change_color()) return;
    for (i = 0; i < 16; i++)
        init_color((short)i,
                   (short)(pal[i][0] * 1000 / 255),
                   (short)(pal[i][1] * 1000 / 255),
                   (short)(pal[i][2] * 1000 / 255));
}


/* SIGINT/SIGTERM：先把终端还原，再按默认行为退出，别把用户终端搞成乱码 */
void on_term_signal(int sig) {
    if (!isendwin()) endwin();
    signal(sig, SIG_DFL);
    raise(sig);
}

void ui_init(void) {
    const char *t = getenv("TERM");
    setlocale(LC_ALL, "");              /* 不设这行，nl_langinfo 永远返回 C，宽字符也算错 */
    {
        const char *cs = nl_langinfo(CODESET);
        g_utf8 = cs && (strstr(cs, "UTF") || strstr(cs, "utf"));
    }
    /* 没终端/终端太简陋（dumb），curses 画不出来也读不到键，直接说明白再退，
       不然会空转一屏乱码 */
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "需要在终端里运行（不是管道/后台）\n");
        exit(EXIT_INVALID_PARAM);
    }
    if (!t || !*t || strstr(t, "dumb")) {
        fprintf(stderr, "终端类型不对（TERM=%s），试试：export TERM=xterm-256color\n", t ? t : "未设置");
        exit(EXIT_INVALID_PARAM);
    }
    setlocale(LC_ALL, "");          /* 必须，否则中文按字节算宽度会错位 */
    initscr();
    set_escdelay(80);   /* Esc 别等 1 秒，但也要够慢终端把方向键整串送完 */
    if (has_colors()) {
        int f, b;
        start_color();
        use_default_colors();
        for (f = -1; f < 8; f++)
            for (b = -1; b < 8; b++)
                init_pair(8 + (f + 1) * 9 + (b + 1), f, b);
    }
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    /* 有些终端/输入法发的是「普通模式」方向键（CSI 形式），
       terminfo 里只认应用模式（SS3），不补上就会被当成一个孤立的 Esc 直接退页 */
    define_key("\033[A", KEY_UP);
    define_key("\033[B", KEY_DOWN);
    define_key("\033[C", KEY_RIGHT);
    define_key("\033[D", KEY_LEFT);
    define_key("\033[H", KEY_HOME);
    define_key("\033[F", KEY_END);
    define_key("\033[1~", KEY_HOME);
    define_key("\033[2~", KEY_IC);
    define_key("\033[3~", KEY_DC);
    define_key("\033[4~", KEY_END);
    define_key("\033[5~", KEY_PPAGE);
    define_key("\033[6~", KEY_NPAGE);
    curs_set(0);
    signal(SIGINT, on_term_signal);
    signal(SIGTERM, on_term_signal);
    signal(SIGHUP, on_term_signal);
    if (has_colors()) {
        start_color();
        use_default_colors();
        force_palette();
        init_pair(1, COLOR_BLUE, -1);    /* 标题 */
        init_pair(2, COLOR_YELLOW, -1);  /* 提示 */
        init_pair(3, COLOR_RED, -1);     /* 错误 */
        init_pair(4, COLOR_GREEN, -1);   /* 成功 */
        init_pair(5, COLOR_CYAN, -1);    /* 选中行 */
        init_pair(6, COLOR_BLACK, COLOR_WHITE); /* 选中整行 */
        init_pair(7, COLOR_WHITE, COLOR_RED);   /* 错误状态条 */
        if (COLORS >= 16) {
            init_pair(90, 8, -1);               /* 8 = bright black，就是浅灰 */
            init_pair(95, 15, -1);              /* 15 = 纯白，给 [INFO] 这类标签 */
            g_grey = COLOR_PAIR(90);
        }
    }
}

void ui_done(void) {
    endwin();
}

/* 按显示宽度（不是字节）输出 UTF-8；maxw<=0 表示不限制 */
int put_u8(WINDOW *w, int y, int x, const char *s, int maxw, int attr) {
    wchar_t buf[4096];
    size_t n, i;
    int used = 0;
    if (!s) return 0;
    n = mbstowcs(buf, s, sizeof buf / sizeof buf[0] - 1);
    if (n == (size_t)-1) {
        /* 串里混了半个 UTF-8 字符（日志被按字节截断就会这样）：
           把坏字节换成 ? 再画，否则整行只显示出坏字之前的一小段 */
        char clean[4096];
        size_t si = 0, ci = 0;
        while (s[si] && ci < sizeof clean - 2) {
            unsigned char c = (unsigned char)s[si];
            int len = c < 0x80 ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 0)));
            int k, ok = len > 0;
            for (k = 1; ok && k < len; k++)
                if (((unsigned char)s[si + k] & 0xC0) != 0x80) ok = 0;
            if (!ok) { clean[ci++] = '?'; si++; continue; }
            for (k = 0; k < len; k++) clean[ci++] = s[si++];
        }
        clean[ci] = '\0';
        mvwaddnstr(w, y, x, clean, maxw > 0 ? maxw : getmaxx(w) - x - 1);
        return 0;
    }
    buf[n] = L'\0';
    {
        int lim = getmaxx(w) - x - 1;
        if (lim < 1) lim = 1;
        if (maxw <= 0 || maxw > lim) maxw = lim;
    }
    wmove(w, y, x);
    if (attr) wattron(w, attr);
    for (i = 0; i < n; i++) {
        int cw = wcwidth(buf[i]);
        if (cw < 0) cw = 1;
        if (maxw > 0 && used + cw > maxw) break;
        waddnwstr(w, &buf[i], 1);
        used += cw;
    }
    if (attr) wattroff(w, attr);
    return used;
}

WINDOW *g_top;      /* 当前这一屏用的窗口，确认框直接画上去 */
void close_win(WINDOW *w) { if (g_top == w) g_top = NULL; delwin(w); }

WINDOW *mkwin(const char *title, int h, int w) {
    WINDOW *win;
    int y, x;
    if (h > LINES - 1) h = LINES - 1;
    if (w > COLS - 1) w = COLS - 1;
    if (h < 5) h = 5;
    if (w < 20) w = 20;
    y = (LINES - h) / 2;
    x = (COLS - w) / 2;
    werase(stdscr);
    wrefresh(stdscr);
    win = newwin(h, w, y, x);
    if (!win) return NULL;
    g_top = win;
    /* 和主界面一个样式：不画框，标题下面一条细横线 */
    if (title && *title) {
        put_u8(win, 0, 1, title, w - 2, A_BOLD);
        wattron(win, g_grey);
        mvwhline(win, 1, 0, ACS_HLINE, w);
        wattroff(win, g_grey);
    }
    return win;
}

void rule(WINDOW *w, int y);
void hline_grey(WINDOW *w, int y, int x0, int wd);

/* 全屏页统一头：第 1 行左边 CQemuKit，后面灰字跟页名，右边版本号；第 2 行横线
   内容从第 3 行开始，底下一行放方括号提示 —— 主页就是这套，别处照抄 */
void page_head(WINDOW *w, const char *where) {
    int x = 2 + (int)strlen(APP_NAME);
    put_u8(w, 1, 1, APP_NAME, 0, A_BOLD);
    if (where && *where) {
        x += put_u8(w, 1, x, "  ", 0, g_grey);
        put_u8(w, 1, x, where, getmaxx(w) - x - 12, g_grey);
    }
    put_right(w, 1, getmaxx(w) - 2, "v" APP_VERSION, g_grey);
    rule(w, 2);
}

void win_destroy(WINDOW *w) {
    if (!w) return;
    wborder(w, ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ');
    wrefresh(w);
    close_win(w);
    touchwin(stdscr);
    refresh();
}


int dwidth(const char *s);

/* ---- 底部状态条：不弹窗，错误整行红 ---- */
char g_status[512];
time_t g_status_at;
int g_status_err;
int g_keep_menu;          /* 1 = 这层菜单先留着窗口，调用方自己关（删除要问话时用） */
WINDOW *g_menu_w;

/* 提示的写法统一在这里收口：
   1. 句末不要句号（中英文都去掉）
   2. 只有一句话、又不带冒号的短提示，用半角方括号包起来，例如 [已保存]
   长句、多行说明保持原样，别把整段话塞进方括号 */
static void polish_hint(const char *in, char *out, size_t n) {
    const char *tail;
    size_t l;

    fmt_to(out, n, "%s", in ? in : "");
    l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == ' ' || out[l - 1] == '\t')) out[--l] = '\0';
    /* “。”是 3 字节，按后缀整体去掉 */
    tail = out[0] ? out + strlen(out) : out;
    for (;;) {
        size_t len = strlen(out);
        if (len >= 3 && !strcmp(out + len - 3, "。")) { out[len - 3] = '\0'; continue; }
        if (len >= 3 && !strcmp(out + len - 3, "．")) { out[len - 3] = '\0'; continue; }
        if (len >= 1 && out[len - 1] == '.') { out[len - 1] = '\0'; continue; }
        break;
    }
    (void)tail;
    l = strlen(out);
    if (l && out[0] != '[' && !strchr(out, '\n') && !strstr(out, "：") && dwidth(out) <= 16) {
        char inner[512];
        fmt_to(inner, sizeof inner, "%s", out);
        fmt_to(out, n, "[%s]", inner);
    }
}

void status_set(int err, const char *txt) {
    polish_hint(txt, g_status, sizeof g_status);
    if (txt && (strstr(txt, "删除") || strstr(txt, "删掉") || strstr(txt, "清空")))
        err = 2;                                  /* 2 = 危险提示，红字 */
    else if (!err && txt) {
        if (strstr(txt, "已") || strstr(txt, "成功") || strstr(txt, "完成") ||
            strstr(txt, "就绪") || strstr(txt, "继续"))
            err = 4;                              /* 4 = 成功，绿字 */
        else if (strstr(txt, "失败") || strstr(txt, "错误") || strstr(txt, "不能") ||
                 strstr(txt, "无法") || strstr(txt, "不存在") || strstr(txt, "缺少") ||
                 strstr(txt, "拒绝"))
            err = 1;                              /* 1 = 错误，红底白字 */
    }
    { size_t l = strlen(g_status); while (l && g_status[l - 1] == '\n') g_status[--l] = '\0'; }
    { size_t i; for (i = 0; g_status[i]; i++) if (g_status[i] == '\n') g_status[i] = ' '; }
    g_status_at = time(NULL);
    g_status_err = err;
}

void status_clear(void) { g_status[0] = '\0'; g_status_err = 0; }

int status_active(void) {
    return g_status[0] && time(NULL) - g_status_at <= 4;
}

/* 画状态条，没状态就画普通提示 */
/* 按显示宽度截断并补省略号：状态条放不下时至少让人看出被截了 */
static void fit_ellipsis(const char *s, int maxw, char *out, int n) {
    wchar_t buf[1024];
    size_t cnt, i;
    int used = 0, oi = 0;
    out[0] = '\0';
    if (!s) return;
    cnt = mbstowcs(buf, s, sizeof buf / sizeof buf[0] - 1);
    if (cnt == (size_t)-1) { fmt_to(out, n, "%s", s); return; }
    for (i = 0; i < cnt; i++) {
        char tmp[8];
        int cw = wcwidth(buf[i]);
        size_t bl;
        if (cw < 0) cw = 1;
        if (used + cw > maxw - 1) break;
        bl = wcrtomb(tmp, buf[i], NULL);
        if (bl == (size_t)-1 || oi + (int)bl >= n - 2) break;
        memcpy(out + oi, tmp, bl);
        oi += (int)bl;
        used += cw;
    }
    out[oi] = '\0';
    if (i < cnt) fmt_to(out + oi, n - oi, "…");
}

void status_or_hint_at(WINDOW *w, int y, const char *hint) {
    int wid = getmaxx(w);
    int pad = (getbegx(w) >= 0 && y == getmaxy(w) - 2 && getmaxx(w) < COLS) ? 1 : 0;
    if (status_active()) {
        mvwhline(w, y, pad, ' ', wid - pad * 2);
        if (g_status_err == 2) {                  /* 危险动作：红字，不铺红底 */
            put_u8(w, y, 1 + pad, g_status, wid - 2 - pad * 2, S_RED);
        } else if (g_status_err == 4) {            /* 成功：绿字 */
            put_u8(w, y, 1 + pad, g_status, wid - 2 - pad * 2, COLOR_PAIR(4) | A_BOLD);
        } else if (g_status_err == 5) {            /* 停止类提示：黄字 */
            put_u8(w, y, 1 + pad, g_status, wid - 2 - pad * 2, COLOR_PAIR(2) | A_BOLD);
        } else if (g_status_err) {
            char fit[600];
            wattron(w, COLOR_PAIR(7) | A_BOLD);
            mvwhline(w, y, pad, ' ', wid - pad * 2);
            fit_ellipsis(g_status, wid - 2 - pad * 2, fit, sizeof fit);
            put_u8(w, y, 1 + pad, fit, wid - 2 - pad * 2, COLOR_PAIR(7) | A_BOLD);
            wattroff(w, COLOR_PAIR(7) | A_BOLD);
        } else {
            put_u8(w, y, 1 + pad, g_status, wid - 2 - pad * 2, A_BOLD);
        }
    } else if (hint && *hint) {
        mvwhline(w, y, pad, ' ', wid - pad * 2);      /* 状态消失后要把旧字擦掉 */
        put_u8(w, y, 1 + pad, hint, wid - 2 - pad * 2, g_grey);
    } else {
        mvwhline(w, y, pad, ' ', wid - pad * 2);
    }
}

void ui_note(const char *text);

/* 多行说明走一个小面板：标题 + 横线 + 正文 + 底行提示，和主页同一套骨架，
   状态条只放一句话，别把三四行塞进去让人看不全 */
void ui_note(const char *text) {
    char buf[2048];
    char *lines[24];
    int n = 0, i, h, wd, maxw = 0;
    WINDOW *w;

    fmt_to(buf, sizeof buf, "%s", text ? text : "");
    {
        char *p = buf;
        while (p && *p && n < 24) {
            char *nl = strchr(p, '\n');
            lines[n++] = p;
            if (!nl) break;
            *nl = '\0';
            p = nl + 1;
        }
    }
    for (i = 0; i < n; i++) if (dwidth(lines[i]) > maxw) maxw = (int)dwidth(lines[i]);
    wd = maxw + 4;
    if (wd > COLS - 2) wd = COLS - 2;
    if (wd < 24) wd = 24;
    h = n + 4;
    if (h > LINES - 2) h = LINES - 2;
    w = mkwin("提示", h, wd);
    if (!w) return;
    keypad(w, TRUE);
    for (i = 0; i < n && 2 + i < getmaxy(w) - 1; i++)
        put_u8(w, 2 + i, 2, lines[i], getmaxx(w) - 4, 0);
    status_or_hint_at(w, getmaxy(w) - 1, "Enter [关闭]   Esc [关闭]");
    wrefresh(w);
    wtimeout(w, -1);
    for (;;) {
        int ch = wgetch(w);
        if (ch == ERR) break;
        if (ch == 27 || ch == 'q' || ch == '\n' || ch == '\r' || ch == KEY_ENTER || ch == ' ') break;
    }
    win_destroy(w);
    touchwin(stdscr);
    refresh();
}

void ui_msg(const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    int err;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (strchr(buf, '\n')) { ui_note(buf); return; }   /* 多行就别挤状态条了 */
    err = strstr(buf, "失败") || strstr(buf, "错误") || strstr(buf, "缺少") ||
          strstr(buf, "不存在") || strstr(buf, "无法") || strstr(buf, "不能") ||
          strstr(buf, "不是") || strstr(buf, "异常") || strstr(buf, "拒绝") ||
          strstr(buf, "Error") || strstr(buf, "error");
    if (strstr(buf, "已停止")) { status_set(5, "已停止"); return; }
    status_set(err ? 1 : 0, buf);
}

int ui_confirm(const char *fmt, ...) {
    char buf[1024], line[1024];
    va_list ap;
    int ch;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    { size_t i; for (i = 0; buf[i]; i++) if (buf[i] == '\n') buf[i] = ' '; }
    fmt_to(line, sizeof line, "%s [y] 确认 [n] 取消", buf);
    {
        /* 超过一行会被终端折到下一行，底行就糊了：截断加省略号 */
        int lim = COLS > 20 ? COLS : 80;
        if ((int)strlen(line) > lim - 1) {
            size_t cut = (size_t)(lim - 2);
            while (cut > 0 && (line[cut] & 0xC0) == 0x80) cut--;   /* 别把 UTF-8 切一半 */
            line[cut] = 0;
            fmt_to(line + strlen(line), sizeof line - strlen(line), "…");
        }
    }

    /* 直接写终端：curses 的 refresh() 会拿空白的 stdscr 把整屏擦掉，
       确认框就变成"另一个空界面"了。这里只动最底下一行，页面原样留着 */
    {
        FILE *tty = fopen("/dev/tty", "w");
        int yes = 0;
        if (tty) {
            fprintf(tty, "\033[%d;1H\033[0m\033[K\033[7m%s\033[0m", LINES, line);
            fflush(tty);
        }
        /* 必须是 wgetch 到"这一屏"的窗口上：
           对 stdscr 调 getch 时，ncurses 会顺手把空白的 stdscr 刷一遍，
           整屏就被擦掉了 */
        if (g_top) wtimeout(g_top, -1);
        while ((ch = wgetch(g_top ? g_top : stdscr)) != ERR) {
            if (ch == 'y' || ch == 'Y') { yes = 1; break; }
            /* 回车/空格按“不改”处理，误碰也不会把东西删掉 */
            if (ch == 'n' || ch == 'N' || ch == 27 || ch == 'q' ||
                ch == ' ' || ch == '\n' || ch == '\r' || ch == KEY_ENTER) break;
        }
        if (tty) { fclose(tty); }
        /* 那一行是绕过 curses 直接写的，它自己不知道；
           强制整窗重画一次，页面和底行提示就都回来了 */
        if (g_top) { clearok(g_top, TRUE); wrefresh(g_top); }
        status_clear();
        return yes;
    }
}

/* 输入框：默认值可编辑（Backspace 删），回车确认，Esc 取消 */
int ui_input(const char *title, const char *prompt, const char *def,
                    char *out, int outlen, int secret) {
    char buf[PATHBUF];
    char line[PATHBUF * 2];
    int len, ok = 0;
    wint_t ch;
    FILE *tty;
    WINDOW *tw = g_top ? g_top : stdscr;

    fmt_to(buf, sizeof buf, "%s", def ? def : "");
    len = (int)strlen(buf);
    curs_set(1);
    keypad(tw, TRUE);
    wtimeout(tw, -1);          /* 别继承主页那 300ms 的轮询超时，否则输入时一直被 ERR 打断 */
    tty = fopen("/dev/tty", "w");

    while (1) {
        const char *vis = buf;
        char show[PATHBUF], ptext[200];
        int pcol, vcol, avail;
        size_t skip = 0;

        if (secret) {
            int i;
            for (i = 0; i < len && i < PATHBUF - 1; i++) show[i] = '*';
            show[len] = '\0';
            vis = show;
        }
        /* 提示太长就只留「标题：」，宽度全给正在输入的字 */
        if ((int)dwidth(prompt) > COLS - 10) {
            if (title && *title) fmt_to(ptext, sizeof ptext, "%s：", title);
            else fmt_to(ptext, sizeof ptext, "输入：");
        } else {
            fmt_to(ptext, sizeof ptext, "%s", prompt);
        }
        pcol = (int)dwidth(ptext);
        avail = COLS - 2 - pcol;
        if (avail < 4) avail = 4;
        while ((int)dwidth(vis + skip) > avail) {           /* 值太长只显示尾部 */
            skip++;
            while (vis[skip] && (vis[skip] & 0xC0) == 0x80) skip++;
        }
        fmt_to(line, sizeof line, "%s", "");
        if (tty) {
            /* 只动最后一行：提示黄、内容亮白，页面一个像素都不碰 */
            fprintf(tty, "\033[%d;1H\033[0m\033[K\033[33m%s\033[0m\033[1m", LINES, ptext);
            fflush(tty);
        }
        vcol = pcol + (secret ? len : (int)dwidth(vis + skip));
        if (vcol > COLS - 2) vcol = COLS - 2;
        if (vcol < 0) vcol = 0;
        if (tty) {
            /* 值用亮白写出来 */
            fprintf(tty, "%s\033[0m\033[%d;%dH", secret ? show : (vis + skip), LINES, vcol + 1);
            fflush(tty);
        }

        if (wget_wch(tw, &ch) == ERR) continue;
        if (ch == 27) { ok = 0; break; }

        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) { ok = 1; break; }
        if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (len > 0) {
                len--;
                while (len > 0 && (buf[len] & 0xC0) == 0x80) len--;
                buf[len] = '\0';
            }
            continue;
        }
        if (ch == KEY_RESIZE) continue;
        if (ch >= KEY_MIN && ch <= KEY_MAX) continue;   /* 方向键等特殊键 */
        if (ch < 32) continue;
        {
            char mb[8];
            size_t mlen = wcrtomb(mb, (wchar_t)ch, NULL);
            if (mlen == (size_t)-1 || mlen == 0) continue;
            if (len + (int)mlen < outlen - 1 && len + (int)mlen < PATHBUF - 1) {
                memcpy(buf + len, mb, mlen);
                len += (int)mlen;
                buf[len] = '\0';
            }
        }
    }
    curs_set(0);
    if (tty) {
        fprintf(tty, "\033[%d;1H\033[K", LINES);
        fflush(tty);
        fclose(tty);
    }
    /* 最后一行是绕过 curses 写的，强制把整页重画回来 */
    if (g_top) { clearok(g_top, TRUE); wrefresh(g_top); }
    if (ok) { fmt_to(out, outlen, "%s", buf); trim(out); }
    return ok;
}

/* 就地编辑：在列表某一行上直接输入，不跳新页面。Enter 提交，Esc 取消 */
/* 终端不是 UTF-8 时，线框退成 ASCII，免得画出乱码方块 */
static const char *line_ch(void) { return g_utf8 ? "─" : "-"; }
static const char *bar_ch(void)  { return g_utf8 ? "│" : "|"; }

/* 状态词与配色：未启动 浅灰 / 已挂起 蓝 / 已暂停 黄 / 运行中 绿 / 异常 红 */
static const char *state_word(int st) {
    switch (st) {
    case 1: return "已挂起";
    case 2: return "已暂停";
    case 3: return "运行中";
    case 4: return "异常";
    default: return "未启动";
    }
}

static int state_attr(int st) {
    switch (st) {
    case 1: return COLOR_PAIR(1) | A_BOLD;
    case 2: return COLOR_PAIR(2) | A_BOLD;
    case 3: return COLOR_PAIR(4) | A_BOLD;
    case 4: return S_RED;
    default: return g_grey;
    }
}

/* >0 时输入框只清这么多列，别把右边的详情一起擦掉（主页就地新建用） */
static int g_clear_cols = 0;
static void vm_share_note(const VM *v, char *note, int n);
static int put_wrap(WINDOW *w, int y, int x, int wd, const char *s, int attr, int maxlines, int *trunc);
static int cfg_left_cols(void);
static void cfg_paint_desc(WINDOW *w, int idx);

int inline_text(WINDOW *w, int y, int x, const char *init,
                       char *out, int outlen, int secret, int digits) {
    char buf[PATHBUF];
    int len, maxw = getmaxx(w) - x - 2;
    if (g_clear_cols > 0 && g_clear_cols < maxw) maxw = g_clear_cols;
    wint_t wc;
    int fresh = 1;          /* 直接敲字就替换旧值，按退格才改旧值 */

    fmt_to(buf, sizeof buf, "%s", init ? init : "");
    len = (int)strlen(buf);
    curs_set(1);
    while (1) {
        char show[PATHBUF];
        int i;
        if (secret) {
            for (i = 0; i < len && i < PATHBUF - 1; i++) show[i] = '*';
            show[len > 0 ? len : 0] = '\0';
        } else fmt_to(show, sizeof show, "%s", buf);
        wmove(w, y, x);
        if (g_clear_cols > 0) {
            int k;
            for (k = 0; k < maxw; k++) mvwaddch(w, y, x + k, ' ');
        } else wclrtoeol(w);
        if (maxw > 0) put_u8(w, y, x, show, maxw, A_BOLD);
        {
            int cx = x + (int)dwidth(show);
            if (cx > getmaxx(w) - 2) cx = getmaxx(w) - 2;
            wmove(w, y, cx);
        }
        wrefresh(w);

        if (wget_wch(w, &wc) == ERR) { if (getmaxx(w) != COLS) { } continue; }
        if (wc == 27) { curs_set(0); return 0; }
        if (wc == '\n' || wc == '\r' || wc == KEY_ENTER) {
            curs_set(0);
            fmt_to(out, outlen, "%s", buf);
            trim(out);
            return 1;
        }
        if (wc == 0x15) { len = 0; buf[0] = '\0'; fresh = 1; continue; }   /* Ctrl+U 清空 */
        if (wc == KEY_BACKSPACE || wc == 127 || wc == 8) {
            fresh = 0;
            if (len > 0) {
                len--;
                while (len > 0 && (buf[len] & 0xC0) == 0x80) len--;
                buf[len] = '\0';
            }
            continue;
        }
        if (wc >= KEY_MIN && wc <= KEY_MAX) continue;
        if (wc < 32) continue;
        if (digits && !(wc >= L'0' && wc <= L'9')) continue;   /* 数字项就别让它打进去 */
        {
            char mb[8];
            size_t mlen = wcrtomb(mb, (wchar_t)wc, NULL);
            if (mlen == (size_t)-1 || mlen == 0) continue;
            if (fresh) { len = 0; buf[0] = '\0'; fresh = 0; }
            if (len + (int)mlen < outlen - 1 && len + (int)mlen < PATHBUF - 1) {
                memcpy(buf + len, mb, mlen);
                len += (int)mlen;
                buf[len] = '\0';
            }
        }
    }
}

/* 通用列表菜单，返回下标，Esc/q 返回 -1 */
/* 带"删除/强制/覆盖"字样的菜单项一律标红，手别抖 */
int item_danger(const char *s) {
    return s && (strstr(s, "删除") || strstr(s, "删掉") || strstr(s, "清空") ||
                 strstr(s, "覆盖") || strstr(s, "强制") || strstr(s, "丢弃"));
}
unsigned item_attr(const char *s) { return item_danger(s) ? S_RED : 0; }

int ui_menu_hdr(const char *title, const char *header,
                      const char *const *items, int n) {
    WINDOW *w;
    int top = 0, sel = 0, ch, i;
    int hdr_lines = 0, list_y, rows;

    /* 先算头部行数：按换行切 */
    if (header && *header) {
        const char *p = header;
        hdr_lines = 1;
        while ((p = strchr(p, '\n')) != NULL) { hdr_lines++; p++; }
    }
    /* 整屏：头 2 行 + 说明 + 列表 + 底线，和主页一样的排法 */
    w = newwin(LINES, COLS, 0, 0);
    if (!w) return -1;
    g_top = w;
    keypad(w, TRUE);
    werase(w);
    page_head(w, title);

    if (header && *header) {
        const char *p = header;
        int ln = 0;
        char linebuf[PATHBUF * 2];
        int maxlen = COLS - 3;
        if (maxlen < 4) maxlen = 4;
        wattron(w, g_grey);
        while (ln < hdr_lines && 3 + ln < LINES - 3) {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len > (size_t)maxlen) len = (size_t)maxlen;
            memcpy(linebuf, p, len);
            linebuf[len] = '\0';
            put_u8(w, 3 + ln, 1, linebuf, COLS - 2, 0);
            ln++;
            if (!nl) break;
            p = nl + 1;
        }
        wattroff(w, g_grey);
    }
    if (hdr_lines) hline_grey(w, 3 + hdr_lines, 1, COLS - 3);
    list_y = 3 + hdr_lines + (hdr_lines ? 1 : 0);
    rows = LINES - 2 - list_y;
    if (rows < 1) rows = 1;

    {
        int need = 1, last_act = -1;
        while (1) {
            if (need) {
                for (i = 0; i < rows; i++) {
                    int idx = top + i;
                    int y = list_y + i;
                    if (y > LINES - 2) break;
                    mvwhline(w, y, 0, ' ', COLS);
                    if (idx >= n) continue;
                    if (idx == sel) {
                        wattron(w, COLOR_PAIR(6));
                        mvwhline(w, y, 0, ' ', COLS);
                        wattroff(w, COLOR_PAIR(6));
                        put_u8(w, y, 1, items[idx], COLS - 3, COLOR_PAIR(6) | A_BOLD);
                    } else {
                        put_u8(w, y, 1, items[idx], COLS - 3, item_attr(items[idx]));
                    }
                }
                {
                    const char *hint = "↑↓ [选择]   Enter [确认]   Esc [返回]";
                    if (dwidth(hint) > COLS - 14) hint = "↑↓ [选择]  Enter [确认]  Esc [返回]";
                    status_or_hint_at(w, LINES - 1, hint);
                }
                if (n > rows && !status_active()) {
                    char hint[32];
                    fmt_to(hint, sizeof hint, "%d/%d", sel + 1, n);
                    put_right(w, LINES - 1, COLS - 2, hint, g_grey);
                }
                wrefresh(w);
                need = 0;
                last_act = status_active();
            }

            wtimeout(w, 350);
            ch = wgetch(w);
            if (ch == ERR) {
                int act = status_active();
                if (act != last_act) { need = 1; last_act = act; }
                continue;
            }
            if (ch == KEY_RESIZE) {
                wresize(w, LINES, COLS);
                werase(w);
                page_head(w, title);
                rows = LINES - 2 - list_y;
                if (rows < 1) rows = 1;
                if (sel >= top + rows) top = sel - rows + 1;
                need = 1;
                continue;
            }
            if (ch == 27 || ch == 'q') { sel = -1; break; }
            if (ch == KEY_UP || ch == 'k' || ch == 'K') {
                if (sel > 0) sel--;
                if (sel < top) top = sel;
                need = 1;                      /* 整列表重画，别用增量重绘 */
            } else if (ch == KEY_DOWN || ch == 'j' || ch == 'J') {
                if (sel < n - 1) sel++;
                if (sel >= top + rows) top = sel - rows + 1;
                need = 1;
            } else if (ch == 'g' || ch == KEY_HOME) {
                sel = 0; top = 0; need = 1;
            } else if (ch == 'G' || ch == KEY_END) {
                sel = n - 1; top = sel - rows + 1; if (top < 0) top = 0; need = 1;
            } else if (ch == KEY_PPAGE) {
                sel -= rows; if (sel < 0) sel = 0;
                top = sel;
                need = 1;
            } else if (ch == KEY_NPAGE) {
                sel += rows; if (sel > n - 1) sel = n - 1;
                if (sel >= top + rows) top = sel - rows + 1;
                need = 1;
            } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
                break;
            }
        }
    }
    if (g_keep_menu) { g_keep_menu = 0; g_menu_w = w; return sel; }
    win_destroy(w);
    return sel;
}

int ui_menu(const char *title, const char *const *items, int n) {
    return ui_menu_hdr(title, NULL, items, n);
}

/* 文本翻页查看 */
void ui_pager(const char *title, char *const *lines, int n) {
    WINDOW *w;
    int top = 0, ch, rows, i;
    w = newwin(LINES, COLS, 0, 0);
    if (!w) return;
    g_top = w;
    keypad(w, TRUE);
    werase(w);
    page_head(w, title);
    rows = LINES - 4;
    while (1) {
        for (i = 0; i < rows; i++) {
            int idx = top + i;
            mvwhline(w, 3 + i, 0, ' ', COLS);
            if (idx < n) {
                const char *ln = lines[idx];
                if (ln[0] == '\x01') {
                    int x = 2 + (int)dwidth(ln + 1);
                    put_u8(w, 3 + i, 1, ln + 1, COLS - 2, A_BOLD);
                    hline_grey(w, 3 + i, x, COLS - 2 - x);
                } else put_u8(w, 3 + i, 1, ln, COLS - 2, 0);
            }
        }
        {
            const char *hint = "↑↓ [滚动]   PgUp/PgDn [翻页]   q/Esc [返回]";
            if (dwidth(hint) > COLS - 2) hint = "↑↓ [滚动]  PgUp/PgDn [翻页]  Esc [返回]";
            status_or_hint_at(w, LINES - 1, hint);
        }
        if (n > rows) {
            char pos[32];
            fmt_to(pos, sizeof pos, "%d/%d", top + 1, n);
            if (!status_active()) put_right(w, LINES - 1, COLS - 2, pos, g_grey);
        }
        wrefresh(w);
        ch = wgetch(w);
        if (ch == KEY_RESIZE) {
            wresize(w, LINES, COLS);
            werase(w);
            page_head(w, title);
            rows = LINES - 4;
            if (rows < 1) rows = 1;
            if (top > n - rows) top = n - rows > 0 ? n - rows : 0;
            continue;
        }
        if (ch == 27 || ch == 'q') break;
        if (ch == KEY_UP && top > 0) top--;
        if (ch == KEY_DOWN && top < n - rows) top++;
        if (ch == KEY_PPAGE) { top -= rows; if (top < 0) top = 0; }
        if (ch == KEY_NPAGE) { top += rows; if (top > n - rows) top = n - rows > 0 ? n - rows : 0; }
    }
    win_destroy(w);
}

/* ------------------------------------------------------------------
 * 文件选择器
 * ------------------------------------------------------------------ */

int ent_cmp(const void *a, const void *b) {
    const FEnt *x = a, *y = b;
    if (x->isdir != y->isdir) return y->isdir - x->isdir;   /* 目录优先 */
    return strcasecmp(x->name, y->name);
}

int ext_match(const char *name, const char *ext) {
    size_t nl, el;
    if (!ext || !*ext) return 1;
    nl = strlen(name);
    el = strlen(ext);
    if (nl < el) return 0;
    return strcasecmp(name + nl - el, ext) == 0;
}

int scan_dir(const char *dir, const char *ext, FEnt **out) {
    DIR *d;
    struct dirent *e;
    FEnt *list = NULL;
    int n = 0, cap = 0;

    d = opendir(dir);
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        char full[PATHBUF];
        struct stat st;
        if (!strcmp(e->d_name, ".")) continue;
        if (!strcmp(e->d_name, "..")) continue;
        if (e->d_name[0] == '.' && !ext_match(e->d_name, ext)) continue;
        fmt_to(full, sizeof full, "%s/%s", dir, e->d_name);
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (n + 1 >= cap) {
                int ncap = cap ? cap * 2 : 64;
                FEnt *nl = realloc(list, ncap * sizeof(FEnt));
                if (!nl) break;                 /* 扩不动就先把已读到的交出去，别丢指针 */
                list = nl;
                cap = ncap;
            }
            fmt_to(list[n].name, sizeof list[n].name, "%s", e->d_name);
            list[n].isdir = 1;
            list[n].size = 0;
            n++;
        } else if (S_ISREG(st.st_mode) && ext_match(e->d_name, ext)) {
            if (n + 1 >= cap) {
                int ncap = cap ? cap * 2 : 64;
                FEnt *nl = realloc(list, ncap * sizeof(FEnt));
                if (!nl) break;
                list = nl;
                cap = ncap;
            }
            fmt_to(list[n].name, sizeof list[n].name, "%s", e->d_name);
            list[n].isdir = 0;
            list[n].size = (long long)st.st_size;
            n++;
        }
    }
    closedir(d);
    if (list) qsort(list, n, sizeof(FEnt), ent_cmp);
    *out = list;
    return n;
}


/* 底行常驻提示：不切屏、不阻塞，用来显示“正在保存内存… 已 N 秒” */
void tty_line_msg(const char *msg) {
    FILE *tty = fopen("/dev/tty", "w");
    char line[520];
    fmt_to(line, sizeof line, " %s", msg);
    if (tty) {
        fprintf(tty, "\033[%d;1H\033[0m\033[K\033[33m%.*s\033[0m", LINES,
                (int)(COLS > 2 ? COLS - 1 : COLS), line);
        fflush(tty);
        fclose(tty);
    }
}

void tty_line_clear(void) {
    if (g_top) { clearok(g_top, TRUE); wrefresh(g_top); }
}

void flash_err(const char *msg) {
    FILE *tty = fopen("/dev/tty", "w");
    char line[520];
    fmt_to(line, sizeof line, " %s", msg);
    if (tty) {
        /* 红底白字，只占最后一行；不触碰页面，页面保持原样 */
        fprintf(tty, "\033[%d;1H\033[0m\033[K\033[7m%.*s\033[0m", LINES,
                (int)(COLS > 2 ? COLS - 1 : COLS), line);
        fflush(tty);
        fclose(tty);
    }
    napms(700);
    if (g_top) { clearok(g_top, TRUE); wrefresh(g_top); }
}

int ui_input_port(const char *what, int *val) {
    char t[32];
    fmt_to(t, sizeof t, "%d", *val > 0 ? *val : 2222);
    while (1) {
        if (!ui_input(what, "端口 [1024-65535，0 关闭]：", t, t, sizeof t, 0)) return 0;
        if (!t[0] || !strcmp(t, "0")) { *val = 0; return 1; }
        {
            const char *p;
            int ok = 1, v;
            for (p = t; *p; p++) if (*p < '0' || *p > '9') { ok = 0; break; }
            v = atoi(t);
            if (!ok) { flash_err("端口该项只能填写数字"); continue; }
            if (v < 1024 || v > 65535) { flash_err("端口要在 1024-65535"); continue; }
            *val = v;
            return 1;
        }
    }
}
int ui_browse(const char *title, const char *start, const char *ext,
                     char *out, int outlen, int dir_mode) {
    char cur[PATHBUF];
    int ret = 0;
    if (start && dir_exists(start)) fmt_to(cur, sizeof cur, "%s", start);
    else if (app_is_termux()) fmt_to(cur, sizeof cur, "%s", "/storage/emulated/0");   /* Termux 的“平台默认” */
    else {
        char dl[PATHBUF];
        fmt_to(dl, sizeof dl, "%s/Downloads", HOME_DIR);
        fmt_to(cur, sizeof cur, "%s", dir_exists(dl) ? dl : HOME_DIR);
    }

    while (1) {
        FEnt *list = NULL;
        int n, i, sel = 0, ch, top = 0;
        char **items;
        char status[PATHBUF * 2];
        WINDOW *w;
        int rows;

        int base;
        n = scan_dir(cur, ext, &list);
        items = calloc(n + 3, sizeof(char *));
        base = dir_mode ? 2 : 1;
        items[0] = strdup("..");
        if (dir_mode) {
            char sel_cur[PATHBUF * 2];
            fmt_to(sel_cur, sizeof sel_cur, "使用当前目录：%s", cur);
            items[1] = strdup(sel_cur);
        }
        for (i = 0; i < n; i++) {
            char line[400];
            char sz[32];
            if (list[i].isdir)
                fmt_to(line, sizeof line, "  %s/", list[i].name);
            else {
                fmt_bytes(sz, sizeof sz, list[i].size);
                fmt_to(line, sizeof line, "  %s    (%s)", list[i].name, sz);
            }
            items[i + base] = strdup(line);
        }
        fmt_to(status, sizeof status, "当前目录：%s%s", cur,
                 dir_mode ? "    [目录] Enter [进入下一层]  p [手输路径]" : "");

        w = newwin(LINES, COLS, 0, 0);
        if (!w) return -1;
        g_top = w;
        keypad(w, TRUE);
        werase(w);
        page_head(w, title);
        put_u8(w, 3, 1, status, COLS - 2, g_grey);
        rows = LINES - 6;
        if (rows < 1) rows = 1;

        while (1) {
            for (i = 0; i < rows; i++) {
                int idx = top + i;
                mvwhline(w, 4 + i, 0, ' ', COLS);
                if (idx >= n + base) continue;
                if (idx == sel) {
                    wattron(w, COLOR_PAIR(6));
                    mvwhline(w, 4 + i, 0, ' ', COLS);
                    put_u8(w, 4 + i, 1, items[idx], COLS - 2, COLOR_PAIR(6) | A_BOLD);
                    wattroff(w, COLOR_PAIR(6));
                } else {
                    put_u8(w, 4 + i, 1, items[idx], COLS - 2, 0);
                }
            }
            {
                const char *hint = "↑↓ [选择]   Enter [进入]   p [手输路径]   Esc [取消]";
                if (dwidth(hint) > COLS - 2) hint = "↑↓ [选择]  Enter [进入]  p [手输]  Esc [取消]";
                status_or_hint_at(w, LINES - 1, hint);
            }
            wrefresh(w);

            ch = wgetch(w);
            if (ch == 27 || ch == 'q') goto done;
            if (ch == KEY_UP && sel > 0) { sel--; if (sel < top) top = sel; }
            else if (ch == KEY_DOWN && sel < n + base - 1) { sel++; if (sel >= top + rows) top = sel - rows + 1; }
            else if (ch == 'p' || ch == 'P') {
                char tmp[PATHBUF];
                fmt_to(tmp, sizeof tmp, "%s", cur);
                if (ui_input("手动输入路径", "直接输入完整路径（可留空取消）", tmp, tmp, sizeof tmp, 0)) {
                    if (dir_exists(tmp)) fmt_to(cur, sizeof cur, "%s", tmp);
                    else if (file_exists(tmp)) {
                        fmt_to(out, outlen, "%s", tmp);
                        ret = 1;
                        goto done;
                    }
                }
            } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
                if (sel == 0) {
                    char *slash = strrchr(cur, '/');
                    if (slash && slash != cur) *slash = '\0';
                    else if (slash == cur) cur[1] = '\0';
                    top = 0; sel = 0;
                    break;
                } else if (dir_mode && sel == 1) {
                    fmt_to(out, outlen, "%s", cur);
                    ret = 1;
                    goto done;
                } else {
                    char full[PATHBUF];
                    int li = sel - base;
                    fmt_to(full, sizeof full, "%s/%s", cur, list[li].name);
                    if (list[li].isdir) {
                        fmt_to(cur, sizeof cur, "%s", full);
                        top = 0; sel = 0;
                        break;
                    } else {
                        fmt_to(out, outlen, "%s", full);
                        ret = 1;
                        goto done;
                    }
                }
            }
        }
        win_destroy(w);
        for (i = 0; i < n + 3; i++) free(items[i]);
        free(items);
        free(list);
        continue;
done:
        win_destroy(w);
        for (i = 0; i < n + 3; i++) free(items[i]);
        free(items);
        free(list);
        return ret;
    }
}
/* ------------------------------------------------------------------
 * 菜单
 * ------------------------------------------------------------------ */
static const char *ARCH_ITEMS[] = {"x86_64（64 位 PC）", "i386（32 位 PC）", "aarch64（ARM64）", "ppc（PowerPC）"};
static const char *ARCH_VALS[] = {"x86_64", "i386", "aarch64", "ppc"};

static const char *MACHINE_X86[] = {"(默认)", "pc（i440fx）", "q35"};
static const char *MACHINE_X86_V[] = {"", "pc", "q35"};
static const char *MACHINE_ARM[] = {"virt"};
static const char *MACHINE_ARM_V[] = {"virt"};
static const char *MACHINE_PPC[] = {"(默认)", "mac99", "g3beige", "pegasos2", "amigaone", "sam460ex"};
static const char *MACHINE_PPC_V[] = {"", "mac99", "g3beige", "pegasos2", "amigaone", "sam460ex"};

static const char *CPU_X86[] = {"(默认)", "qemu64", "qemu32", "base", "max", "Snowridge", "Cooperlake",
    "Cascadelake-Server", "Skylake-Server", "Skylake-Client", "Broadwell", "Haswell",
    "IvyBridge", "SandyBridge", "Westmere", "Nehalem", "n270", "Penryn", "core2duo",
    "coreduo", "Conroe", "pentium3", "pentium2", "pentium", "486"};
static const char *CPU_X86_V[] = {"", "qemu64", "qemu32", "base", "max", "Snowridge", "Cooperlake",
    "Cascadelake-Server", "Skylake-Server", "Skylake-Client", "Broadwell", "Haswell",
    "IvyBridge", "SandyBridge", "Westmere", "Nehalem", "n270", "Penryn", "core2duo",
    "coreduo", "Conroe", "pentium3", "pentium2", "pentium", "486"};
static const char *CPU_ARM[] = {"max", "cortex-a76", "cortex-a72", "cortex-a57", "cortex-a55",
    "cortex-a53", "cortex-a35", "cortex-a15", "cortex-a9", "cortex-a8", "cortex-a7",
    "cortex-m55", "cortex-m33", "cortex-m7", "cortex-m4", "cortex-m3", "cortex-m0",
    "cortex-r52", "cortex-r5f", "cortex-r5"};
static const char *CPU_ARM_V[] = {"max", "cortex-a76", "cortex-a72", "cortex-a57", "cortex-a55",
    "cortex-a53", "cortex-a35", "cortex-a15", "cortex-a9", "cortex-a8", "cortex-a7",
    "cortex-m55", "cortex-m33", "cortex-m7", "cortex-m4", "cortex-m3", "cortex-m0",
    "cortex-r52", "cortex-r5f", "cortex-r5"};
static const char *CPU_PPC[] = {"g3", "460ex", "e500v2", "7457", "g4", "604e", "603e"};
static const char *CPU_PPC_V[] = {"g3", "460ex", "e500v2", "7457", "g4", "604e", "603e"};

static const char *NIC_ITEMS[] = {"(不接网卡)", "e1000e", "igb", "e1000", "e1000-82545em",
    "e1000-82544gc", "i82801", "i82562", "i82559er", "i82558b", "i82557c", "i82551",
    "i82550", "rtl8139", "pcnet", "ne2k_pci", "vmxnet3", "virtio-net-pci",
    "virtio-net-pci-transitional"};
static const char *NIC_VALS[] = {"", "e1000e", "igb", "e1000", "e1000-82545em",
    "e1000-82544gc", "i82801", "i82562", "i82559er", "i82558b", "i82557c", "i82551",
    "i82550", "rtl8139", "pcnet", "ne2k_pci", "vmxnet3", "virtio-net-pci",
    "virtio-net-pci-transitional"};

static const char *AUDIO_ITEMS[] = {"未启用", "hda-duplex", "ac97", "sb16", "es1370", "cs4231a", "adlib"};
static const char *AUDIO_VALS[] = {"none", "hda-duplex", "ac97", "sb16", "es1370", "cs4231a", "adlib"};

int find_index(const char *const *vals, int n, const char *val) {
    int i;
    for (i = 0; i < n; i++) if (!strcmp(vals[i], val)) return i;
    return 0;
}

/* 纯方向键选择：只改值，不让人手打 */
int pick_value(const char *title, const char *cur, const char *const *items,
                      const char *const *vals, int n, char *dst, int dstn) {
    int i = find_index(vals, n, cur);
    int sel = ui_menu_hdr(title, cur[0] ? cur : "(空)", items, n);
    if (sel < 0) return 0;
    (void)i;
    fmt_to(dst, dstn, "%s", vals[sel]);
    return 1;
}

/* 数字输入：直接在底行敲，Esc 取消；不是数字或越界就提示重来 */
int ui_num(const char *title, const char *what, int min, int max, int step, int *val) {
    char t[32], prompt[160], msg[160];
    (void)step;
    fmt_to(t, sizeof t, "%d", *val);
    fmt_to(prompt, sizeof prompt, "%s（%d-%d）：", what, min, max);
    while (1) {
        const char *p;
        int ok = 1, v;
        if (!ui_input(title, prompt, t, t, sizeof t, 0)) return 0;
        if (!t[0]) continue;                       /* 什么都没输就再问一次 */
        for (p = t; *p; p++) if (*p < '0' || *p > '9') { ok = 0; break; }
        if (!ok) { flash_err("该项只能填写数字"); continue; }
        v = atoi(t);
        if (v < min || v > max) {
            fmt_to(msg, sizeof msg, "%s要在 %d-%d 之间", what, min, max);
            flash_err(msg);
            continue;
        }
        *val = v;
        return 1;
    }
}

void menu_arch(void) {
    int sel = ui_menu_hdr("架构", vm.arch, ARCH_ITEMS, 4);
    if (sel < 0) return;
    fmt_to(vm.arch, sizeof vm.arch, "%s", ARCH_VALS[sel]);
    if (!strcmp(vm.arch, "aarch64")) {
        fmt_to(vm.machine, sizeof vm.machine, "virt");
        fmt_to(vm.cpu, sizeof vm.cpu, "max");
        fmt_to(vm.gpu, sizeof vm.gpu, "VGA");
    } else if (!strcmp(vm.arch, "ppc")) {
        fmt_to(vm.machine, sizeof vm.machine, "mac99");
        fmt_to(vm.cpu, sizeof vm.cpu, "g3");
        vm.gpu[0] = '\0';
    } else {
        fmt_to(vm.machine, sizeof vm.machine, "pc");
        fmt_to(vm.cpu, sizeof vm.cpu, "qemu64");
        fmt_to(vm.gpu, sizeof vm.gpu, "std");
    }
}

void menu_machine(void) {
    if (!strcmp(vm.arch, "aarch64")) pick_value("主板", vm.machine, MACHINE_ARM, MACHINE_ARM_V, 1, vm.machine, sizeof vm.machine);
    else if (!strcmp(vm.arch, "ppc")) pick_value("主板", vm.machine, MACHINE_PPC, MACHINE_PPC_V, 6, vm.machine, sizeof vm.machine);
    else pick_value("主板", vm.machine, MACHINE_X86, MACHINE_X86_V, 3, vm.machine, sizeof vm.machine);
}

void menu_cpu(void) {
    int n = (int)(sizeof CPU_X86 / sizeof CPU_X86[0]);
    if (!strcmp(vm.arch, "aarch64")) pick_value("CPU 型号", vm.cpu, CPU_ARM, CPU_ARM_V, 20, vm.cpu, sizeof vm.cpu);
    else if (!strcmp(vm.arch, "ppc")) pick_value("CPU 型号", vm.cpu, CPU_PPC, CPU_PPC_V, 7, vm.cpu, sizeof vm.cpu);
    else pick_value("CPU 型号", vm.cpu, CPU_X86, CPU_X86_V, n, vm.cpu, sizeof vm.cpu);
}

void menu_cores(void) {
    char items[16][48];
    const char *p[16];
    int i, n = 0, sel;
    for (i = 1; i <= host_cores() && i <= 8; i++) {
        fmt_to(items[n], sizeof items[i], "%d 核 / 每核 %d 线程（共 %d vCPU）", i, vm.threads, i * vm.threads);
        p[n] = items[n];
        n++;
    }
    sel = ui_menu_hdr("核心数与线程", "↑↓ 选择，按 T 修改每核线程数", p, n);
    if (sel >= 0) vm.cores = sel + 1;
}

void menu_threads(void) {
    int t = vm.threads;
    if (ui_num("每核线程数", "线程", 1, 4, 1, &t)) vm.threads = t;
}

void menu_mem(void) {
    const char *items[] = {"自动（可用内存 - 100M）", "512 MB", "1024 MB", "2048 MB",
        "3072 MB", "4096 MB", "6144 MB", "8192 MB", "12288 MB", "16384 MB", "自定义（手动输入 MB）"};
    int sel = ui_menu_hdr("内存", vm.mem_auto ? "自动" : "固定", items, 11);
    if (sel < 0) return;
    if (sel == 0) { vm.mem_auto = 1; return; }
    vm.mem_auto = 0;
    if (sel == 10) {
        char t[32];
        fmt_to(t, sizeof t, "%d", vm.mem > 0 ? vm.mem : 2048);
        while (1) {
            int m;
            if (!ui_input("内存大小", "直接输 MB 数，至少 256", t, t, sizeof t, 0)) return;
            m = atoi(t);
            if (m < 256) { flash_err("内存至少 256 MB"); continue; }
            if (m > host_avail_mb()) {
                char msg[96];
                fmt_to(msg, sizeof msg, "超过本机可用内存 %d MB", host_avail_mb());
                flash_err(msg);
                continue;
            }
            vm.mem = m;
            return;
        }
    }
    {
        static const int table[] = {0, 512, 1024, 2048, 3072, 4096, 6144, 8192, 12288, 16384};
        if (sel > 0 && sel < (int)(sizeof table / sizeof table[0])) vm.mem = table[sel];
        else vm.mem = 2048;
    }
}

void menu_gpu(void) {
    const char *items[] = {"-vga std（默认）", "-device VGA", "-device cirrus-vga", "-device qxl-vga",
        "-device virtio-vga", "-device virtio-gpu", "不设显卡"};
    const char *vals[] = {"std", "VGA", "cirrus-vga", "qxl-vga", "virtio-vga", "virtio-gpu", ""};
    pick_value("显卡", vm.gpu, items, vals, 7, vm.gpu, sizeof vm.gpu);
}

void menu_audio(void) {
    pick_value("声卡", vm.audio, AUDIO_ITEMS, AUDIO_VALS, 7, vm.audio, sizeof vm.audio);
}

void menu_nic(void) {
    pick_value("网卡", vm.nic, NIC_ITEMS, NIC_VALS, 19, vm.nic, sizeof vm.nic);
}

/* 把 QEMU 的 c/d/a/n 翻译成用户看得懂的设备名 */
void boot_value(char *out, int n) {
    const char *p;
    char tmp[256];
    out[0] = '\0';
    if (!vm.boot[0]) { fmt_to(out, n, "[默认]"); return; }
    for (p = vm.boot; *p; p++) {
        const char *name = NULL;
        if (*p == 'c') name = vm.hda[0] ? "[HardDisk A]" : (vm.hda2[0] ? "[HardDisk B]" : "[硬盘]");
        else if (*p == 'd') name = vm.cdrom[0] ? "[CDROM A]" : (vm.cdrom2[0] ? "[CDROM B]" : "[光盘]");
        else if (*p == 'a') name = vm.fda[0] ? "[Floppy A]" : (vm.fdb[0] ? "[Floppy B]" : "[软盘]");
        else if (*p == 'n') name = "[网络]";
        if (!name) continue;
        if (out[0]) { fmt_to(tmp, sizeof tmp, "%s %s", out, name); fmt_to(out, n, "%s", tmp); }
        else fmt_to(out, n, "%s", name);
    }
    if (!out[0]) fmt_to(out, n, "[默认]");
}

void menu_boot(void) {
    const char *items[] = {"[默认]", "[HardDisk A]", "[HardDisk B]", "[CDROM A]",
                           "[CDROM B]", "[Floppy A]", "[Floppy B]", "[网络]"};
    const char *vals[] = {"", "cd", "cd", "dc", "dc", "ac", "ac", "nc"};
    char cur[256];
    int sel;
    boot_value(cur, sizeof cur);
    sel = ui_menu_hdr("启动顺序", cur, items, 8);
    if (sel < 0) return;
    fmt_to(vm.boot, sizeof vm.boot, "%s", vals[sel]);
}

void menu_firmware(void) {
    const char *items[] = {"默认 BIOS（bios.bin）", "UEFI / OVMF（x86）",
        "不使用固件参数", "选择自定义 BIOS 文件", "选择自定义 OVMF CODE", "选择自定义 OVMF VARS"};
    int sel = ui_menu_hdr("固件", vm.firmware, items, 6);
    if (sel < 0) return;
    if (sel == 0) fmt_to(vm.firmware, sizeof vm.firmware, "default");
    else if (sel == 1) fmt_to(vm.firmware, sizeof vm.firmware, "uefi");
    else if (sel == 2) fmt_to(vm.firmware, sizeof vm.firmware, "none");
    else if (sel == 3) ui_browse("选择 BIOS 文件", "/storage/emulated/0", ".bin", vm.bios_file, sizeof vm.bios_file, 0);
    else if (sel == 4) ui_browse("选择 OVMF CODE", "/storage/emulated/0", ".fd", vm.code_file, sizeof vm.code_file, 0);
    else if (sel == 5) ui_browse("选择 OVMF VARS", "/storage/emulated/0", ".fd", vm.vars_file, sizeof vm.vars_file, 0);
}

void menu_display(void) {
    const char *items[] = {"VNC（本地 unix socket）", "VNC（TCP，可外部连）", "SPICE",
        "SDL 窗口", "GTK 窗口", "无显示", "VNC 密码", "VNC/IP 与端口", "SPICE 端口"};
    int sel = ui_menu_hdr("显示", vm.display, items, 9);
    if (sel < 0) return;
    switch (sel) {
    case 0: fmt_to(vm.display, sizeof vm.display, "vnc"); vm.vnc_ext = 0; break;
    case 1: fmt_to(vm.display, sizeof vm.display, "vnc"); vm.vnc_ext = 1; break;
    case 2: fmt_to(vm.display, sizeof vm.display, "spice"); break;
    case 3: fmt_to(vm.display, sizeof vm.display, "sdl"); break;
    case 4: fmt_to(vm.display, sizeof vm.display, "gtk"); break;
    case 5: fmt_to(vm.display, sizeof vm.display, "none"); break;
    case 6: {
        char tmp[32];
        fmt_to(tmp, sizeof tmp, "%s", vm.vnc_pass);
        if (ui_input("VNC 密码", "直接输入，留空表示不要密码", tmp, tmp, sizeof tmp, 0))
            fmt_to(vm.vnc_pass, sizeof vm.vnc_pass, "%s", tmp);
        break;
    }
    case 7: {
        char tmp[32];
        fmt_to(tmp, sizeof tmp, "%s", vm.vnc_addr);
        while (ui_input("VNC 监听地址", "比如 127.0.0.1 或 0.0.0.0", tmp, tmp, sizeof tmp, 0)) {
            char why[128];
            if (valid_addr(tmp, why, sizeof why)) {
                fmt_to(vm.vnc_addr, sizeof vm.vnc_addr, "%s", tmp);
                break;
            }
            flash_err(why);
        }
        {
            int p = vm.vnc_port;
            if (ui_num("VNC 端口", "端口", 5900, 5999, 1, &p)) vm.vnc_port = p;
        }
        break;
    }
    case 8: {
        int p = vm.spice_port;
        if (ui_num("SPICE 端口", "端口", 1024, 65535, 100, &p)) vm.spice_port = p;
        break;
    }
    }
}

void menu_args(void) {
    char t[512];
    fmt_to(t, sizeof t, "%s", vm.args);
    if (ui_input("自定义 QEMU 参数", "追加在网卡参数之后，避免与已有参数冲突", t, t, sizeof t, 0))
        fmt_to(vm.args, sizeof vm.args, "%s", t);
}

/* 显示界面真正会执行的那条命令：串口走 socket，控制台才接得上。
   前台/后台只是进程托管方式不同（双 fork 还是前台挂着），argv 一模一样，
   所以这里只出一份，别再拿 -serial stdio/file 糊弄人。 */
void show_command(void) {
    char *argv[MAXARGV];
    char pool[MAXARGV][PATHBUF];
    char *lines[MAXARGV];
    int argc, i;
    argc = vm_build_argv(&vm, argv, MAXARGV, pool, MAXARGV, 1, "auto");
    for (i = 0; i < argc; i++) lines[i] = argv[i];
    ui_pager("启动命令（界面实际执行）", lines, argc);
}

void menu_img(void) {
    const char *items[] = {"新建 qcow2 虚拟磁盘", "检查磁盘错误", "查看磁盘信息",
        "离线快照列表", "建立离线快照", "恢复离线快照"};
    char path[PATHBUF];
    int sel = ui_menu_hdr("虚拟磁盘工具[Qemu-img]", vm.hda[0] ? vm.hda : "[未选择]", items, 6);
    if (sel < 0) return;
    fmt_to(path, sizeof path, "%s", vm.hda);
    if (sel == 0) {
        char name[64] = "disk0.qcow2";
        char out[2048], base[PATHBUF], msg[PATHBUF + 64];
        int gb = 8;
        runtime_dir_for(vm.name, base, sizeof base);   /* 和磁盘、日志放一处 */
        fmt_to(msg, sizeof msg, "文件名，保存于 %s", base);
        if (!ui_input("新建磁盘", msg, name, name, sizeof name, 0)) return;
        if (!ui_num("磁盘大小 GB", "大小", 1, 512, 1, &gb)) return;
        fmt_to(path, sizeof path, "%s/%s", base, name);
        {
            char *argv2[6] = {"qemu-img", "create", "-f", "qcow2", path, NULL};
            char size[16];
            fmt_to(size, sizeof size, "%dG", gb);
            argv2[5] = size;
            run_cmd(argv2, out, sizeof out);
        }
        fmt_to(vm.hda, sizeof vm.hda, "%s", path);
        ui_msg("已创建：%s\n已设为当前主磁盘", path);
        return;
    }
    if (!path[0]) { ui_msg("请先在磁盘菜单选择一块磁盘"); return; }
    if (sel == 1) { char *a[] = {"qemu-img", "check", path, NULL}; char out[4096]; run_cmd(a, out, sizeof out); ui_msg("%s", out); }
    else if (sel == 2) { char *a[] = {"qemu-img", "info", path, NULL}; char out[4096]; run_cmd(a, out, sizeof out); ui_msg("%s", out); }
    else if (sel == 3) { char *a[] = {"qemu-img", "snapshot", "-l", path, NULL}; char out[4096]; run_cmd(a, out, sizeof out); ui_msg("%s", out); }
    else if (sel == 4) {
        char sn[64] = "snap1";
        if (!ui_input("建立快照", "快照名", sn, sn, sizeof sn, 0)) return;
        { char *a[] = {"qemu-img", "snapshot", "-c", sn, path, NULL}; char out[4096]; run_cmd(a, out, sizeof out); ui_msg("%s", out); }
    } else {
        char sn[64] = "snap1";
        if (!ui_input("恢复快照", "快照名", sn, sn, sizeof sn, 0)) return;
        { char *a[] = {"qemu-img", "snapshot", "-a", sn, path, NULL}; char out[4096]; run_cmd(a, out, sizeof out); ui_msg("%s", out); }
    }
}

/* ------------------------------------------------------------------
 * 界面：主页列表 / 单机控制页 / 分组配置页
 * ------------------------------------------------------------------ */
const char *which_path(const char *name) {
    static char out[PATHBUF];
    const char *p = getenv("PATH");
    char *dup, *tok, *save = NULL;
    if (!p || !*p) return "";
    dup = strdup(p);
    if (!dup) return "";
    for (tok = strtok_r(dup, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        fmt_to(out, sizeof out, "%s/%s", tok, name);
        if (access(out, X_OK) == 0) { free(dup); return out; }
    }
    free(dup);
    {   /* PATH 不全时补几处常规位置，Termux 的 $PREFIX/bin 常被漏掉 */
        const char *pre = getenv("PREFIX");
        if (pre && *pre) {
            fmt_to(out, sizeof out, "%s/bin/%s", pre, name);
            if (access(out, X_OK) == 0) return out;
        }
        fmt_to(out, sizeof out, "/usr/local/bin/%s", name);
        if (access(out, X_OK) == 0) return out;
        fmt_to(out, sizeof out, "/usr/bin/%s", name);
        if (access(out, X_OK) == 0) return out;
    }
    out[0] = '\0';
    return out;
}

void vnc_text(const VM *v, char *out, int n) {
    if (!strcmp(v->display, "vnc")) {
        if (v->vnc_ext) fmt_to(out, n, "%s:%d", v->vnc_addr, v->vnc_port);
        else {
            char sp[PATHBUF];                       /* 跟着磁盘目录走，别写死 ~/.vvm */
            vnc_path_for(v->name, sp, sizeof sp);
            fmt_to(out, n, "unix:%s", sp);
        }
    } else if (!strcmp(v->display, "spice")) {
        fmt_to(out, n, "spice://:%d", v->spice_port);
    } else {
        fmt_to(out, n, "%s", v->display);
    }
}

/* 文件多大，按 MB 说；读不到就返回 -1 */
long file_mb(const char *path) {
    struct stat st;
    if (!path || !path[0]) return -1;
    if (stat(path, &st) != 0) return -1;
    return (long)((st.st_size + 1048575) / 1048576);
}

/* ------------------------------------------------------------------
 * 环境检查
 *
 * 排版跟主页一套：分组标题后面接细线，左边浅灰标签，中间值，最右一列
 * 放状态 [正常] [缺失] [可选]。缺东西时底行直接问「是否修复以上问题
 * [y/n]？」，按 y 就把缺的包装上、固件目录建好，装完再复查一遍
 * ------------------------------------------------------------------ */
enum { ENV_OK = 0, ENV_MISS, ENV_OPT, ENV_INFO };

typedef struct {
    int sec;                        /* 1 = 分组标题 */
    const char *label;
    char val[256];
    int st;
} EnvRow;

static int env_fix_cmd(char *cmd, size_t cap);

static void env_add(EnvRow *r, int *n, int cap, int sec,
                    const char *label, const char *val, int st) {
    if (*n >= cap) return;
    r[*n].sec = sec;
    r[*n].label = label;
    if (val) fmt_to(r[*n].val, sizeof r[*n].val, "%s", val);
    else r[*n].val[0] = '\0';
    r[*n].st = st;
    (*n)++;
}

/* 收集一遍环境，返回行数；*bad_out 是需要处理的项数 */
static int env_collect(EnvRow *r, int cap, int *bad_out) {
    char buf[PATHBUF], sp[PATHBUF], p[PATHBUF];
    const char *wx = which_path("qemu-system-x86_64");
    const char *wa = which_path("qemu-system-aarch64");
    const char *wi = which_path("qemu-img");
    int n = 0, bad = 0, fam = os_release_detect();
    long mb;
    struct stat stb;

    env_add(r, &n, cap, 1, "宿主", NULL, ENV_INFO);
    short_path(CONF_DIR, sp, sizeof sp, COLS - 12);
    env_add(r, &n, cap, 0, "配置目录", sp, ENV_INFO);
    fmt_to(buf, sizeof buf, "可用 %d MB   %d 核", host_avail_mb(), host_cores());
    env_add(r, &n, cap, 0, "系统资源", buf, ENV_INFO);

    env_add(r, &n, cap, 1, "虚拟机监控程序", NULL, ENV_INFO);
    env_add(r, &n, cap, 0, "x86_64 模拟器", wx[0] ? wx : "没有找到", wx[0] ? ENV_OK : ENV_MISS);
    if (!wx[0]) bad++;
    env_add(r, &n, cap, 0, "ARM64 模拟器", wa[0] ? wa : "没有找到", wa[0] ? ENV_OK : ENV_MISS);
    if (!wa[0]) bad++;
    env_add(r, &n, cap, 0, "磁盘工具", wi[0] ? wi : "没有找到", wi[0] ? ENV_OK : ENV_MISS);
    if (!wi[0]) bad++;

    env_add(r, &n, cap, 1, "固件", NULL, ENV_INFO);
    {
        char code[PATHBUF], vars[PATHBUF], why[256];
        if (fw_find("aarch64", code, sizeof code, vars, sizeof vars, why, sizeof why)) {
            long long csz = (stat(code, &stb) == 0) ? (long long)stb.st_size : 0;
            fmt_to(buf, sizeof buf, "%s [%lld MB]", base_name(code), csz / (1024 * 1024));
            env_add(r, &n, cap, 0, "ARM UEFI 代码", buf, ENV_OK);
        } else {
            env_add(r, &n, cap, 0, "ARM UEFI 代码", "没有找到", ENV_MISS);
            bad++;
        }
    }
    fw_path(p, sizeof p, "RELEASEX64_OVMF.fd");
    mb = file_mb(p);
    if (mb > 0) {
        fmt_to(buf, sizeof buf, "%ld MB", mb);
        env_add(r, &n, cap, 0, "x86 UEFI 代码", buf, ENV_OK);
    } else {
        env_add(r, &n, cap, 0, "x86 UEFI 代码", "没有找到", ENV_OPT);   /* 走 BIOS 就用不上 */
    }
    fw_path(p, sizeof p, "bios.bin");
    env_add(r, &n, cap, 0, "x86 BIOS", file_exists(p) ? "自定义 bios.bin" : "QEMU 内置 SeaBIOS",
            ENV_INFO);

    env_add(r, &n, cap, 1, "图像转换", NULL, ENV_INFO);
    env_add(r, &n, cap, 0, "PNG 输出", "内置实现，不依赖 Python", ENV_OK);
    {
        const char *wp = which_path("python3");
        if (wp[0]) env_add(r, &n, cap, 0, "Python 3", wp, ENV_OPT);
        else env_add(r, &n, cap, 0, "Python 3", "未安装 [本程序不需要]", ENV_OPT);
    }

    env_add(r, &n, cap, 1, "检查结果", NULL, ENV_INFO);
    if (bad) fmt_to(buf, sizeof buf, "%d 项需要处理", bad);
    else fmt_to(buf, sizeof buf, "一切就绪");
    env_add(r, &n, cap, 0, "状态", buf, bad ? ENV_MISS : ENV_OK);
    if (bad) {                       /* 修复那一行写真正要执行的命令，别写笼统建议 */
        char cmd[1024];
        if (env_fix_cmd(cmd, sizeof cmd)) env_add(r, &n, cap, 0, "修复", cmd, ENV_INFO);
        else {
            short_path(FW_DIR, sp, sizeof sp, COLS - 24);
            fmt_to(buf, sizeof buf, "固件要手动下载 [放 %s]", sp);
            env_add(r, &n, cap, 0, "修复", buf, ENV_INFO);
        }
    }
    (void)fam;

    *bad_out = bad;
    return n;
}

static void env_paint(WINDOW *w, EnvRow *r, int n) {
    int i, y = 3;
    for (i = 0; i < n; i++) {
        if (y >= LINES - 2) break;
        if (r[i].sec) {
            int x;
            if (y > 3) y++;
            if (y >= LINES - 2) break;
            put_u8(w, y, 1, r[i].label, COLS - 2, A_BOLD);
            x = 1 + (int)dwidth(r[i].label) + 2;
            hline_grey(w, y, x, COLS - 2 - x);
            y++;
            continue;
        }
        put_u8(w, y, 2, r[i].label, 18, g_grey);
        put_u8(w, y, 20, r[i].val, COLS - 24, r[i].st == ENV_INFO ? g_grey : 0);
        if (r[i].st == ENV_OK) put_right(w, y, COLS - 2, "正常", COLOR_PAIR(4));
        else if (r[i].st == ENV_MISS) put_right(w, y, COLS - 2, "缺失", S_RED);
        else if (r[i].st == ENV_OPT) put_right(w, y, COLS - 2, "可选", g_grey);
        y++;
    }
}

/* 需要装什么：缺哪个装哪个，别让人整包装一遍 */
static int env_fix_cmd(char *cmd, size_t cap) {
    const char *wx = which_path("qemu-system-x86_64");
    const char *wa = which_path("qemu-system-aarch64");
    const char *wi = which_path("qemu-img");
    char fwp[PATHBUF], pkgs[600];
    int fam, need_fw;

    {
        char cd[PATHBUF], vr[PATHBUF], wy[128];
        memset(fwp, 0, sizeof fwp);
        need_fw = !fw_find("aarch64", cd, sizeof cd, vr, sizeof vr, wy, sizeof wy);
    }
    pkgs[0] = '\0';

    if (app_is_termux()) {
        if (!wx[0]) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " qemu-system-x86-64-headers");
        if (!wa[0]) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " qemu-system-aarch64-headers");
        if (!wi[0]) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " qemu-utils");
        if (!pkgs[0]) return 0;
        fmt_to(cmd, cap, "pkg install -y%s", pkgs);
        return 1;
    }

    fam = os_release_detect();
    {
        const char *tool = NULL, *n_x86 = NULL, *n_arm = NULL, *n_img = NULL, *n_fw = NULL;
        switch (fam) {
        case OS_DEBIAN:
            tool = "apt install -y"; n_x86 = "qemu-system-x86"; n_arm = "qemu-system-arm";
            n_img = "qemu-utils"; n_fw = "qemu-efi-aarch64"; break;
        case OS_FEDORA:
            tool = "dnf install -y"; n_x86 = "qemu-system-x86"; n_arm = "qemu-system-aarch64";
            n_img = "qemu-img"; n_fw = "edk2-aarch64"; break;
        case OS_ARCH:
            tool = "pacman -S --noconfirm"; n_x86 = "qemu-system-x86"; n_arm = "qemu-system-aarch64";
            n_img = "qemu-utils"; n_fw = "edk2-armvirt"; break;
        case OS_SUSE:
            tool = "zypper --non-interactive install"; n_x86 = "qemu-x86"; n_arm = "qemu-arm";
            n_img = "qemu-tools"; n_fw = "qemu-uefi-aarch64"; break;
        default:
            return 0;
        }
        if (!wx[0] && n_x86) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " %s", n_x86);
        if (!wa[0] && n_arm) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " %s", n_arm);
        if (!wi[0] && n_img) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " %s", n_img);
        if (need_fw && n_fw) fmt_to(pkgs + strlen(pkgs), sizeof pkgs - strlen(pkgs), " %s", n_fw);
        if (!pkgs[0]) return 0;
        fmt_to(cmd, cap, "%s%s%s", geteuid() == 0 ? "" : "sudo ", tool, pkgs);
        return 1;
    }
}

/* 装包得让出终端：curses 一直霸着屏幕，apt 的输出和 sudo 的密码提示都看不见 */
static int env_run(const char *cmd) {
    int rc, c;
    def_prog_mode();
    endwin();
    printf("\n  %s\n\n", cmd);
    fflush(stdout);
    rc = system(cmd);
    printf("\n  [回车返回]\n");
    fflush(stdout);
    while ((c = getchar()) != '\n' && c != EOF) { }
    reset_prog_mode();
    refresh();
    return rc;
}

void menu_env(void) {
    EnvRow rows[24];
    int ask = 1;                    /* 进页面先问一次要不要修 */

    while (1) {
        WINDOW *w = newwin(LINES, COLS, 0, 0);
        char hint[128];
        int n, bad = 0, ch;
        if (!w) return;
        g_top = w;
        keypad(w, TRUE);
        werase(w);
        page_head(w, "Qemu 环境检查");
        n = env_collect(rows, 24, &bad);
        env_paint(w, rows, n);

        if (ask && bad > 0) fmt_to(hint, sizeof hint, "是否修复以上问题 [y/n]？");
        else if (bad > 0) fmt_to(hint, sizeof hint, "r [自动修复]   Esc [返回]");
        else fmt_to(hint, sizeof hint, "Esc [返回]");
        status_or_hint_at(w, LINES - 1, hint);
        wrefresh(w);

        ch = wgetch(w);
        if (ch == KEY_RESIZE) { win_destroy(w); continue; }
        if (ch == 27 || ch == 'q') { win_destroy(w); return; }
        if (ch == 'n' && ask) { ask = 0; win_destroy(w); continue; }
        if ((ch == 'y' && ask) || ch == 'r') {
            char cmd[1024];
            int rc, bad2 = 0;
            ask = 0;
            win_destroy(w);
            ensure_dir(FW_DIR);
            if (!env_fix_cmd(cmd, sizeof cmd)) {
                ui_msg("未识别到可自动安装的软件包\nARM 固件请手动放入 %s", FW_DIR);
                continue;
            }
            rc = env_run(cmd);
            env_collect(rows, 24, &bad2);
            if (!bad2) ui_msg("[修复完成] 命令退出码 %d，环境现在一切就绪", rc);
            else ui_msg("命令退出码 %d，仍有 %d 项未解决\n固件需手动放到 %s\n其余项目可在本页按 [r] 重试",
                        rc, bad2, FW_DIR);
            continue;
        }
    }
}

/* 显示宽度（按终端列数，不是字节） */
int dwidth(const char *s) {
    wchar_t b[1024];
    size_t n, i;
    int w = 0;
    if (!s || !*s) return 0;
    n = mbstowcs(b, s, sizeof b / sizeof b[0] - 1);
    if (n == (size_t)-1) return (int)strlen(s);
    for (i = 0; i < n; i++) {
        int cw = wcwidth(b[i]);
        w += (cw < 0) ? 1 : cw;
    }
    return w;
}

/* 路径缩略：$HOME 换成 ~，太长就在中间打省略号，保留头和尾 */
int len0(const char *s) { return (int)strlen(s); }

void short_path(const char *in, char *out, int n, int maxw) {
    char tmp[PATHBUF * 2];
    int w, keep, head, tail, len;
    if (strncmp(in, HOME_DIR, strlen(HOME_DIR)) == 0)
        fmt_to(tmp, sizeof tmp, "~%s", in + strlen(HOME_DIR));
    else
        fmt_to(tmp, sizeof tmp, "%s", in);
    w = dwidth(tmp);
    if (w <= maxw) { fmt_to(out, n, "%s", tmp); return; }
    if (maxw < 8) { fmt_to(out, n, "%s", tmp + (len0(tmp) > maxw ? len0(tmp) - maxw : 0)); return; }
    keep = maxw - 3;
    head = keep / 2;
    tail = keep - head;
    len = (int)strlen(tmp);
    if (len <= head + tail) { fmt_to(out, n, "%s", tmp); return; }
    fmt_to(out, n, "%.*s...%s", head, tmp, tmp + len - tail);
}

void yellow_hint(WINDOW *w, int y, const char *text) {
    wattrset(w, COLOR_PAIR(2) | A_BOLD);
    mvwhline(w, y, 0, ' ', getmaxx(w));
    put_u8(w, y, 1, text, getmaxx(w) - 2, COLOR_PAIR(2) | A_BOLD);
    wattrset(w, A_NORMAL);
}

/* 右对齐输出 */
void put_right(WINDOW *w, int y, int right, const char *s, int attr) {
    int wd = dwidth(s);
    int x = right - wd;
    if (x < 0) x = 0;
    put_u8(w, y, x, s, right - x + 1, attr);
}

int scan_cards(Card *cards, int maxn) {
    char names[64][64];
    int n = list_configs(names, 64), i, c = 0;
    for (i = 0; i < n && c < maxn; i++) {
        vm_load(names[i]);
        fmt_to(cards[c].name, sizeof cards[c].name, "%s", vm.name);
        fmt_to(cards[c].arch, sizeof cards[c].arch, "%s", vm.arch);
        fmt_to(cards[c].machine, sizeof cards[c].machine, "%s", vm.machine);
        fmt_to(cards[c].cpu, sizeof cards[c].cpu, "%s", vm.cpu);
        fmt_to(cards[c].display, sizeof cards[c].display, "%s", vm.display);
        cards[c].mem = vm.mem_auto ? host_avail_mb() - 100 : vm.mem;
        cards[c].cores = vm.cores * vm.threads;
        cards[c].vnc_port = vm.vnc_port;
        cards[c].vnc_ext = vm.vnc_ext;
        cards[c].st = vm_state_of_disk(names[i], read_pid(names[i]), vm.hda);
        cards[c].running = cards[c].st >= 2;
        c++;
    }
    return c;
}

void draw_entry(WINDOW *w, int y, int x, int wid, const Card *c, int sel) {
    char info[160], right[48];
    int budget;
    const char *cpu = c->cpu[0] ? c->cpu : "max";
    const char *board = c->machine[0] ? c->machine : "pc";

    if (sel) {
        wattron(w, COLOR_PAIR(6));
        mvwhline(w, y, 0, ' ', getmaxx(w));
        mvwhline(w, y + 1, 0, ' ', getmaxx(w));
        wattroff(w, COLOR_PAIR(6));
    }
    put_u8(w, y, x + 1, c->name, wid - 22, sel ? (COLOR_PAIR(6) | A_BOLD) : 0);
    put_right(w, y, x + wid, c->arch, sel ? COLOR_PAIR(6) : g_grey);

    /* 状态文字先算，第二行左边剩多少位置才知道；VNC 单独画，不跟着状态变色 */
    {
        char vncstr[48] = "", ststr[24];
        unsigned st_attr;
        if (c->st == 3) {
            fmt_to(ststr, sizeof ststr, "[运行中]");
            st_attr = COLOR_PAIR(4) | A_BOLD;
            if (wid >= 66) fmt_to(vncstr, sizeof vncstr, c->vnc_ext ? "VNC : %d" : "VNC : unix", c->vnc_port);
        } else if (c->st == 2) {
            fmt_to(ststr, sizeof ststr, "[已暂停]");
            st_attr = COLOR_PAIR(2) | A_BOLD;
            if (wid >= 66) fmt_to(vncstr, sizeof vncstr, c->vnc_ext ? "VNC : %d" : "VNC : unix", c->vnc_port);
        } else if (c->st == 1) {
            fmt_to(ststr, sizeof ststr, "[已挂起]");
            st_attr = COLOR_PAIR(1) | A_BOLD;
        } else if (c->st == 4) {
            fmt_to(ststr, sizeof ststr, "[异常]");
            st_attr = S_RED;
        } else {
            fmt_to(ststr, sizeof ststr, "[未启动]");
            st_attr = g_grey;
        }
        fmt_to(right, sizeof right, "%s%s%s", vncstr, vncstr[0] ? "   " : "", ststr);
        budget = wid - (int)dwidth(right) - 2;
        if (budget < 12) budget = 0;   /* 窄到放不下就别硬挤，免得和右边状态粘在一起 */

        /* 先把第二行左边信息画出来（下面还会用到 budget） */
        fmt_to(info, sizeof info, "CPU：%s / 主板：%s / 核心：%d核 / RAM：%d MB",
                 cpu, board, c->cores, c->mem);
        if ((int)dwidth(info) > budget)
            fmt_to(info, sizeof info, "%s / %s / %d核 / %dMB", cpu, board, c->cores, c->mem);
        if ((int)dwidth(info) > budget)
            fmt_to(info, sizeof info, "%s / %d核 / %dMB", cpu, c->cores, c->mem);
        if (budget > 0) put_u8(w, y + 1, x + 1, info, budget, sel ? COLOR_PAIR(6) : g_grey);

        if (vncstr[0])
            put_right(w, y + 1, x + wid - (int)dwidth(ststr) - 3, vncstr, sel ? COLOR_PAIR(6) : 0);
        put_right(w, y + 1, x + wid, ststr, sel ? (COLOR_PAIR(6) | A_BOLD) : st_attr);
        return;
    }

}

void rule(WINDOW *w, int y);


/* 只统计当前架构真正需要的固件，别拿 ARM 的文件吓 x86 */
int fw_missing(void) {
    char code[PATHBUF], vars[PATHBUF], why[256];
    /* 按配对表找，不只看几个写死的文件名：Termux 的固件叫 edk2-aarch64-code.fd */
    if (!strcmp(vm.arch, "aarch64"))
        return fw_find("aarch64", code, sizeof code, vars, sizeof vars, why, sizeof why) ? 0 : 1;
    if (!strcmp(vm.arch, "x86_64") && !strcmp(vm.firmware, "uefi"))
        return fw_find("x86_64", code, sizeof code, vars, sizeof vars, why, sizeof why) ? 0 : 1;
    return 0;
}

/* 固件页：看状态和目录，不含任何打包文件的拆解 */
void about_screen(void) {
    WINDOW *w = NULL;
    int ch;
    while (1) {
        int y = 3, x = 2, wd = COLS - 4, ybot = LINES - 2;
        char buf[PATHBUF];
        if (!w) {
            w = newwin(LINES, COLS, 0, 0);
            g_top = w;
            if (!w) return;
            keypad(w, TRUE);
        }
        wresize(w, LINES, COLS);
        werase(w);
        page_head(w, "关于");
        if (wd < 20) wd = 20;

        put_u8(w, y, x, "CQemuKit", wd, A_BOLD);
        y += 2;
        fmt_to(buf, sizeof buf, "版本　　v%s", APP_VERSION);
        y = put_wrap(w, y, x, wd, buf, 0, ybot - y, NULL);
        y = put_wrap(w, y, x, wd, "仓库　　https://github.com/whoishow/CQemuKit", 0, ybot - y, NULL);
        y = put_wrap(w, y, x, wd, "邮箱　　" APP_EMAIL, 0, ybot - y, NULL);
        y = put_wrap(w, y, x, wd, "作者　　" APP_AUTHOR, 0, ybot - y, NULL);
        y++;
        if (y < ybot) { hline_grey(w, y, x, wd); y++; }
        y = put_wrap(w, y, x, wd,
                     "面向 Linux 与移动端终端的 QEMU 虚拟机管理器，C 与 ncursesw 实现，"
                     "单文件运行，不依赖图形界面与 Python",
                     0, ybot - y, NULL);
        status_or_hint_at(w, LINES - 1, "Esc [返回]");
        wrefresh(w);
        ch = wgetch(w);
        if (ch == KEY_RESIZE) continue;
        if (ch == 27 || ch == 'q' || ch == 'i' || ch == 'I') {
            close_win(w);
            return;
        }
    }
}

void firmware_screen(void) {
    int sel = 0;
    while (1) {
        WINDOW *w = newwin(LINES, COLS, 0, 0);
        g_top = w;
        char p[PATHBUF], sub[96];
        int miss;
        if (!w) return;
        keypad(w, TRUE);
        werase(w);

        miss = fw_missing();
        fmt_to(sub, sizeof sub, miss ? "固件 [缺 %d 个]" : "固件 [已就绪]", miss);
        page_head(w, sub);

        int ytop = 3, sysok = 0;
        {
            /* 系统装在哪、能不能直接用：先给一行结论，省得对着下面清单猜 */
            char sc[PATHBUF], sv[PATHBUF], sw[256];
            if (fw_find(vm.arch, sc, sizeof sc, sv, sizeof sv, sw, sizeof sw)) {
                sysok = 1;
                int x = 1 + (int)dwidth("系统固件");
                put_u8(w, ytop, 1, "系统固件", COLS - 2, A_BOLD);
                hline_grey(w, ytop, x, COLS - 2 - x);
                ytop++;
                put_u8(w, ytop, 2, base_name(sc), COLS - 14, 0);
                put_right(w, ytop, COLS - 2, "就绪", COLOR_PAIR(4));
                ytop++;
                if (ytop < LINES - 3) {
                    char sp2[PATHBUF];
                    short_path(sc, sp2, sizeof sp2, COLS - 6);
                    put_u8(w, ytop, 4, sp2, COLS - 6, g_grey);
                    ytop += 2;
                }
            }
        }
        {
            /* 三段：x86 BIOS（默认）、ARM UEFI、x86 UEFI */
            static const char *sec[3] = { "x86_64 BIOS 默认", "ARM aarch64 UEFI", "x86_64 UEFI" };
            static const char *files[3][2] = {
                { "bios.bin", NULL },
                { "QEMU_EFI.img", "QEMU_VARS.img" },
                { "RELEASEX64_OVMF.fd", "RELEASEX64_OVMF_VARS.fd" }
            };
            int y = ytop, si, idx = 0;
            for (si = 0; si < 3; si++) {
                int k;
                if (y >= LINES - 3) break;
                {
                    int x = 1 + (int)dwidth(sec[si]);
                    put_u8(w, y, 1, sec[si], COLS - 2, A_BOLD);
                    hline_grey(w, y, x, COLS - 2 - x);
                }
                y++;
                for (k = 0; k < 2 && files[si][k]; k++, idx++) {
                    int ok, need = 0, vars, bios;
                    char st[32];
                    if (y >= LINES - 3) break;
                    bios = (idx == 0);
                    vars = (idx == 2 || idx == 4);
                    fw_path(p, sizeof p, files[si][k]);
                    ok = file_exists(p);
                    need = (idx == 1) ? (!sysok && !strcmp(vm.arch, "aarch64"))
                           : (idx == 3) ? (!strcmp(vm.arch, "x86_64") && !strcmp(vm.firmware, "uefi"))
                           : 0;
                    if (bios) fmt_to(st, sizeof st, "内置");   /* SeaBIOS 在 QEMU 里，不需要文件 */
                    else if (vars) fmt_to(st, sizeof st, "自动");
                    else if (need) {
                        if (!ok) fmt_to(st, sizeof st, "缺失");
                        else if (idx == 1) {
                            struct stat fst;
                            long long fsz = (stat(p, &fst) == 0) ? (long long)fst.st_size : 0;
                            fmt_to(st, sizeof st, fw_size_ok(fsz) ? "就绪" : "损坏");
                        }
                        else fmt_to(st, sizeof st, "就绪");
                    }
                    else fmt_to(st, sizeof st, "可选");
                    if (idx == sel) {
                        wattron(w, COLOR_PAIR(6));
                        mvwhline(w, y, 0, ' ', getmaxx(w));
                        wattroff(w, COLOR_PAIR(6));
                    }
                    put_u8(w, y, 2, files[si][k], COLS - 14, idx == sel ? (COLOR_PAIR(6) | A_BOLD) : 0);
                    put_right(w, y, COLS - 3, st, idx == sel ? COLOR_PAIR(6)
                                                             : (need && (!ok || !strcmp(st, "损坏")) ? (S_RED) : g_grey));
                    y++;
                    if (ok && y < LINES - 3) {
                        char sp[PATHBUF * 2];
                        short_path(p, sp, sizeof sp, COLS - 4);
                        put_u8(w, y, 4, sp, COLS - 4, idx == sel ? COLOR_PAIR(6) : g_grey);
                        y++;
                    }
                }
                y++;
            }
        }

        {
            char hint[PATHBUF];
            put_u8(w, LINES - 2, 1, FW_DIR, COLS - 2, g_grey);
            if (miss)
                fmt_to(hint, sizeof hint, "缺少固件　Enter [查看放置位置]　Esc [返回]");
            else if (!strcmp(vm.arch, "aarch64"))
                fmt_to(hint, sizeof hint, "系统固件可用　变量盘自动生成　Enter [说明]　Esc [返回]");
            else
                fmt_to(hint, sizeof hint, "x86 默认 BIOS 无需 UEFI　变量盘自动生成　Enter [说明]　Esc [返回]");
            if (dwidth(hint) > COLS - 2)          /* 窄终端只留最要紧的两件事 */
                fmt_to(hint, sizeof hint, miss ? "缺少固件　Enter [说明]　Esc [返回]"
                                                : "变量盘自动生成　Enter [说明]　Esc [返回]");
            status_or_hint_at(w, LINES - 1, hint);
        }
        wrefresh(w);
        {
            int ch = wgetch(w);
            if (ch == 27) { close_win(w); return; }        /* 只留 Esc 退出，q 不再退出 */
            if (ch == KEY_UP && sel > 0) sel--;
            else if (ch == KEY_DOWN && sel < 4) sel++;
            else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
                char d[PATHBUF];
                close_win(w);
                fmt_to(d, sizeof d, "%s", FW_DIR);
                ui_msg("系统里装的固件会自动使用，不需要拷\n只有想换自定义固件时，才把文件放到：\n%s\n这里的优先于系统目录，重名覆盖", d);
                continue;
            }
            close_win(w);
        }
        touchwin(stdscr);
        refresh();
    }
}

void draw_new_entry(WINDOW *w, int y, int x, int wid, int sel) {
    if (sel) {
        wattron(w, COLOR_PAIR(6));
        mvwhline(w, y, 0, ' ', getmaxx(w));
        mvwhline(w, y + 1, 0, ' ', getmaxx(w));   /* 和虚拟机条目一样高 */
        wattroff(w, COLOR_PAIR(6));
    }
    put_u8(w, y, x + 1, "＋ 新建虚拟机", wid, sel ? (COLOR_PAIR(6) | A_BOLD) : g_grey);
}

void rule(WINDOW *w, int y) {
    unsigned a = g_grey;
    wattron(w, a);
    mvwhline(w, y, 1, ACS_HLINE, getmaxx(w) - 2);
    wattroff(w, a);
}

/* 名字可以带空格和中文（老配置就有 "alpine x86" 这种），
   只要不越界、不带路径分隔符、不以 . 开头就行 */
int name_ok(const char *s) {
    int i;
    if (!s || !s[0]) return 1;                 /* 空名走时间戳 */
    if (strlen(s) > 48) return 0;
    if (s[0] == '.') return 0;
    if (strstr(s, "..")) return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 32 || c == 127) return 0;
        if (c == '/' || c == '\\') return 0;
    }
    return 1;
}

int prompt_make_disk(const char *name);

int new_vm_named(const char *name) {
    char t[64];
    if (!name || !name[0]) {
        time_t now = time(NULL);
        struct tm *tmv = localtime(&now);
        strftime(t, sizeof t, "vm-%Y%m%d%H%M%S", tmv);
    } else {
        if (!name_ok(name)) {
            ui_msg("名字不能为空、不能带 / 或 ..、不能以 . 开头，最长 48 字节");
            return 0;
        }
        fmt_to(t, sizeof t, "%s", name);
    }
    if (vm_load(t) == 0) { ui_msg("这个名字已经存在"); return 0; }
    vm_defaults(&vm);
    fmt_to(vm.name, sizeof vm.name, "%s", t);
    if (vm_save(&vm) != 0)
        ui_msg("配置无法写入 [%s 不可写]", CONF_DIR);
    /* 只建配置，不弹磁盘对话框：留在主页，用户按 s 挂盘、按 b 启动时再问 */
    {
        char note[128];
        fmt_to(note, sizeof note, "已新建 %s，按 s 配置磁盘，按 b 启动", t);
        status_set(0, note);
    }
    return 1;
}

/* 给这台 VM 建一块空 qcow2：~/start/<名字>/<名字>.qcow2
   磁盘在这一层，运行文件（pid/日志/socket）也就在这一层，不再套娃。 */
int create_disk_for_vm(const char *name, int gb, char *outpath, int outn) {
    char dir[PATHBUF], out[2048], size[16];
    char *argv[8];
    struct stat st;

    fmt_to(dir, sizeof dir, "%s/%s", CONF_DIR, name);
    ensure_dir(dir);
    fmt_to(outpath, outn, "%s/%s.qcow2", dir, name);
    if (stat(outpath, &st) == 0) {
        if (st.st_size > 0) return 0;                  /* 已经有了，别覆盖人家的盘 */
        unlink(outpath);
    }
    fmt_to(size, sizeof size, "%dG", gb);
    argv[0] = "qemu-img";
    argv[1] = "create";
    argv[2] = "-f";
    argv[3] = "qcow2";
    argv[4] = outpath;
    argv[5] = size;
    argv[6] = NULL;
    if (run_cmd(argv, out, sizeof out) != 0) {
        ui_msg("[建磁盘失败]\n%s\n先安装 qemu-img / qemu-utils", out[0] ? out : "qemu-img 未返回原因");
        return -1;
    }
    return 1;
}

/* 启动前发现这块 VM 连盘都没有：问一句就地建一块，装系统要用 */
int prompt_make_disk(const char *name) {
    char path[PATHBUF], nm[64];
    int gb = 8;
    fmt_to(nm, sizeof nm, "%s", name);          /* 传进来的可能是指向 vm.name 的指针 */
    if (!ui_confirm("未挂载磁盘，是否为 %s 新建空白磁盘？", nm)) return 0;
    if (!ui_num("磁盘大小 GB", "大小", 1, 512, 1, &gb)) return 0;
    if (create_disk_for_vm(nm, gb, path, sizeof path) < 0) return 0;
    vm_load(nm);
    fmt_to(vm.hda, sizeof vm.hda, "%s", path);
    vm_save(&vm);
    ui_msg("磁盘已创建 [%s]\n将安装 ISO 挂到 CDRom 即可开始安装", path);
    return 1;
}

void new_vm(void) {
    char t[64];
    t[0] = '\0';
    if (!ui_input("新建虚拟机", "命名虚拟机启动配置文件[字母 数字 下划线 横线]", "", t, sizeof t, 0)) return;
    new_vm_named(t);
}

/* 从 .sh 里把 VM_HDA 抠出来，用来问"磁盘要不要一起删" */
void hda_of_conf(const char *name, char *out, int n) {
    char p[PATHBUF], line[PATHBUF + 48];
    FILE *f;
    out[0] = '\0';
    conf_path(name, p, sizeof p);
    f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "VM_HDA=", 7) != 0) continue;
        {
            char *v = line + 7, *q = v;
            size_t len;
            while (*q && *q != '\n') q++;
            *q = '\0';
            if (v[0] == '\'') {
                v++;
                len = strlen(v);
                if (len && v[len - 1] == '\'') v[len - 1] = '\0';
                sh_unquote(v);
            }
            fmt_to(out, n, "%s", v);
        }
        break;
    }
    fclose(f);
}

/* 删配置：两步问，都答在底行，不弹新窗口；第二步才碰磁盘 */
void vm_delete(const char *name) {
    char nm[64], path[PATHBUF], hda[PATHBUF], msg[PATHBUF + 96];
    long mb;
    int disk_gone = 0;

    fmt_to(nm, sizeof nm, "%s", name);         /* 下面 vm_load 会清参数，先存一份 */
    hda_of_conf(nm, hda, sizeof hda);
    if (!ui_confirm("删除 %s 的配置？", nm)) return;
    {
        int rp = read_pid(nm);
        if (rp > 0 && pid_alive(rp)) {
            char rq[2048], re[256];
            if (!ui_confirm("%s 正在运行 [pid %d]，需先停止再删除", nm, rp))
                return;
            if (qmp_exec(nm, "{\"execute\":\"quit\"}", rq, sizeof rq, re, sizeof re) != 0) {
                kill(rp, SIGKILL);
            }
            { int i; for (i = 0; i < 30 && pid_alive(rp); i++) usleep(100000); }
        }
    }

    conf_path(nm, path, sizeof path);
    if (unlink(path) != 0) { status_set(0, "[删除失败] 没有这个配置文件"); return; }
    conf_path_legacy(nm, path, sizeof path);
    unlink(path);

    if (hda[0] && file_exists(hda)) {
        char tail[48] = "";
        mb = file_mb(hda);
        if (mb >= 1024) fmt_to(tail, sizeof tail, "（%.1fG）", mb / 1024.0);
        else if (mb > 0) fmt_to(tail, sizeof tail, "（%ldM）", mb);
        if (ui_confirm("磁盘 %s%s 也一起删掉？删了就找不回来了", base_name(hda), tail)) {
            if (unlink(hda) == 0) disk_gone = 1;
        }
    }
    if (disk_gone) {
        /* 盘没了，盘旁边那个同名文件夹里的 pid / 日志 / 挂起标记也没意义了 */
        char dir[PATHBUF], f[PATHBUF];
        run_dir_of_disk(hda, nm, dir, sizeof dir);
        if (dir[0] && strcmp(dir, CONF_DIR) != 0) {
            const char *sfx[] = { "%s/%s.log", "%s/%s.pid", "%s/%s.qemu.log",
                                  "%s/%s.ppm", "%s/%s.suspend", "%s/%s.paused",
                                  "%s/cqemukit-%s.sock", "%s/qmp-%s.sock" };
            int k;
            for (k = 0; k < 8; k++) {
                fmt_to(f, sizeof f, sfx[k], dir, nm);
                unlink(f);
            }
            rmdir(dir);
        }
    }
    if (disk_gone) fmt_to(msg, sizeof msg, "已删除 %s，磁盘也一起删了", nm);
    else fmt_to(msg, sizeof msg, "已删除 %s [磁盘保留]", nm);
    status_set(0, msg);
}

/* 日志看最后 400 行：开机报错、panic 都长在尾巴上，从头往后翻没意义 */
void show_log(void) {
    char path[PATHBUF], *buf;
    static char *lines[400];
    FILE *f;
    long sz;
    int n = 0, i;
    size_t len = 0, k;
    { char d[PATHBUF]; runtime_dir_for(vm.name, d, sizeof d); fmt_to(path, sizeof path, "%s/%s.log", d, vm.name); }
    f = fopen(path, "r");
    if (!f) { ui_msg("没有日志 [尚未启动]"); return; }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    if (sz <= 0) { fclose(f); ui_msg("日志是空的"); return; }
    if (sz > 512 * 1024) sz = 512 * 1024;          /* 最多读尾部 512KB */
    fseek(f, -sz, SEEK_END);
    buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); ui_msg("可用内存不足，无法读取日志"); return; }
    len = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[len] = '\0';
    /* 从后往前数够 400 行，再从那里开始逐行切 */
    {
        size_t start = 0, cnt = 0, pos = len;
        while (pos > 0) {
            pos--;
            if (buf[pos] == '\n' && pos + 1 < len) {
                if (++cnt >= 400) { start = pos + 1; break; }
            }
        }
        k = start;
    }
    while (k < len && n < 400) {
        char *nl = strchr(buf + k, '\n');
        size_t l;
        char *s2;
        if (nl) *nl = '\0';
        while (k < len && (buf[k] == '\r')) k++;
        l = strlen(buf + k);
        if (l) {
            while (l && (buf[k + l - 1] == '\r' || buf[k + l - 1] == ' ')) buf[k + l - 1] = '\0';
            if (buf[k]) { s2 = strdup(buf + k); if (s2) lines[n++] = s2; }
        }
        if (!nl) break;
        k = (size_t)(nl - buf) + 1;
    }
    free(buf);
    if (n == 0) ui_msg("日志是空的");
    else {
        char title[PATHBUF + 32];
        fmt_to(title, sizeof title, "%s（尾部 %d 行）", path, n);
        ui_pager(title, lines, n);
    }
    for (i = 0; i < n; i++) free(lines[i]);
}
void do_control(int which) {
    char reply[2048], err[256], json[512];
    switch (which) {
    case 0: fmt_to(json, sizeof json, "{\"execute\":\"query-status\"}"); break;
    case 1: fmt_to(json, sizeof json, "{\"execute\":\"stop\"}"); break;
    case 2: fmt_to(json, sizeof json, "{\"execute\":\"cont\"}"); break;
    case 3: fmt_to(json, sizeof json, "{\"execute\":\"system_powerdown\"}"); break;
    case 4: fmt_to(json, sizeof json, "{\"execute\":\"quit\"}"); break;
    case 5: fmt_to(json, sizeof json, "{\"execute\":\"system_reset\"}"); break;
    case 6: fmt_to(json, sizeof json,
             "{\"execute\":\"send-key\",\"arguments\":{\"keys\":["
             "{\"type\":\"qcode\",\"data\":\"ctrl\"},"
             "{\"type\":\"qcode\",\"data\":\"alt\"},"
             "{\"type\":\"qcode\",\"data\":\"delete\"}]}}"); break;
    default: return;
    }
    if (qmp_exec(vm.name, json, reply, sizeof reply, err, sizeof err) == 0) {
        char pp[PATHBUF];
        paused_path_for(vm.name, pp, sizeof pp);
        if (which == 1) { FILE *f = fopen(pp, "w"); if (f) fclose(f); }
        else if (which == 2) unlink(pp);
        if (which == 0) ui_msg("%s", reply);
        else ui_msg("已发送");
    } else ui_msg("%s", err);
}
/* ------------------------------------------------------------------
 * 控制菜单：照主页骨架，左列表 + 右说明
 * ------------------------------------------------------------------ */
static const char *vm_act_items[] = {
    "启动虚拟机", "控制台启动", "暂停 / 恢复", "挂起", "删除挂起存档",
    "正常关机", "强制断电", "截图保存为 PNG", "查看 QEMU 日志", "查看启动命令",
    "QEMU 监视器", "修改启动配置", "虚拟磁盘工具", "QEMU 环境检查",
    "清空 UEFI 变量盘", "删除此配置"
};
static const char *vm_act_desc[] = {
    "后台启动虚拟机，进程不依赖当前终端\n画面通过 VNC 查看，SSH 端口可直接连接",
    "在当前终端启动，退出画面按 Ctrl+Alt+Q\n适用于安装系统或查看开机自检",
    "暂停后进程保留，内存不写入磁盘\n恢复后从暂停处继续运行",
    "把内存与设备状态写入磁盘后关闭虚拟机\nBIOS 虚拟机写进 qcow2 快照；UEFI 虚拟机写独立内存文件",
    "删除挂起时写入的内存镜像以释放空间\n删除后下次启动需重新引导",
    "向客户机发送关机请求并等待其退出\n较强制断电安全，需要客户机可响应",
    "直接终止 QEMU 进程，等同于断电\n可能导致数据丢失或文件系统损坏，仅在无响应时使用",
    "将当前画面保存为 PNG 文件，存放于虚拟机运行目录\n需要虚拟机处于运行状态",
    "查看 QEMU 运行输出与错误信息\n启动失败或异常退出时优先检查",
    "列出实际执行的 QEMU 命令行\n可用于调试或改写为脚本",
    "输入 HMP 命令，直接问 QEMU 当前状态\n例如 info status、info block、info network",
    "修改 CPU、内存、磁盘、显示与网络参数\n保存后于下次启动生效",
    "新建 qcow2、检查磁盘、查看占用与扩容",
    "检查 QEMU 程序与固件是否齐全\n缺失项给出对应安装命令",
    "将 UEFI 变量盘恢复为出厂状态\n启动项与安全启动设置将一并清除",
    "删除该虚拟机配置，可选择同时删除磁盘\n删除后无法恢复"
};
#define VM_ACT_N 16

/* 这一项是不是必须虚拟机正在跑 */
static int vm_act_need_run(int i) {
    return i == 2 || i == 3 || i == 5 || i == 6 || i == 7 || i == 10;
}
static int vm_act_danger(int i) {
    return i == 4 || i == 6 || i == 14 || i == 15;
}

static int vm_menu(void) {
    int sel = 0, top = 0;
    WINDOW *w = newwin(LINES, COLS, 0, 0);
    if (!w) return -1;
    g_top = w;
    keypad(w, TRUE);

    while (1) {
        int lw = COLS / 3, vis = LINES - 8, i;
        int live = vm_running(vm.name);
        int susp_ok = vm_suspend_supported(&vm, NULL, 0);
        char st[24];
        if (lw < 24) lw = 24;
        if (lw > 38) lw = 38;
        if (vis < 1) vis = 1;
        if (sel < top) top = sel;
        if (sel >= top + vis) top = sel - vis + 1;

        werase(w);
        page_head(w, "控制");
        put_u8(w, 3, 2, vm.name, lw - 3, A_BOLD);
        fmt_to(st, sizeof st, "[%s]", state_word(vm_state_of(vm.name, read_pid(vm.name))));
        put_right(w, 3, COLS - 2, st, state_attr(vm_state_of(vm.name, read_pid(vm.name))));
        rule(w, 4);
        put_u8(w, 5, 2, "操作 16 项", lw - 2, g_grey);
        put_u8(w, 5, lw + 3, "说明", COLS - lw - 5, g_grey);
        for (i = 4; i < LINES - 1; i++) put_u8(w, i, lw + 1, bar_ch(), 1, g_grey);

        for (i = 0; i < vis && top + i < VM_ACT_N; i++) {
            int idx = top + i, y = 6 + i;
            if (idx == sel) {
                int k;
                for (k = 1; k < lw - 1; k++) put_u8(w, y, k, " ", 1, COLOR_PAIR(6));
                put_u8(w, y, 2, vm_act_items[idx], lw - 3, COLOR_PAIR(6));
            } else {
                put_u8(w, y, 2, vm_act_items[idx], lw - 3,
                       vm_act_danger(idx) ? (S_RED) : 0);
            }
        }
        {
            int y = 7, x = lw + 3, wd = COLS - lw - 5;
            const char *d = vm_act_desc[sel];
            while (*d && y < LINES - 3) {
                const char *nl = strchr(d, '\n');
                int len = nl ? (int)(nl - d) : (int)strlen(d);
                char ln[256];
                if (len > (int)sizeof ln - 1) len = (int)sizeof ln - 1;
                memcpy(ln, d, len);
                ln[len] = '\0';
                put_u8(w, y++, x, ln, wd, 0);
                if (!nl) break;
                d = nl + 1;
            }
            if (vm_act_danger(sel)) {
                put_u8(w, y++, x, "[这一步不可撤销]", wd, S_RED);
            }
            if (sel == 3 && !susp_ok) {
                put_u8(w, y++, x, "[UEFI 变量盘不支持挂起]", wd, S_RED);
            }
            if (vm_act_need_run(sel) && !live) {
                put_u8(w, y, x, "[需要虚拟机正在运行]", wd, g_grey);
            }
        }
        if (VM_ACT_N > vis) {
            char cnt[24];
            fmt_to(cnt, sizeof cnt, "%d/%d", sel + 1, VM_ACT_N);
            put_right(w, LINES - 2, lw - 2, cnt, g_grey);
        }
        status_or_hint_at(w, LINES - 1, "↑↓ [选择]   Enter [执行]   Esc [返回]");
        wrefresh(w);

        {
            int ch = wgetch(w);
            if (ch == ERR) continue;
            if (ch == KEY_RESIZE) continue;
            if (ch == 27 || ch == 'q' || ch == 'Q') { sel = -1; break; }
            if (ch == KEY_UP || ch == 'k' || ch == 'K') { if (sel > 0) sel--; continue; }
            if (ch == KEY_DOWN || ch == 'j' || ch == 'J') { if (sel < VM_ACT_N - 1) sel++; continue; }
            if (ch == KEY_PPAGE) { sel -= vis - 1; if (sel < 0) sel = 0; continue; }
            if (ch == KEY_NPAGE) { sel += vis - 1; if (sel > VM_ACT_N - 1) sel = VM_ACT_N - 1; continue; }
            if (ch == KEY_HOME || ch == 'g') { sel = 0; continue; }
            if (ch == KEY_END || ch == 'G') { sel = VM_ACT_N - 1; continue; }
            if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) break;
        }
    }
    close_win(w);
    touchwin(stdscr);
    return sel;
}

void vm_page(void) {
    char vnc[128];
    while (1) {
        int pid = vm_live_pid(&vm);      /* pid 文件丢了也要认出“正在跑”，否则又去起一台撞锁 */
        vnc_text(&vm, vnc, sizeof vnc);
        {
            int sel = vm_menu();
            if (sel < 0) return;
            if (sel == 15) { vm_delete(vm.name); return; }
            if (sel == 0) {
                char err[512];
                if (vm_validate(&vm, err, sizeof err) != EXIT_OK) {
                    if (!vm.hda[0] && !vm.hda2[0] && prompt_make_disk(vm.name)) {
                        if (vm_validate(&vm, err, sizeof err) != EXIT_OK) { ui_msg("%s", err); continue; }
                    } else { ui_msg("%s", err); continue; }
                }
                if (disk_conflict_guard(&vm)) continue;
                if (vm_running(vm.name)) { vm_start_foreground(&vm); continue; }   /* 已在跑就直接接控制台 */
                {
                    char rdir[PATHBUF];
                    char note[320];
                    int p;
                    runtime_dir_for(vm.name, rdir, sizeof rdir);
                    p = vm_start_background(&vm, err, sizeof err);
                    note_join(note, sizeof note);
                    if (p > 0) ui_msg("已启动 pid %d\nVNC：%s\n日志：%s/%s.log%s%s", p, vnc, rdir, vm.name,
                                      note[0] ? "\n" : "", note);
                    else ui_msg("[启动失败] %s", err);
                }
            } else if (sel == 1) {
                char err[512];
                if (vm_validate(&vm, err, sizeof err) != EXIT_OK) {
                    if (!vm.hda[0] && !vm.hda2[0] && prompt_make_disk(vm.name)) {
                        if (vm_validate(&vm, err, sizeof err) != EXIT_OK) { ui_msg("%s", err); continue; }
                    } else { ui_msg("%s", err); continue; }
                }
                if (disk_conflict_guard(&vm)) continue;
                if (pid_alive(pid)) {
                    char sp[PATHBUF];
                    serial_sock_path(vm.name, sp, sizeof sp);
                    if (access(sp, F_OK) != 0) {
                        if (!ui_confirm("这台在后台运行，串口未连接，停止并改用控制台重启？")) continue;
                        vm_force_stop();
                        if (pid_alive(pid)) { ui_msg("进程未停止，请先执行强制断电"); continue; }
                    }
                }
                vm_start_foreground(&vm);
            } else if (sel == 2) {
                const char *act[] = {"暂停[继续占内存]", "恢复运行", "查看状态",
                                     "发送 Ctrl+Alt+Del", "系统重启[Reset]"};
                int a = ui_menu("控制", act, 5);
                if (a == 0) do_control(1);
                else if (a == 1) do_control(2);
                else if (a == 2) do_control(0);
                else if (a == 3) do_control(6);
                else if (a == 4) do_control(5);
            } else if (sel == 3) {
                char why[256];
                if (!vm_suspend_supported(&vm, why, sizeof why)) {
                    ui_msg("%s\n改用 [暂停] 或 [正常关机]\n把固件改成不使用 UEFI 变量盘也可挂起，但会丢失启动项记录", why);
                } else vm_suspend();
            }
            else if (sel == 4) { if (ui_confirm("删除后将无法快速回滚，是否继续？")) vm_drop_suspend(); }
            else if (sel == 5) vm_poweroff();
            else if (sel == 6) {
                int fp = vm_live_pid(&vm);
                if (fp <= 0) ui_note("虚拟机未启动\n没有可断电的进程");
                else if (ui_confirm("该操作可能导致数据丢失或虚拟机损坏，是否继续？")) vm_force_stop();
            } else if (sel == 7) {
                char path[PATHBUF], err[320];
                if (shot_take(vm.name, path, sizeof path, err, sizeof err) == 0)
                    ui_msg("已保存 [%s]", path);
                else ui_msg("%s", err);
            } else if (sel == 8) show_log();
            else if (sel == 9) show_command();
            else if (sel == 10) vm_monitor();
            else if (sel == 11) action_screen();
            else if (sel == 12) menu_img();
            else if (sel == 13) menu_env();
            else if (sel == 14) {
                char err[256];
                if (ui_confirm("清空这台机器的 UEFI 变量盘？\n启动项和安全启动状态会一起没，下次启动按出厂状态走"))
                {
                    if (vm_vars_clear(&vm, err, sizeof err)) ui_msg("变量盘已清空，下次启动时重建");
                    else ui_msg("%s", err);
                }
            }
            else if (sel == 15) { vm_delete(vm.name); return; }
            else return;
        }
    }
}
/* ------------------------------------------------------------------
 * QEMU 监视器：把 HMP 命令原样送给 qemu（走 QMP 的 human-monitor-command）
 * ------------------------------------------------------------------ */
#define MON_ROWS 200
#define MON_LINE 300

static int mon_kind[MON_ROWS];
static char mon_buf[MON_ROWS][MON_LINE];
static int mon_n = 0;

/* 一行太长就按显示宽度折开，别让它在屏幕上截一半 */
static void mon_wrap_push(const char *txt, int kind, int width) {
    const char *p = txt;
    if (width < 10) width = 10;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);
        int i = 0;
        while (i < len) {
            int start = i, wsum = 0, step;
            while (i < len) {
                unsigned char c = (unsigned char)p[i];
                int cw = c >= 0xE0 ? 2 : 1;
                step = c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 1));
                if (wsum + cw > width) break;
                wsum += cw;
                i += step;
            }
            if (i == start) break;
            if (mon_n >= MON_ROWS) {
                memmove(mon_buf[0], mon_buf[1], (MON_ROWS - 1) * MON_LINE);
                memmove(mon_kind, mon_kind + 1, (MON_ROWS - 1) * sizeof(int));
                mon_n = MON_ROWS - 1;
            }
            {
                int l = i - start;
                if (l > MON_LINE - 1) l = MON_LINE - 1;
                memcpy(mon_buf[mon_n], p + start, l);
                mon_buf[mon_n][l] = '\0';
                mon_kind[mon_n] = kind;
                mon_n++;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

void vm_monitor(void) {
    WINDOW *w;
    char sock[PATHBUF], info[PATHBUF + 64];
    int live = vm_state_of(vm.name, read_pid(vm.name));

    mon_n = 0;
    qmp_path_for(vm.name, sock, sizeof sock);
    if (live == 3 || live == 2)
        mon_wrap_push("QEMU 监视器：输入 HMP 命令后回车，help 看全部命令；Esc 返回", 0, COLS - 4);
    else
        mon_wrap_push("虚拟机未启动，监视器只在运行中可用；先按 b 启动", 2, COLS - 4);

    w = newwin(LINES, COLS, 0, 0);
    if (!w) return;
    g_top = w;
    keypad(w, TRUE);

    while (1) {
        int rows = LINES - 6, i, first;
        char cmd[256];

        if (rows < 1) rows = 1;
        werase(w);
        page_head(w, "QEMU 监视器");
        fmt_to(info, sizeof info, "%s   [%s]", vm.name, state_word(live));
        put_u8(w, 3, 1, info, COLS - 2, A_BOLD);
        put_right(w, 3, COLS - 2, base_name(sock), g_grey);
        hline_grey(w, 4, 1, COLS - 3);

        first = mon_n - rows;
        if (first < 0) first = 0;
        for (i = 0; i < rows && first + i < mon_n; i++) {
            int k = mon_kind[first + i];
            int attr = k == 2 ? (S_RED) : (k == 1 ? A_BOLD : 0);
            put_u8(w, 5 + i, 1, mon_buf[first + i], COLS - 3, attr);
        }
        status_or_hint_at(w, LINES - 1, "输入 HMP 命令回车执行   help [命令列表]   Esc [返回]");
        put_u8(w, LINES - 2, 1, ">", 1, COLOR_PAIR(5) | A_BOLD);
        wrefresh(w);

        cmd[0] = '\0';
        if (!inline_text(w, LINES - 2, 2, "", cmd, sizeof cmd, 0, 0)) break;
        if (!cmd[0]) continue;
        {
            char out[32768], err[512], echo[300];
            mon_wrap_push("", 0, COLS - 4);
            fmt_to(echo, sizeof echo, "> %s", cmd);
            mon_wrap_push(echo, 1, COLS - 4);
            if (qmp_hmp(vm.name, cmd, out, sizeof out, err, sizeof err) != 0) {
                mon_wrap_push(err, 2, COLS - 4);
            } else if (!out[0]) {
                mon_wrap_push("(无输出)", 0, COLS - 4);
            } else mon_wrap_push(out, 0, COLS - 4);
        }
        touchwin(stdscr);
    }
    close_win(w);
    touchwin(stdscr);
}

/* ------------------------------------------------------------------
 * 配置页：分组的字段列表
 * ------------------------------------------------------------------ */


static const Row cfg_rows[] = {
    {1, "[硬件]", 0},
    {0, "架构", F_ARCH},
    {0, "主板类型", F_MACHINE},
    {0, "CPU 型号", F_CPU},
    {0, "核心数", F_CORES},
    {0, "每核线程", F_THREADS},
    {0, "内存", F_MEM},
    {0, "显卡", F_GPU},
    {0, "声卡", F_AUDIO},
    {2, "", 0},
    {1, "[存储]", 0},
    {0, "硬盘A", F_HDA},
    {0, "硬盘B", F_HDA2},
    {0, "光驱A", F_CD},
    {0, "光驱B", F_CD2},
    {0, "软驱A", F_FDA},
    {0, "软驱B", F_FDB},
    {0, "磁盘接口", F_IFTYPE},
    {2, "", 0},
    {1, "[共享]", 0},
    {0, "启用共享", F_SHARE_ON},
    {0, "共享文件夹", F_SHARED},
    {0, "挂载点", F_SHARE_MNT},
    {0, "9p 共享名", F_SHARE_TAG},
    {0, "只读共享", F_SHARE_RO},
    {0, "自动挂载", F_SHARE_AUTO},
    {2, "", 0},
    {1, "[显示]", 0},
    {0, "显示方式", F_DISPLAY},
    {0, "VNC 地址", F_VNCADDR},
    {0, "VNC 端口", F_VNCPORT},
    {0, "VNC 密码", F_VNCPASS},
    {0, "SPICE 端口", F_SPICE},
    {2, "", 0},
    {1, "[网络]", 0},
    {0, "网卡", F_NIC},
    {0, "User模式网络", F_NETUSER},
    {0, "SSH 转发端口", F_SSH},
    {0, "DNS 服务器 1", F_DNS1},
    {0, "DNS 服务器 2", F_DNS2},
    {2, "", 0},
    {1, "[启动与固件]", 0},
    {0, "启动顺序", F_BOOT},
    {0, "启动菜单", F_BOOTMENU},
    {0, "固件", F_FW},
    {0, "自定义 BIOS", F_BIOS},
    {0, "OVMF CODE", F_CODE},
    {0, "OVMF VARS", F_VARS},
    {2, "", 0},
    {1, "[高级设置]", 0},
    {0, "时间跟随物理机", F_LOCALTIME},
    {0, "mem-lock=off", F_OVERCOMMIT},
    {0, "嵌套虚拟化", F_NVIRT},
    {0, "自定义Qemu参数", F_ARGS}
};
#define CFG_N ((int)(sizeof cfg_rows / sizeof cfg_rows[0]))

void field_value(int id, char *out, int n) {
    switch (id) {
    case F_ARCH: fmt_to(out, n, "%s", vm.arch); break;
    case F_MACHINE: fmt_to(out, n, "%s", vm.machine[0] ? vm.machine : "[默认]"); break;
    case F_CPU: fmt_to(out, n, "%s", vm.cpu[0] ? vm.cpu : "[默认]"); break;
    case F_CORES: fmt_to(out, n, "%d", vm.cores); break;
    case F_THREADS: fmt_to(out, n, "%d", vm.threads); break;
    case F_MEM: if (vm.mem_auto) fmt_to(out, n, "自动（%d M）", host_avail_mb() - 100); else fmt_to(out, n, "%d M", vm.mem); break;
    case F_GPU: fmt_to(out, n, "%s", vm.gpu[0] ? vm.gpu : "[不设]"); break;
    case F_AUDIO: fmt_to(out, n, "%s", strcmp(vm.audio, "none") ? vm.audio : "[无]"); break;
    case F_HDA: fmt_to(out, n, "%s", vm.hda[0] ? vm.hda : "[未选择]"); break;
    case F_HDA2: fmt_to(out, n, "%s", vm.hda2[0] ? vm.hda2 : "[未选择]"); break;
    case F_CD: fmt_to(out, n, "%s", vm.cdrom[0] ? vm.cdrom : "[未选择]"); break;
    case F_CD2: fmt_to(out, n, "%s", vm.cdrom2[0] ? vm.cdrom2 : "[未选择]"); break;
    case F_FDA: fmt_to(out, n, "%s", vm.fda[0] ? vm.fda : "[未选择]"); break;
    case F_FDB: fmt_to(out, n, "%s", vm.fdb[0] ? vm.fdb : "[未选择]"); break;
    case F_IFTYPE: fmt_to(out, n, "%s", vm.if_type[0] ? vm.if_type : "[不指定]"); break;
    case F_SHARED:
        if (vm.shared_path[0]) fmt_to(out, n, "%s", vm.shared_path);
        else fmt_to(out, n, "[未选择]");
        break;
    case F_SHARE_ON: fmt_to(out, n, "%s", vm.shared ? "[开]" : "[关]"); break;
    case F_SHARE_TAG: fmt_to(out, n, "%s", vm.share_tag[0] ? vm.share_tag : "[默认 hostshare]"); break;
    case F_SHARE_MNT: fmt_to(out, n, "%s", vm.share_mnt[0] ? vm.share_mnt : "[未设置]"); break;
    case F_SHARE_RO: fmt_to(out, n, "%s", vm.share_ro ? "[开]" : "[关]"); break;
    case F_SHARE_AUTO: fmt_to(out, n, "%s", vm.share_auto ? "[开]" : "[关]"); break;
    case F_DISPLAY: fmt_to(out, n, "%s", vm.display); break;
    case F_VNCADDR: fmt_to(out, n, "%s", vm.vnc_addr); break;
    case F_VNCPORT: fmt_to(out, n, "%d", vm.vnc_port); break;
    case F_VNCPASS: fmt_to(out, n, "%s", vm.vnc_pass[0] ? vm.vnc_pass : "[无密码]"); break;
    case F_SPICE: fmt_to(out, n, "%d", vm.spice_port); break;
    case F_NIC: fmt_to(out, n, "%s", vm.nic[0] ? vm.nic : "[不接网卡]"); break;
    case F_NETUSER: fmt_to(out, n, "%s", vm.net_user ? "[开]" : "[关]"); break;
    case F_SSH: fmt_to(out, n, "%d", vm.ssh_port); break;
    case F_DNS1: fmt_to(out, n, "%s", vm.dns1[0] ? vm.dns1 : "[空]"); break;
    case F_DNS2: fmt_to(out, n, "%s", vm.dns2[0] ? vm.dns2 : "[空]"); break;
    case F_BOOT: boot_value(out, n); break;
    case F_BOOTMENU: fmt_to(out, n, "%s", vm.boot_menu ? "[开]" : "[关]"); break;
    case F_FW:
        if (!strcmp(vm.firmware, "uefi")) fmt_to(out, n, "[UEFI]");
        else if (!strcmp(vm.firmware, "none")) fmt_to(out, n, "[不使用固件]");
        else fmt_to(out, n, "[默认BIOS]");
        break;
    case F_BIOS: fmt_to(out, n, "%s", vm.bios_file[0] ? vm.bios_file : "[默认]"); break;
    case F_CODE: fmt_to(out, n, "%s", vm.code_file[0] ? vm.code_file : "[默认]"); break;
    case F_VARS: fmt_to(out, n, "%s", vm.vars_file[0] ? vm.vars_file : "[默认]"); break;
    case F_LOCALTIME: fmt_to(out, n, "%s", vm.localtime ? "[开]" : "[关]"); break;
    case F_OVERCOMMIT: fmt_to(out, n, "%s", vm.overcommit ? "[开]" : "[关]"); break;
    case F_NVIRT: fmt_to(out, n, "%s", vm.nvirt ? "[开]" : "[关]"); break;
    case F_ARGS: fmt_to(out, n, "%s", vm.args[0] ? vm.args : "[空]"); break;
    default: out[0] = '\0'; break;
    }
}

void field_edit(int id) {
    char t[PATHBUF];
    switch (id) {
    case F_ARCH: menu_arch(); break;
    case F_MACHINE: menu_machine(); break;
    case F_CPU: menu_cpu(); break;
    case F_CORES: menu_cores(); break;
    case F_THREADS: menu_threads(); break;
    case F_MEM: menu_mem(); break;
    case F_GPU: menu_gpu(); break;
    case F_AUDIO: menu_audio(); break;
    case F_HDA: ui_browse("选择主磁盘", "/storage/emulated/0", ".qcow2", vm.hda, sizeof vm.hda, 0); break;
    case F_HDA2: ui_browse("选择第二块硬盘", "/storage/emulated/0", ".qcow2", vm.hda2, sizeof vm.hda2, 0); break;
    case F_CD: ui_browse("选择光盘 1", "/storage/emulated/0", ".iso", vm.cdrom, sizeof vm.cdrom, 0); break;
    case F_CD2: ui_browse("选择光盘 2", "/storage/emulated/0", ".iso", vm.cdrom2, sizeof vm.cdrom2, 0); break;
    case F_FDA: ui_browse("选择软盘 a", "/storage/emulated/0", ".img", vm.fda, sizeof vm.fda, 0); break;
    case F_FDB: ui_browse("选择软盘 b", "/storage/emulated/0", ".img", vm.fdb, sizeof vm.fdb, 0); break;
    case F_IFTYPE: {
        const char *items[] = {"virtio（最快）", "ide", "scsi", "sata", "nvme", "不指定（用 -hda）"};
        const char *vals[] = {"virtio", "ide", "scsi", "sata", "nvme", ""};
        pick_value("磁盘接口", vm.if_type, items, vals, 6, vm.if_type, sizeof vm.if_type);
        break;
    }
    case F_SHARED: {
        char t2[PATHBUF];
        fmt_to(t2, sizeof t2, "%s", vm.shared_path);
        if (ui_browse("选择要共享的目录", "/storage/emulated/0", "", t2, sizeof t2, 1)) {
            fmt_to(vm.shared_path, sizeof vm.shared_path, "%s", t2);
            if (!vm.share_mnt[0]) {
                char m[PATHBUF], sug[PATHBUF];
                const char *b = strrchr(t2, '/');
                fmt_to(sug, sizeof sug, "/mnt/%s", b && b[1] ? b + 1 : "share");
                fmt_to(m, sizeof m, "%s", sug);
                if (ui_input("挂载点", "客户机内的挂载目录，须为绝对路径；留空则不共享", m, m, sizeof m, 0) && m[0] == '/')
                    fmt_to(vm.share_mnt, sizeof vm.share_mnt, "%s", m);
            }
        }
        break;
    }
    case F_SHARE_ON:
        vm.shared = !vm.shared;
        break;
    case F_SHARE_TAG: {
        fmt_to(t, sizeof t, "%s", vm.share_tag);
        while (ui_input("挂载标签", "9p 共享名，可用字母、数字与下划线", t, t, sizeof t, 0)) {
            if (!t[0] || strpbrk(t, " ,=\t")) { flash_err("标签不能为空，且不能包含空格、逗号或等号"); continue; }
            fmt_to(vm.share_tag, sizeof vm.share_tag, "%s", t);
            break;
        }
        break;
    }
    case F_SHARE_MNT: {
        fmt_to(t, sizeof t, "%s", vm.share_mnt);
        while (ui_input("挂载点", "客户机内绝对路径，例如 /mnt/hostshare", t, t, sizeof t, 0)) {
            if (t[0] != '/') { flash_err("挂载点须以 / 开头"); continue; }
            fmt_to(vm.share_mnt, sizeof vm.share_mnt, "%s", t);
            break;
        }
        break;
    }
    case F_SHARE_RO: vm.share_ro = !vm.share_ro; break;
    case F_SHARE_AUTO: vm.share_auto = !vm.share_auto; break;
    case F_DISPLAY: menu_display(); break;
    case F_VNCADDR: {
        fmt_to(t, sizeof t, "%s", vm.vnc_addr);
        while (ui_input("VNC 地址", "127.0.0.1 只给本机，0.0.0.0 允许局域网", t, t, sizeof t, 0)) {
            char why[128];
            if (valid_addr(t, why, sizeof why)) {
                fmt_to(vm.vnc_addr, sizeof vm.vnc_addr, "%s", t);
                break;
            }
            flash_err(why);
        }
        break;
    }
    case F_VNCPORT: ui_num("VNC 端口", "端口", 5900, 5999, 1, &vm.vnc_port); break;
    case F_VNCPASS: {
        fmt_to(t, sizeof t, "%s", vm.vnc_pass);
        if (ui_input("VNC 密码", "留空表示不要密码", t, t, sizeof t, 0))
            fmt_to(vm.vnc_pass, sizeof vm.vnc_pass, "%s", t);
        break;
    }
    case F_SPICE: ui_num("SPICE 端口", "端口", 1024, 65535, 100, &vm.spice_port); break;
    case F_NIC: menu_nic(); break;
    case F_NETUSER: vm.net_user = !vm.net_user; break;
    case F_SSH: ui_input_port("SSH 转发端口", &vm.ssh_port); break;
    case F_DNS1: fmt_to(t, sizeof t, "%s", vm.dns1); if (ui_input("DNS 1", "留空表示不用", t, t, sizeof t, 0)) fmt_to(vm.dns1, sizeof vm.dns1, "%s", t); break;
    case F_DNS2: fmt_to(t, sizeof t, "%s", vm.dns2); if (ui_input("DNS 2", "留空表示不用", t, t, sizeof t, 0)) fmt_to(vm.dns2, sizeof vm.dns2, "%s", t); break;
    case F_BOOT: menu_boot(); break;
    case F_BOOTMENU: vm.boot_menu = !vm.boot_menu; break;
    case F_FW: menu_firmware(); break;
    case F_BIOS: ui_browse("选择 BIOS 文件", "/storage/emulated/0", ".bin", vm.bios_file, sizeof vm.bios_file, 0); break;
    case F_CODE: ui_browse("选择 OVMF CODE", "/storage/emulated/0", ".fd", vm.code_file, sizeof vm.code_file, 0); break;
    case F_VARS: ui_browse("选择 OVMF VARS", "/storage/emulated/0", ".fd", vm.vars_file, sizeof vm.vars_file, 0); break;
    case F_LOCALTIME: vm.localtime = !vm.localtime; break;
    case F_OVERCOMMIT: vm.overcommit = !vm.overcommit; break;
    case F_NVIRT: vm.nvirt = !vm.nvirt; break;
    case F_ARGS: menu_args(); break;
    default: break;
    }
}

/* 配置页：一个可滚动的分组表单，方向键选字段、回车改 */
/* 配置页：分组字段，方向键选、回车改 */
/* 配置页：极简表单 */
int neg_value(const char *v) {
    const char *p = v;
    if (!v || !v[0]) return 0;
    if (*p == '[') p++;
    if (!strncmp(p, "未", 3) || !strncmp(p, "无", 3) || !strncmp(p, "空", 3)) return 1;
    if (!strncmp(p, "不", 3) && strncmp(p, "不使用", 9)) return 1;
    return 0;
}

int cfg_inline_edit(WINDOW *w, int y, int id) {
    char *dst = NULL;
    char init[PATHBUF], got[PATHBUF];
    int maxlen = 0, ok, num = 0, lo = 0, hi = 0;
    fmt_to(init, sizeof init, "%s", "");
    switch (id) {
    case F_VNCADDR: dst = vm.vnc_addr; maxlen = sizeof vm.vnc_addr; break;
    case F_VNCPASS: dst = vm.vnc_pass; maxlen = sizeof vm.vnc_pass; break;
    case F_DNS1: dst = vm.dns1; maxlen = sizeof vm.dns1; break;
    case F_DNS2: dst = vm.dns2; maxlen = sizeof vm.dns2; break;
    case F_ARGS: dst = vm.args; maxlen = sizeof vm.args; break;
    case F_SHARE_TAG: dst = vm.share_tag; maxlen = sizeof vm.share_tag; break;
    case F_SHARE_MNT: dst = vm.share_mnt; maxlen = sizeof vm.share_mnt; break;
    case F_VNCPORT: num = 1; lo = 5900; hi = 5999; break;
    case F_SPICE: num = 2; lo = 1024; hi = 65535; break;
    case F_SSH: num = 3; lo = 0; hi = 65535; break;
    case F_CORES: num = 4; lo = 1; hi = host_cores(); break;
    case F_THREADS: num = 5; lo = 1; hi = 4; break;
    case F_MEM: num = 6; lo = 256; hi = host_avail_mb(); break;
    default: return -1;
    }
    if (num == 1) fmt_to(init, sizeof init, "%d", vm.vnc_port);
    else if (num == 2) fmt_to(init, sizeof init, "%d", vm.spice_port);
    else if (num == 3) fmt_to(init, sizeof init, "%d", vm.ssh_port > 0 ? vm.ssh_port : 0);
    else if (num == 4) fmt_to(init, sizeof init, "%d", vm.cores);
    else if (num == 5) fmt_to(init, sizeof init, "%d", vm.threads);
    else if (num == 6) { if (!vm.mem_auto) fmt_to(init, sizeof init, "%d", vm.mem); }
    else fmt_to(init, sizeof init, "%s", dst);
    {
        const Row *r = &cfg_rows[0];
        int i;
        for (i = 0; i < CFG_N; i++) if (cfg_rows[i].id == id) { r = &cfg_rows[i]; break; }
        g_clear_cols = cfg_left_cols();
        mvwhline(w, y, 0, ' ', g_clear_cols);   /* 只清左栏，别把右边说明擦掉 */
        put_u8(w, y, 2, r->label, 15, A_BOLD);
    }
    wrefresh(w);
    yellow_hint(w, getmaxy(w) - 2, "输入中：Enter 保存   Esc 取消");
    wrefresh(w);
    ok = inline_text(w, y, 18, init, got, maxlen > 0 ? maxlen : (int)sizeof got, id == F_VNCPASS, num != 0);
    g_clear_cols = 0;
    if (!ok) { touchwin(w); return 0; }
    if (num) {
        char *p;
        int v;
        if (!got[0]) {
            if (num == 6) { vm.mem_auto = 1; return 1; }
            flash_err("这一项不能空着"); touchwin(w); return 0;
        }
        for (p = got; *p; p++) if (*p < '0' || *p > '9') { flash_err("该项只能填写数字"); touchwin(w); return 0; }
        v = atoi(got);
        if (v < lo || v > hi) {
            char msg[96];
            if (num == 6) fmt_to(msg, sizeof msg, "内存范围 %d-%d MB", lo, hi);
            else if (num == 3) fmt_to(msg, sizeof msg, "端口填 0 关闭，或 1024-65535");
            else fmt_to(msg, sizeof msg, "范围 %d-%d", lo, hi);
            flash_err(msg); touchwin(w); return 0;
        }
        if (num == 1) vm.vnc_port = v;
        else if (num == 2) vm.spice_port = v;
        else if (num == 3) vm.ssh_port = v;
        else if (num == 4) vm.cores = v;
        else if (num == 5) vm.threads = v;
        else if (num == 6) { vm.mem = v; vm.mem_auto = 0; }
        return 1;
    }
    if (id == F_VNCADDR) {
        char why[128];
        if (!valid_addr(got, why, sizeof why)) { flash_err(why); touchwin(w); return 0; }
    }
    fmt_to(dst, maxlen, "%s", got);
    if (id == F_SHARED) vm.shared = got[0] ? 1 : 0;
    return 1;
}

/* 长路径压成 "…/父目录/文件名"，尾巴看得见 */
static void ell_path(const char *in, char *out, size_t cap, int width) {
    const char *p, *cut = NULL;
    int seen = 0;
    for (p = in + strlen(in); p > in; p--) {
        if (*p == '/') { seen++; if (seen == 2) { cut = p; break; } }
    }
    if (cut) fmt_to(out, cap, "…%s", cut);
    else fmt_to(out, cap, "%s", in);
    if ((int)dwidth(out) > width) {
        const char *s2 = strrchr(in, '/');
        fmt_to(out, cap, "…%s", s2 ? s2 + 1 : in);
    }
}

/* 配置页左栏宽度：够宽才分栏，窄屏照旧单栏，不然说明栏会挤成一团 */
static int cfg_two_col(void) { return COLS >= 78; }

static int cfg_left_cols(void) {
    int rw, lw;
    if (!cfg_two_col()) return COLS - 2;
    rw = (COLS >= 96) ? 32 : 26;
    lw = COLS - rw - 3;
    if (lw < 44) lw = COLS - 26;
    if (lw > COLS - 2) lw = COLS - 2;
    return lw;
}

/* 选中这一项到底是什么意思，右侧说清 */
static const char *field_desc(int id) {
    switch (id) {
    case F_ARCH: return "客户机 CPU 架构\n需与安装的系统镜像一致\n更改后原系统无法启动";
    case F_MACHINE: return "主板型号\nx86_64 通常为 pc\nARM 通常为 virt";
    case F_CPU: return "模拟的处理器型号\n留空则使用该架构默认值";
    case F_CORES: return "分配给虚拟机的核心数\n不应超过宿主机核心数";
    case F_THREADS: return "每个核心的线程数\n通常填 1";
    case F_MEM: return "内存容量，单位 MB\n留空则按宿主机剩余内存计算";
    case F_GPU: return "显示适配器类型\nstd 为标准 VGA";
    case F_AUDIO: return "声卡设备\n选择无则不启用音频";
    case F_HDA: return "主硬盘镜像文件\n支持 qcow2 与 raw";
    case F_HDA2: return "第二块硬盘，可留空";
    case F_CD: return "光驱中的 ISO 镜像\n安装系统时挂载，完成后可移除";
    case F_CD2: return "第二张 ISO 镜像，可留空";
    case F_FDA: return "软盘镜像，仅旧系统使用";
    case F_FDB: return "第二张软盘，可留空";
    case F_IFTYPE: return "磁盘控制器类型\nvirtio 性能最好，ide 兼容性最强";
    case F_SHARE_ON: return "共享功能总开关\n关闭后以下各项均不生效";
    case F_SHARED: return "宿主机上要共享的目录\n回车打开目录选择器\n默认为空，选择后生效";
    case F_SHARE_MNT: return "客户机中的挂载路径\n须为绝对路径，如 /mnt/share\n为空时共享不生效";
    case F_SHARE_TAG: return "9p 共享名，即 mount_tag\n客户机挂载命令中使用该名称\n默认 hostshare，不含空格";
    case F_SHARE_RO: return "以只读方式挂载共享目录\n启用后不再附加 FAT 设备";
    case F_SHARE_AUTO: return "启动时生成挂载命令\n并在运行目录写入 fstab 记录";
    case F_DISPLAY: return "画面输出方式\nvnc 供远程连接，sdl 在本机开窗口";
    case F_VNCADDR: return "VNC 监听地址\n127.0.0.1 仅限本机访问";
    case F_VNCPORT: return "VNC 端口，范围 5900-5999";
    case F_VNCPASS: return "VNC 访问密码\n留空则不设密码";
    case F_SPICE: return "SPICE 端口\n未使用可忽略";
    case F_NIC: return "网卡型号\nvirtio 性能最好";
    case F_NETUSER: return "用户模式网络\n无需额外配置即可联网";
    case F_SSH: return "将客户机 22 端口映射到宿主机\n填 0 表示不转发";
    case F_DNS1: return "客户机使用的第一个 DNS";
    case F_DNS2: return "备用 DNS";
    case F_BOOT: return "启动顺序\nc 硬盘，d 光驱，a 软驱，n 网络";
    case F_BOOTMENU: return "开机时显示启动设备菜单";
    case F_FW: return "固件类型，BIOS 或 UEFI\nARM 架构必须使用 UEFI 固件";
    case F_BIOS: return "自定义 BIOS 文件\n通常无需修改";
    case F_CODE: return "UEFI CODE 固件文件";
    case F_VARS: return "UEFI 变量存储文件\n保存启动项等设置\n删除后会自动重建";
    case F_LOCALTIME: return "客户机时间与宿主机保持一致";
    case F_OVERCOMMIT: return "允许内存超额分配\n可节省内存，负载高时性能下降";
    case F_NVIRT: return "嵌套虚拟化\n允许在客户机内再运行虚拟机";
    case F_ARGS: return "附加的 QEMU 命令行参数\n参数错误会导致启动失败";
    }
    return "";
}

static void cfg_paint_desc(WINDOW *w, int idx) {
    int lw = cfg_left_cols(), rw = COLS - lw - 3;
    const char *d = (idx >= 0 && idx < CFG_N && !cfg_rows[idx].hdr) ? field_desc(cfg_rows[idx].id) : "";
    const char *p = d;
    int y = 5;
    if (!cfg_two_col()) return;
    /* 先把整块说明擦干净，不然短文案盖不掉上一项的长文案 */
    for (y = 3; y < LINES - 1; y++) { wmove(w, y, lw + 2); wclrtoeol(w); }
    y = 6;
    put_u8(w, 3, lw + 3, "说明", rw, A_BOLD);
    hline_grey(w, 4, lw + 3, rw);
    while (p && *p && y < LINES - 2) {
        const char *nl = strchr(p, '\n');
        char line[128];
        int ln = nl ? (int)(nl - p) : (int)strlen(p);
        if (ln > (int)sizeof line - 1) ln = (int)sizeof line - 1;
        memcpy(line, p, (size_t)ln);
        line[ln] = '\0';
        put_u8(w, y++, lw + 3, line, rw, 0);
        p = nl ? nl + 1 : NULL;
    }
}

void cfg_paint_row(WINDOW *w, int rowi, int idx, int selp) {
    const Row *r = &cfg_rows[idx];
    int y = 3 + rowi;
    int lw = cfg_left_cols();
    char val[PATHBUF];
    /* 这一行只清左栏：清整行会把右边说明擦掉，完全不擦又会留下上一帧的白条 */
    wattron(w, COLOR_PAIR(0));
    mvwhline(w, y, 0, ' ', lw);
    wattroff(w, COLOR_PAIR(0));
    if (r->hdr == 2) return;
    if (r->hdr) {
        int x;
        put_u8(w, y, 1, r->label, lw - 2, A_BOLD);
        x = 1 + (int)dwidth(r->label) + 2;
        hline_grey(w, y, x, lw - 2 - x);
        return;
    }
    field_value(r->id, val, sizeof val);
    if ((int)dwidth(val) > lw - 20) {
        char sv[PATHBUF];
        ell_path(val, sv, sizeof sv, lw - 20);
        fmt_to(val, sizeof val, "%s", sv);
    }
    if (selp) {
        wattron(w, COLOR_PAIR(6));
        mvwhline(w, y, 0, ' ', lw);
        wattroff(w, COLOR_PAIR(6));
    }
    {
        int vattr = selp ? (COLOR_PAIR(6) | A_BOLD) : (neg_value(val) ? g_grey : 0);
        put_u8(w, y, 1, r->label, 16, selp ? (COLOR_PAIR(6) | A_BOLD) : 0);
        put_u8(w, y, 18, val, lw - 19, vattr);
    }
}


void action_screen(void) {
    int sel = 1, top = 0, ch;
    WINDOW *w = NULL;
    int need = 1, last_act = -1, dirty = 0;

    while (1) {
        int rows_vis = LINES - 5, i;
        char head[192], pos[32];

        if (sel > CFG_N - 1) sel = CFG_N - 1;
        if (sel < top) top = sel;
        if (sel >= top + rows_vis) top = sel - rows_vis + 1;
        if (!w) {
            w = newwin(LINES, COLS, 0, 0);
    g_top = w;
            if (!w) return;
            keypad(w, TRUE);
            need = 1;
        }

        if (need) {
            wresize(w, LINES, COLS);
            werase(w);
            rows_vis = LINES - 5;
            fmt_to(head, sizeof head, dirty ? "配置 [%s] *" : "配置 [%s]", vm.name);
            page_head(w, head);
            for (i = 0; i < rows_vis && top + i < CFG_N; i++)
                cfg_paint_row(w, i, top + i, (top + i) == sel);
            if (cfg_two_col()) {
                int lw = cfg_left_cols(), j;
                for (j = 3; j < LINES - 1; j++) put_u8(w, j, lw + 1, bar_ch(), 1, g_grey);
                cfg_paint_desc(w, sel);
            }
            {
                const char *hint = "↑↓ [选择]   Enter [修改]   S [保存]   Esc [返回]";
                if (dwidth(hint) > COLS - 18) hint = "↑↓ [选择]  Enter [修改]  S [保存]  Esc [返回]";
                status_or_hint_at(w, LINES - 1, hint);
                fmt_to(pos, sizeof pos, "%d/%d", sel + 1, CFG_N);
                if (status_active()) pos[0] = '\0';
                put_right(w, LINES - 1, COLS - 2, pos, g_grey);
            }
            wrefresh(w);
            need = 0;
            last_act = status_active();
        }

        wtimeout(w, 300);
        ch = wgetch(w);
        if (ch == ERR) {
            int act = status_active();
            if (act != last_act) { need = 1; last_act = act; }
            continue;
        }
        if (ch == 27) {
            if (dirty) {
                int k;
                status_or_hint_at(w, LINES - 1,
                    "有未保存的改动   S [保存并返回]   N [不保存]   Esc [继续改]");
                wrefresh(w);
                wtimeout(w, -1);
                k = wgetch(w);
                wtimeout(w, 300);
                if (k == 's' || k == 'S' || k == 'y' || k == 'Y') {
                    vm_save(&vm);
                } else if (k == 'n' || k == 'N' || k == 'q' || k == 'Q') {
                    { char keep[64]; fmt_to(keep, sizeof keep, "%s", vm.name); vm_load(keep); }   /* 丢掉内存里的改动 */
                } else {
                    need = 1;
                    continue;                  /* 留在配置页继续改 */
                }
            }
            close_win(w);
            return;
        }

        if (ch == 's' || ch == 'S') {
            int k;
            char q[512], path[PATHBUF], shown[PATHBUF];
            const char *a = "保存到 %s？  [y] 保存  [n] 取消";
            const char *b = "保存 %s？ y 保存  n 取消";
            const char *c = "保存 %s？ y/n";
            const char *fmt;
            int fixedw, avail;
            fmt_to(path, sizeof path, "%s/%s.sh", CONF_DIR, vm.name);
            fmt_to(q, sizeof q, a, "");
            if (dwidth(q) + 10 <= COLS - 2) fmt = a;
            else {
                fmt_to(q, sizeof q, b, "");
                if (dwidth(q) + 10 <= COLS - 2) fmt = b;
                else fmt = c;
            }
            fmt_to(q, sizeof q, fmt, "");
            fixedw = dwidth(q);
            avail = COLS - 2 - fixedw;
            short_path(path, shown, sizeof shown, avail);
            fmt_to(q, sizeof q, fmt, shown);
            yellow_hint(w, LINES - 1, q);
            wrefresh(w);
            wtimeout(w, -1);
            k = wgetch(w);
            wtimeout(w, 300);
            if (k == 'y' || k == 'Y' || k == 's' || k == 'S') {
                vm_save(&vm);
                dirty = 0;
                ui_msg("[已保存] %s/%s.sh", CONF_DIR, vm.name);
            }
            need = 1;
            continue;
        }

        if (ch == KEY_UP || ch == 'k' || ch == KEY_DOWN || ch == 'j') {
            int old = sel;
            int n2 = sel;
            if (ch == KEY_UP || ch == 'k') {
                do { n2--; } while (n2 > 0 && cfg_rows[n2].hdr);
                if (n2 >= 0 && !cfg_rows[n2].hdr) sel = n2;
            } else {
                do { n2++; } while (n2 < CFG_N - 1 && cfg_rows[n2].hdr);
                if (n2 <= CFG_N - 1 && !cfg_rows[n2].hdr) sel = n2;
            }
            if (sel < top || sel >= top + rows_vis) {
                need = 1;
            } else if (sel != old) {
                cfg_paint_row(w, old - top, old, 0);
                cfg_paint_row(w, sel - top, sel, 1);
                cfg_paint_desc(w, sel);
                {
                    const char *hint = "↑↓ [选择]   Enter [修改]   S [保存]   Esc [返回]";
                    if (dwidth(hint) > COLS - 18) hint = "↑↓ [选择]  Enter [修改]  S [保存]  Esc [返回]";
                    status_or_hint_at(w, LINES - 1, hint);
                    fmt_to(pos, sizeof pos, "%d/%d", sel + 1, CFG_N);
                    if (status_active()) pos[0] = '\0';
                    put_right(w, LINES - 1, COLS - 2, pos, g_grey);
                }
                wrefresh(w);
            }
            last_act = status_active();
            continue;
        }

        if (ch == KEY_NPAGE) {
            sel += rows_vis; if (sel > CFG_N - 1) sel = CFG_N - 1;
            top = sel - rows_vis + 1; if (top < 0) top = 0;
            need = 1; continue;
        }
        if (ch == KEY_PPAGE) {
            sel -= rows_vis; if (sel < 0) sel = 0;
            top = sel; if (top > CFG_N - rows_vis) top = CFG_N - rows_vis > 0 ? CFG_N - rows_vis : 0;
            need = 1; continue;
        }
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            if (!cfg_rows[sel].hdr) {
                int id = cfg_rows[sel].id;
                /* 能直接填的就在这一行填，别跳到别处去问 */
                {
                    int y = 3 + (sel - top);
                    int r = cfg_inline_edit(w, y, id);
                    if (r != -1) {
                        if (r) dirty = 1;
                        need = 1;
                        continue;
                    }
                }
                close_win(w);
                w = NULL;
                field_edit(id);
                dirty = 1;
                need = 1;
            }
            continue;
        }
    }
}




/* 主页：虚拟机卡片列表 */
/* 主页：虚拟机卡片列表 */
/* 主页：一条一条的虚拟机，简约列表 */
void home_paint_slot(WINDOW *w, int top, int rowi, int idx, Card *cards, int n,
                            int total, int wid, int sel) {
    int y = 3 + rowi * 3;   /* 顶部空一行 */
    char sub[64];
    int miss;
    if (y + 2 > LINES - 2) return;
    mvwhline(w, y, 0, ' ', COLS);
    mvwhline(w, y + 1, 0, ' ', COLS);
    mvwhline(w, y + 2, 0, ' ', COLS);
    if (idx < n) {
        draw_entry(w, y, 1, wid, &cards[idx], sel);
    } else if (idx == n) {
        draw_new_entry(w, y, 1, wid, sel);
    } else {
        miss = fw_missing();
        if (miss) fmt_to(sub, sizeof sub, "[缺 %d 个]", miss);
        else fmt_to(sub, sizeof sub, "[就绪]");
        if (sel) {
            wattron(w, COLOR_PAIR(6));
            mvwhline(w, y, 0, ' ', getmaxx(w));
            mvwhline(w, y + 1, 0, ' ', getmaxx(w));
            wattroff(w, COLOR_PAIR(6));
        }
        put_u8(w, y, 1, "系统固件", wid - 10 > 4 ? wid - 10 : 4, sel ? (COLOR_PAIR(6) | A_BOLD) : 0);
        if (wid >= 30) put_right(w, y, wid, sub, sel ? COLOR_PAIR(6) : g_grey);
    }
    rule(w, y + 2);
    (void)top; (void)total;
}

static void home_screen_classic(void) {
    int sel = 0, top = 0, ch;
    WINDOW *w = NULL;
    int need = 1, last_act = -1;
    Card cards[32];
    int n = 0;
    time_t last_scan = 0;

    while (1) {
        int total, wid, vis, i;
        /* 只在内容可能变过或过了一秒才重扫，按键移动光标不重复读配置 */
        if (need || time(NULL) != last_scan) {
            n = scan_cards(cards, 32);
            last_scan = time(NULL);
            need = 1;
        }
        total = n + 2;

        vis = (LINES - 5) / 3;
        if (vis < 1) vis = 1;
        if (sel >= total) sel = total - 1;
        if (sel < 0) sel = 0;
        if (sel < top) top = sel;
        if (sel >= top + vis) top = sel - vis + 1;

        if (!w) {
            w = newwin(LINES, COLS, 0, 0);
    g_top = w;
            if (!w) return;
            keypad(w, TRUE);
        }
        wid = COLS - 3;
        if (wid > 76) wid = 76;

        if (need) {
            wresize(w, LINES, COLS);
            werase(w);
            page_head(w, NULL);
            for (i = 0; i < vis && top + i < total; i++) {
                int idx = top + i;
                if (3 + i * 3 + 2 > LINES - 2) break;
                home_paint_slot(w, top, i, idx, cards, n, total, wid, idx == sel);
            }
            {
                const char *hint = "↑↓ [选择]   Enter [打开]   b [启动]   c [配置]   x [删除]   i [关于]   Esc [退出]";
                if (dwidth(hint) > COLS - 2) hint = "↑↓ [选择]  Enter [打开]  c [配置]  Esc [退出]";
                if (dwidth(hint) > COLS - 2) hint = "↑↓[选择] Enter[打开] Esc[退出]";
                status_or_hint_at(w, LINES - 1, hint);
            }
            wrefresh(w);
            need = 0;
            last_act = status_active();
        }

        wtimeout(w, 300);
        ch = wgetch(w);
        if (ch == ERR) {
            int act = status_active();
            if (act != last_act) { need = 1; last_act = act; }
            continue;
        }

        if (ch == 27) { close_win(w); return; }        /* 只留 Esc 退出，q 不再退出 */

        if (ch == KEY_UP || ch == KEY_DOWN) {
            int old = sel;
            int moved = 0;
            if (ch == KEY_UP && sel > 0) { sel--; moved = 1; }
            if (ch == KEY_DOWN && sel < total - 1) { sel++; moved = 1; }
            if (moved) {
                if (sel < top || sel >= top + vis) {
                    need = 1;                       /* 翻页了，整屏重画 */
                } else {
                    home_paint_slot(w, top, old - top, old, cards, n, total, wid, 0);
                    home_paint_slot(w, top, sel - top, sel, cards, n, total, wid, 1);
                    {
                        const char *hint = "↑↓ [选择]   Enter [打开]   b [启动]   c [配置]   x [删除]   Esc [退出]";
                        if (dwidth(hint) > COLS - 2) hint = "↑↓ [选择]  Enter [打开]  c [配置]  Esc [退出]";
                        if (dwidth(hint) > COLS - 2) hint = "↑↓[选择] Enter[打开] Esc[退出]";
                        status_or_hint_at(w, LINES - 1, hint);
                    }
                    wrefresh(w);
                }
                last_act = status_active();
            }
            continue;
        }

        if (ch == 'i' || ch == 'I') {
            about_screen();
            need = 1;
            touchwin(stdscr);
            continue;
        }

        /* 按 n 只是把光标挪到“＋ 新建虚拟机”，跟回车一样就地输入 */
        if (ch == 'n' || ch == 'N') {
            sel = n;
            if (sel < top) top = sel;
            if (sel >= top + vis) top = sel - vis + 1;
        }

        /* 新建虚拟机：就在“＋ 新建虚拟机”这一行上输入，不跳新页面 */
        if ((ch == 'n' || ch == 'N' ||
             ch == '\n' || ch == '\r' || ch == KEY_ENTER) && sel == n) {
            int y = 3 + (sel - top) * 3;
            char nm[64];
            int x;
            mvwhline(w, y, 0, ' ', getmaxx(w));
            mvwhline(w, y + 1, 0, ' ', getmaxx(w));
            put_u8(w, y, 1, "＋ 新建虚拟机", 0, A_BOLD);
            x = getcurx(w) + 2;
            wrefresh(w);
            if (inline_text(w, y, x, "", nm, sizeof nm, 0, 0)) {
                new_vm_named(nm);
            }
            touchwin(stdscr);
            need = 1;
            continue;
        }

        if ((ch == 'x' || ch == 'X' || ch == 'b' || ch == 'B') && sel >= n) {
            status_set(0, "这张卡不是虚拟机，先去「＋ 新建虚拟机」");
            continue;
        }

        /* 需要弹确认的两件事先做完再关窗口：
           窗口一关，确认就只能画在空白的 stdscr 上，看着像跳到了另一个界面 */
        if ((ch == 'x' || ch == 'X') && sel < n) {
            vm_delete(cards[sel].name);
            close_win(w);                    /* 卡片没了，整屏重建一遍，别留旧格子 */
            w = NULL;
            need = 1;
            last_act = status_active();
            continue;
        }
        if ((ch == 'b' || ch == 'B') && sel < n) {
            vm_load(cards[sel].name);
            if (vm_validate(&vm, NULL, 0) == EXIT_OK) {
                int rp = vm_live_pid(&vm);
                if (!(rp > 0) && disk_conflict_guard(&vm)) {
                    need = 1;
                    last_act = status_active();
                    continue;
                }
            }
        }

        close_win(w);
        w = NULL;
        if ((ch == 'b' || ch == 'B') && sel < n) {
            char err[512];
            int runpid;
            vm_load(cards[sel].name);
            runpid = vm_live_pid(&vm);
            if (vm_validate(&vm, err, sizeof err) != EXIT_OK) { ui_msg("%s", err); }
            else if (runpid > 0) {
                /* 已经在跑：b 直接接控制台，不再重复启动 */
                vm_start_foreground(&vm);
            } else {
                char note[512];
                int p = vm_start_background(&vm, err, sizeof err);
                note_join(note, sizeof note);
                vm_share_note(&vm, note, sizeof note);
                if (p <= 0) {
                    int ap = vm_adopt_pid(vm.name, vm.hda);
                    if (ap > 0) ui_msg("该镜像已被 PID %d 占用，已接管该进程\n按 m 打开控制项，必要时强制断电后重启", ap);
                    else ui_msg("[启动失败] %s", err);
                }
                else if (note[0]) ui_msg("已启动 %s [pid %d]\n%s", vm.name, p, note);
                else {
                    char ok[96];
                    fmt_to(ok, sizeof ok, "已启动 %s [pid %d]", vm.name, p);
                    status_set(0, ok);
                }
            }
        } else if ((ch == 'c' || ch == 'C') && sel < n) {
            vm_load(cards[sel].name);
            action_screen();
        } else if ((ch == 'x' || ch == 'X') && sel < n) {
            vm_delete(cards[sel].name);
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            if (sel == n) new_vm();
            else if (sel > n) firmware_screen();
            else { vm_load(cards[sel].name); vm_page(); }
        } else if (ch == KEY_RESIZE) {
            ;
        }
        touchwin(stdscr);
        need = 1;
        last_act = status_active();
    }
}

/* ==================================================================
 * 主页（宽屏）：左边一列虚拟机，右边 2/3 显示当前这台的全部要点，
 * 顶部一排按钮：新建 / 设置 / 启动 / 固件。窄终端仍然走卡片版。
 * ================================================================== */


static void home_wide_buttons(WINDOW *w, int focus) {
    static const char *keys[5]  = {"n", "s", "b", "m", "f"};
    static const char *names[5] = {"新建", "设置", "启动", "控制", "固件"};
    int i, x = 2;

    for (i = 0; i < 5; i++) {
        char b[48];
        int wd, k;
        fmt_to(b, sizeof b, "%s [%s]", keys[i], names[i]);
        wd = dwidth(b);
        if (focus == i + 1) {
            for (k = -1; k <= wd; k++) put_u8(w, 3, x + k, " ", 1, COLOR_PAIR(6));
            put_u8(w, 3, x, b, wd, COLOR_PAIR(6) | A_BOLD);
        } else {
            put_u8(w, 3, x, keys[i], 1, A_BOLD);            /* 键位亮一点，好认 */
            put_u8(w, 3, x + 1, b + 1, wd - 1, g_grey);
        }
        x += wd + 3;
    }
}

static void home_wide_list(WINDOW *w, Card *cards, int n, int sel, int top, int lw) {
    int i, vis = LINES - 7;

    for (i = 0; i < vis && top + i < n; i++) {
        int idx = top + i, y = 7 + i, k;
        if (idx == sel) {
            for (k = 0; k < lw - 9; k++) put_u8(w, y, 1 + k, " ", 1, COLOR_PAIR(6));
        }
        put_u8(w, y, 2, cards[idx].name, lw - 13, idx == sel ? (COLOR_PAIR(6) | A_BOLD) : 0);
        {
            char stt[24];
            fmt_to(stt, sizeof stt, "[%s]", state_word(cards[idx].st));
            put_right(w, y, lw - 3, stt,
                      idx == sel ? (int)(COLOR_PAIR(6) | A_BOLD) : state_attr(cards[idx].st));
        }
    }
    if (!n) put_u8(w, 6, 2, "暂无虚拟机", lw - 2, g_grey);
}

/* 一条浅灰细线，跟页头那条同一副模样（逐格写制表符，老终端也不会花屏） */
void hline_grey(WINDOW *w, int y, int x0, int wd) {
    int i;
    for (i = 0; i < wd; i++) put_u8(w, y, x0 + i, line_ch(), 1, g_grey);
}



/* 按显示宽度折行写，返回下一行的 y。用于日志这类长文本 */
static int put_wrap(WINDOW *w, int y, int x, int wd, const char *s, int attr, int maxlines, int *trunc) {
    int lines = 0;
    if (trunc) *trunc = 0;
    if (wd < 4) return y;
    while (s && *s && lines < maxlines && y < LINES - 1) {
        const char *p = s, *lastsp = NULL;
        if (*s == '\n') { s++; continue; }
        char line[600];
        int used = 0, n;
        while (*p) {
            int cl = (*p & 0x80) ? 3 : 1, cw;
            char g[4];
            memcpy(g, p, (size_t)cl); g[cl] = '\0';
            cw = (int)dwidth(g);
            if (*p == '\n') break;
            if (used + cw > wd) break;
            if (*p == ' ') lastsp = p;
            used += cw;
            p += cl;
        }
        if (*p && lastsp && lastsp > s) p = lastsp;
        n = (int)(p - s);
        if (n > (int)sizeof line - 1) n = (int)sizeof line - 1;
        memcpy(line, s, (size_t)n); line[n] = '\0';
        put_u8(w, y, x, line, wd, attr);
        s = p;
        while (*s == ' ') s++;
        y++; lines++;
    }
    if (trunc && s && *s) *trunc = 1;
    return y;
}

static void home_wide_field(WINDOW *w, int y, int x, int lw, const char *label, const char *val) {
    int attr = neg_value(val) ? g_grey : 0;      /* 未启用、无 这类占位值用浅灰 */
    put_u8(w, y, x, label, lw, 0);
    put_u8(w, y, x + lw, val, getmaxx(w) - (x + lw) - 2, attr);
}

static void home_wide_detail(WINDOW *w, int x0, int wd, const Card *c) {
    char v[PATHBUF + 128];
    int y = 5, npid;

    if (!c) {
        put_u8(w, y, x0, "暂无虚拟机", wd, g_grey);
        put_u8(w, y + 1, x0, "按 [n] 新建，按 [f] 查看固件", wd, g_grey);
        return;
    }

    if (vm_load(c->name) != EXIT_OK) {
        put_u8(w, y, x0, c->name, wd, A_BOLD);
        put_u8(w, y + 1, x0, "配置读不出来，可能文件被删了", wd, S_RED);
        return;
    }

    put_u8(w, y, x0, vm.name, wd, A_BOLD);
    npid = c->st == 2 ? read_pid(c->name) : 0;
    if (npid > 0) fmt_to(v, sizeof v, "[%s] [pid %d]", state_word(c->st), npid);
    else fmt_to(v, sizeof v, "[%s]", state_word(c->st));
    put_right(w, y, x0 + wd, v, state_attr(c->st));
    y++;
    hline_grey(w, y, x0, wd);
    y += 2;

    home_wide_field(w, y++, x0, 12, "架构", vm.arch);
    home_wide_field(w, y++, x0, 12, "主板类型", vm.machine);
    fmt_to(v, sizeof v, "%s [%d 核]", vm.cpu, vm.cores);
    home_wide_field(w, y++, x0, 12, "CPU", v);
    fmt_to(v, sizeof v, "%d MB", vm.mem);
    home_wide_field(w, y++, x0, 12, "内存", v);

    if (y < LINES - 4) { hline_grey(w, y, x0, wd); y += 1; }
    if (vm.hda[0]) {
        char sp[PATHBUF];
        long mb = file_mb(vm.hda);
        short_path(vm.hda, sp, sizeof sp, wd - 22);
        if (mb >= 1024) fmt_to(v, sizeof v, "%s  %.1fG", sp, mb / 1024.0);
        else if (mb > 0) fmt_to(v, sizeof v, "%s  %ldM", sp, mb);
        else fmt_to(v, sizeof v, "%s", sp);
    } else fmt_to(v, sizeof v, "未挂载");
    home_wide_field(w, y++, x0, 12, "硬盘A", v);

    if (vm.cdrom[0]) {
        char sp[PATHBUF];
        short_path(vm.cdrom, sp, sizeof sp, wd - 12);
        fmt_to(v, sizeof v, "%s", sp);
        home_wide_field(w, y++, x0, 12, "光驱A", v);
    }

    if (!strcmp(vm.display, "vnc"))
        fmt_to(v, sizeof v, "VNC %s:%d", vm.vnc_addr, vm.vnc_port);
    else fmt_to(v, sizeof v, "%s", vm.display[0] ? vm.display : "vnc");
    home_wide_field(w, y++, x0, 12, "显示方式", v);

    fmt_to(v, sizeof v, "%s", !strcmp(vm.firmware, "uefi") ? "UEFI"
                              : (!strcmp(vm.firmware, "none") ? "不使用固件" : "默认 BIOS"));
    home_wide_field(w, y++, x0, 12, "固件", v);

    fmt_to(v, sizeof v, "%s", vm.audio[0] && strcmp(vm.audio, "none") ? vm.audio : "[无]");
    home_wide_field(w, y++, x0, 12, "声卡", v);
    fmt_to(v, sizeof v, "%s%s", vm.nic[0] ? vm.nic : "[无]",
            vm.net_user ? "[用户网络]" : "");
    home_wide_field(w, y++, x0, 12, "网卡", v);
    if (vm.shared) {
        char sp[PATHBUF];
        short_path(vm.shared_path, sp, sizeof sp, wd - 12);
        fmt_to(v, sizeof v, "%s%s%s", sp,
                vm.share_mode == 1 ? "  FAT" : (vm.share_mode == 0 ? "  9p" : "  9p+FAT"),
                (vm.share_mode != 1 && vm.share_ro) ? " 只读" : "");
    } else fmt_to(v, sizeof v, "[未启用]");
    home_wide_field(w, y++, x0, 12, "共享文件夹", v);

    if (y < LINES - 4) { hline_grey(w, y, x0, wd); y += 1; }
    {
        char lp[PATHBUF], tail[1024], rd[PATHBUF];
        FILE *f;
        tail[0] = '\0';
        runtime_dir_for(c->name, rd, sizeof rd);
        fmt_to(lp, sizeof lp, "%s/%s.qemu.log", rd, c->name);
        f = fopen(lp, "r");
        if (f) {
            char line[512], keep[6][512];
            int nk = 0, i2;
            memset(keep, 0, sizeof keep);
            while (fgets(line, sizeof line, f)) {
                trim(line);
                if (!line[0]) continue;
                if (nk < 6) fmt_to(keep[nk++], sizeof keep[0], "%s", line);
                else {
                    for (i2 = 1; i2 < 6; i2++) memcpy(keep[i2 - 1], keep[i2], sizeof keep[0]);
                    fmt_to(keep[5], sizeof keep[0], "%s", line);
                }
            }
            fclose(f);
            tail[0] = '\0';
            for (i2 = 0; i2 < nk; i2++) {
                int ln = (int)strlen(tail);
                fmt_to(tail + ln, sizeof tail - ln, "%s%s", ln ? "\n" : "", keep[i2]);
            }
        }
        if (!tail[0]) fmt_to(tail, sizeof tail, "无运行记录");
        /* 日志不截断：先写标签，剩余宽度里折行往下排，占满右栏可见区域 */
        int trunc = 0;
        put_u8(w, y, x0, "日志", 12, g_grey);
        y = put_wrap(w, y, x0 + 12, wd - 12, tail, 0, (LINES - 2) - y > 0 ? (LINES - 2) - y : 1, &trunc);
        if (trunc) put_u8(w, y++, x0 + 12, "…", wd - 12, g_grey);
        y++;
    }

}

/* 启动提示里补一句共享目录怎么挂 */
static void vm_share_note(const VM *v, char *note, int n) {
    char sh[260];
    int ln;
    vm_share_hint(v, sh, sizeof sh);
    if (!sh[0]) return;
    ln = (int)strlen(note);
    if (ln >= n - 1) return;
    fmt_to(note + ln, n - ln, "%s%s", ln ? "\n" : "", sh);
}

static void home_wide_start(const char *name) {
    char err[512], note[512];
    int p;

    vm_load(name);
    if (vm_validate(&vm, err, sizeof err) != EXIT_OK) { ui_msg("%s", err); return; }
    if (vm_live_pid(&vm) > 0) { vm_start_foreground(&vm); return; }
    if (disk_conflict_guard(&vm)) return;
    p = vm_start_background(&vm, err, sizeof err);
    note_join(note, sizeof note);
    vm_share_note(&vm, note, sizeof note);
    if (p <= 0) {
        int ap = vm_adopt_pid(vm.name, vm.hda);
        if (ap > 0) ui_msg("该镜像已被 PID %d 占用，已接管该进程\n按 m 打开控制项，必要时强制断电后重启", ap);
        else ui_msg("[启动失败] %s", err);
    }
    else if (note[0]) ui_msg("已启动 %s [pid %d]\n%s", vm.name, p, note);
    else {
        char ok[96];
        fmt_to(ok, sizeof ok, "已启动 %s [pid %d]", vm.name, p);
        status_set(0, ok);
    }
}

static void home_wide(void) {
    int sel = 0, top = 0, focus = 0;
    Card cards[32];
    int n = 0;
    WINDOW *w = NULL;
    int need = 1;
    time_t last_tick = 0;

    while (1) {
        int ch, lw, i, vis;

        if (!need) {
            wtimeout(w, 300);
            ch = wgetch(w);
            if (ch == ERR) {
                if (time(NULL) != last_tick) { last_tick = time(NULL); need = 1; }
                else continue;
            } else {
                need = 1;
                goto handle;
            }
        }

        n = scan_cards(cards, 32);
        if (sel >= n) sel = n - 1;
        if (sel < 0) sel = 0;
        vis = LINES - 8;
        if (vis < 1) vis = 1;
        if (sel < top) top = sel;
        if (sel >= top + vis) top = sel - vis + 1;
        if (top > n - vis) top = n - vis;
        if (top < 0) top = 0;

        lw = COLS / 3;
        if (lw < 22) lw = 22;
        if (lw > 38) lw = 38;

        if (!w) {
            w = newwin(LINES, COLS, 0, 0);
            g_top = w;
            if (!w) return;
            keypad(w, TRUE);
        }
        wresize(w, LINES, COLS);
        werase(w);
        page_head(w, NULL);
        home_wide_buttons(w, focus);
        rule(w, 4);
        put_u8(w, 5, 2, "虚拟机列表", lw - 2, g_grey);
        for (i = 4; i < LINES - 1; i++) put_u8(w, i, lw + 1, bar_ch(), 1, g_grey);
        home_wide_list(w, cards, n, sel, top, lw);
        home_wide_detail(w, lw + 3, COLS - lw - 5, n ? &cards[sel] : NULL);
        if (n > vis) {
            char cnt[32];
            fmt_to(cnt, sizeof cnt, "%d/%d", sel + 1, n);
            put_right(w, LINES - 2, lw - 2, cnt, g_grey);
        }
        {
            const char *hint = "↑↓ [选择]   Tab [换按钮]   Enter [设置]   m [控制]   b [启动]   n [新建]   x [删除]   i [关于]   Esc [退出]";
            if (dwidth(hint) > COLS - 2) hint = "↑↓ [选择]  Enter [设置]  b [启动]  m [控制]  i [关于]  Esc [退出]";
            if (dwidth(hint) > COLS - 2) hint = "↑↓[选择] Enter[设置] Esc[退出]";
            status_or_hint_at(w, LINES - 1, hint);
        }
        wrefresh(w);
        need = 0;
        last_tick = time(NULL);

        wtimeout(w, 300);
        ch = wgetch(w);
        if (ch == ERR) continue;
        need = 1;
handle:
        if (ch == 27) { close_win(w); return; }
        if (ch == KEY_RESIZE) continue;

        if (ch == 'i' || ch == 'I') {
            close_win(w);
            w = NULL;
            g_top = NULL;
            about_screen();
            touchwin(stdscr);
            need = 1;
            continue;
        }
        if (ch == '\t') { focus = (focus + 1) % 6; continue; }

        if (ch == KEY_UP || ch == KEY_DOWN) {
            focus = 0;
            if (ch == KEY_UP && sel > 0) sel--;
            if (ch == KEY_DOWN && sel < n - 1) sel++;
            continue;
        }
        if (focus > 0 && (ch == KEY_LEFT || ch == KEY_RIGHT)) {
            focus = (ch == KEY_LEFT) ? (focus == 1 ? 5 : focus - 1)
                                     : (focus == 5 ? 1 : focus + 1);
            continue;
        }

        {
            int act = -1;
            if (ch == '\n' || ch == '\r' || ch == KEY_ENTER)
                act = focus > 0 ? focus - 1 : 1;        /* 列表上回车＝设置 */
            else if (ch == 'n' || ch == 'N') act = 0;
            else if (ch == 's' || ch == 'S' || ch == 'c' || ch == 'C') act = 1;
            else if (ch == 'b' || ch == 'B') act = 2;
            else if (ch == 'm' || ch == 'M') act = 3;
            else if (ch == 'f' || ch == 'F') act = 4;
            else if (ch == 'x' || ch == 'X') act = 5;
            if (act < 0) continue;
            if (act != 0 && act != 4 && !n) {
                status_set(0, "请先按 n 新建一台");
                continue;
            }
            if (act == 0) {           /* 新建：就在左栏列表下面打字，不跳新页面 */
                int y = 7 + (n < vis ? n : vis - 1);
                char nm[64];
                int x;
                if (y > LINES - 3) y = LINES - 3;
                mvwhline(w, y, 0, ' ', lw);
                put_u8(w, y, 2, "＋ 新建虚拟机", 0, A_BOLD);
                x = getcurx(w) + 2;
                wrefresh(w);
                g_clear_cols = lw - x - 1;
                if (inline_text(w, y, x, "", nm, sizeof nm, 0, 0)) new_vm_named(nm);
                g_clear_cols = 0;
                touchwin(stdscr);
                continue;
            }
            close_win(w);
            w = NULL;
            g_top = NULL;
            switch (act) {
            case 1: vm_load(cards[sel].name); action_screen(); break;
            case 2: home_wide_start(cards[sel].name); break;
            case 3: vm_load(cards[sel].name); vm_page(); break;
            case 4: firmware_screen(); break;
            case 5: vm_delete(cards[sel].name); break;
            default: break;
            }
            focus = 0;
            touchwin(stdscr);
        }
    }
}

void home_screen(void) {
    if (COLS >= 74 && LINES >= 18) home_wide();
    else home_screen_classic();
}
