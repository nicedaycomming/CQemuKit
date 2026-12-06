#include "cqemukit.h"

/* ------------------------------------------------------------------
 * 小工具
 * ------------------------------------------------------------------ */

/* 纯拷贝：永远留 '\0'，超长截断不报错。用来说明“这里就是允许截断的”。 */
void cpy_s(char *dst, size_t n, const char *src) {
    size_t i = 0;
    if (!dst || n == 0) return;
    if (src) { for (; src[i] && i + 1 < n; i++) dst[i] = src[i]; }
    dst[i] = '\0';
}

/* 格式化到定长缓冲：与 snprintf 语义一样，返回 void 是为了让截断成为显式约定，
   避免 GCC 逐个调用点做 -Wformat-truncation 推断（路径拼接天然可能超长）。 */
void fmt_to(char *dst, size_t n, const char *fmt, ...) {
    va_list ap;
    if (!dst || n == 0) return;
    va_start(ap, fmt);
    vsnprintf(dst, n, fmt, ap);
    va_end(ap);
}
void trim(char *s) {
    char *p = s;
    size_t n;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

int file_exists(const char *p) {
    return p && *p && access(p, R_OK) == 0;
}

int dir_exists(const char *p) {
    struct stat st;
    if (!p || !*p) return 0;
    if (stat(p, &st) != 0) return 0;
    return S_ISDIR(st.st_mode);
}

void ensure_dir(const char *p) {
    char tmp[PATHBUF];
    size_t i, n;
    fmt_to(tmp, sizeof tmp, "%s", p);
    n = strlen(tmp);
    for (i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    mkdir(tmp, 0755);
}

const char *base_name(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

void fmt_bytes(char *out, size_t n, long long bytes) {
    if (bytes < 1024) fmt_to(out, n, "%lld B", bytes);
    else if (bytes < 1024LL * 1024) fmt_to(out, n, "%.1f KB", bytes / 1024.0);
    else if (bytes < 1024LL * 1024 * 1024) fmt_to(out, n, "%.1f MB", bytes / 1048576.0);
    else fmt_to(out, n, "%.1f GB", bytes / 1073741824.0);
}

/* ------------------------------------------------------------------
 * App 单例：所有路径只在这里算一次
 * ------------------------------------------------------------------ */
static App g_app;

App *app_get(void) { return &g_app; }

int app_is_termux(void) {
    const char *p = getenv("PREFIX");
    if (p && strstr(p, "com.termux")) return 1;
    return dir_exists("/data/data/com.termux");
}

const char *app_legacy_conf(void) { return g_app.legacy; }

static void path_join(char *out, size_t n, const char *a, const char *b) {
    if (!b || !*b) fmt_to(out, n, "%s", a);
    else if (!a || !*a) fmt_to(out, n, "%s", b);
    else fmt_to(out, n, "%s/%s", a, b);
}

void app_init(const char *home_override) {
    const char *env;
    App *a = &g_app;

    memset(a, 0, sizeof *a);
    env = getenv("HOME");
    fmt_to(a->home, sizeof a->home, "%s", (env && *env) ? env : "/tmp");

    if (home_override && *home_override) {
        fmt_to(a->root, sizeof a->root, "%s", home_override);
    } else if ((env = getenv("CQEMUKIT_HOME")) != NULL && *env) {
        fmt_to(a->root, sizeof a->root, "%s", env);
    } else {
        path_join(a->root, sizeof a->root, a->home, "cqemukit");
    }
    /* 去掉结尾多余的 /，否则会拼出 //conf */
    {
        size_t l = strlen(a->root);
        while (l > 1 && a->root[l - 1] == '/') a->root[--l] = '\0';
    }
    path_join(a->conf, sizeof a->conf, a->root, "conf");
    path_join(a->firmware, sizeof a->firmware, a->root, "firmware");
    path_join(a->cache, sizeof a->cache, a->root, "cache");
    path_join(a->run, sizeof a->run, a->root, "run");
    path_join(a->legacy, sizeof a->legacy, a->home, "start");

    env = getenv("PREFIX");
    fmt_to(a->prefix, sizeof a->prefix, "%s", (env && *env) ? env : "/usr");
    a->termux = app_is_termux();

    ensure_dir(a->conf);
    ensure_dir(a->firmware);
    ensure_dir(a->cache);
    ensure_dir(a->run);
}

/* 复制文件（不覆盖已存在的目标），成功返回 1 */
static int copy_no_clobber(const char *from, const char *to) {
    FILE *in, *ou;
    char buf[65536];
    size_t rd;
    if (!file_exists(from) || file_exists(to)) return 0;
    in = fopen(from, "rb");
    if (!in) return 0;
    ou = fopen(to, "wb");
    if (!ou) { fclose(in); return 0; }
    while ((rd = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, rd, ou) != rd) { rd = 0; break; }
    }
    fclose(in);
    if (fclose(ou) != 0) { unlink(to); return 0; }
    return 1;
}

static int migrate_one_dir(const char *dir, int *count) {
    DIR *d;
    struct dirent *e;
    int moved = 0;
    d = opendir(dir);
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        char from[PATHBUF], to[PATHBUF];
        if (l < 4) continue;
        if (strcmp(e->d_name + l - 3, ".sh") && strcmp(e->d_name + l - 3, ".vm")) continue;
        fmt_to(from, sizeof from, "%s/%s", dir, e->d_name);
        fmt_to(to, sizeof to, "%s/%s", CONF_DIR, e->d_name);
        if (copy_no_clobber(from, to)) moved++;
    }
    closedir(d);
    if (count) *count += moved;
    return moved;
}

static int migrate_firmware(int *count) {
    char old[PATHBUF];
    DIR *d;
    struct dirent *e;
    int moved = 0;

    fmt_to(old, sizeof old, "%s/.vvm/firmware", HOME_DIR);
    d = opendir(old);
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        char from[PATHBUF], to[PATHBUF];
        struct stat st;
        if (e->d_name[0] == '.') continue;
        fmt_to(from, sizeof from, "%s/%s", old, e->d_name);
        if (stat(from, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        fmt_to(to, sizeof to, "%s/%s", FW_DIR, e->d_name);
        if (copy_no_clobber(from, to)) moved++;
    }
    closedir(d);
    if (count) *count += moved;
    return moved;
}

/* 迁移只复制，不搬：用户原件一律保留，中途失败也能重跑 */
int app_migrate(void) {
    static int done;
    int count = 0;
    if (done) return 0;
    done = 1;
    migrate_one_dir(g_app.legacy, &count);
    migrate_one_dir(g_app.root, &count);            /* 老版本把 .sh 直接放在 ~/.vvm 里 */
    {
        char old[PATHBUF];
        fmt_to(old, sizeof old, "%s/config", HOME_DIR);
        migrate_one_dir(old, &count);
    }
    migrate_firmware(&count);
    return count;
}

/* 保留旧入口：老 .sh 仍然照旧能读 */
void migrate_configs(void) {
    (void)app_migrate();
}