#include "cqemukit.h"



/* 配置名不允许跳出 ~/start（CLI 传参时防 ../ 之类） */
int name_safe(const char *n) {
    if (!n || !*n) return 0;
    if (*n == '.' || strstr(n, "..")) return 0;
    if (strchr(n, '/') || strchr(n, '\\')) return 0;
    return 1;
}

int cli_mode(int argc, char **argv) {
    char *outargs[MAXARGV];
    char pool[MAXARGV][PATHBUF];
    int n, i, bg;
    const char *name = (argc > 2) ? argv[2] : "default";
    char probe[PATHBUF], err[512];

    bg = (!strcmp(argv[1], "--run-bg") || !strcmp(argv[1], "--command-bg"));
    if (!name_safe(name)) {
        fprintf(stderr, "配置名不合法：%s\n", name);
        return EXIT_INVALID_PARAM;
    }
    if (!conf_resolve(name, probe, sizeof probe)) {
        fprintf(stderr, "找不到配置：%s（新目录 %s，旧目录 %s）\n",
                name, CONF_DIR, app_legacy_conf());
        return EXIT_FILE_MISS;
    }
    vm_load(name);
    if (vm_validate(&vm, err, sizeof err) != EXIT_OK) {
        fprintf(stderr, "%s\n", err);
        return EXIT_INVALID_PARAM;
    }
    /* 真要启动（不是 --command 预览）时，端口冲突也按 2222/5901 重新扫 */
    if (!strncmp(argv[1], "--run", 5)) vm_fix_ports(&vm);
    /* 后台形态和界面里「启动」走的是同一套串口通道，打印出来的才是真会执行的命令 */
    n = vm_build_argv(&vm, outargs, MAXARGV, pool, MAXARGV, bg, bg ? "auto" : NULL);
    if (!strcmp(argv[1], "--command") || !strcmp(argv[1], "--command-bg")) {
        for (i = 0; i < n; i++) printf("%s%s", i ? " " : "", outargs[i]);
        printf("\n");
        return EXIT_OK;
    }

    /* 真启动之前先看是不是已经有一台在跑，不然两块 qemu 抢同一块磁盘 */
    {
        int pid = read_pid(name);
        if (pid > 0 && pid_alive(pid)) {
            fprintf(stderr, "%s 已经在运行 [pid %d]，先停掉它再启动\n", name, pid);
            return EXIT_INVALID_PARAM;
        }
    }

    if (bg) {
        char sp[PATHBUF], qp[PATHBUF], pp[PATHBUF];
        int fd;
        serial_sock_path(vm.name, sp, sizeof sp);
        qmp_path_for(vm.name, qp, sizeof qp);
        unlink(sp);
        unlink(qp);
        pid_path_for(vm.name, pp, sizeof pp);
        fd = open(pp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {                     /* exec 之后这个 pid 就是 qemu 自己的 */
            char buf[32];
            fmt_to(buf, sizeof buf, "%d\n", (int)getpid());
            if (write(fd, buf, strlen(buf)) < 0) { }
            close(fd);
        }
        { char sus[PATHBUF]; suspend_path_for(vm.name, sus, sizeof sus); unlink(sus); }
    }
    execvp(outargs[0], outargs);
    fprintf(stderr, "启动失败：%s\n", outargs[0]);
    return EXIT_QEMU_FAIL;
}
/* 子进程退出即回收，避免僵尸（容器/安卓里子进程可能挂到本进程名下） */
void on_sigchld(int sig) {
    int old;
    (void)sig;
    old = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) { }
    errno = old;
}

void setup_reaper(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigchld;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
}

/* 启动前自检：照原版脚本 POST 的做法，先确认 qemu 程序和固件在不在。
   有问题就整页列出来，而不是等用户点启动才在底行报一句被截断的话。 */
void startup_env_check(void) {
    static char *lines[16];
    char a[PATHBUF], sp[PATHBUF], out[512], vs[PATHBUF], why[256];
    const char *bins[] = { "qemu-system-x86_64", "qemu-system-aarch64", "qemu-img" };
    const char *labels[] = { "x86_64 模拟器", "ARM64 模拟器", "磁盘工具" };
    int i, n = 0, bad = 0, pkg_bad = 0, fw_bad = 0;
    int fam = os_release_detect();

    for (i = 0; i < 3; i++) {
        const char *wp = which_path(bins[i]);
        char *l = malloc(PATHBUF + 160);
        if (!l) break;
        if (!wp[0]) {
            fmt_to(l, PATHBUF + 160, "　%s　未安装", labels[i]);
            bad++;
            pkg_bad++;
        } else {
            char *av[3] = { (char *)bins[i], "--version", NULL };
            out[0] = '\0';
            if (run_cmd(av, out, sizeof out) != 0) {
                fmt_to(l, PATHBUF + 160, "　%s　无法运行 [安装包可能已损坏]", labels[i]);
                bad++;
                pkg_bad++;
            } else {
                int mj = 0, mn = 0;
                probe_version(out, &mj, &mn);
                fmt_to(l, PATHBUF + 160, "　%s　正常 [QEMU %d.%d]", labels[i], mj, mn);
            }
        }
        lines[n++] = l;
    }
    {
        long long sz = 0;
        struct stat st;
        char *l = malloc(PATHBUF + 220);
        if (fw_find("aarch64", a, sizeof a, vs, sizeof vs, why, sizeof why)) {
            sz = (stat(a, &st) == 0) ? (long long)st.st_size : 0;
        } else {
            fw_path(a, sizeof a, "QEMU_EFI.img");        /* 老布局兜底 */
            if (file_exists(a) && stat(a, &st) == 0) sz = (long long)st.st_size;
        }
        if (!sz) {
            fmt_to(l, PATHBUF + 220, "　ARM UEFI 固件　未安装");
            bad++;
            fw_bad = 1;
        } else if (!fw_size_ok(sz)) {
            fmt_to(l, PATHBUF + 220, "　ARM UEFI 固件　大小异常 [%lld KB，应为 2M/4M/64M]", sz / 1024);
            bad++;
            fw_bad = 1;
        } else {
            short_path(a, sp, sizeof sp, COLS - 8);
            fmt_to(l, PATHBUF + 220, "　ARM UEFI 固件　正常 [%lld MB]　%s", sz / (1024 * 1024), sp);
        }
        lines[n++] = l;
    }
    if (bad) {
        char *l = malloc(260);
        fmt_to(l, 260, "发现 %d 项问题，相关架构的虚拟机可能无法启动", bad);
        lines[n++] = l;
        if (pkg_bad) {                       /* 缺模拟器才提装包，别把固件问题也算进去 */
            l = malloc(420);
            fmt_to(l, 420, "修复 [%s]　%s", os_release_name(fam), os_install_hint(fam, 1));
            lines[n++] = l;
        }
        if (fw_bad) {
            l = malloc(PATHBUF + 120);
            fmt_to(l, PATHBUF + 120, "固件 [将 QEMU_EFI.img 放入 %s]", FW_DIR);
            lines[n++] = l;
        }
        l = malloc(200);
        fmt_to(l, 200, "按 q 或 Esc 继续　[也可先新建一台 x86 BIOS 虚拟机]");
        lines[n++] = l;
        ui_pager("启动前环境检查", lines, n);
    }
    for (i = 0; i < n; i++) free(lines[i]);
}

static void print_help(void) {
    printf("%s v%s —— Linux 上的 QEMU 虚拟机管理器\n\n", APP_NAME, APP_VERSION);
    printf(
           "  cqemukit                      打开菜单\n"
           "  cqemukit -home <目录>         指定数据目录（等同 $CQEMUKIT_HOME）\n"
           "  cqemukit --command [名字]     打印前台启动命令\n"
           "  cqemukit --command-bg [名字]  打印后台启动命令\n"
           "  cqemukit --run [名字]         前台启动\n"
           "  cqemukit --run-bg [名字]      后台启动\n"
           "  cqemukit --firmware           查看固件目录与配对状态\n"
           "  cqemukit --version            只打印版本号\n\n"
           "数据目录：%s [conf/ firmware/ cache/ run/]\n"
           "运行文件：<磁盘目录>/<磁盘名去后缀>/ 里 [pid/日志/socket/截图]\n", ROOT_DIR);
}

int main(int argc, char **argv) {
    const char *home_override = NULL;
    int i, argc2 = 1;
    char *argv2[64];
    int migrated;

    argv2[0] = argv[0];
    for (i = 1; i < argc && argc2 < 63; i++) {
        if ((!strcmp(argv[i], "-home") || !strcmp(argv[i], "--home")) && i + 1 < argc) {
            home_override = argv[++i];
            continue;
        }
        argv2[argc2++] = argv[i];
    }
    argc = argc2;
    argv = argv2;

    app_init(home_override);
    migrated = app_migrate();

    vm_defaults(&vm);
    {
        char names[64][64];
        if (list_configs(names, 64) > 0) vm_load(names[0]);
    }

    if (argc > 1 && !strcmp(argv[1], "--firmware")) {
        int k, bad = 0, m = fw_pair_count();
        char p[PATHBUF];
        printf("固件目录：%s\n", FW_DIR);
        for (k = 0; k < fw_file_count(); k++) {
            fw_path(p, sizeof p, FW_FILES[k]);
            printf("  %-22s %s\n", FW_FILES[k], file_exists(p) ? "已有" : "缺失");
        }
        printf("\n配对表 [CODE + VARS，同尺寸才可用]：\n");
        for (k = 0; k < m; k++) {
            const FwPair *fp = fw_pair_at(k);
            char c[PATHBUF], v[PATHBUF], rootbuf[6][PATHBUF];
            const char *roots[6];
            int r, n;
            fmt_to(rootbuf[0], PATHBUF, "%s", FW_DIR);
            fmt_to(rootbuf[1], PATHBUF, "%s/.vvm/firmware", HOME_DIR);
            fmt_to(rootbuf[2], PATHBUF, "%s", PREFIX_DIR);
            fmt_to(rootbuf[3], PATHBUF, "%s", "/usr");
            n = 4;
            for (r = 0; r < n; r++) roots[r] = rootbuf[r];
            c[0] = v[0] = '\0';
            (void)roots;
            {
                char why[256];
                char one[6][PATHBUF];
                const char *one_roots[6];
                int q;
                char probe_c[PATHBUF], probe_v[PATHBUF];
                for (q = 0; q < n; q++) fmt_to(one[q], PATHBUF, "%s", rootbuf[q]);
                for (q = 0; q < n; q++) one_roots[q] = one[q];
                if (fw_pick(fp->arch, one_roots, n, probe_c, sizeof probe_c,
                            probe_v, sizeof probe_v, why, sizeof why)) {
                    fmt_to(c, sizeof c, "%s", probe_c);
                    fmt_to(v, sizeof v, "%s", probe_v);
                }
            }
            if (c[0]) printf("  %-8s 可用  %s\n", fp->arch, c);
            else printf("  %-8s %s%s\n", fp->arch, fp->code, fp->qcow2 ? "[qcow2，仅列出]" : "");
        }
        printf("\n%s\n", os_install_hint(os_release_detect(), 1));
        (void)bad;
        return EXIT_OK;
    }

    if (argc > 1) {
        if (!strcmp(argv[1], "--command") || !strcmp(argv[1], "--command-bg") ||
            !strcmp(argv[1], "--run") || !strcmp(argv[1], "--run-bg"))
            return cli_mode(argc, argv);
        if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
            print_help();
            return EXIT_OK;
        }
        if (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version")) {
            printf("%s v%s\n", APP_NAME, APP_VERSION);
            return EXIT_OK;
        }
        if (argv[1][0] == '-' && argv[1][1] != '\0') {
            fprintf(stderr, "不认识的选项：%s\n\n", argv[1]);
            print_help();
            return EXIT_INVALID_PARAM;
        }
    }

    setup_reaper();
    ui_init();
    if (migrated > 0) {
        char mbuf[128];
        fmt_to(mbuf, sizeof mbuf, "已从旧目录迁移 %d 个配置 [原件保留]", migrated);
        status_set(0, mbuf);
    }
    startup_env_check();
    home_screen();
    ui_done();
    return EXIT_OK;
}
