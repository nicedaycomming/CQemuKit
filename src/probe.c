#include "cqemukit.h"

/* ------------------------------------------------------------------
 * 固件：既然 CODE 和 VARS 必须成对、同尺寸，就把它们写成一张表，
 * 让「哪个文件配哪个文件」变成数据，而不是散在 if 里。
 *
 * 相对路径的根依次是：本程序自己的 firmware/、旧 ~/.vvm/firmware/、
 * $PREFIX（Termux 的 usr）、/usr。qcow2 的 CODE 不参与自动选择，
 * 只在固件页里列出来并标注需要 format=qcow2。
 * ------------------------------------------------------------------ */
const FwPair FW_PAIRS[] = {
    /* ---- x86_64 UEFI ---- */
    { "x86_64",  "QEMU_EFI.img", "QEMU_VARS.img", 0 },   /* Termux 老布局，放本机 firmware/ */
    { "x86_64",  "share/OVMF/OVMF_CODE_4M.fd",  "share/OVMF/OVMF_VARS_4M.fd",  0 },  /* Ubuntu 24.04+ */
    { "x86_64",  "share/OVMF/OVMF_CODE.fd",     "share/OVMF/OVMF_VARS.fd",     0 },  /* Debian / Fedora 2M */
    { "x86_64",  "share/edk2/ovmf/OVMF_CODE.fd","share/edk2/ovmf/OVMF_VARS.fd",0 },
    { "x86_64",  "share/edk2/x86_64/OVMF_CODE.4m.fd", "share/edk2/x86_64/OVMF_VARS.4m.fd", 0 }, /* Arch */
    { "x86_64",  "share/qemu/edk2-x86_64-code.fd", "share/qemu/edk2-x86_64-vars.fd", 0 },
    { "x86_64",  "share/qemu/ovmf-x86_64-code.bin", "share/qemu/ovmf-x86_64-vars.bin", 0 },      /* openSUSE */
    { "x86_64",  "share/qemu/ovmf-x86_64-ms-code.bin", "share/qemu/ovmf-x86_64-ms-vars.bin", 0 },
    /* 只列出，不自动选用：qcow2 的 pflash 要 qemu 自己按格式认 */
    { "x86_64",  "share/OVMF/OVMF_CODE_4M.qcow2", "share/OVMF/OVMF_VARS_4M.fd", 1 },

    /* ---- aarch64 UEFI ---- */
    { "aarch64", "QEMU_EFI.img", "QEMU_VARS.img", 0 },   /* Termux 老布局，放本机 firmware/ */
    { "aarch64", "share/AAVMF/AAVMF_CODE.fd", "share/AAVMF/AAVMF_VARS.fd", 0 },
    { "aarch64", "share/qemu-efi-aarch64/QEMU_EFI.fd", "share/qemu-efi-aarch64/QEMU_VARS.fd", 0 },
    { "aarch64", "share/edk2/aarch64/QEMU_EFI-pflash.raw", "share/edk2/aarch64/vars-template-pflash.raw", 0 }, /* Fedora */
    { "aarch64", "share/qemu/aavmf-aarch64-code.bin", "share/qemu/aavmf-aarch64-vars.bin", 0 },               /* openSUSE */
    { "aarch64", "share/qemu/edk2-aarch64-code.fd", "share/qemu/edk2-aarch64-vars.fd", 0 },                   /* Termux 包内 */
};

/* 旧的固定文件名清单：--firmware 页与固件页还在用，保持原样 */
const char *const FW_FILES[] = {
    "QEMU_EFI.img", "QEMU_VARS.img", "RELEASEX64_OVMF.fd",
    "RELEASEX64_OVMF_VARS.fd", "bios.bin"
};

int fw_file_count(void) {
    return (int)(sizeof FW_FILES / sizeof FW_FILES[0]);
}

int fw_pair_count(void) {
    return (int)(sizeof FW_PAIRS / sizeof FW_PAIRS[0]);
}

const FwPair *fw_pair_at(int i) {
    if (i < 0 || i >= fw_pair_count()) return NULL;
    return &FW_PAIRS[i];
}

/* 尺寸档：2M / 4M / 64M。发行版打包会带几十 KB 零头，给 128KB 余量 */
long long fw_size_class(long long size) {
    const long long K = 1024;
    if (size <= 0) return 0;
    if (size >= 60 * 1024 * K && size <= 96 * 1024 * K) return 64 * 1024 * K;
    if (size >= 4 * 1024 * K - 128 * K && size <= 4 * 1024 * K + 128 * K) return 4 * 1024 * K;
    if (size >= 2 * 1024 * K - 128 * K && size <= 2 * 1024 * K + 128 * K) return 2 * 1024 * K;
    return 0;
}

int fw_size_ok(long long size) {
    return fw_size_class(size) != 0;
}

int fw_vars_match(long long code_size, long long vars_size) {
    if (code_size <= 0 || vars_size <= 0) return 0;
    return code_size == vars_size;
}

static int fsize(const char *path, long long *out) {
    struct stat st;
    if (!path || !*path) return 0;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    if (out) *out = (long long)st.st_size;
    return 1;
}

static void join_path(char *out, int n, const char *root, const char *rel) {
    if (root && *root) {
        size_t l = strlen(root);
        if (root[l - 1] == '/') fmt_to(out, n, "%s%s", root, rel);
        else fmt_to(out, n, "%s/%s", root, rel);
    } else {
        fmt_to(out, n, "%s", rel);
    }
}

/* 纯函数：在给定搜索根里按表顺序找第一对可用的 CODE+VARS。
   找不到时 why 里写清楚卡在哪，不静默。 */
int fw_pick(const char *arch, const char *const *roots, int nroots,
            char *code, int cn, char *vars, int vn, char *why, int wn) {
    int i, r;
    char why_buf[256];
    int have_reason = 0;

    if (code && cn > 0) code[0] = '\0';
    if (vars && vn > 0) vars[0] = '\0';
    if (why && wn > 0) why[0] = '\0';
    if (!arch || !*arch || !roots || nroots <= 0) {
        if (why && wn > 0) fmt_to(why, wn, "没有可用的固件搜索目录");
        return 0;
    }
    for (i = 0; i < fw_pair_count(); i++) {
        const FwPair *p = &FW_PAIRS[i];
        char cpath[PATHBUF], vpath[PATHBUF];
        long long csz = 0, vsz = 0;
        if (strcmp(p->arch, arch) != 0) continue;
        if (p->qcow2) continue;                  /* 不自动选用 */
        for (r = 0; r < nroots; r++) {
            if (!roots[r] || !*roots[r]) continue;
            join_path(cpath, sizeof cpath, roots[r], p->code);
            if (!fsize(cpath, &csz)) continue;
            if (!fw_size_ok(csz)) {
                fmt_to(why_buf, sizeof why_buf, "%s 尺寸 %lld KB 不属于 2M/4M/64M",
                         base_name(cpath), csz / 1024);
                have_reason = 1;
                continue;
            }
            join_path(vpath, sizeof vpath, roots[r], p->vars);
            if (!fsize(vpath, &vsz)) {
                /* 只有 CODE 也认：变量盘可以按 CODE 的尺寸现建（edk2 首次启动自己格式化），
                   Termux 的 edk2-aarch64-code.fd 就是这种只有固件没有模板的情况 */
                if (code && cn > 0) fmt_to(code, cn, "%s", cpath);
                if (vars && vn > 0) vars[0] = '\0';
                if (why && wn > 0) fmt_to(why, wn, "%s", "变量盘将在启动时自动创建");
                return 1;
            }
            if (!fw_vars_match(csz, vsz)) {
                fmt_to(why_buf, sizeof why_buf,
                         "%s [%lld KB] 与 %s [%lld KB] 尺寸不一致，需要重建变量盘",
                         base_name(cpath), csz / 1024, base_name(vpath), vsz / 1024);
                have_reason = 1;
                continue;
            }
            if (code && cn > 0) fmt_to(code, cn, "%s", cpath);
            if (vars && vn > 0) fmt_to(vars, vn, "%s", vpath);
            return 1;
        }
    }
    if (why && wn > 0) {
        if (have_reason) fmt_to(why, wn, "%s", why_buf);
        else fmt_to(why, wn, "没找到可用的 UEFI 固件对 [CODE 与 VARS 必须同尺寸成套]");
    }
    return 0;
}

/* 标准搜索根：本机 firmware 优先，其次旧 ~/.vvm/firmware，再系统 */
static int std_roots(char rootbuf[][PATHBUF]) {
    int n = 0;
    fmt_to(rootbuf[n], PATHBUF, "%s", FW_DIR); n++;
    fmt_to(rootbuf[n], PATHBUF, "%s/.vvm/firmware", HOME_DIR); n++;
    fmt_to(rootbuf[n], PATHBUF, "%s", PREFIX_DIR); n++;
    fmt_to(rootbuf[n], PATHBUF, "%s", "/usr"); n++;
    return n;
}

int fw_find(const char *arch, char *code, int cn, char *vars, int vn,
            char *why, int wn) {
    char rootbuf[6][PATHBUF];
    const char *roots[6];
    int n = std_roots(rootbuf), i;
    for (i = 0; i < n; i++) roots[i] = rootbuf[i];
    return fw_pick(arch, roots, n, code, cn, vars, vn, why, wn);
}

/* 按文件名找单个固件（老的调用方还在用）：本机 firmware → 旧 ~/.vvm → 系统 */
void fw_path(char *out, int n, const char *name) {
    char p[PATHBUF];
    int i, r;
    fmt_to(out, n, "%s/%s", FW_DIR, name);
    if (file_exists(out)) return;
    fmt_to(out, n, "%s/.vvm/firmware/%s", HOME_DIR, name);
    if (file_exists(out)) return;
    for (i = 0; i < fw_pair_count(); i++) {
        const char *rels[2];
        rels[0] = FW_PAIRS[i].code;
        rels[1] = FW_PAIRS[i].vars;
        for (r = 0; r < 2; r++) {
            if (strcmp(base_name(rels[r]), name) != 0) continue;
            join_path(p, sizeof p, PREFIX_DIR, rels[r]);
            if (file_exists(p)) { fmt_to(out, n, "%s", p); return; }
            join_path(p, sizeof p, "/usr", rels[r]);
            if (file_exists(p)) { fmt_to(out, n, "%s", p); return; }
        }
    }
    out[0] = '\0';
}

/* ------------------------------------------------------------------
 * QEMU 版本 / 能力探测
 * ------------------------------------------------------------------ */
int probe_version(const char *text, int *major, int *minor) {
    const char *p;
    char *end;
    long a, b;
    int digits = 0;

    if (major) *major = 0;
    if (minor) *minor = 0;
    if (!text) return 0;
    p = strstr(text, "version");
    if (!p) p = text;
    while (*p && !isdigit((unsigned char)*p)) p++;
    if (!*p) return 0;
    {
        const char *q = p;
        while (isdigit((unsigned char)*q)) { q++; digits++; }
        if (digits == 0 || digits > 3) return 0;
    }
    a = strtol(p, &end, 10);
    if (!end || *end != '.') return 0;
    b = strtol(end + 1, NULL, 10);
    if (a < 0 || a > 99 || b < 0 || b > 99) return 0;
    if (major) *major = (int)a;
    if (minor) *minor = (int)b;
    return 1;
}

int probe_machine_has(const char *help_text, const char *machine) {
    const char *p;
    size_t ml;
    if (!help_text || !machine || !*machine) return 0;
    ml = strlen(machine);
    p = help_text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, machine, ml) == 0 &&
            (s[ml] == ' ' || s[ml] == '\t' || s[ml] == '\r' || s[ml] == '\n' || s[ml] == '\0'))
            return 1;
        if (!eol) break;
        p = eol + 1;
    }
    return 0;
}

/* 缓存：<cache>/qemu-<arch>.txt
   第一行 "bin mtime"，之后是 --version 原文和 -machine help 原文。
   qemu 一换（mtime 变了）就自动失效，重跑一次。 */
static void cache_path_for(const char *qemu, char *out, int n) {
    const char *tag = "x86_64";
    if (strstr(qemu, "aarch64")) tag = "aarch64";
    else if (strstr(qemu, "i386")) tag = "i386";
    else if (strstr(qemu, "ppc")) tag = "ppc";
    fmt_to(out, n, "%s/qemu-%s.txt", CACHE_DIR, tag);
}

void probe_invalidate_cache(void) {
    static const char *tags[] = { "x86_64", "aarch64", "i386", "ppc" };
    char p[PATHBUF];
    int i;
    for (i = 0; i < 4; i++) {
        fmt_to(p, sizeof p, "%s/qemu-%s.txt", CACHE_DIR, tags[i]);
        unlink(p);
    }
}

static long file_mtime(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (long)st.st_mtime;
}

static int load_cache(const char *qemu, char *ver, int vn, char *mach, int mn) {
    char p[PATHBUF], line[512];
    FILE *f;
    long mt = file_mtime(qemu), cmt = 0;
    char bin[PATHBUF];

    cache_path_for(qemu, p, sizeof p);
    f = fopen(p, "r");
    if (!f) return 0;
    if (!fgets(line, sizeof line, f)) { fclose(f); return 0; }
    if (sscanf(line, "%511s %ld", bin, &cmt) != 2 || strcmp(bin, qemu) != 0 || cmt != mt) {
        fclose(f);
        return 0;
    }
    if (!fgets(ver, vn, f)) { fclose(f); return 0; }
    ver[strcspn(ver, "\n")] = '\0';
    mach[0] = '\0';
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(mach);
        size_t need = strlen(line);
        if (l + need + 1 >= (size_t)mn) break;
        memcpy(mach + l, line, need + 1);
    }
    fclose(f);
    return mach[0] != '\0';
}

static void save_cache(const char *qemu, const char *ver, const char *mach) {
    char p[PATHBUF];
    FILE *f;
    ensure_dir(CACHE_DIR);
    cache_path_for(qemu, p, sizeof p);
    f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "%s %ld\n%s\n%s\n", qemu, file_mtime(qemu), ver, mach ? mach : "");
    fclose(f);
}

int probe_qemu_version(const char *qemu, int *major, int *minor) {
    char *av[3], out[1024], ver[1024], mach[8192];
    int mj = 0, mn = 0;
    if (major) *major = 0;
    if (minor) *minor = 0;
    if (!qemu || !*qemu) return 0;
    if (load_cache(qemu, ver, sizeof ver, mach, sizeof mach)) {
        if (!probe_version(ver, &mj, &mn)) return 0;
        if (major) *major = mj;
        if (minor) *minor = mn;
        return 1;
    }
    av[0] = (char *)qemu;
    av[1] = "--version";
    av[2] = NULL;
    out[0] = '\0';
    if (run_cmd(av, out, sizeof out) != 0) return 0;
    if (!probe_version(out, &mj, &mn)) return 0;
    if (major) *major = mj;
    if (minor) *minor = mn;
    return 1;
}

/* -machine help 原文（带缓存）；缓存里同时存版本行 */
static int machine_help(const char *qemu, char *out, int n) {
    char *av[4], ver[1024], mach[8192];
    if (!qemu || !*qemu) return 0;
    if (load_cache(qemu, ver, sizeof ver, mach, sizeof mach)) {
        fmt_to(out, n, "%s", mach);
        return 1;
    }
    av[0] = (char *)qemu;
    av[1] = "-machine";
    av[2] = "help";
    av[3] = NULL;
    out[0] = '\0';
    if (run_cmd(av, out, n) != 0) return 0;
    {
        char *av2[3], vout[1024];
        av2[0] = (char *)qemu;
        av2[1] = "--version";
        av2[2] = NULL;
        vout[0] = '\0';
        if (run_cmd(av2, vout, sizeof vout) == 0) save_cache(qemu, vout, out);
    }
    return 1;
}

int probe_qemu_machine(const char *qemu, const char *machine, char *err, int errn) {
    char help[8192];
    int mj = 0, mn = 0;
    if (!machine || !*machine) return 1;        /* 留空 = 用 qemu 默认主板 */
    if (!machine_help(qemu, help, sizeof help)) {
        if (err) fmt_to(err, errn, "无法读取 %s -machine help，QEMU 可能没装好", qemu);
        return 0;
    }
    probe_qemu_version(qemu, &mj, &mn);
    if (probe_machine_has(help, machine)) return 1;
    if (!strcmp(machine, "mac99")) {
        if (err) fmt_to(err, errn,
                          "当前 QEMU %d.%d 不支持 mac99（QEMU 8.0 才加入），\n"
                          "换 g3beige / pegasos2，或升级 QEMU 后再选 mac99", mj, mn);
    } else {
        if (err) fmt_to(err, errn, "当前 QEMU %d.%d 没有主板 %s [-machine help 里找不到]",
                          mj, mn, machine);
    }
    return 0;
}

/* tcg,thread=multi 是防御性校验：老 qemu 不认这个参数会直接退出 */
int probe_accel_ok(const char *qemu, char *err, int errn) {
    char *av[4], out[2048];
    if (!qemu || !*qemu) { if (err) fmt_to(err, errn, "QEMU 路径为空"); return 0; }
    av[0] = (char *)qemu;
    av[1] = "-accel";
    av[2] = "help";
    av[3] = NULL;
    out[0] = '\0';
    if (run_cmd(av, out, sizeof out) != 0) return 1;     /* 老版本没有 -accel help，别卡死启动 */
    if (strstr(out, "tcg")) return 1;
    if (err) fmt_to(err, errn, "%s 不支持 tcg 加速器", qemu);
    return 0;
}

/* ------------------------------------------------------------------
 * 发行版识别：读 /etc/os-release 的 ID / ID_LIKE，给对应的安装命令
 * ------------------------------------------------------------------ */
static int fam_of_token(const char *tok, size_t len) {
    struct { const char *name; int fam; } map[] = {
        { "debian", OS_DEBIAN }, { "ubuntu", OS_DEBIAN }, { "linuxmint", OS_DEBIAN },
        { "raspbian", OS_DEBIAN }, { "pop", OS_DEBIAN }, { "kali", OS_DEBIAN },
        { "fedora", OS_FEDORA }, { "rhel", OS_FEDORA }, { "centos", OS_FEDORA },
        { "rocky", OS_FEDORA }, { "almalinux", OS_FEDORA }, { "oracle", OS_FEDORA },
        { "arch", OS_ARCH }, { "manjaro", OS_ARCH }, { "endeavouros", OS_ARCH },
        { "opensuse", OS_SUSE }, { "opensuse-leap", OS_SUSE }, { "opensuse-tumbleweed", OS_SUSE },
        { "suse", OS_SUSE }, { "sles", OS_SUSE }, { "sled", OS_SUSE },
    };
    int i;
    for (i = 0; i < (int)(sizeof map / sizeof map[0]); i++) {
        if (strlen(map[i].name) == len && !strncmp(map[i].name, tok, len)) return map[i].fam;
    }
    return OS_UNKNOWN;
}

/* 纯函数：喂 /etc/os-release 的原文，出家族。ID 优先，其次 ID_LIKE 链 */
int os_release_parse(const char *text) {
    const char *p;
    int fam_id = OS_UNKNOWN, fam_like = OS_UNKNOWN;

    if (!text) return OS_UNKNOWN;
    p = text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        {
            char *eq = strchr(line, '=');
            if (eq) {
                char *k = line, *v;
                *eq = '\0';
                v = eq + 1;
                while (*k == ' ' || *k == '\t') k++;
                while (*v == '"' || *v == '\'') v++;
                {
                    size_t vl = strlen(v);
                    while (vl && (v[vl - 1] == '"' || v[vl - 1] == '\'' ||
                                  v[vl - 1] == '\r' || v[vl - 1] == ' ')) v[--vl] = '\0';
                }
                if (*v) {
                    if (!strcmp(k, "ID")) {
                        fam_id = fam_of_token(v, strlen(v));
                    } else if (!strcmp(k, "ID_LIKE")) {
                        char tmp[256];
                        char *tok, *save = NULL;
                        fmt_to(tmp, sizeof tmp, "%s", v);
                        for (tok = strtok_r(tmp, " \t", &save); tok;
                             tok = strtok_r(NULL, " \t", &save)) {
                            int f = fam_of_token(tok, strlen(tok));
                            if (f != OS_UNKNOWN) { fam_like = f; break; }
                        }
                    }
                }
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (fam_id != OS_UNKNOWN) return fam_id;
    return fam_like;
}

const char *os_release_name(int family) {
    switch (family) {
    case OS_DEBIAN: return "Debian/Ubuntu 系";
    case OS_FEDORA: return "Fedora/RHEL 系";
    case OS_ARCH:   return "Arch 系";
    case OS_SUSE:   return "openSUSE 系";
    default:        return "未识别的发行版";
    }
}

const char *os_install_hint(int family, int want_arm) {
    static char buf[256];

    /* Termux 也有 apt，别让用户去背 pkg：包名按 Termux 的来，命令统一 apt install */
    if (app_is_termux()) {
        return want_arm
            ? "apt install qemu-system-aarch64-headless qemu-utils"
            : "apt install qemu-system-x86_64-headless qemu-system-aarch64-headless qemu-utils";
    }
    switch (family) {
    case OS_DEBIAN:
        return want_arm ? "sudo apt install qemu-system-arm qemu-utils ovmf"
                        : "sudo apt install qemu-system-x86 qemu-utils ovmf";
    case OS_FEDORA:
        return want_arm ? "sudo dnf install qemu-system-aarch64 qemu-img edk2-aarch64"
                        : "sudo dnf install qemu-system-x86 qemu-img edk2-ovmf";
    case OS_ARCH:
        return want_arm ? "sudo pacman -S qemu-system-aarch64 edk2-armvirt"
                        : "sudo pacman -S qemu-system-x86 qemu-utils edk2-ovmf";
    case OS_SUSE:
        return want_arm ? "sudo zypper in qemu-arm qemu-tools qemu-uefi-aarch64"
                        : "sudo zypper in qemu-x86 qemu-tools qemu-ovmf-x86_64";
    default:
        fmt_to(buf, sizeof buf, "装 qemu-system 与 %s 即可",
               want_arm ? "AAVMF / edk2-aarch64" : "OVMF / edk2-ovmf");
        return buf;
    }
}

int os_release_detect(void) {
    FILE *f = fopen("/etc/os-release", "r");
    char buf[4096];
    size_t n;
    if (!f) {
        f = fopen("/usr/lib/os-release", "r");
        if (!f) return OS_UNKNOWN;
    }
    n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = '\0';
    fclose(f);
    return os_release_parse(buf);
}
/* ------------------------------------------------------------------
 * 宿主机能力：核数、可用内存
 * ------------------------------------------------------------------ */
int host_cores(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

int host_avail_mb(void) {
    /* 主页每画一次卡片就问一次内存，缓存 3 秒够用，别反复读 meminfo */
    static int cached = 0;
    static time_t stamp = 0;
    time_t now = time(NULL);
    FILE *f;
    if (cached > 0 && now - stamp <= 3) return cached;
    stamp = now;
    f = fopen("/proc/meminfo", "r");
    char line[256];
    int mb = 0;
    if (!f) return 2048;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "MemAvailable:", 13)) {
            long kb = atol(line + 13);
            mb = (int)(kb / 1024);
            break;
        }
        if (!strncmp(line, "MemTotal:", 9) && !mb) mb = (int)(atol(line + 9) / 1024);
    }
    fclose(f);
    cached = mb > 0 ? mb : 2048;
    return cached;
}
