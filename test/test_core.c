/* test_core.c —— CQemuKit 纯逻辑单元测试
 *
 * 不碰终端、不启动真 qemu：全部是“喂字符串 / 喂临时目录”的纯函数与路径逻辑。
 * 用法：make check
 */
#include "cqemukit.h"

static int g_fail = 0;
static int g_pass = 0;

#define CHK(cond, what) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, what); } \
} while (0)

/* ------------------------------------------------------------------ */
static void touch_size(const char *path, long long size) {
    FILE *f = fopen(path, "wb");
    if (!f) { printf("FAIL  无法创建 %s\n", path); g_fail++; return; }
    fclose(f);
    if (truncate(path, (off_t)size) != 0) { printf("FAIL  truncate %s\n", path); g_fail++; }
}

static void mkdirs(const char *path) {
    char buf[PATHBUF];
    size_t i, n;
    fmt_to(buf, sizeof buf, "%s", path);
    n = strlen(buf);
    for (i = 1; i < n; i++) {
        if (buf[i] == '/') { buf[i] = '\0'; mkdir(buf, 0755); buf[i] = '/'; }
    }
    mkdir(buf, 0755);
}

/* ------------------------------------------------------------------
 * 1. 版本解析
 * ------------------------------------------------------------------ */
static void test_probe_version(void) {
    int maj = -1, min = -1;

    CHK(probe_version("QEMU emulator version 7.2.9 (Debian 1:7.2+dfsg-7+deb12u1)",
                     &maj, &min) == 1, "Debian 版本文本应能解析");
    CHK(maj == 7 && min == 2, "7.2.9 应解析成 7.2");

    CHK(probe_version("QEMU emulator version 8.0.0", &maj, &min) == 1, "8.0.0 应能解析");
    CHK(maj == 8 && min == 0, "8.0.0 应解析成 8.0");

    /* 畸形输入：只能不崩、返回 0，不许读到越界 */
    maj = min = -1;
    CHK(probe_version(NULL, &maj, &min) == 0, "NULL 应返回 0");
    CHK(probe_version("", &maj, &min) == 0, "空串应返回 0");
    CHK(probe_version("QEMU emulator version", &maj, &min) == 0, "只有 version 无数字应返回 0");
    CHK(probe_version("QEMU version seven.two", &maj, &min) == 0, "非数字应返回 0");
    CHK(probe_version("version 7", &maj, &min) == 0, "没有小数点应返回 0");
    CHK(probe_version("version 1234.5", &maj, &min) == 0, "主版本超三位应返回 0");
    CHK(probe_version("version 7.", &maj, &min) == 1 && min == 0, "7. 按 7.0 处理");
}

/* ------------------------------------------------------------------
 * 2. -machine help 解析（mac99 在 8.x 有、7.2 没有）
 * ------------------------------------------------------------------ */
static void test_probe_machine(void) {
    const char *help72 =
        "Supported machines are:\n"
        "none                 empty machine\n"
        "g3beige              PowerMac G3 (Beige) (default)\n"
        "mac99                PowerMac G4 (default)\n"
        "ppce500              generic paravirt e500 platform\n";
    const char *help72_no_mac99 =
        "Supported machines are:\n"
        "none                 empty machine\n"
        "g3beige              PowerMac G3 (Beige) (default)\n"
        "pegasos2             Pegasos II (default)\n";
    const char *help80 =
        "Supported machines are:\n"
        "mac99                PowerMac G4 (default)\n"
        "mac99,quirk           PowerMac G4 with quirks\n"
        "virt                 QEMU 8.0 ARM Virtual Machine\n";

    CHK(probe_machine_has(help72_no_mac99, "mac99") == 0, "7.2 的 machine help 里没有 mac99");
    CHK(probe_machine_has(help80, "mac99") == 1, "8.0 的 machine help 里有 mac99");
    CHK(probe_machine_has(help72, "mac99") == 1, "行首精确匹配应命中");
    CHK(probe_machine_has(help80, "mac99,quirk") == 1, "带变体后缀的主板名要能精确命中");
    CHK(probe_machine_has(help80, "mac") == 0, "前缀不能误命中");
    CHK(probe_machine_has(help80, "virt") == 1, "virt 应命中");
    CHK(probe_machine_has(help80, "virtio") == 0, "virtio 不能当成 virt");
    CHK(probe_machine_has(help80, NULL) == 0, "NULL 主板名返回 0");
    CHK(probe_machine_has(NULL, "mac99") == 0, "NULL 文本返回 0");
}

/* ------------------------------------------------------------------
 * 3. 固件配对表 fw_pick：尺寸必须成套，qcow2 不自动选
 * ------------------------------------------------------------------ */
static void test_fw_pick(void) {
    char tmpl[] = "/tmp/cqtest-fw-XXXXXX";
    char *dir = mkdtemp(tmpl);
    char code[PATHBUF], vars[PATHBUF], why[256];
    char p[PATHBUF];
    const char *roots[1];
    const long long M4 = 4LL * 1024 * 1024;
    const long long M2 = 2LL * 1024 * 1024;

    if (!dir) { CHK(0, "mkdtemp 失败"); return; }
    roots[0] = dir;

    /* 3a. 4M code + 4M vars → 选中 */
    fmt_to(p, sizeof p, "%s/QEMU_EFI.img", dir);
    touch_size(p, M4);
    fmt_to(p, sizeof p, "%s/QEMU_VARS.img", dir);
    touch_size(p, M4);
    CHK(fw_pick("x86_64", roots, 1, code, sizeof code, vars, sizeof vars,
               why, sizeof why) == 1, "4M code + 4M vars 应命中");
    CHK(strstr(code, "QEMU_EFI.img") != NULL, "code 路径应指向 QEMU_EFI.img");
    CHK(strstr(vars, "QEMU_VARS.img") != NULL, "vars 路径应指向 QEMU_VARS.img");

    /* 3b. code 换成 4M、vars 只有 2M → 这一对必须跳过，并说明要重建 */
    fmt_to(p, sizeof p, "%s/QEMU_VARS.img", dir);
    touch_size(p, M2);
    code[0] = vars[0] = '\0';
    CHK(fw_pick("x86_64", roots, 1, code, sizeof code, vars, sizeof vars,
               why, sizeof why) == 0, "尺寸不成套不能命中");
    CHK(strstr(why, "重建变量盘") != NULL, "提示里要写“重建变量盘”");

    /* 3c. 只有 qcow2 型 code → 自动选择必须跳过 */
    unlink(p);
    fmt_to(p, sizeof p, "%s/QEMU_EFI.img", dir);
    unlink(p);
    mkdirs(p);  /* 占位没用，删掉重建目录结构 */
    rmdir(p);
    fmt_to(p, sizeof p, "%s/share/OVMF", dir);
    mkdirs(p);
    fmt_to(p, sizeof p, "%s/share/OVMF/OVMF_CODE_4M.qcow2", dir);
    touch_size(p, M4);
    fmt_to(p, sizeof p, "%s/share/OVMF/OVMF_VARS_4M.fd", dir);
    touch_size(p, M4);
    code[0] = vars[0] = '\0';
    CHK(fw_pick("x86_64", roots, 1, code, sizeof code, vars, sizeof vars,
               why, sizeof why) == 0, "qcow2 型 code 不参与自动选择");

    /* 3e. 只有 CODE、没有 VARS（Termux 的 edk2-aarch64-code.fd 就是这样）→ 认，变量盘启动时建 */
    {
        char sub[PATHBUF];
        const char *r2[1];
        fmt_to(sub, sizeof sub, "%s/only", dir);
        mkdirs(sub);
        fmt_to(p, sizeof p, "%s/share/qemu", sub);
        mkdirs(p);
        fmt_to(p, sizeof p, "%s/share/qemu/edk2-aarch64-code.fd", sub);
        touch_size(p, M4);
        r2[0] = sub;
        code[0] = vars[0] = '\0';
        why[0] = '\0';
        CHK(fw_pick("aarch64", r2, 1, code, sizeof code, vars, sizeof vars,
                   why, sizeof why) == 1, "只有固件没有变量盘模板也要认");
        CHK(strstr(code, "edk2-aarch64-code.fd") != NULL, "code 应指向 edk2-aarch64-code.fd");
        CHK(vars[0] == '\0', "vars 留空，等启动时自动建");
        CHK(strstr(why, "自动创建") != NULL, "说明里要写变量盘会自动创建");
    }

    /* 3d. 尺寸档与等长判断 */
    CHK(fw_size_class(M4) == M4, "4M 归 4M 档");
    CHK(fw_size_class(M2) == M2, "2M 归 2M 档");
    CHK(fw_size_class(70LL * 1024 * 1024) == 64LL * 1024 * 1024, "70M 归 64M 档");
    CHK(fw_size_class(12345) == 0, "12345 字节不可用");
    CHK(fw_size_class(0) == 0, "0 字节不可用");
    CHK(fw_vars_match(M4, M4) == 1, "同尺寸视为配对");
    CHK(fw_vars_match(M4, M2) == 0, "不同尺寸视为不配对");
    CHK(fw_vars_match(M4, 0) == 0, "vars 缺失视为不配对");

    fmt_to(p, sizeof p, "rm -rf %s", dir);
    if (system(p) != 0) printf("WARN  临时目录没删干净：%s\n", dir);
}

/* ------------------------------------------------------------------
 * 4. 发行版识别（ID_LIKE 链）
 * ------------------------------------------------------------------ */
static void test_os_release(void) {
    CHK(os_release_parse("NAME=\"Debian GNU/Linux\"\nID=debian\nVERSION_ID=\"12\"\n")
       == OS_DEBIAN, "ID=debian → Debian 系");
    CHK(os_release_parse("ID=ubuntu\nID_LIKE=debian\n") == OS_DEBIAN, "ID=ubuntu → Debian 系");
    /* ID 认不出时才看 ID_LIKE：custom 靠 ID_LIKE 落到 debian */
    CHK(os_release_parse("ID=customos\nID_LIKE=\"ubuntu debian\"\n") == OS_DEBIAN,
       "ID 未知但 ID_LIKE 含 ubuntu → Debian 系");
    CHK(os_release_parse("ID=\"rocky\"\nID_LIKE=\"rhel centos fedora\"\n") == OS_FEDORA,
       "rocky → Fedora 系");
    CHK(os_release_parse("ID=arch\n") == OS_ARCH, "arch → Arch 系");
    CHK(os_release_parse("ID=opensuse-leap\n") == OS_SUSE, "opensuse-leap → SUSE 系");
    CHK(os_release_parse("ID=totallyunknown\n") == OS_UNKNOWN, "认不出就是 UNKNOWN，不猜");
    CHK(os_release_parse(NULL) == OS_UNKNOWN, "NULL 返回 UNKNOWN");
    CHK(strstr(os_install_hint(OS_DEBIAN, 1), "apt") != NULL, "Debian 建议用 apt");
    CHK(strstr(os_install_hint(OS_FEDORA, 0), "dnf") != NULL, "Fedora 建议用 dnf");
    CHK(strstr(os_install_hint(OS_ARCH, 0), "pacman") != NULL, "Arch 建议用 pacman");
    CHK(strstr(os_install_hint(OS_SUSE, 0), "zypper") != NULL, "SUSE 建议用 zypper");
    CHK(strstr(os_install_hint(OS_UNKNOWN, 0), "pkg install") == NULL,
       "认不出发行版时不许硬编码 pkg install");
}

/* ------------------------------------------------------------------
 * 5. 路径解析与首次迁移：CQEMUKIT_HOME 生效，~/start 里的 .sh 只复制不移走
 * ------------------------------------------------------------------ */
static void test_app_paths(void) {
    char home[] = "/tmp/cqtest-home-XXXXXX";
    char croot[] = "/tmp/cqtest-root-XXXXXX";
    char oldhome[PATHBUF], p[PATHBUF], cmd[PATHBUF * 2];
    int n;
    FILE *f;

    if (!mkdtemp(home) || !mkdtemp(croot)) { CHK(0, "mkdtemp 失败"); return; }
    fmt_to(oldhome, sizeof oldhome, "%s", getenv("HOME") ? getenv("HOME") : "/tmp");
    setenv("HOME", home, 1);
    setenv("CQEMUKIT_HOME", croot, 1);

    fmt_to(p, sizeof p, "%s/start", home);
    mkdirs(p);
    fmt_to(p, sizeof p, "%s/start/demo.sh", home);
    f = fopen(p, "w");
    if (f) { fprintf(f, "VM_NAME=demo\nVM_ARCH=aarch64\n"); fclose(f); }

    app_init(NULL);
    CHK(strcmp(ROOT_DIR, croot) == 0, "CQEMUKIT_HOME 应覆盖数据根");
    fmt_to(p, sizeof p, "%s/conf", croot);
    CHK(strcmp(CONF_DIR, p) == 0, "conf 目录 = root/conf");
    CHK(dir_exists(CONF_DIR), "conf 目录应被创建");

    n = app_migrate();
    CHK(n >= 1, "首次运行应复制至少一个旧配置");
    fmt_to(p, sizeof p, "%s/conf/demo.sh", croot);
    CHK(file_exists(p), "demo.sh 应复制进新 conf/");
    fmt_to(p, sizeof p, "%s/start/demo.sh", home);
    CHK(file_exists(p), "旧 ~/start/demo.sh 必须原地保留，不能搬走");

    /* 收尾 */
    fmt_to(cmd, sizeof cmd, "rm -rf %s %s", home, croot);
    if (system(cmd) != 0) printf("WARN  临时目录没删干净\n");
    if (*oldhome) setenv("HOME", oldhome, 1);
    unsetenv("CQEMUKIT_HOME");
}

/* ------------------------------------------------------------------
 * 6. argv 回归护栏：同配置两次生成必须逐参数一致
 * ------------------------------------------------------------------ */
static void test_vm_argv(void) {
    VM a, b;
    char pa[MAXARGV][PATHBUF], pb[MAXARGV][PATHBUF];
    char *va[MAXARGV], *vb[MAXARGV];
    int na, nb;

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    vm_defaults(&a);
    vm_defaults(&b);

    na = vm_build_argv(&a, va, MAXARGV, pa, MAXARGV, 0, NULL);
    nb = vm_build_argv(&b, vb, MAXARGV, pb, MAXARGV, 0, NULL);
    CHK(na > 0, "默认配置应该能拼出 argv");
    CHK(vm_argv_eq(va, na, vb, nb) == 1, "同一份配置两次生成的 argv 必须完全一致");

    /* 改一个字段就必须不一致，否则护栏是假的 */
    b.mem = a.mem + 128;
    nb = vm_build_argv(&b, vb, MAXARGV, pb, MAXARGV, 0, NULL);
    CHK(vm_argv_eq(va, na, vb, nb) == 0, "内存不同时 argv 必须不同");

    /* 后台启动只多 -daemonize 一类参数，参数个数或内容必然不同 */
    memset(&b, 0, sizeof b);
    vm_defaults(&b);
    nb = vm_build_argv(&b, vb, MAXARGV, pb, MAXARGV, 1, NULL);
    CHK(vm_argv_eq(va, na, vb, nb) == 0, "前后台 argv 不应相同");
}

/* ------------------------------------------------------------------
 * 7. 字符串小工具
 * ------------------------------------------------------------------ */
static void test_utils(void) {
    char buf[8];

    cpy_s(buf, sizeof buf, "0123456789");
    CHK(strlen(buf) == 7, "cpy_s 截断后要留 '\0'");
    CHK(!strcmp(buf, "0123456"), "cpy_s 截断内容正确");

    fmt_to(buf, sizeof buf, "%s-%d", "abcdef", 12345);
    CHK(strlen(buf) == 7, "fmt_to 截断后要留 '\0'");

    {
        char t[] = "  hello  ";
        trim(t);
        CHK(!strcmp(t, "hello"), "trim 去两端空白");
        CHK(!strcmp(base_name("/a/b/c.txt"), "c.txt"), "base_name 取文件名");
        CHK(!strcmp(base_name("c.txt"), "c.txt"), "base_name 无目录时原样");
    }
}

static void test_vars_clear(void) {
    char base[] = "/tmp/cqk-vars-XXXXXX";
    char err[256], rd[PATHBUF], p[PATHBUF], c[PATHBUF];
    FILE *f;

    CHK(mkdtemp(base) != NULL, "临时数据根");
    setenv("CQEMUKIT_HOME", base, 1);
    app_init(NULL);
    ensure_dir(CONF_DIR);
    fmt_to(c, sizeof c, "%s/disks/t1", base);
    ensure_dir(c);
    fmt_to(p, sizeof p, "%s/t1.sh", CONF_DIR);
    f = fopen(p, "w");
    CHK(f != NULL, "写配置");
    if (f) {
        fprintf(f, "VM_NAME=t1\nVM_ARCH=x86_64\nVM_MACHINE=pc\nVM_CPU=qemu64\n");
        fprintf(f, "VM_CORES=1\nVM_THREADS=1\nVM_MEM=512\n");
        fprintf(f, "VM_HDA=%s/disks/t1/disk.qcow2\n", base);
        fclose(f);
    }
    CHK(vm_load("t1") == EXIT_OK, "读回配置");
    runtime_dir_for("t1", rd, sizeof rd);
    CHK(strstr(rd, "/disks/t1/") != NULL, "运行目录落在磁盘旁边");

    CHK(vm_vars_clear(&vm, err, sizeof err) == 0, "没有变量盘时返回 0");
    CHK(strstr(err, "变量盘不存在") != NULL, "没变量盘要说清楚");

    fmt_to(p, sizeof p, "%s/t1.vars.fd", rd);
    f = fopen(p, "wb");
    CHK(f != NULL, "造一个变量盘");
    if (f) { fputc(0, f); fclose(f); }
    CHK(vm_vars_clear(&vm, err, sizeof err) == 1, "有变量盘时删掉");
    CHK(!file_exists(p), "删完文件真没了");
}

static void test_shot_png(void) {
    char base[] = "/tmp/cqk-shot-XXXXXX";
    char ppm[PATHBUF], png[PATHBUF], err[256];
    unsigned char hdr[33];
    FILE *f;

    CHK(mkdtemp(base) != NULL, "截图测试临时目录");
    fmt_to(ppm, sizeof ppm, "%s/in.ppm", base);
    fmt_to(png, sizeof png, "%s/out.png", base);
    f = fopen(ppm, "wb");
    CHK(f != NULL, "造一张 P6 PPM");
    if (f) {
        fputs("P6\n3 2\n255\n", f);
        fputc(255, f); fputc(0, f); fputc(0, f);
        fputc(0, f); fputc(255, f); fputc(0, f);
        fputc(0, f); fputc(0, f); fputc(255, f);
        fputc(10, f); fputc(20, f); fputc(30, f);
        fputc(40, f); fputc(50, f); fputc(60, f);
        fputc(70, f); fputc(80, f); fputc(90, f);
        fclose(f);
    }
    CHK(png_from_ppm(ppm, png, err, sizeof err) == 0, "PPM 转 PNG 成功");
    f = fopen(png, "rb");
    CHK(f != NULL, "PNG 文件写出来了");
    if (f) {
        size_t n = fread(hdr, 1, sizeof hdr, f);
        fclose(f);
        CHK(n == sizeof hdr, "PNG 头部完整");
        CHK(hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G', "PNG 签名对");
        CHK(hdr[16] == 0 && hdr[17] == 0 && hdr[18] == 0 && hdr[19] == 3, "IHDR 宽 3");
        CHK(hdr[20] == 0 && hdr[21] == 0 && hdr[22] == 0 && hdr[23] == 2, "IHDR 高 2");
        CHK(hdr[24] == 8 && hdr[25] == 2, "8 位真彩色");
    }
    CHK(png_from_ppm(ppm, "/proc/self/nonexist.png", err, sizeof err) != 0, "写不进去要报错");
}

/* 共享文件夹：9p 参数、只读、FAT 回退、标签校验 */
static void test_share(void) {
    char base[] = "/tmp/cqk-share-XXXXXX";
    char hd[PATHBUF], err[256];
    char pool[MAXARGV][PATHBUF];
    char *av[MAXARGV];
    int n, i, hit_virtfs = 0, hit_ro = 0, hit_fat = 0;
    FILE *f;
    VM v;

    CHK(mkdtemp(base) != NULL, "共享测试临时目录");
    fmt_to(hd, sizeof hd, "%s/disk.qcow2", base);
    f = fopen(hd, "wb");
    CHK(f != NULL, "造一个空磁盘文件");
    if (f) fclose(f);

    vm_defaults(&v);
    fmt_to(v.name, sizeof v.name, "sharet");
    fmt_to(v.hda, sizeof v.hda, "%s", hd);
    v.shared = 1;
    fmt_to(v.shared_path, sizeof v.shared_path, "%s", base);

    /* 挂载点空着就等于没共享 */
    n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
    {
        int any = 0;
        for (i = 0; i < n; i++) if (!strcmp(av[i], "-virtfs") || strstr(av[i], "fat:rw:")) any = 1;
        CHK(!any, "挂载点空着不挂共享");
    }
    CHK(vm_validate(&v, err, sizeof err) == EXIT_INVALID_PARAM, "挂载点空着要拦住启动");
    fmt_to(v.share_mnt, sizeof v.share_mnt, "/mnt/hostshare");

    n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
    for (i = 0; i < n; i++) {
        if (!strcmp(av[i], "-virtfs")) hit_virtfs = 1;
        if (strstr(av[i], "mount_tag=hostshare")) CHK(1, "9p 带上挂载标签");
        if (strstr(av[i], "readonly=on")) hit_ro = 1;
    }
    CHK(hit_virtfs, "默认走 -virtfs 9p");
    CHK(!hit_ro, "默认不是只读");
    {
        int fat = 0;
        for (i = 0; i < n; i++) if (strstr(av[i], "fat:rw:")) fat = 1;
        CHK(fat, "默认自动档同时挂 FAT，Windows 才能直接用");
    }

    v.share_ro = 1;
    hit_ro = 0;
    {
        int fat = 0;
        n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
        for (i = 0; i < n; i++) {
            if (strstr(av[i], "readonly=on")) hit_ro = 1;
            if (strstr(av[i], "fat:rw:")) fat = 1;
        }
        CHK(hit_ro, "只读时加 readonly=on");
        CHK(!fat, "只读时不能挂可写的 FAT");
    }

    v.share_ro = 0;
    v.share_mode = 0;
    {
        int fat = 0;
        n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
        for (i = 0; i < n; i++) if (strstr(av[i], "fat:rw:")) fat = 1;
        CHK(!fat, "只挂 9p 时没有 FAT 盘");
    }

    /* FAT 单独用时不需要挂载点 */
    v.share_mode = 1;
    {
        char keep[PATHBUF];
        fmt_to(keep, sizeof keep, "%s", v.share_mnt);
        v.share_mnt[0] = '\0';
        {
            int fat = 0;
            n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
            for (i = 0; i < n; i++) if (strstr(av[i], "fat:rw:")) fat = 1;
            CHK(fat, "只挂 FAT 时没有挂载点也照样挂");
        }
        CHK(vm_validate(&v, err, sizeof err) == EXIT_OK, "只挂 FAT 不要求挂载点");
        fmt_to(v.share_mnt, sizeof v.share_mnt, "%s", keep);
    }
    hit_virtfs = hit_fat = 0;
    n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
    for (i = 0; i < n; i++) {
        if (!strcmp(av[i], "-virtfs")) hit_virtfs = 1;
        if (strstr(av[i], "fat:rw:")) hit_fat = 1;
    }
    CHK(!hit_virtfs && hit_fat, "FAT 方式不再带 -virtfs");

    v.share_mode = 0;
    v.shared = 1;
    fmt_to(v.hda, sizeof v.hda, "%s", hd);
    CHK(vm_validate(&v, err, sizeof err) == EXIT_OK, "合规的 9p 共享能通过校验");
    fmt_to(v.share_tag, sizeof v.share_tag, "bad tag");
    CHK(vm_validate(&v, err, sizeof err) == EXIT_INVALID_PARAM, "标签带空格要拦住");
    fmt_to(v.share_tag, sizeof v.share_tag, "hostshare");
    fmt_to(v.share_mnt, sizeof v.share_mnt, "mnt/x");
    CHK(vm_validate(&v, err, sizeof err) == EXIT_INVALID_PARAM, "挂载点不是绝对路径要拦住");
    fmt_to(v.share_mnt, sizeof v.share_mnt, "/mnt/hostshare");
    fmt_to(v.shared_path, sizeof v.shared_path, "%s/nope", base);
    CHK(vm_validate(&v, err, sizeof err) == EXIT_FILE_MISS, "共享目录不存在要拦住");
    fmt_to(v.shared_path, sizeof v.shared_path, "%s", base);
    {
        char keep[PATHBUF];
        fmt_to(keep, sizeof keep, "%s", v.shared_path);
        v.shared_path[0] = '\0';
        CHK(vm_validate(&v, err, sizeof err) == EXIT_INVALID_PARAM, "开关开着但没选目录要拦住");
        fmt_to(v.shared_path, sizeof v.shared_path, "%s", keep);
        v.shared = 0;
        CHK(vm_validate(&v, err, sizeof err) == EXIT_OK, "关掉共享后不校验共享项");
    }
}

/* 磁盘占用检测：只认命令行里真的带着这块盘的 qemu 进程 */
static void test_disk_lock(void) {
    char base[] = "/tmp/cqk-lock-XXXXXX";
    char a[PATHBUF], b[PATHBUF], drv[PATHBUF + 32];
    pid_t pid;
    int hit = 0;

    CHK(mkdtemp(base) != NULL, "占用检测临时目录");
    fmt_to(a, sizeof a, "%s/a.qcow2", base);
    fmt_to(b, sizeof b, "%s/b.qcow2", base);
    touch_size(a, 1024);
    touch_size(b, 1024);
    fmt_to(drv, sizeof drv, "file=%s,if=virtio", a);

    pid = fork();
    if (pid == 0) {
        char *av[] = { (char *)"qemu-system-x86_64", (char *)"-c", (char *)"sleep 20",
                       drv, NULL };
        execv("/bin/sh", av);
        _exit(127);
    }
    CHK(pid > 0, "起一个假 qemu 进程");
    if (pid > 0) {
        struct timespec ts = { 0, 300000000L };
        nanosleep(&ts, NULL);
        hit = 0;
        CHK(find_qemu_on_disk(a, 0, &hit) == 1 && hit == (int)pid, "认出占着这块盘的进程");
        hit = 0;
        CHK(find_qemu_on_disk(b, 0, &hit) == 0, "别的盘不能被误判成占用");
        hit = 0;
        CHK(find_qemu_on_disk(a, (int)pid, &hit) == 0, "自己的 pid 要跳过");
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }

    /* 真实的 -drive 常把 file= 埋在中间：media=disk,if=virtio,file=... */
    {
        char drv2[PATHBUF + 48];
        fmt_to(drv2, sizeof drv2, "media=disk,if=virtio,file=%s", a);
        pid = fork();
        if (pid == 0) {
            char *av[] = { (char *)"qemu-system-x86_64", (char *)"-c", (char *)"sleep 20",
                           drv2, NULL };
            execv("/bin/sh", av);
            _exit(127);
        }
        if (pid > 0) {
            struct timespec ts = { 0, 300000000L };
            nanosleep(&ts, NULL);
            hit = 0;
            CHK(find_qemu_on_disk(a, 0, &hit) == 1 && hit == (int)pid,
                "file= 夹在 -drive 参数中间也能认出");
            kill(pid, SIGKILL);
            waitpid(pid, NULL, 0);
        }
    }
}

/* 孤儿 qemu：pid 文件丢了也要认出来，别误报“磁盘被占用” */
static void test_state_adopt(void) {
    char base[] = "/tmp/cqk-adopt-XXXXXX";
    char disk[PATHBUF], other[PATHBUF], drv[PATHBUF + 32];
    pid_t pid;
    int st;

    CHK(mkdtemp(base) != NULL, "认领测试临时目录");
    setenv("CQEMUKIT_HOME", base, 1);
    app_init(NULL);
    ensure_dir(CONF_DIR);
    fmt_to(disk, sizeof disk, "%s/disk.qcow2", base);
    fmt_to(other, sizeof other, "%s/other.qcow2", base);
    touch_size(disk, 4096);
    touch_size(other, 4096);
    fmt_to(drv, sizeof drv, "file=%s,if=virtio", disk);

    pid = fork();
    if (pid == 0) {
        char *av[] = { (char *)"qemu-system-x86_64", (char *)"-c", (char *)"sleep 20",
                       drv, NULL };
        execv("/bin/sh", av);
        _exit(127);
    }
    if (pid > 0) {
        struct timespec ts = { 0, 400000000L };
        nanosleep(&ts, NULL);
        st = vm_state_of_disk("orphan", 0, disk);
        CHK(st == 3, "孤儿 qemu 占着盘时判为运行中");
        CHK(read_pid("orphan") == (int)pid, "认领后 pid 文件写回进程号");
        CHK(vm_state_of_disk("orphan", 0, other) != 3, "别的磁盘不会被认成这台");
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
}

/* 正常关机后不该显示 [异常]：只有日志里有硬错误才算崩 */
static void test_state_after_exit(void) {
    char base[] = "/tmp/cqk-exit-XXXXXX";
    char rd[PATHBUF], pp[PATHBUF], lp[PATHBUF];
    pid_t kid;
    FILE *f;
    int st;

    CHK(mkdtemp(base) != NULL, "关机状态测试目录");
    setenv("CQEMUKIT_HOME", base, 1);
    app_init(NULL);
    ensure_dir(CONF_DIR);

    kid = fork();
    if (kid == 0) _exit(0);
    waitpid(kid, NULL, 0);                  /* 拿一个已经退出的 pid */

    runtime_dir_for("t1", rd, sizeof rd);
    ensure_dir(rd);
    pid_path_for("t1", pp, sizeof pp);
    f = fopen(pp, "w");
    if (f) { fprintf(f, "%d\n", (int)kid); fclose(f); }
    fmt_to(lp, sizeof lp, "%s/t1.qemu.log", rd);
    f = fopen(lp, "w");
    if (f) { fputs("warning: Image format was not specified\n", f); fclose(f); }

    st = vm_state_of("t1", (int)kid);
    CHK(st == 0, "正常关机后是未启动，不是异常");

    f = fopen(lp, "w");
    if (f) { fputs("qemu-system-x86_64: -drive file=/x.qcow2: Failed to get write lock\n", f); fclose(f); }
    st = vm_state_of("t1", (int)kid);
    CHK(st == 4, "日志有硬错误才判异常");
}

/* UEFI 挂起走迁移：标记里写 migrate，启动参数要带 -incoming file:xxx.mem */
static void test_suspend_migrate(void) {
    char base[] = "/tmp/cqk-susp-XXXXXX";
    char hd[PATHBUF], rd[PATHBUF], mk[PATHBUF], mp[PATHBUF];
    char *av[MAXARGV];
    char pool[MAXARGV][PATHBUF];
    FILE *f;
    VM v;
    int i, n, hit = 0, got = 0;

    CHK(mkdtemp(base) != NULL, "挂起迁移测试目录");
    setenv("CQEMUKIT_HOME", base, 1);
    app_init(NULL);
    ensure_dir(CONF_DIR);
    fmt_to(hd, sizeof hd, "%s/disk.qcow2", base);
    f = fopen(hd, "wb"); if (f) fclose(f);

    vm_defaults(&v);
    fmt_to(v.name, sizeof v.name, "susp");
    fmt_to(v.hda, sizeof v.hda, "%s", hd);
    fmt_to(v.firmware, sizeof v.firmware, "uefi");
    fmt_to(v.arch, sizeof v.arch, "x86_64");

    runtime_dir_for("susp", rd, sizeof rd);
    ensure_dir(rd);
    suspend_path_for("susp", mk, sizeof mk);
    suspend_mem_path("susp", mp, sizeof mp);
    f = fopen(mp, "wb"); if (f) fclose(f);
    f = fopen(mk, "w");
    if (f) { fprintf(f, "migrate\n%s\n", mp); fclose(f); }
    CHK(suspend_is_migrate("susp") == 1, "认出迁移式挂起");

    n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
    for (i = 0; i < n; i++) {
        if (!strcmp(av[i], "-incoming")) hit = 1;
        if (strstr(av[i], "file:") && strstr(av[i], ".mem")) got = 1;
        if (!strcmp(av[i], "-loadvm")) CHK(0, "迁移式挂起不能同时加 -loadvm");
    }
    CHK(hit && got, "启动参数带上 -incoming 内存文件");

    unlink(mp);
    n = vm_build_argv(&v, av, MAXARGV, pool, MAXARGV, 0, NULL);
    hit = 0;
    for (i = 0; i < n; i++) if (!strcmp(av[i], "-incoming")) hit = 1;
    CHK(!hit, "内存文件丢了就不加 -incoming");
}

int main(void) {
    printf("CQemuKit 单元测试（%s %s）\n\n", APP_NAME, APP_VERSION);
    test_probe_version();
    test_probe_machine();
    test_fw_pick();
    test_os_release();
    test_app_paths();
    test_vm_argv();
    test_utils();
    test_vars_clear();
    test_shot_png();
    test_share();
    test_disk_lock();
    test_state_adopt();
    test_state_after_exit();
    test_suspend_migrate();
    printf("\n通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}