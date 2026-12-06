#include "cqemukit.h"

/* 全局状态只有这一份：VM 当前配置 + 运行目录缓存 */
VM vm;
RDir g_rdir[64];
int g_rdir_n;

/* ------------------------------------------------------------------
 * 配置读写
 * ------------------------------------------------------------------ */
void vm_defaults(VM *v) {
    memset(v, 0, sizeof(*v));
    fmt_to(v->name, sizeof v->name, "default");
    fmt_to(v->arch, sizeof v->arch, "x86_64");
    fmt_to(v->machine, sizeof v->machine, "pc");
    fmt_to(v->cpu, sizeof v->cpu, "qemu64");
    v->cores = 2;
    v->threads = 1;
    v->mem = 2048;
    v->mem_auto = 0;
    fmt_to(v->gpu, sizeof v->gpu, "std");
    fmt_to(v->audio, sizeof v->audio, "none");
    fmt_to(v->if_type, sizeof v->if_type, "virtio");
    fmt_to(v->firmware, sizeof v->firmware, "default");
    fmt_to(v->nic, sizeof v->nic, "virtio-net-pci");
    v->net_user = 1;
    v->ssh_port = 2222;
    fmt_to(v->dns1, sizeof v->dns1, "223.5.5.5");
    fmt_to(v->dns2, sizeof v->dns2, "8.8.8.8");
    v->boot[0] = '\0';
    v->boot_menu = 0;
    fmt_to(v->display, sizeof v->display, "vnc");
    v->vnc_ext = 1;
    fmt_to(v->vnc_addr, sizeof v->vnc_addr, "127.0.0.1");
    v->vnc_port = 5901;
    v->spice_port = 6999;
    v->localtime = 1;
    v->share_mode = 2;
    v->share_ro = 0;
    v->share_auto = 1;
    fmt_to(v->share_tag, sizeof v->share_tag, "hostshare");
    /* 挂载点留空：没填就不共享，避免把东西挂到用户不知道的地方 */
}
int vm_load(const char *name);

/* 运行文件跟着主磁盘走：日志、pid、挂起/暂停标记都放 qcow2 同目录 */
/* 运行目录 = <磁盘同目录>/<磁盘名去后缀>/：磁盘文件搬到哪，pid/日志/socket 就跟到哪。
   没有磁盘、或磁盘目录写不进去时，退回 ~/start/<VM名>/，不再往 ~/.vvm 塞东西。 */
void run_dir_of_disk(const char *disk, const char *name, char *out, int n) {
    char d[PATHBUF], stem[PATHBUF], safe[64];
    const char *b;
    char *dot;
    int i;

    out[0] = '\0';
    if (disk && disk[0]) {
        fmt_to(d, sizeof d, "%s", disk);
        { char *sl = strrchr(d, '/'); if (sl) *sl = '\0'; }
        b = strrchr(disk, '/');
        b = b ? b + 1 : disk;
        fmt_to(stem, sizeof stem, "%s", b);
        dot = strrchr(stem, '.');
        if (dot && dot != stem) *dot = '\0';
        if (!stem[0]) fmt_to(stem, sizeof stem, "disk");
        if (d[0] && access(d, W_OK) == 0) {
            {   const char *db = strrchr(d, '/');
                db = db ? db + 1 : d;
                if (!strcmp(db, stem)) {          /* 磁盘已经躺在同名文件夹里，就用这个文件夹 */
                    fmt_to(out, n, "%s", d);
                    if (access(out, W_OK) == 0) return;
                }
            }
            fmt_to(out, n, "%s/%s", d, stem);
            ensure_dir(out);
            if (access(out, W_OK) == 0) return;
        }
    }
    if (!name || !name[0]) { fmt_to(out, n, "%s", CONF_DIR); return; }   /* 名字都没定，别乱建目录 */
    fmt_to(safe, sizeof safe, "%s", name);
    for (i = 0; safe[i]; i++) if (safe[i] == '/' || safe[i] == '\\') safe[i] = '_';
    fmt_to(out, n, "%s/%s", CONF_DIR, safe);
    ensure_dir(out);
}

void runtime_dir_for(const char *name, char *out, int n) {
    VM bak = vm;
    char d[PATHBUF], nm[64];        /* name 常常是 &vm.name 本身，vm_load 会把那块内存清空，先拷出来 */
    int i;
    if (!name || !name[0]) { fmt_to(out, n, "%s", CONF_DIR); return; }
    fmt_to(nm, sizeof nm, "%s", name);
    for (i = 0; i < g_rdir_n; i++) {
        if (strcmp(g_rdir[i].name, nm) == 0) { fmt_to(out, n, "%s", g_rdir[i].dir); return; }
    }
    vm_load(nm);
    run_dir_of_disk(vm.hda, nm, d, sizeof d);
    vm = bak;
    if (!d[0]) fmt_to(d, sizeof d, "%s/%s", CONF_DIR, nm);
    fmt_to(out, n, "%s", d);
}

void conf_path(const char *name, char *out, int n) {
    fmt_to(out, n, "%s/%s.sh", CONF_DIR, name);
}

void conf_path_legacy(const char *name, char *out, int n) {
    fmt_to(out, n, "%s/%s.vm", CONF_DIR, name);
}

void copyfield(char *dst, size_t n, const char *val) {
    fmt_to(dst, n, "%s", val ? val : "");
}

void sh_q(FILE *f, const char *s) {
    fputc('\'', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '\'') fputs("'\\''", f);
        else if (c < 32 || c == 127) fputc(' ', f);   /* 换行/制表/控制字符写进去会把配置写坏 */
        else fputc(*s, f);
    }
    fputc('\'', f);
}

/* sh_q 的反操作：剥外层引号，再把 '\'' 还原成 ' */
void sh_unquote(char *s) {
    size_t l = strlen(s);
    char *p;

    if (l >= 2 && ((s[0] == '\'' && s[l - 1] == '\'') || (s[0] == '"' && s[l - 1] == '"'))) {
        memmove(s, s + 1, l - 2);
        s[l - 2] = '\0';
    }
    while ((p = strstr(s, "'\\''")) != NULL) {
        memmove(p + 1, p + 4, strlen(p + 4) + 1);
        *p = '\'';
    }
}

/* 注释行里的 #KEY=VALUE 只有当键名是纯 ASCII 标识符时才当老配置读，
   否则 "# 完整启动命令（一行字符串）" 这种注释会被误认成配置项 */
int key_plain(const char *k) {
    int i;
    if (!k || !k[0] || strlen(k) > 24) return 0;
    for (i = 0; k[i]; i++)
        if (!((k[i] >= 'a' && k[i] <= 'z') || (k[i] >= 'A' && k[i] <= 'Z') ||
              (k[i] >= '0' && k[i] <= '9') || k[i] == '_')) return 0;
    return 1;
}
void serial_sock_path(const char *name, char *out, int n);

int disk_has_suspend(const char *hda);

int vm_build_argv(const VM *v, char **argv, int maxargv,
                         char pool[][PATHBUF], int pooln, int background,
                         const char *serial_dev);

/* 回归护栏：同一份配置生成的 argv 必须逐参数一致（拆模块时最容易悄悄改坏） */
int vm_argv_eq(char **a, int na, char **b, int nb) {
    int i;
    if (na != nb) return 0;
    for (i = 0; i < na; i++) {
        if (!a[i] || !b[i] || strcmp(a[i], b[i])) return 0;
    }
    return 1;
}

int vm_save(VM *v) {
    char path[PATHBUF];
    char pool[MAXARGV][PATHBUF];
    char *argv[MAXARGV];
    int argc, i;
    FILE *f;

    ensure_dir(CONF_DIR);
    conf_path(v->name, path, sizeof path);
    argc = vm_build_argv(v, argv, MAXARGV, pool, MAXARGV, 0, NULL);

    f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "#!/usr/bin/env sh\n");
    fprintf(f, "# CQemuKit 生成：直接执行 = 启动这台虚拟机；source 它 = 只取配置和命令行\n");
    {
        char safe[PATHBUF];
        int k;
        fmt_to(safe, sizeof safe, "%s", path);
        for (k = 0; safe[k]; k++) if ((unsigned char)safe[k] < 32) safe[k] = ' ';
        fprintf(f, "# 其他程序用法： . \"%s\" ; cqemukit_start &   （cqemukit_start 会 exec，放进后台自己加 &）\n", safe);
    }
    fprintf(f, "\nVM_NAME="); sh_q(f, v->name); fputc('\n', f);
    fprintf(f, "VM_ARCH="); sh_q(f, v->arch); fputc('\n', f);
    fprintf(f, "VM_MACHINE="); sh_q(f, v->machine); fputc('\n', f);
    fprintf(f, "VM_CPU="); sh_q(f, v->cpu); fputc('\n', f);
    fprintf(f, "VM_CORES=%d\n", v->cores);
    fprintf(f, "VM_THREADS=%d\n", v->threads);
    fprintf(f, "VM_MEM=%d\n", v->mem);
    fprintf(f, "VM_MEM_AUTO=%d\n", v->mem_auto);
    fprintf(f, "VM_GPU="); sh_q(f, v->gpu); fputc('\n', f);
    fprintf(f, "VM_AUDIO="); sh_q(f, v->audio); fputc('\n', f);
    fprintf(f, "VM_IF_TYPE="); sh_q(f, v->if_type); fputc('\n', f);
    fprintf(f, "VM_NVIRT=%d\n", v->nvirt);
    fprintf(f, "VM_FIRMWARE="); sh_q(f, v->firmware); fputc('\n', f);
    fprintf(f, "VM_BIOS_FILE="); sh_q(f, v->bios_file); fputc('\n', f);
    fprintf(f, "VM_CODE_FILE="); sh_q(f, v->code_file); fputc('\n', f);
    fprintf(f, "VM_VARS_FILE="); sh_q(f, v->vars_file); fputc('\n', f);
    fprintf(f, "VM_HDA="); sh_q(f, v->hda); fputc('\n', f);
    fprintf(f, "VM_HDA2="); sh_q(f, v->hda2); fputc('\n', f);
    fprintf(f, "VM_CDROM="); sh_q(f, v->cdrom); fputc('\n', f);
    fprintf(f, "VM_CDROM2="); sh_q(f, v->cdrom2); fputc('\n', f);
    fprintf(f, "VM_FDA="); sh_q(f, v->fda); fputc('\n', f);
    fprintf(f, "VM_FDB="); sh_q(f, v->fdb); fputc('\n', f);
    fprintf(f, "VM_SHARED=%d\n", v->shared);
    fprintf(f, "VM_SHARED_PATH="); sh_q(f, v->shared_path); fputc('\n', f);
    fprintf(f, "VM_SHARE_MODE=%d\n", v->share_mode);
    fprintf(f, "VM_SHARE_RO=%d\n", v->share_ro);
    fprintf(f, "VM_SHARE_AUTO=%d\n", v->share_auto);
    fprintf(f, "VM_SHARE_TAG="); sh_q(f, v->share_tag); fputc('\n', f);
    fprintf(f, "VM_SHARE_MNT="); sh_q(f, v->share_mnt); fputc('\n', f);
    fprintf(f, "VM_NIC="); sh_q(f, v->nic); fputc('\n', f);
    fprintf(f, "VM_NET_USER=%d\n", v->net_user);
    fprintf(f, "VM_SSH_PORT=%d\n", v->ssh_port);
    fprintf(f, "VM_DNS1="); sh_q(f, v->dns1); fputc('\n', f);
    fprintf(f, "VM_DNS2="); sh_q(f, v->dns2); fputc('\n', f);
    fprintf(f, "VM_BOOT="); sh_q(f, v->boot); fputc('\n', f);
    fprintf(f, "VM_BOOT_MENU=%d\n", v->boot_menu);
    fprintf(f, "VM_DISPLAY="); sh_q(f, v->display); fputc('\n', f);
    fprintf(f, "VM_VNC_EXT=%d\n", v->vnc_ext);
    fprintf(f, "VM_VNC_ADDR="); sh_q(f, v->vnc_addr); fputc('\n', f);
    fprintf(f, "VM_VNC_PORT=%d\n", v->vnc_port);
    fprintf(f, "VM_VNC_PASS="); sh_q(f, v->vnc_pass); fputc('\n', f);
    fprintf(f, "VM_SPICE_PORT=%d\n", v->spice_port);
    fprintf(f, "VM_LOCALTIME=%d\n", v->localtime);
    fprintf(f, "VM_OVERCOMMIT=%d\n", v->overcommit);
    fprintf(f, "VM_ARGS="); sh_q(f, v->args); fputc('\n', f);

    fprintf(f, "\n# 完整启动命令（一条便于查看/复制的字符串；真启动请用下面的 cqemukit_start，\n# 它是逐参数的，路径带空格也不会被拆开）\nqemu_cmd=");
    {
        static char joined[MAXARGV * PATHBUF];
        size_t off = 0;

        joined[0] = '\0';
        for (i = 0; i < argc; i++) {
            size_t l = strlen(argv[i]);
            if (i) {
                if (off + 1 >= sizeof joined) break;
                joined[off++] = ' ';
            }
            if (off + l >= sizeof joined) { joined[off] = '\0'; break; }
            memcpy(joined + off, argv[i], l);
            off += l;
            joined[off] = '\0';
        }
        sh_q(f, joined);
    }
    fputc('\n', f);

    fprintf(f, "\n# 启动函数：cqemukit_start 额外参数会追加到命令末尾\ncqemukit_start() {\n  exec");
    for (i = 0; i < argc; i++) {
        fprintf(f, " \\\n    ");
        sh_q(f, argv[i]);
    }
    fprintf(f, " \"$@\"\n}\n");
    /* 老脚本/老习惯还在调 vvm_start：留一个同义函数，只保留一个版本 */
    fprintf(f, "vvm_start() { cqemukit_start \"$@\"; }\n\n");
    fprintf(f, "# 直接执行才启动；被 source 时只加载变量\n");
    fprintf(f, "case \"$0\" in *%s.sh) cqemukit_start \"$@\" ;; esac\n", v->name);

    fclose(f);
    chmod(path, 0755);
    return 0;
}

void remember_rundir(const char *name, const char *disk) {
    char d[PATHBUF];
    int i;
    run_dir_of_disk(disk, name, d, sizeof d);
    for (i = 0; i < g_rdir_n; i++) {
        if (strcmp(g_rdir[i].name, name) == 0) { fmt_to(g_rdir[i].dir, PATHBUF, "%s", d); return; }
    }
    if (g_rdir_n < 64) {
        fmt_to(g_rdir[g_rdir_n].name, sizeof g_rdir[0].name, "%s", name);
        fmt_to(g_rdir[g_rdir_n].dir, PATHBUF, "%s", d);
        g_rdir_n++;
    }
}

/* 配置文件名和里面的 VM_NAME 不一致时（手改名/手拷文件），按 VM_NAME 找回真正的文件。
   返回 1 表示找到了，并把文件名（不含 .sh）写回 name_norm。 */
int conf_find_by_vmname(const char *want, char *path_out, int pn,
                               char *name_norm, int nn) {
    DIR *d = opendir(CONF_DIR);
    struct dirent *e;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        char full[PATHBUF], line[256], vn[128];
        FILE *f;
        size_t l = strlen(e->d_name);
        if (l < 4 || strcmp(e->d_name + l - 3, ".sh") != 0) continue;
        fmt_to(full, sizeof full, "%s/%s", CONF_DIR, e->d_name);
        f = fopen(full, "r");
        if (!f) continue;
        vn[0] = '\0';
        while (fgets(line, sizeof line, f)) {
            char *p2 = line;
            while (*p2 == ' ' || *p2 == '#') p2++;
            if (!strncmp(p2, "VM_NAME=", 8)) {
                char *v = p2 + 8, *end;
                size_t n;
                while (*v == '\'' || *v == '"') v++;
                end = v + strlen(v);
                while (end > v && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == '\'' || end[-1] == '"')) end--;
                *end = '\0';
                n = strlen(v);
                if (n >= sizeof vn) n = sizeof vn - 1;
                memcpy(vn, v, n); vn[n] = '\0';
                break;
            }
        }
        fclose(f);
        if (vn[0] && strcmp(vn, want) == 0) {
            fmt_to(path_out, pn, "%s", full);
            if (name_norm && nn > 0) {
                fmt_to(name_norm, nn, "%.*s", (int)(l - 3), e->d_name);
            }
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

/* 找一个配置的真实路径：新目录 → 旧 ~/start → 旧 .vm → 按 VM_NAME 反查。
   返回 1 = 找到了。CLI 与界面都用它，避免两边各写一套查找。 */
int conf_resolve(const char *name, char *out, int n) {
    char p[PATHBUF], fn[64];
    conf_path(name, p, sizeof p);
    if (file_exists(p)) { fmt_to(out, n, "%s", p); return 1; }
    fmt_to(p, sizeof p, "%s/%s.sh", app_legacy_conf(), name);
    if (file_exists(p)) { fmt_to(out, n, "%s", p); return 1; }
    conf_path_legacy(name, p, sizeof p);
    if (file_exists(p)) { fmt_to(out, n, "%s", p); return 1; }
    if (conf_find_by_vmname(name, p, sizeof p, fn, sizeof fn)) {
        fmt_to(out, n, "%s", p);
        return 1;
    }
    return 0;
}

int vm_load(const char *name) {
    char path[PATHBUF], line[PATHBUF * 2];
    FILE *f;
    vm_defaults(&vm);
    fmt_to(vm.name, sizeof vm.name, "%s", name);
    conf_path(name, path, sizeof path);
    f = fopen(path, "r");
    if (!f) {
        /* 老配置还在 ~/start 里：只读，不搬（迁移时已经复制过一份） */
        fmt_to(path, sizeof path, "%s/%s.sh", app_legacy_conf(), name);
        f = fopen(path, "r");
    }
    if (!f) {
        conf_path_legacy(name, path, sizeof path);
        f = fopen(path, "r");
    }
    if (!f) {
        char fn[64];
        if (conf_find_by_vmname(name, path, sizeof path, fn, sizeof fn) &&
            (f = fopen(path, "r")) != NULL) {
            /* 文件名才是这台机器的“键”：pid/日志/删除都按它来，显示名改成文件名 */
            fmt_to(vm.name, sizeof vm.name, "%s", fn);
        }
    }
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *eq, *key, *val, *nl;
        char *p = line;
        int legacy = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            legacy = 1;
        }
        if (!strchr(p, '=')) continue;
        memmove(line, p, strlen(p) + 1);
        nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        key = line;
        val = eq + 1;
        trim(key);
        trim(val);
        if (strncmp(key, "VM_", 3) == 0) key += 3;
        {
            char *kp;
            for (kp = key; *kp; kp++) if (*kp >= 'A' && *kp <= 'Z') *kp = (char)(*kp - 'A' + 'a');
        }
        /* 注释行里的键必须长得像键（纯 ASCII 标识符），
           否则本文件自己那些中文注释一旦带个 '=' 就会改配置 */
        if (legacy && !key_plain(key)) continue;
        /* 老脚本键名 */
        {
            const char *alias = NULL;
            if (!strcmp(key, "target_arch")) alias = "arch";
            else if (!strcmp(key, "smp")) alias = "cores";
            else if (!strcmp(key, "sound_dev")) alias = "audio";
            else if (!strcmp(key, "vnc_passwd")) alias = "vnc_pass";
            else if (!strcmp(key, "vnc_listen_addr")) alias = "vnc_addr";
            else if (!strcmp(key, "vnc_display")) alias = "vnc_disp";
            else if (!strcmp(key, "dns_main")) alias = "dns1";
            else if (!strcmp(key, "dns_alt")) alias = "dns2";
            else if (!strcmp(key, "ssh_forward_port")) alias = "ssh_port";
            else if (!strcmp(key, "custom_args")) alias = "args";
            if (alias) key = (char *)alias;
        }
        sh_unquote(val);
        if (!strcmp(key, "vnc_disp")) {
            vm.vnc_ext = 1;
            vm.vnc_port = 5900 + atoi(val);
        }
        else if (!strcmp(key, "uefi_code")) {
            copyfield(vm.code_file, sizeof vm.code_file, val);
        }
        else if (!strcmp(key, "uefi_vars")) {
            copyfield(vm.vars_file, sizeof vm.vars_file, val);
        }
        else if (!strcmp(key, "x86_ovmf_code")) {
            copyfield(vm.code_file, sizeof vm.code_file, val);
            if (val[0]) copyfield(vm.firmware, sizeof vm.firmware, "uefi");
        }
        else if (!strcmp(key, "x86_ovmf_vars")) copyfield(vm.vars_file, sizeof vm.vars_file, val);
        else if (!strcmp(key, "extra_disks")) {
            char *sp = strchr(val, ' ');
            if (sp) *sp = '\0';
            while (*val == '(' || *val == '\'' || *val == '"') val++;
            { size_t l = strlen(val); while (l && (val[l-1] == ')' || val[l-1] == '\'' || val[l-1] == '"')) val[--l] = 0; }
            if (val[0]) copyfield(vm.hda2, sizeof vm.hda2, val);
        }
        else if (!strcmp(key, "name")) copyfield(vm.name, sizeof vm.name, val);
        else if (!strcmp(key, "arch")) copyfield(vm.arch, sizeof vm.arch, val);
        else if (!strcmp(key, "machine")) copyfield(vm.machine, sizeof vm.machine, val);
        else if (!strcmp(key, "cpu")) copyfield(vm.cpu, sizeof vm.cpu, val);
        else if (!strcmp(key, "cores")) vm.cores = atoi(val);
        else if (!strcmp(key, "threads")) vm.threads = atoi(val);
        else if (!strcmp(key, "mem")) vm.mem = atoi(val);
        else if (!strcmp(key, "mem_auto")) vm.mem_auto = atoi(val);
        else if (!strcmp(key, "gpu")) copyfield(vm.gpu, sizeof vm.gpu, val);
        else if (!strcmp(key, "audio")) copyfield(vm.audio, sizeof vm.audio, val);
        else if (!strcmp(key, "if_type")) copyfield(vm.if_type, sizeof vm.if_type, val);
        else if (!strcmp(key, "nvirt")) vm.nvirt = atoi(val);
        else if (!strcmp(key, "firmware")) copyfield(vm.firmware, sizeof vm.firmware, val);
        else if (!strcmp(key, "bios_file")) copyfield(vm.bios_file, sizeof vm.bios_file, val);
        else if (!strcmp(key, "code_file")) copyfield(vm.code_file, sizeof vm.code_file, val);
        else if (!strcmp(key, "vars_file")) copyfield(vm.vars_file, sizeof vm.vars_file, val);
        else if (!strcmp(key, "hda")) copyfield(vm.hda, sizeof vm.hda, val);
        else if (!strcmp(key, "hda2")) copyfield(vm.hda2, sizeof vm.hda2, val);
        else if (!strcmp(key, "cdrom")) copyfield(vm.cdrom, sizeof vm.cdrom, val);
        else if (!strcmp(key, "cdrom2")) copyfield(vm.cdrom2, sizeof vm.cdrom2, val);
        else if (!strcmp(key, "fda")) copyfield(vm.fda, sizeof vm.fda, val);
        else if (!strcmp(key, "fdb")) copyfield(vm.fdb, sizeof vm.fdb, val);
        else if (!strcmp(key, "shared")) vm.shared = atoi(val);
        else if (!strcmp(key, "shared_path")) copyfield(vm.shared_path, sizeof vm.shared_path, val);
        else if (!strcmp(key, "share_mode")) vm.share_mode = 2;   /* 老配置里选过的协议作废，统一两样一起挂 */
        else if (!strcmp(key, "share_ro")) vm.share_ro = atoi(val);
        else if (!strcmp(key, "share_auto")) vm.share_auto = atoi(val);
        else if (!strcmp(key, "share_tag")) copyfield(vm.share_tag, sizeof vm.share_tag, val);
        else if (!strcmp(key, "share_mnt")) copyfield(vm.share_mnt, sizeof vm.share_mnt, val);
        else if (!strcmp(key, "nic")) copyfield(vm.nic, sizeof vm.nic, val);
        else if (!strcmp(key, "net_user")) vm.net_user = atoi(val);
        else if (!strcmp(key, "ssh_port")) vm.ssh_port = atoi(val);
        else if (!strcmp(key, "dns1")) copyfield(vm.dns1, sizeof vm.dns1, val);
        else if (!strcmp(key, "dns2")) copyfield(vm.dns2, sizeof vm.dns2, val);
        else if (!strcmp(key, "boot")) copyfield(vm.boot, sizeof vm.boot, val);
        else if (!strcmp(key, "boot_menu")) vm.boot_menu = atoi(val);
        else if (!strcmp(key, "display")) copyfield(vm.display, sizeof vm.display, val);
        else if (!strcmp(key, "vnc_ext")) vm.vnc_ext = atoi(val);
        else if (!strcmp(key, "vnc_addr")) copyfield(vm.vnc_addr, sizeof vm.vnc_addr, val);
        else if (!strcmp(key, "vnc_port")) vm.vnc_port = atoi(val);
        else if (!strcmp(key, "vnc_pass")) copyfield(vm.vnc_pass, sizeof vm.vnc_pass, val);
        else if (!strcmp(key, "spice_port")) vm.spice_port = atoi(val);
        else if (!strcmp(key, "localtime")) vm.localtime = atoi(val);
        else if (!strcmp(key, "overcommit")) vm.overcommit = atoi(val);
        else if (!strcmp(key, "args")) copyfield(vm.args, sizeof vm.args, val);
    }
    fclose(f);
    if (vm.cores < 1) vm.cores = 1;
    if (vm.threads < 1) vm.threads = 1;
    if (vm.mem < 64) vm.mem = 64;
    {   /* 统一以文件名（去掉 .sh）为键：显示名、pid、日志、删除都靠它，避免两边对不上 */
        char base[64];
        const char *sl = strrchr(path, '/');
        size_t n;
        fmt_to(base, sizeof base, "%s", sl ? sl + 1 : path);
        n = strlen(base);
        if (n > 3 && !strcmp(base + n - 3, ".sh")) base[n - 3] = '\0';
        if (base[0] && strcmp(base, vm.name) != 0) fmt_to(vm.name, sizeof vm.name, "%s", base);
    }
    remember_rundir(vm.name, vm.hda);
    return 0;
}

int list_configs(char names[][64], int maxn) {
    DIR *d;
    struct dirent *e;
    int n = 0;
    d = opendir(CONF_DIR);
    if (!d) return 0;
    while ((e = readdir(d)) != NULL && n < maxn) {
        size_t l = strlen(e->d_name);
        char base[64];
        int dup = 0, i;
        if (l < 4) continue;
        if (strcmp(e->d_name + l - 3, ".sh") && strcmp(e->d_name + l - 3, ".vm")) continue;
        fmt_to(base, sizeof base, "%.*s", (int)(l - 3), e->d_name);
        for (i = 0; i < n; i++) if (!strcmp(names[i], base)) { dup = 1; break; }
        if (dup) continue;
        fmt_to(names[n], 64, "%s", base);
        n++;
    }
    closedir(d);
    return n;
}
/* ------------------------------------------------------------------
 * 路径 / 依赖
 * ------------------------------------------------------------------ */
const char *qemu_bin(const VM *v) {
    if (!strcmp(v->arch, "aarch64")) return "qemu-system-aarch64";
    if (!strcmp(v->arch, "i386")) return "qemu-system-i386";
    if (!strcmp(v->arch, "ppc")) return "qemu-system-ppc";
    return "qemu-system-x86_64";
}

/* 在 PATH 里找 qemu 的绝对路径；找不到返回空串（探测功能就跳过，不拦启动） */
static const char *qemu_probe_path(const VM *v) {
    static char found[PATHBUF];
    const char *path = getenv("PATH"), *p;
    const char *name = qemu_bin(v);

    found[0] = '\0';
    if (!path || !*path) return found;
    p = path;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        char cand[PATHBUF];
        if (len == 0) fmt_to(cand, sizeof cand, "./%s", name);
        else if (len >= sizeof cand - 2) fmt_to(cand, sizeof cand, "%s", name);
        else fmt_to(cand, sizeof cand, "%.*s/%s", (int)len, p, name);
        if (access(cand, X_OK) == 0) { fmt_to(found, sizeof found, "%s", cand); return found; }
        if (!sep) break;
        p = sep + 1;
    }
    return found;
}
/* 每台 VM 自己的 UEFI 变量盘（vars.fd）：
   原版脚本就是每台盘旁边放一个 64MB 的 raw，而不是所有人共用一个。
   共用会出两个问题：两台 ARM 同时跑会抢同一把 pflash 写锁；一台改了启动项
   另一台跟着变。文件名跟着磁盘走，和运行时目录放一起。 */
int vm_vars_clear(const VM *v, char *err, int errn) {
    char d[PATHBUF], p[PATHBUF];

    if (!v || !v->name[0]) { fmt_to(err, errn, "没有选中虚拟机"); return 0; }
    runtime_dir_for(v->name, d, sizeof d);
    fmt_to(p, sizeof p, "%s/%s.vars.fd", d, v->name);
    if (!file_exists(p)) { fmt_to(err, errn, "变量盘不存在，启动时自动创建"); return 0; }
    if (unlink(p) != 0) { fmt_to(err, errn, "[删除失败] %s", p); return 0; }
    return 1;
}

void vars_fd_path(const VM *v, char *out, int n) {
    char d[PATHBUF];
    runtime_dir_for(v->name, d, sizeof d);
    fmt_to(out, n, "%s/%s.vars.fd", d, v->name);
}

/* 变量盘大小必须跟 CODE 匹配：ARM 的 edk2 是 64MB，x86 的 OVMF 只有 2–4MB。
   以前一律 ftruncate 64MB，x86 pflash 两块加起来超过 8MB 上限，
   qemu 会直接报 "combined size of system firmware exceeds 8388608 bytes"。 */
int ensure_vars_fd(const char *path, long want, char *err, int errn) {
    struct stat st;
    char d[PATHBUF];
    int fd;
    fmt_to(d, sizeof d, "%s", path);
    { char *sl = strrchr(d, '/'); if (sl) *sl = '\0'; else fmt_to(d, sizeof d, "."); }
    ensure_dir(d);
    if (want < 65536) want = 65536;
    if (stat(path, &st) == 0 && st.st_size == want) return 1;
    fd = open(path, O_CREAT | O_RDWR, 0644);
    if (fd < 0) { fmt_to(err, errn, "无法创建 UEFI 变量盘：%s", path); return 0; }
    if (ftruncate(fd, want) != 0) {
        close(fd);
        fmt_to(err, errn, "[变量盘调整失败] %s", path);
        return 0;
    }
    close(fd);
    return 1;
}

void suspend_mem_path(const char *name, char *out, int n) {
    char d[PATHBUF];
    runtime_dir_for(name, d, sizeof d);
    fmt_to(out, n, "%s/%s.mem", d, name);
}

/* 挂起标记的第一行：migrate 表示内存写进了独立文件（UEFI 走这条），
   否则是老式的 qcow2 内部快照 suspend */
int suspend_is_migrate(const char *name) {
    char p[PATHBUF], line[64] = "";
    FILE *f;
    suspend_path_for(name, p, sizeof p);
    f = fopen(p, "r");
    if (!f) return 0;
    if (fgets(line, sizeof line, f) == NULL) line[0] = '\0';
    fclose(f);
    return !strncmp(line, "migrate", 7);
}

void suspend_path_for(const char *name, char *out, int n) {
    char d[PATHBUF];
    runtime_dir_for(name, d, sizeof d);
    fmt_to(out, n, "%s/%s.suspend", d, name);
}

void paused_path_for(const char *name, char *out, int n) {
    char d[PATHBUF];
    runtime_dir_for(name, d, sizeof d);
    fmt_to(out, n, "%s/%s.paused", d, name);
}
/* 目录能不能真的放 unix socket：路径够短 + bind 成功。
   /sdcard 是 FUSE 挂载，AF_UNIX 在那里 bind 会直接失败，所以必须探一下再决定 */
int unix_sock_ok(const char *dir) {
    char p[PATHBUF];
    struct sockaddr_un sa;
    int fd, ok;

    if (!dir || !dir[0]) return 0;
    fmt_to(p, sizeof p, "%s/.cqemukit-probe-%d.sock", dir, (int)getpid());
    if (strlen(p) >= SOCKPATH_MAX) return 0;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    fmt_to(sa.sun_path, sizeof sa.sun_path, "%s", p);
    unlink(p);
    ok = (bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0);
    close(fd);
    if (ok) unlink(p);
    return ok;
}

/* socket 放哪：优先主磁盘同目录（跟磁盘一起搬走），
   放不进去（/sdcard 不支持 AF_UNIX、或路径太长）才退回 TMPDIR / /tmp */
/* socket 文件名里不能有逗号（-qmp/-chardev 的路径是按逗号解析的） */
void sock_name(const char *name, char *out, int n) {
    int i;
    fmt_to(out, n, "%s", name ? name : "");
    for (i = 0; out[i]; i++)
        if (out[i] == ',') out[i] = '_';
}

void sock_dir_for(const char *name, const char *prefix, char *out, int n) {
    char d[PATHBUF], p[PATHBUF], sn[PATHBUF];
    const char *tmp;
    sock_name(name, sn, sizeof sn);

    runtime_dir_for(name, d, sizeof d);
    fmt_to(p, sizeof p, "%s/%s%s.sock", d, prefix, sn);
    if (d[0] && strlen(p) < SOCKPATH_MAX && unix_sock_ok(d) && !strchr(p, ',')) {
        fmt_to(out, n, "%s", d);
        return;
    }

    tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    fmt_to(p, sizeof p, "%s/%s%s.sock", tmp, prefix, sn);
    if (strlen(p) >= SOCKPATH_MAX || !unix_sock_ok(tmp)) {
        if (unix_sock_ok("/tmp")) tmp = "/tmp";
        else if (unix_sock_ok(RUN_DIR)) tmp = RUN_DIR;
        else if (unix_sock_ok(HOME_DIR)) tmp = HOME_DIR;
    }
    fmt_to(out, n, "%s", tmp);
}

void qmp_path_for(const char *name, char *out, int n) {
    char d[PATHBUF], sn[PATHBUF];
    sock_dir_for(name, "qmp-", d, sizeof d);
    sock_name(name, sn, sizeof sn);
    fmt_to(out, n, "%s/qmp-%s.sock", d, sn);
}

void vnc_path_for(const char *name, char *out, int n) {
    char d[PATHBUF], sn[PATHBUF];
    sock_dir_for(name, "vnc-", d, sizeof d);
    sock_name(name, sn, sizeof sn);
    fmt_to(out, n, "%s/vnc-%s.sock", d, sn);
}

void pid_path_for(const char *name, char *out, int n) {
    char d[PATHBUF];
    runtime_dir_for(name, d, sizeof d);
    fmt_to(out, n, "%s/%s.pid", d, name);
}

void log_path_for(const VM *v, char *out, int n) {
    char d[PATHBUF];
    runtime_dir_for(v->name, d, sizeof d);
    fmt_to(out, n, "%s/%s.log", d, v->name);
}

int read_pid(const char *name) {
    char path[PATHBUF], buf[64];
    FILE *f;
    int pid = 0;
    pid_path_for(name, path, sizeof path);
    f = fopen(path, "r");
    if (!f) return 0;
    if (fgets(buf, sizeof buf, f)) pid = atoi(buf);
    fclose(f);
    return pid;
}

int pid_alive(int pid) {
    if (pid <= 0) return 0;
    return kill(pid, 0) == 0;
}

/* pid 文件里的号码可能是：僵尸、或者重启后又被系统分给了别的进程。
   光靠 kill(pid,0) 会说谎，得看看 /proc 里这个进程到底是啥。 */
int qemu_alive(int pid) {
    char p[PATHBUF], buf[1024];
    FILE *f;
    size_t n, i;
    if (!pid_alive(pid)) return 0;
    fmt_to(p, sizeof p, "/proc/%d/stat", pid);
    f = fopen(p, "r");
    if (f) {
        if (fgets(buf, sizeof buf, f)) {
            char *rp = strrchr(buf, ')');
            if (rp && rp[1] == ' ' && rp[2] == 'Z') { fclose(f); return 0; }   /* 僵尸：其实已经死了 */
        }
        fclose(f);
    }
    fmt_to(p, sizeof p, "/proc/%d/cmdline", pid);
    f = fopen(p, "r");
    if (!f) return 1;                             /* 读不到 /proc 就信 kill() */
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    for (i = 0; i < n; i++) if (buf[i] == '\0') buf[i] = ' ';
    return strstr(buf, "qemu") != NULL;           /* 不是 qemu 就是 pid 被复用了 */
}

/* 连一下 socket 就知道那边有没有人在听（pid 丢了也能认出来） */
int sock_connectable(const char *path) {
    struct sockaddr_un a;
    int fd, ok;
    if (!path || !path[0] || access(path, F_OK) != 0) return 0;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    fmt_to(a.sun_path, sizeof a.sun_path, "%s", path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    ok = connect(fd, (struct sockaddr *)&a, sizeof a) == 0;
    close(fd);
    return ok;
}

/* 进程没了以后，判断是正常关机还是崩了：看 qemu 自己的日志末尾有没有硬错误 */
static int log_looks_crashed(const char *name) {
    char p[PATHBUF], d[PATHBUF], buf[2048];
    FILE *f;
    size_t rd;
    const char *keys[] = {
        "Failed to get", "Is another process using", "qemu: could not",
        "Could not open", "error while loading", "VNC server is not",
        "cannot initialize", "No space left", "Permission denied"
    };
    size_t i;
    runtime_dir_for(name, d, sizeof d);
    fmt_to(p, sizeof p, "%s/%s.qemu.log", d, name);
    f = fopen(p, "r");
    if (!f) return 0;
    rd = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[rd] = '\0';
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (strstr(buf, keys[i])) return 1;
    return 0;
}

int vm_state_of(const char *name, int pid) {
    char p[PATHBUF];
    int live = qemu_alive(pid);
    if (!live) {                                  /* pid 文件没了/过期：用 QMP socket 兜底 */
        qmp_path_for(name, p, sizeof p);
        live = sock_connectable(p);
    }
    if (live) {
        paused_path_for(name, p, sizeof p);
        return access(p, F_OK) == 0 ? 2 : 3;      /* 2 已暂停  3 运行中 */
    }
    suspend_path_for(name, p, sizeof p);
    if (access(p, F_OK) == 0) return 1;           /* 1 已挂起 */
    if (pid > 0) {
        /* pid 还在但进程没了：日志里有硬错误才算异常，正常关机就清掉 pid 记录回到未启动 */
        if (log_looks_crashed(name)) return 4;
        {
            char pp[PATHBUF];
            pid_path_for(name, pp, sizeof pp);
            unlink(pp);
        }
        return 0;
    }
    return 0;                                     /* 0 未启动 */
}

/* 状态判定带上磁盘：pid 文件丢了，但 qemu 还活着占着盘，也算运行中。
   顺手把 pid 写回去，后面打开控制台、关机、截图都要用。 */
int vm_state_of_disk(const char *name, int pid, const char *hda) {
    /* 扫 /proc 不便宜，主页每次重画都扫 6 台会卡：同一台 2 秒内只扫一次 */
    static struct { char name[64]; char disk[PATHBUF]; int st; time_t t; } cache[16];
    static int cache_n = 0;
    int ci, st;
    st = vm_state_of(name, pid);
    if (st != 0 && st != 4) return st;
    for (ci = 0; ci < cache_n; ci++)
        if (!strcmp(cache[ci].name, name) && !strcmp(cache[ci].disk, hda ? hda : "")) {
            time_t now = time(NULL);
            if (now - cache[ci].t <= 2) return cache[ci].st;
            break;
        }
    st = vm_state_of(name, pid);
    if ((st == 0 || st == 4) && hda && hda[0]) {
        int q = 0;
        if (find_qemu_on_disk(hda, pid, &q) && q > 0 && proc_really_alive(q)) {
            char pp[PATHBUF];
            FILE *f;
            pid_path_for(name, pp, sizeof pp);
            f = fopen(pp, "w");
            if (f) { fprintf(f, "%d\n", q); fclose(f); }
            st = 3;
        }
    }
    {
        int slot = (ci < cache_n) ? ci : (cache_n < 16 ? cache_n++ : 0);
        fmt_to(cache[slot].name, sizeof cache[slot].name, "%s", name);
        fmt_to(cache[slot].disk, sizeof cache[slot].disk, "%s", hda ? hda : "");
        cache[slot].st = st;
        cache[slot].t = time(NULL);
    }
    return st;
}

/* 界面各处判断"虚拟机是否在运行"统一走这里 */
int vm_running(const char *name) {
    int st = vm_state_of(name, read_pid(name));
    return st == 2 || st == 3;
}

/* 端口是否已被占用（bind 一下就知道，不用连） */
int port_busy(int port) {
    int fd, r;
    struct sockaddr_in sa;
    if (port <= 0 || port > 65535) return 0;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    r = bind(fd, (struct sockaddr *)&sa, sizeof sa);
    close(fd);
    return r != 0;
}

/* 有没有别的“正在跑”的虚拟机占着这个 SSH 端口 */
int ssh_port_taken_by_other(int port, const char *self) {
    char names[64][64];
    int n = list_configs(names, 64), i, taken = 0;
    VM bak = vm;
    for (i = 0; i < n; i++) {
        if (strcmp(names[i], self) == 0) continue;
        vm_load(names[i]);
        if (pid_alive(read_pid(vm.name)) && vm.ssh_port == port) { taken = 1; break; }
    }
    vm = bak;
    return taken;
}

/* 有没有别的“正在跑”的虚拟机占着这个 VNC 端口 */
int vnc_port_taken_by_other(int port, const char *self) {
    char names[64][64];
    int n = list_configs(names, 64), i, taken = 0;
    VM bak = vm;
    for (i = 0; i < n; i++) {
        if (strcmp(names[i], self) == 0) continue;
        vm_load(names[i]);
        if (pid_alive(read_pid(vm.name)) && vm.vnc_ext &&
            strcmp(vm.display, "vnc") == 0 && vm.vnc_port == port) { taken = 1; break; }
    }
    vm = bak;
    return taken;
}

/* 往一段提示后面追加一句，别拿同一个缓冲区既当源又当目标（那是未定义行为） */
void note_append(char *dst, int n, const char *msg) {
    char tmp[192];
    if (!dst || n <= 0) return;
    if (dst[0]) fmt_to(tmp, sizeof tmp, "%s；%s", dst, msg);
    else fmt_to(tmp, sizeof tmp, "%s", msg);
    fmt_to(dst, n, "%s", tmp);
}

/* 换端口时的说明，启动完拿给状态条用 */
char g_port_note[128];
/* 核数被本机上限压下来时的说明，和端口说明一起放进启动消息 */
char g_cpu_note[128];

void note_join(char *out, int n) {
    out[0] = '\0';
    if (g_port_note[0] && g_cpu_note[0]) fmt_to(out, n, "%s；%s", g_port_note, g_cpu_note);
    else if (g_port_note[0]) fmt_to(out, n, "%s", g_port_note);
    else if (g_cpu_note[0]) fmt_to(out, n, "%s", g_cpu_note);
}

/* 端口被别的虚拟机占了就换一个，别让 qemu 因为 hostfwd 直接退出 */
/* 端口被占就重新从 2222（SSH）/5901（VNC）往上扫，不沿用上次换到的号，
   否则每启动一次数字就往后爬一段，越跑越大。
   扫的时候要跳过本机占用，也要跳过别的在跑的虚拟机已经占着的号。 */
int scan_port(int base, int span, int self_old, int is_vnc, const char *self) {
    int p, n = 0, cand[300];
    for (p = base; p < 65535 && n < 300 && p < base + span; p++) {
        if (p == self_old) continue;
        if (port_busy(p)) continue;
        cand[n++] = p;
    }
    for (p = 0; p < n; p++)
        if (!(is_vnc ? vnc_port_taken_by_other(cand[p], self) : ssh_port_taken_by_other(cand[p], self)))
            return cand[p];
    return 0;
}

void vm_fix_ports(VM *v) {
    int old;
    g_port_note[0] = '\0';
    if (v->ssh_port > 0 && (port_busy(v->ssh_port) || ssh_port_taken_by_other(v->ssh_port, v->name))) {
        int np;
        old = v->ssh_port;
        np = scan_port(2222, 300, old, 0, v->name);
        if (np > 0) {
            v->ssh_port = np;
            fmt_to(g_port_note, sizeof g_port_note, "SSH 端口 %d 被占用，改用 %d", old, v->ssh_port);
        } else {
            fmt_to(g_port_note, sizeof g_port_note, "SSH 端口 %d 被占用，2222 往后 300 个都满了", old);
        }
    }
    if (!strcmp(v->display, "vnc") && v->vnc_ext &&
        (port_busy(v->vnc_port) || vnc_port_taken_by_other(v->vnc_port, v->name))) {
        char note[96];
        int np;
        old = v->vnc_port;
        np = scan_port(5901, 99, old, 1, v->name);
        if (np > 0) {
            v->vnc_port = np;
            fmt_to(note, sizeof note, "%sVNC 端口 %d 被占用，改用 %d",
                     g_port_note[0] ? "；" : "", old, v->vnc_port);
        } else {
            fmt_to(note, sizeof note, "%sVNC 端口 %d 被占用，5900-5999 里没有空位",
                     g_port_note[0] ? "；" : "", old);
        }
        strncat(g_port_note, note, sizeof g_port_note - strlen(g_port_note) - 1);
    }
    if (g_port_note[0]) vm_save(v);
}
/* ------------------------------------------------------------------
 * 命令拼装（顺序照 StartVM.env）
 * ------------------------------------------------------------------ */
/* qemu 的 -drive/-chardev 选项用逗号分隔，路径里的逗号要写成两个逗号 */
/* 把附加参数按引号切词：支持 "..."、'...' 和反斜杠转义 */
int split_args(char *s, char *out[], int max) {
    int n = 0;
    char *p = s;
    while (*p && n < max) {
        char *w;
        int q = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        w = p;
        out[n++] = w;
        while (*p) {
            if (*p == '\\' && p[1]) { *w++ = p[1]; p += 2; continue; }
            if (!q && (*p == '"' || *p == '\'')) { q = *p; p++; continue; }
            if (q && *p == q) { q = 0; p++; continue; }
            if (!q && (*p == ' ' || *p == '\t')) { p++; break; }
            *w++ = *p++;
        }
        *w = '\0';
    }
    return n;
}

const char *qesc(const char *in) {
    static char buf[8][PATHBUF * 2];
    static int k = 0;
    char *o = buf[k = (k + 1) % 8];
    int j = 0;
    if (!in) return "";
    for (; *in && j < (int)(sizeof buf[0]) - 2; in++) {
        if (*in == ',') o[j++] = ',';
        o[j++] = *in;
    }
    o[j] = '\0';
    return o;
}
int vm_build_argv(const VM *v, char **argv, int maxargv,
                         char pool[][PATHBUF], int pooln, int background,
                         const char *serial_dev) {
    int argc = 0, pi = 0;
    char sock[PATHBUF], bufsock[PATHBUF];
    char extra[512], *tok;
    int mem = v->mem, i;

    g_cpu_note[0] = '\0';

#define ADD(...) do { \
        if (pi < pooln - 1 && argc < maxargv - 3) { \
            fmt_to(pool[pi], PATHBUF, __VA_ARGS__); \
            argv[argc++] = pool[pi++]; \
        } \
    } while (0)

    ADD("%s", qemu_bin(v));
    {
        /* 宿主机有 /dev/kvm 且架构一致才用 kvm；安卓上一般没有，就还是 tcg 多线程 */
        char harch[64] = "";
        FILE *uf = fopen("/proc/sys/kernel/osrelease", "r");
        int kvm_ok = (access("/dev/kvm", R_OK | W_OK) == 0);
        if (uf) fclose(uf);
        if (kvm_ok) {
            struct utsname un;
            if (uname(&un) == 0) {
                if (strstr(un.machine, "aarch64") || strstr(un.machine, "arm64")) fmt_to(harch, sizeof harch, "aarch64");
                else if (strstr(un.machine, "x86_64")) fmt_to(harch, sizeof harch, "x86_64");
            }
        }
        if (kvm_ok && harch[0] && !strcmp(v->arch, harch)) { ADD("-accel"); ADD("kvm"); }
        else { ADD("-accel"); ADD("tcg,thread=multi"); }
    }
    qmp_path_for(v->name, sock, sizeof sock);
    ADD("-qmp");
    ADD("unix:%s,server,nowait", qesc(sock));

    if (v->machine[0]) {
        char m[96];
        fmt_to(m, sizeof m, "%s", v->machine);
        if (v->nvirt && !strcmp(v->arch, "aarch64")) strncat(m, ",virtualization=true", sizeof m - strlen(m) - 1);
        ADD("-M");
        ADD("%s", m);
    }
    if (v->cpu[0]) {
        char c[96];
        fmt_to(c, sizeof c, "%s", v->cpu);
        if (v->nvirt && (!strcmp(v->arch, "x86_64") || !strcmp(v->arch, "i386")))
            strncat(c, ",+vmx,+svm", sizeof c - strlen(c) - 1);
        ADD("-cpu");
        ADD("%s", c);
    }
    {
        int cores = v->cores > 0 ? v->cores : 1;
        int threads = v->threads > 0 ? v->threads : 1;
        if (cores * threads > host_cores()) {
            int hc = host_cores();
            if (hc < 1) hc = 1;
            fmt_to(g_cpu_note, sizeof g_cpu_note, "本机只有 %d 个核，已按 %d 核 1 线程启动", hc, hc);
            cores = hc;
            threads = 1;
        }
        ADD("-smp");
        ADD("sockets=1,cores=%d,threads=%d", cores, threads);
    }
    if (v->boot_menu) {
        ADD("-boot");
        if (v->boot[0]) ADD("%s,menu=on", v->boot);
        else ADD("menu=on");
    } else if (v->boot[0]) { ADD("-boot"); ADD("%s", v->boot); }

    if (v->nic[0]) ADD("-device");
    if (v->nic[0]) ADD("%s,netdev=net0", v->nic);
    if (v->net_user) {
        char net[320];
        fmt_to(net, sizeof net, "user,id=net0");
        if (v->ssh_port > 0) {
            char tmp[128];
            fmt_to(tmp, sizeof tmp, ",hostfwd=tcp::%d-:22", v->ssh_port);
            strncat(net, tmp, sizeof net - strlen(net) - 1);
        }
        if (v->dns1[0]) {
            char tmp[80];
            fmt_to(tmp, sizeof tmp, ",dns=%s", v->dns1);
            strncat(net, tmp, sizeof net - strlen(net) - 1);
        }
        if (v->dns2[0]) {
            char tmp[80];
            fmt_to(tmp, sizeof tmp, ",dns=%s", v->dns2);
            strncat(net, tmp, sizeof net - strlen(net) - 1);
        }
        ADD("-netdev");
        ADD("%s", net);
    }

    if (v->gpu[0]) {
        if (!strcmp(v->gpu, "std") || !strcmp(v->gpu, "qxl") || !strcmp(v->gpu, "virtio") ||
            !strcmp(v->gpu, "vmware") || !strcmp(v->gpu, "cirrus") || !strcmp(v->gpu, "none")) {
            ADD("-vga");
            ADD("%s", v->gpu);
        } else {
            ADD("-device");
            ADD("%s", v->gpu);
        }
    }

    if (v->args[0]) {
        char *toks[64];
        int nt;
        fmt_to(extra, sizeof extra, "%s", v->args);
        nt = split_args(extra, toks, 64);
        for (tok = 0, i = 0; i < nt; i++) {
            if (pi >= pooln - 3 || argc >= maxargv - 3) {   /* 参数被截断了，让用户知道 */
                char m[96];
                fmt_to(m, sizeof m, "附加参数太多，只用了前 %d 个", i);
                note_append(g_cpu_note, sizeof g_cpu_note, m);
                break;
            }
            ADD("%s", toks[i]);
        }
        (void)tok;
    }

    if (v->hda[0]) {
        if (!v->if_type[0]) { ADD("-hda"); ADD("%s", v->hda); }
        else if ((!strcmp(v->arch, "aarch64") && !strcmp(v->if_type, "ide")) || !strcmp(v->arch, "ppc")) {
            ADD("-drive"); ADD("media=disk,file=%s", qesc(v->hda));
        } else {
            ADD("-drive"); ADD("media=disk,if=%s,file=%s", v->if_type, qesc(v->hda));
        }
    }
    if (v->hda2[0]) {
        if (!v->if_type[0]) { ADD("-hdb"); ADD("%s", v->hda2); }
        else if ((!strcmp(v->arch, "aarch64") && !strcmp(v->if_type, "ide")) || !strcmp(v->arch, "ppc")) {
            ADD("-drive"); ADD("media=disk,file=%s", qesc(v->hda2));
        } else {
            ADD("-drive"); ADD("media=disk,if=%s,file=%s", v->if_type, qesc(v->hda2));
        }
    }

    if (v->cdrom[0]) {
        if (!strcmp(v->arch, "aarch64")) {
            ADD("-device"); ADD("nec-usb-xhci,id=usbopticaldiscreader0");
            ADD("-device"); ADD("usb-storage,bus=usbopticaldiscreader0.0,drive=cdromdrive0");
            ADD("-drive"); ADD("if=none,id=cdromdrive0,format=raw,media=cdrom,file=%s", qesc(v->cdrom));
        } else {
            ADD("-drive"); ADD("media=cdrom,file=%s", qesc(v->cdrom));
        }
    }
    if (v->cdrom2[0]) {
        const char *bus = v->cdrom[0] ? "usbopticaldiscreader1" : "usbopticaldiscreader0";
        if (!strcmp(v->arch, "aarch64")) {
            ADD("-device"); ADD("nec-usb-xhci,id=%s", bus);
            ADD("-device"); ADD("usb-storage,bus=%s.0,drive=cdromdrive1", bus);
            ADD("-drive"); ADD("if=none,id=cdromdrive1,format=raw,media=cdrom,file=%s", qesc(v->cdrom2));
        } else {
            ADD("-drive"); ADD("media=cdrom,file=%s", qesc(v->cdrom2));
        }
    }

    if (v->fda[0] && strcmp(v->arch, "aarch64")) { ADD("-fda"); ADD("%s", v->fda); }
    if (v->fdb[0] && strcmp(v->arch, "aarch64")) { ADD("-fdb"); ADD("%s", v->fdb); }

    if (v->shared && v->shared_path[0] && (v->share_mode == 1 || v->share_mnt[0])) {
        /* 自动：9p 给 Linux，FAT 给 Windows，两条一起挂；
           只读没法套在 FAT 上，所以只读时自动降成只挂 9p */
        int use9p = (v->share_mode == 0 || v->share_mode == 2);
        int usefat = (v->share_mode == 1 || (v->share_mode == 2 && !v->share_ro));
        if (use9p) {
            ADD("-virtfs"); ADD("local,path=%s,mount_tag=%s,security_model=none%s",
                                qesc(v->shared_path), v->share_tag[0] ? v->share_tag : "hostshare",
                                v->share_ro ? ",readonly=on" : "");
        }
        if (usefat) {
            ADD("-drive"); ADD("file=fat:rw:%s,format=raw", qesc(v->shared_path));
        }
    }

    /* 固件：CODE 与 VARS 必须成对，尺寸以 CODE 的 st_size 为准 */
    if (strcmp(v->firmware, "none")) {
        char code[PATHBUF], varsf[PATHBUF], tplc[PATHBUF], tplv[PATHBUF], why[256];
        code[0] = varsf[0] = tplc[0] = tplv[0] = '\0';
        if (v->bios_file[0]) {
            ADD("-bios"); ADD("%s", v->bios_file);
        } else if (!strcmp(v->arch, "ppc")) {
            ADD("-L"); ADD("pc-bios");
        } else if (!strcmp(v->arch, "aarch64") || !strcmp(v->firmware, "uefi")) {
            const char *fwarch = !strcmp(v->arch, "aarch64") ? "aarch64" : "x86_64";
            if (v->code_file[0]) {
                fmt_to(code, sizeof code, "%s", v->code_file);
            } else if (fw_find(fwarch, tplc, sizeof tplc, tplv, sizeof tplv, why, sizeof why)) {
                fmt_to(code, sizeof code, "%s", tplc);
            } else {
                /* 老布局（固件直接放在 firmware/ 里、没有配套 vars）：只挂 CODE，不猜 */
                fw_path(code, sizeof code, !strcmp(fwarch, "aarch64") ? "QEMU_EFI.img" : "RELEASEX64_OVMF.fd");
                if (!file_exists(code)) note_append(g_cpu_note, sizeof g_cpu_note, why);
            }
            if (v->vars_file[0]) fmt_to(varsf, sizeof varsf, "%s", v->vars_file);
            else vars_fd_path(v, varsf, sizeof varsf);

            if (file_exists(code)) {
                struct stat cst, vst;
                long long csz = 0, vsz = 0;
                csz = (stat(code, &cst) == 0) ? (long long)cst.st_size : 0;
                if (!fw_size_ok(csz)) {
                    char m[220];
                    fmt_to(m, sizeof m, "%s 尺寸 %lld KB 不属于 2M/4M/64M，可能不完整",
                             base_name(code), csz / 1024);
                    note_append(g_cpu_note, sizeof g_cpu_note, m);
                } else if (!file_exists(varsf)) {
                    int got = 0;
                    if (!v->vars_file[0] && tplv[0] && file_exists(tplv) &&
                        fw_vars_match(csz, (stat(tplv, &vst) == 0) ? (long long)vst.st_size : 0) &&
                        strcmp(tplv, varsf) != 0) {
                        /* 第一次用：拷一份同尺寸的系统模板，格式才是 OVMF 认的 */
                        FILE *in = fopen(tplv, "rb"), *ou = fopen(varsf, "wb");
                        if (in && ou) {
                            char buf[65536];
                            size_t rd;
                            got = 1;
                            while ((rd = fread(buf, 1, sizeof buf, in)) > 0)
                                if (fwrite(buf, 1, rd, ou) != rd) { got = 0; break; }
                        }
                        if (in) fclose(in);
                        if (ou && fclose(ou) != 0) got = 0;
                        if (!got) unlink(varsf);
                    }
                    if (!got) {
                        char ve[256];
                        if (!ensure_vars_fd(varsf, (long)csz, ve, sizeof ve)) varsf[0] = '\0';
                    }
                }
                if (varsf[0] && file_exists(varsf)) {
                    vsz = (stat(varsf, &vst) == 0) ? (long long)vst.st_size : 0;
                    if (!fw_vars_match(csz, vsz)) {
                        /* 尺寸不等长绝不静默截断，也不偷偷删：这会把启动项一起丢掉 */
                        char m[260];
                        fmt_to(m, sizeof m,
                                 "变量盘 %s 与固件尺寸不一致 [%lld KB / %lld KB]，已停用；请到控制菜单清空变量盘后重启",
                                 base_name(varsf), vsz / 1024, csz / 1024);
                        note_append(g_cpu_note, sizeof g_cpu_note, m);
                        varsf[0] = '\0';
                    }
                }
                ADD("-drive"); ADD("file=%s,format=raw,readonly=on,if=pflash", qesc(code));
                if (varsf[0] && file_exists(varsf)) {
                    ADD("-drive"); ADD("file=%s,format=raw,if=pflash", qesc(varsf));
                }
            }
        } else {
            fw_path(code, sizeof code, "bios.bin");
            if (file_exists(code)) { ADD("-bios"); ADD("%s", code); }
        }
    }

    {
        char sm[PATHBUF];
        suspend_path_for(v->name, sm, sizeof sm);
        if (file_exists(sm)) {
            char mp[PATHBUF];
            suspend_mem_path(v->name, mp, sizeof mp);
            if (suspend_is_migrate(v->name)) {
                if (file_exists(mp)) { ADD("-incoming"); ADD("file:%s", mp); }
                else unlink(sm);
            } else if (disk_has_suspend(v->hda)) { ADD("-loadvm"); ADD("suspend"); }
            else unlink(sm);        /* 标记过期，别让 qemu 带着 -loadvm 秒退 */
        }
    }

    if (v->overcommit) { ADD("-overcommit"); ADD("mem-lock=off"); }
    if (v->localtime) { ADD("-rtc"); ADD("base=localtime"); }

    if (v->mem_auto) {
        mem = host_avail_mb() - 100;
        if (mem < 256) mem = 256;
    }
    if (mem < 64) mem = 64;
    if (mem > host_avail_mb()) {           /* 配置被手改成超大值：别让 qemu 直接分配失败 */
        char m[96];
        fmt_to(m, sizeof m, "内存 %d MB 超过本机可用 %d MB，已降到 %d MB",
                 mem, host_avail_mb(), host_avail_mb() - 100 > 256 ? host_avail_mb() - 100 : 256);
        mem = host_avail_mb() - 100 > 256 ? host_avail_mb() - 100 : 256;
        note_append(g_cpu_note, sizeof g_cpu_note, m);
    }
    if (!strcmp(v->arch, "ppc") && mem > 2048) mem = 2048;
    ADD("-m");
    ADD("%d", mem);

    if (!strcmp(v->display, "vnc") || !strcmp(v->display, "spice")) {
        ADD("-device"); ADD("qemu-xhci");
        ADD("-device"); ADD("usb-kbd");
        ADD("-device"); ADD("usb-tablet");
        ADD("-k"); ADD("en-us");
    }

    if (v->audio[0] && strcmp(v->audio, "none")) {
        ADD("-device"); ADD("%s,audiodev=snd0", v->audio);
        ADD("-audiodev"); ADD("none,id=snd0");
    }

    if (!strcmp(v->display, "vnc")) {
        if (v->vnc_pass[0]) {
            ADD("-object"); ADD("secret,id=vncpass,data=%s", v->vnc_pass);
        }
        if (v->vnc_ext) {
            if (v->vnc_pass[0]) {
                ADD("-vnc"); ADD("%s:%d,password-secret=vncpass", v->vnc_addr, v->vnc_port - 5900);
            } else {
                ADD("-vnc"); ADD("%s:%d", v->vnc_addr, v->vnc_port - 5900);
            }
        } else {
            vnc_path_for(v->name, bufsock, sizeof bufsock);
            ADD("-vnc"); ADD("unix:%s,lossy=off", qesc(bufsock));
        }
        ADD("-monitor"); ADD("vc");
    } else if (!strcmp(v->display, "spice")) {
        ADD("-spice"); ADD("port=%d,disable-ticketing=on", v->spice_port);
    } else if (!strcmp(v->display, "sdl")) {
        ADD("-display"); ADD("sdl");
        ADD("-monitor"); ADD("vc");
    } else if (!strcmp(v->display, "gtk")) {
        ADD("-display"); ADD("gtk,gl=on");
        ADD("-monitor"); ADD("vc");
    } else {
        ADD("-display"); ADD("none");
    }

    if (serial_dev && *serial_dev) {
        char sp[PATHBUF], lp[PATHBUF];
        serial_sock_path(v->name, sp, sizeof sp);
        log_path_for(v, lp, sizeof lp);
        ADD("-chardev");
        ADD("socket,id=vser0,path=%s,server=on,wait=off,logfile=%s,logappend=on", qesc(sp), qesc(lp));
        ADD("-serial"); ADD("chardev:vser0");
    } else if (background) {
        char logp[PATHBUF];
        log_path_for(v, logp, sizeof logp);
        ADD("-serial"); ADD("file:%s", logp);
    } else {
        ADD("-serial"); ADD("stdio");
    }

    argv[argc] = NULL;
#undef ADD
    return argc;
}


/* 只接受：IPv4（四段 0-255）、IPv6（含冒号）、普通主机名；其余拒绝 */
int valid_addr(const char *s, char *why, int n) {
    const char *p;
    if (!s || !*s) { fmt_to(why, n, "地址不能为空（本机用 127.0.0.1）"); return 0; }
    if (strlen(s) > 31) { fmt_to(why, n, "地址太长"); return 0; }
    if (strchr(s, ':')) {                      /* IPv6 */
        for (p = s; *p; p++)
            if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') ||
                  (*p >= 'A' && *p <= 'F') || *p == ':' || *p == '.')) {
                fmt_to(why, n, "IPv6 只能有 0-9 a-f : ."); return 0;
            }
        if (strlen(s) < 3) { fmt_to(why, n, "IPv6 写法不完整"); return 0; }
        return 1;
    }
    {
        int allnum = 1, dots = 0, i;
        for (p = s; *p; p++) {
            if (*p == '.') { dots++; continue; }
            if (*p < '0' || *p > '9') { allnum = 0; break; }
        }
        if (allnum) {
            int a, b, c, d;
            char tail;
            if (dots != 3) { fmt_to(why, n, "IPv4 必须是四段，形如 127.0.0.1"); return 0; }
            a = b = c = d = 0; tail = 0;
            i = sscanf(s, "%d.%d.%d.%d%c", &a, &b, &c, &d, &tail);
            if (i != 4 || a < 0 || a > 255 || b < 0 || b > 255 ||
                c < 0 || c > 255 || d < 0 || d > 255) {
                fmt_to(why, n, "每段要在 0-255 之间"); return 0;
            }
            return 1;
        }
    }
    {                                          /* 主机名 */
        int len = 0;
        for (p = s; *p; p++, len++) {
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_')) {
                fmt_to(why, n, "只能包含字母、数字、. - _"); return 0;
            }
        }
        if (s[0] == '.' || s[0] == '-' || s[len - 1] == '.' || s[len - 1] == '-') {
            fmt_to(why, n, "主机名不能以 . 或 - 开头结尾"); return 0;
        }
    }
    return 1;
}

int path_is_dir(const char *p) {
    struct stat st;
    if (!p || !*p) return 0;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

int vm_validate(const VM *v, char *err, int errn) {
    char a[PATHBUF];
    if (!err || errn <= 0) { err = NULL; errn = 0; }   /* 只想问"合不合法"时不传缓冲区 */
    else err[0] = '\0';
    if (v->cores < 1 || v->threads < 1) { fmt_to(err, errn, "核心数/线程数必须 >= 1"); return EXIT_INVALID_PARAM; }
    /* 配置被手改坏时不至于悄悄用错二进制/错参数，先挡下来 */
    if (strcmp(v->arch, "x86_64") && strcmp(v->arch, "i386") &&
        strcmp(v->arch, "aarch64") && strcmp(v->arch, "ppc")) {
        fmt_to(err, errn, "不认识的架构：%s（只支持 x86_64 / i386 / aarch64 / ppc）", v->arch);
        return EXIT_INVALID_PARAM;
    }
    {
        const char *okdisp[] = { "none", "vnc", "spice" };
        int i, hit = 0;
        for (i = 0; i < 3; i++) if (!strcmp(v->display, okdisp[i])) hit = 1;
        if (!hit) { fmt_to(err, errn, "显示方式不认识：%s（none / vnc / spice）", v->display); return EXIT_INVALID_PARAM; }
    }
    {
        const char *okif[] = { "virtio", "ide", "scsi", "usb" };
        int i, hit = 0;
        for (i = 0; i < 4; i++) if (!strcmp(v->if_type, okif[i])) hit = 1;
        if (!hit) { fmt_to(err, errn, "磁盘接口不认识：%s（virtio / ide / scsi / usb）", v->if_type); return EXIT_INVALID_PARAM; }
    }
    {
        const char *p2;
        for (p2 = v->machine; *p2; p2++)
            if (!isalnum((unsigned char)*p2) && *p2 != '-' && *p2 != '_' && *p2 != '.') {
                fmt_to(err, errn, "主板型号里有不合法字符：%s", v->machine);
                return EXIT_INVALID_PARAM;
            }
        for (p2 = v->cpu; *p2; p2++)
            if (!isalnum((unsigned char)*p2) && *p2 != '-' && *p2 != '_' && *p2 != '.') {
                fmt_to(err, errn, "CPU 型号里有不合法字符：%s", v->cpu);
                return EXIT_INVALID_PARAM;
            }
    }
    if (v->mem < 64) { fmt_to(err, errn, "内存至少 64 MB"); return EXIT_INVALID_PARAM; }
    {
        char why[128];
        if (strcmp(v->display, "vnc") == 0 && !valid_addr(v->vnc_addr, why, sizeof why)) {
            fmt_to(err, errn, "VNC 地址不对：%s", why);
            return EXIT_INVALID_PARAM;
        }
    }
    if (!v->hda[0] && !v->hda2[0] && !v->cdrom[0] && !v->cdrom2[0]) {
        fmt_to(err, errn, "未配置磁盘与光盘，无法启动：请添加磁盘或挂载 ISO");
        return EXIT_INVALID_PARAM;
    }
    if (v->hda[0] && !file_exists(v->hda)) { fmt_to(err, errn, "磁盘不存在：%s", v->hda); return EXIT_FILE_MISS; }
    if (v->hda[0] && path_is_dir(v->hda)) { fmt_to(err, errn, "磁盘路径指向目录：%s", v->hda); return EXIT_FILE_CORRUPT; }
    if (v->hda2[0] && !file_exists(v->hda2)) { fmt_to(err, errn, "第二块磁盘不存在：%s", v->hda2); return EXIT_FILE_MISS; }
    if (v->hda2[0] && path_is_dir(v->hda2)) { fmt_to(err, errn, "第二块磁盘路径指向目录：%s", v->hda2); return EXIT_FILE_CORRUPT; }
    if (v->cdrom[0] && !file_exists(v->cdrom)) { fmt_to(err, errn, "ISO 不存在：%s", v->cdrom); return EXIT_FILE_MISS; }
    if (v->cdrom[0] && path_is_dir(v->cdrom)) { fmt_to(err, errn, "ISO 路径指向目录：%s", v->cdrom); return EXIT_FILE_CORRUPT; }
    if (v->cdrom2[0] && !file_exists(v->cdrom2)) { fmt_to(err, errn, "第二张 ISO 不存在：%s", v->cdrom2); return EXIT_FILE_MISS; }
    if (v->cdrom2[0] && path_is_dir(v->cdrom2)) { fmt_to(err, errn, "第二张 ISO 路径指向目录：%s", v->cdrom2); return EXIT_FILE_CORRUPT; }
    /* aarch64 的 virt 机器没有 BIOS：没有 UEFI 固件就是空转，画面黑、串口也没输出 */
    if (!strcmp(v->arch, "aarch64") && strcmp(v->firmware, "none")) {
        char why[256], vs[PATHBUF];
        int have = 0;
        if (v->code_file[0]) have = file_exists(v->code_file);
        else if (fw_find("aarch64", a, sizeof a, vs, sizeof vs, why, sizeof why)) have = 1;
        else { fw_path(a, sizeof a, "QEMU_EFI.img"); have = file_exists(a); }
        if (!have) {
            fmt_to(err, errn,
                     "aarch64 无 BIOS，必须加载 UEFI 固件才能启动\n"
                     "将 edk2-aarch64-code.fd 或 QEMU_EFI.img 放入 %s\n%s",
                     FW_DIR, os_install_hint(os_release_detect(), 1));
            return EXIT_MISS_DEPEND;
        }
    }
    if (v->shared && !v->shared_path[0]) {
        fmt_to(err, errn, "已启用共享，但未选择目录：按 s 进入配置选择目录，或关闭启用共享");
        return EXIT_INVALID_PARAM;
    }
    if (v->shared && v->shared_path[0]) {
        if (!path_is_dir(v->shared_path)) { fmt_to(err, errn, "共享文件夹不存在：%s", v->shared_path); return EXIT_FILE_MISS; }
        if (v->share_mode != 1 && !v->share_mnt[0]) {
            fmt_to(err, errn, "共享文件夹未填写挂载点，共享不会生效：按 s 进入配置填写，例如 /mnt/share");
            return EXIT_INVALID_PARAM;
        }
        if (v->share_mode != 1) {
            if (!v->share_tag[0]) { fmt_to(err, errn, "9p 共享需要挂载标签，不能为空"); return EXIT_INVALID_PARAM; }
            if (strpbrk(v->share_tag, " ,=\t")) { fmt_to(err, errn, "挂载标签不能包含空格、逗号或等号"); return EXIT_INVALID_PARAM; }
            if (v->share_mnt[0] != '/') { fmt_to(err, errn, "挂载点须为绝对路径，例如 /mnt/hostshare"); return EXIT_INVALID_PARAM; }
            if (strchr(v->shared_path, ',')) { fmt_to(err, errn, "9p 的目录路径不能包含逗号，请更换目录"); return EXIT_INVALID_PARAM; }
        }
    }
    if (!strcmp(v->arch, "x86_64") && !strcmp(v->firmware, "uefi")) {
        char why[256], vs[PATHBUF];
        if (!v->code_file[0] &&
            !fw_find("x86_64", a, sizeof a, vs, sizeof vs, why, sizeof why)) {
            fw_path(a, sizeof a, "RELEASEX64_OVMF.fd");        /* 老布局兜底 */
            if (!file_exists(a)) {
                fmt_to(err, errn,
                         "已选择 UEFI，但未找到可用的 OVMF 固件对：%s\n"
                         "请将 OVMF 的 CODE/VARS 放入 %s，或改回默认 BIOS\n%s",
                         why, FW_DIR, os_install_hint(os_release_detect(), 0));
                return EXIT_MISS_DEPEND;
            }
        }
    }
    if (v->bios_file[0] && !file_exists(v->bios_file)) {
        fmt_to(err, errn, "自定义 BIOS 不存在：%s", v->bios_file);
        return EXIT_FILE_MISS;
    }
    if (!strcmp(v->arch, "aarch64")) {
        char why[256], vs[PATHBUF];
        long long csz = 0;
        if (!v->code_file[0] &&
            !fw_find("aarch64", a, sizeof a, vs, sizeof vs, why, sizeof why)) {
            fw_path(a, sizeof a, "QEMU_EFI.img");             /* 老布局兜底 */
            if (!file_exists(a)) {
                fmt_to(err, errn, "缺少 ARM64 固件：%s\n%s", why,
                         os_install_hint(os_release_detect(), 1));
                return EXIT_MISS_DEPEND;
            }
        }
        {
            struct stat fst;
            csz = (stat(a, &fst) == 0) ? (long long)fst.st_size : 0;
        }
        /* 尺寸只认 2M / 4M / 64M 三档：空文件、半截下载都会停 UEFI Shell */
        if (!fw_size_ok(csz)) {
            fmt_to(err, errn,
                     "ARM64 固件大小不对（%lld KB，应为 2M / 4M / 64M 之一）：%s",
                     csz / 1024, base_name(a));
            return EXIT_FILE_CORRUPT;
        }
    }
    if (!strcmp(v->display, "vnc") && v->vnc_ext &&
        (v->vnc_port < 5900 || v->vnc_port > 5999)) {
        fmt_to(err, errn, "VNC 端口应在 5900-5999"); return EXIT_INVALID_PARAM;
    }
    if (v->ssh_port && (v->ssh_port < 1024 || v->ssh_port > 65535)) {
        fmt_to(err, errn, "SSH 转发端口应在 1024-65535"); return EXIT_INVALID_PARAM;
    }
    /* 主板/加速器按探测结果提前判死，而不是等 qemu 自己退出再猜日志 */
    {
        char qp[PATHBUF], perr[320];
        fmt_to(qp, sizeof qp, "%s", qemu_probe_path(v));
        if (qp[0]) {
            if (!probe_qemu_machine(qp, v->machine, perr, sizeof perr)) {
                fmt_to(err, errn, "%s", perr);
                return EXIT_MISS_DEPEND;
            }
            if (!probe_accel_ok(qp, perr, sizeof perr)) {
                fmt_to(err, errn, "%s", perr);
                return EXIT_MISS_DEPEND;
            }
        }
    }
    /* 变量盘尺寸跟固件对不上就当场说清楚：静默跳过会变成"启动项全丢了"这种难题 */
    if (strcmp(v->firmware, "none") && !v->bios_file[0] &&
        (!strcmp(v->arch, "aarch64") || !strcmp(v->arch, "x86_64"))) {
        char code[PATHBUF], varsf[PATHBUF], tplv[PATHBUF], why[256];
        const char *fwarch = !strcmp(v->arch, "aarch64") ? "aarch64" : "x86_64";
        long long csz = 0, vsz = 0;
        struct stat st;

        code[0] = tplv[0] = '\0';
        if (v->code_file[0]) fmt_to(code, sizeof code, "%s", v->code_file);
        else if (!v->bios_file[0] && strcmp(v->firmware, "default")) {
            if (!fw_find(fwarch, code, sizeof code, tplv, sizeof tplv, why, sizeof why)) code[0] = '\0';
        }
        if (v->vars_file[0]) fmt_to(varsf, sizeof varsf, "%s", v->vars_file);
        else vars_fd_path(v, varsf, sizeof varsf);
        if (code[0] && file_exists(code) && file_exists(varsf)) {
            csz = (stat(code, &st) == 0) ? (long long)st.st_size : 0;
            vsz = (stat(varsf, &st) == 0) ? (long long)st.st_size : 0;
            if (csz > 0 && vsz > 0 && csz != vsz) {
                fmt_to(err, errn,
                         "变量盘尺寸不符：变量盘 %lld KB，固件 %lld KB；请到控制菜单清空变量盘 [将丢失启动项]",
                         vsz / 1024, csz / 1024);
                return EXIT_FILE_CORRUPT;
            }
        }
    }
    return EXIT_OK;
}
/* ------------------------------------------------------------------
 * QMP
 * ------------------------------------------------------------------ */
int qmp_connect(const char *name, char *err, int errn) {
    int fd, n;
    struct sockaddr_un addr;
    char sock[PATHBUF], buf[4096];
    qmp_path_for(name, sock, sizeof sock);
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    fmt_to(addr.sun_path, sizeof addr.sun_path, "%s", sock);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { fmt_to(err, errn, "socket 创建失败"); return -1; }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        fmt_to(err, errn, "无法连接 QMP [虚拟机可能未启动]");
        close(fd);
        return -1;
    }
    n = (int)read(fd, buf, sizeof buf - 1);
    if (n <= 0) { fmt_to(err, errn, "QMP 无响应"); close(fd); return -1; }
    buf[n] = '\0';
    if (!strstr(buf, "\"QMP\"")) { fmt_to(err, errn, "QMP 握手失败"); close(fd); return -1; }
    if (write(fd, "{\"execute\":\"qmp_capabilities\"}\n", 31) < 0) {
        fmt_to(err, errn, "QMP 写入失败"); close(fd); return -1;
    }
    n = (int)read(fd, buf, sizeof buf - 1);
    if (n <= 0 || !strstr(buf, "\"return\"")) {
        fmt_to(err, errn, "QMP 未进入命令模式"); close(fd); return -1;
    }
    return fd;
}

int qmp_exec(const char *name, const char *json, char *reply, int rn,
                    char *err, int errn) {
    int fd, n, total = 0;
    fd = qmp_connect(name, err, errn);
    if (fd < 0) return -1;
    if (write(fd, json, strlen(json)) < 0 || write(fd, "\n", 1) < 0) {
        fmt_to(err, errn, "QMP 写入失败");
        close(fd);
        return -1;
    }
    while (total < rn - 1) {
        n = (int)read(fd, reply + total, rn - 1 - total);
        if (n <= 0) break;
        total += n;
        reply[total] = '\0';
        if (strstr(reply, "\"return\"") || strstr(reply, "\"error\"")) break;
    }
    close(fd);
    if (total <= 0) { fmt_to(err, errn, "QMP 无回应"); return -1; }
    if (strstr(reply, "\"error\"")) { fmt_to(err, errn, "QMP 报错：%s", reply); return -1; }
    return 0;
}


/* HMP 命令走 QMP 的 human-monitor-command：这就是 qemu 自己的监视器。
   返回的是一段被 JSON 转义过的字符串，这里顺手解回来给界面用。 */
static void json_unquote(const char *p, char *out, int on) {
    int o = 0;
    if (p) { while (*p == ' ' || *p == '\t') p++; }
    if (!p || *p != '"') { if (on > 0) out[0] = '\0'; return; }
    p++;
    while (*p && *p != '"' && o < on - 1) {
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
            case 'n': out[o++] = '\n'; break;
            case 't': out[o++] = '\t'; break;
            case 'r': break;
            default:  out[o++] = *p;   break;
            }
            p++;
        } else out[o++] = *p++;
    }
    out[o] = '\0';
}

int qmp_hmp(const char *name, const char *cmd, char *out, int on,
            char *err, int en) {
    char *json, *reply, *r;
    size_t i, need = strlen(cmd) * 2 + 160;
    int rc;

    if (on > 0) out[0] = '\0';
    json = malloc(need);
    reply = malloc(65536);
    if (!json || !reply) { free(json); free(reply); fmt_to(err, en, "内存不足"); return -1; }
    fmt_to(json, (int)need, "{\"execute\":\"human-monitor-command\",\"arguments\":{\"command-line\":\"");
    for (i = 0; cmd[i] && strlen(json) < need - 8; i++) {
        char c = cmd[i];
        if (c == '"' || c == '\\') { size_t l = strlen(json); json[l] = '\\'; json[l + 1] = c; json[l + 2] = '\0'; }
        else if (c == '\n') { strcat(json, "\\n"); }
        else { size_t l = strlen(json); json[l] = c; json[l + 1] = '\0'; }
    }
    strcat(json, "\"}}");
    rc = qmp_exec(name, json, reply, 65536, err, en);
    free(json);
    if (rc != 0) { free(reply); return -1; }
    r = strstr(reply, "\"return\"");
    json_unquote(r ? strchr(r, ':') + 1 : NULL, out, on);
    free(reply);
    return 0;
}

/* ------------------------------------------------------------------
 * qemu-img / 启动
 * ------------------------------------------------------------------ */
int run_cmd(char *const argv[], char *out, int outn) {
    int pipefd[2], status = 0, total = 0;
    pid_t pid;
    ssize_t n;
    if (out && outn > 0) out[0] = '\0';
    if (pipe(pipefd) != 0) return -1;
    pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    while (out && outn > 0 && total < outn - 1 &&
           (n = read(pipefd[0], out + total, outn - 1 - total)) > 0) {
        total += (int)n;
        out[total] = '\0';
    }
    close(pipefd[0]);
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void qemu_err_line(const char *name, char *out, int n);
void qemu_err_brief(const char *name, char *out, int n);

/* 这个 qcow2 里到底有没有名为 suspend 的内部快照。
   光看 <name>.suspend 标记文件是不够的：快照可能早被删掉、或者上次保存失败
   只留下了标记，这时还硬加 -loadvm，qemu 会立刻退出（“启动后立刻退出了”）。 */
int disk_has_suspend(const char *hda) {
    char out[4096];
    char *a[] = { "qemu-img", "snapshot", "-l", (char *)hda, NULL };
    if (!hda || !hda[0]) return 0;
    out[0] = '\0';
    if (run_cmd(a, out, sizeof out) != 0) return 0;
    return strstr(out, "suspend") != NULL;
}
/* 共享目录挂进客户机后要执行的命令，直接给用户看 */
void vm_share_hint(const VM *v, char *out, int n) {
    if (out) out[0] = '\0';
    if (!v || !out || !v->shared || !v->shared_path[0]) return;
    if (!v->share_mnt[0]) {
        fmt_to(out, n, "已设置共享目录但挂载点为空，共享未生效");
        return;
    }
    if (v->share_mode == 1) {
        fmt_to(out, n, "共享目录以 FAT 方式挂载，Windows 客户机将新增一个磁盘");
        return;
    }
    {
        const char *tag = v->share_tag[0] ? v->share_tag : "hostshare";
        int ln = 0;
        out[0] = '\0';
        /* x86 客户机才可能出现 Windows，ARM 直接给 Linux 一条，别两种都堆上 */
        if (!strncmp(v->arch, "x86", 3)) {
            if (v->share_ro)
                fmt_to(out, n, "Windows 客户机：只读模式下不挂 FAT 盘，仅 9p 可用\n");
            else
                fmt_to(out, n, "Windows 客户机：新增一个盘符，可在资源管理器中直接打开\n");
            ln = (int)strlen(out);
        }
        if (ln < n - 1)
            fmt_to(out + ln, n - ln,
                     "Linux 客户机　9p 标签 %s\n挂载：sudo mkdir -p %s && sudo mount -t 9p -o trans=virtio%s %s %s",
                     tag, v->share_mnt, v->share_ro ? ",ro" : "", tag, v->share_mnt);
    }
}

int vm_start_background(VM *v, char *err, int errn) {
    char *argv[MAXARGV];
    char pool[MAXARGV][PATHBUF];
    char logp[PATHBUF], qlogp[PATHBUF], sock[PATHBUF], pidp[PATHBUF], sm[PATHBUF];
    pid_t mid, pid = -1;
    int fd, pfd[2], attempt, had_suspend = 0, launched = 0;

    vm_fix_ports(v);
    { char pp[PATHBUF]; paused_path_for(v->name, pp, sizeof pp); unlink(pp); }
    suspend_path_for(v->name, sm, sizeof sm);
    if (file_exists(sm) && !disk_has_suspend(v->hda)) unlink(sm);   /* 过期标记 */
    vm_build_argv(v, argv, MAXARGV, pool, MAXARGV, 1, "auto");
    /* 自动挂载：把 fstab 行落到运行目录，客户机拷一次就永久生效 */
    if (v->shared && v->shared_path[0] && v->share_mnt[0] && v->share_mode != 1 && v->share_auto) {
        char d[PATHBUF], fp[PATHBUF], line[PATHBUF];
        FILE *fb;
        runtime_dir_for(v->name, d, sizeof d);
        fmt_to(fp, sizeof fp, "%s/fstab-%s.txt", d, v->name);
        fb = fopen(fp, "w");
        if (fb) {
            fprintf(fb, "# 共享文件夹 %s\n", v->shared_path);
            fmt_to(line, sizeof line, "%s %s 9p trans=virtio,version=9p2000.L%s,_netdev 0 0\n",
                     v->share_tag, v->share_mnt, v->share_ro ? ",ro" : "");
            fputs(line, fb);
            fclose(fb);
        }
    }
    log_path_for(v, logp, sizeof logp);
    {
        char d[PATHBUF];
        runtime_dir_for(v->name, d, sizeof d);
        fmt_to(qlogp, sizeof qlogp, "%s/%s.qemu.log", d, v->name);
    }
    qmp_path_for(v->name, sock, sizeof sock);
    {
        int i;
        for (i = 0; argv[i]; i++) if (!strcmp(argv[i], "-loadvm")) had_suspend = 1;
    }

    for (attempt = 0; attempt < 2; attempt++) {
        char got[32], eline[512];
        eline[0] = '\0';
        pfd[0] = pfd[1] = -1;
        unlink(sock);
        if (pipe(pfd) != 0) { fmt_to(err, errn, "pipe 失败"); return -1; }

        /* 双 fork：qemu 交给 init 收养，vvm 不留僵尸 */
        mid = fork();
        if (mid == 0) {
            pid_t g;
            close(pfd[0]);
            g = fork();
            if (g == 0) {
                int devnull, logfd;
                setsid();
                close(pfd[1]);
                devnull = open("/dev/null", O_RDONLY);
                dup2(devnull, STDIN_FILENO);
                close(devnull);
                /* stdout 走 *.qemu.log，串口日志那个 *.log 留给 chardev 追加，
                   两份往同一个文件里写会把日志搅烂，还会被 O_TRUNC 清掉旧内容 */
                logfd = open(qlogp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (logfd >= 0) { dup2(logfd, STDOUT_FILENO); dup2(logfd, STDERR_FILENO); close(logfd); }
                execvp(argv[0], argv);
                _exit(127);
            }
            {
                char b[32];
                int n = snprintf(b, sizeof b, "%d", (int)g);
                if (write(pfd[1], b, n) < 0) { }
                close(pfd[1]);
            }
            _exit(0);
        }
        if (mid < 0) { fmt_to(err, errn, "fork 失败"); close(pfd[0]); close(pfd[1]); return -1; }

        close(pfd[1]);
        got[0] = '\0';
        pid = -1;
        if (read(pfd[0], got, sizeof got - 1) > 0) pid = atoi(got);
        close(pfd[0]);
        waitpid(mid, NULL, 0);   /* 收掉中间的壳 */

        if (pid <= 0) {
            if (attempt == 0 && had_suspend) {
                /* 挂起存档还在，但设备图（比如新加的 UEFI 变量盘）和存档里的
                   设备对不上，qemu 会直接拒绝加载。别让用户卡在“启动失败”里：
                   丢掉过期存档，按正常启动再来一次。 */
                unlink(sm);
                had_suspend = 0;
                vm_build_argv(v, argv, MAXARGV, pool, MAXARGV, 1, "auto");
                fmt_to(err, errn, "挂起存档与当前设备不匹配，已跳过挂起并重新启动");
                continue;
            }
            fmt_to(err, errn, "启动失败");
            return -1;
        }

        /* qemu 因为参数/端口/存档问题秒退的话，立刻把原因带回去；
           但库存盘/慢存储上 qemu 初始化要一两秒，150ms 就判死会把
           正在启动的 qemu 当失败，重试时反被它自己占住磁盘 */
        {
            int w;
            for (w = 0; w < 20; w++) {
                struct timespec ts = { 0, 100000000L };
                if (pid_alive(pid)) break;
                nanosleep(&ts, NULL);
            }
        }
        if (pid_alive(pid)) { launched = 1; break; }
        qemu_err_brief(v->name, eline, sizeof eline);
        if (attempt == 0 && had_suspend) {
            unlink(sm);
            had_suspend = 0;
            vm_build_argv(v, argv, MAXARGV, pool, MAXARGV, 1, "auto");
            continue;
        }
        fmt_to(err, errn, "%s", eline[0] ? eline : "QEMU 启动后立即退出");
        return -1;
    }
    if (!launched) { fmt_to(err, errn, "启动失败"); return -1; }

    unlink(sm);
    pid_path_for(v->name, pidp, sizeof pidp);
    fd = open(pidp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        char buf[32];
        fmt_to(buf, sizeof buf, "%d\n", (int)pid);
        if (write(fd, buf, strlen(buf)) < 0) { }
        close(fd);
    }
    return (int)pid;
}

/* 扫 /proc 找 cmdline 里带着这块磁盘的 qemu 进程：
   同一块 qcow2 被两个 qemu 同时写，镜像基本就废了，启动前必须先挡一道 */
/* 一个 argv 是否指向这块磁盘镜像。
   真实命令行里 -drive 的参数可能是 file=... 开头，也可能是
   media=disk,if=virtio,file=... 这种把 file= 埋在中间的写法，
   两种都要认，否则放行后 qemu 自己报 "Failed to get write lock" */
static int arg_hits_path(const char *arg, const char *hda) {
    const char *cand[3];
    int nc = 0, i;
    size_t hl = strlen(hda);
    if (!arg || !*arg) return 0;
    if (strncmp(arg, "file=", 5) == 0) cand[nc++] = arg + 5;
    else {
        const char *ff = strstr(arg, "file=");
        if (ff) cand[nc++] = ff + 5;
    }
    if (arg[0] == '/') cand[nc++] = arg;      /* -hda /path 这种旧写法 */
    for (i = 0; i < nc; i++) {
        const char *vp = cand[i];
        if (strncmp(vp, hda, hl) == 0 && (vp[hl] == '\0' || vp[hl] == ',')) return 1;
        {
            /* qemu 里逗号要写成 ",,"，比较时把路径也按同样规则展开 */
            char enc[PATHBUF * 2];
            size_t x, w = 0;
            for (x = 0; hda[x] && w < sizeof enc - 3; x++) {
                enc[w++] = hda[x];
                if (hda[x] == ',') enc[w++] = ',';
            }
            enc[w] = '\0';
            if (strncmp(vp, enc, w) == 0 && (vp[w] == '\0' || vp[w] == ',')) return 1;
        }
        if (!strchr(vp, ',')) {
            /* 软链接、/storage 与 /mnt/media_rw 这类别名：按真实路径再比一次 */
            char tmp[PATHBUF];
            size_t x;
            char *r1, *r2;
            for (x = 0; vp[x] && x < sizeof tmp - 1; x++) tmp[x] = vp[x];
            tmp[x] = '\0';
            r1 = realpath(hda, NULL);
            r2 = realpath(tmp, NULL);
            if (r1 && r2 && strcmp(r1, r2) == 0) { free(r1); free(r2); return 1; }
            free(r1);
            free(r2);
        }
    }
    return 0;
}

int find_qemu_on_disk(const char *hda, int skip_pid, int *pid_out) {
    DIR *d;
    struct dirent *e;
    char p[PATHBUF], buf[4096];
    int found = 0;
    if (!hda || !hda[0]) return 0;
    d = opendir("/proc");
    if (!d) return 0;
    while (!found && (e = readdir(d)) != NULL) {
        int pid = atoi(e->d_name);
        FILE *f;
        size_t n, k, a;
        char *args[96], *slash;
        int nargs = 0;
        if (pid <= 0 || pid == skip_pid || pid == (int)getpid() || pid == (int)getppid()) continue;
        fmt_to(p, sizeof p, "/proc/%d/cmdline", pid);
        f = fopen(p, "r");
        if (!f) continue;
        n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        if (n == 0) continue;
        buf[n] = '\0';
        a = 0;
        while (a < n && nargs < 96) {
            args[nargs++] = buf + a;
            a += strlen(buf + a) + 1;
            if (buf[a - 1] == '\0' && a >= n) break;
        }
        if (nargs < 2) continue;
        slash = strrchr(args[0], '/');
        if (!strstr(slash ? slash + 1 : args[0], "qemu-system") &&
            !strstr(slash ? slash + 1 : args[0], "qemu-kvm")) continue;
        for (k = 1; k < (size_t)nargs; k++) {
            if (arg_hits_path(args[k], hda)) { *pid_out = pid; found = 1; break; }
        }
    }
    closedir(d);
    return found;
}

/* 把正在用这块盘的进程认领回来：写 pid 文件，返回 pid，0 表示没有 */
int vm_adopt_pid(const char *name, const char *hda) {
    char pp[PATHBUF];
    int pid = 0;
    FILE *f;
    if (!name || !name[0] || !hda || !hda[0]) return 0;
    if (!find_qemu_on_disk(hda, 0, &pid) || pid <= 0) return 0;
    if (!proc_really_alive(pid)) return 0;
    pid_path_for(name, pp, sizeof pp);
    f = fopen(pp, "w");
    if (f) { fprintf(f, "%d\n", pid); fclose(f); }
    return pid;
}

/* 进程是不是真的还活着（僵尸/已退出都不算） */
int proc_really_alive(int pid) {
    char p[PATHBUF], buf[512];
    FILE *f;
    fmt_to(p, sizeof p, "/proc/%d/stat", pid);
    f = fopen(p, "r");
    if (!f) return 0;
    if (fread(buf, 1, sizeof buf - 1, f) <= 0) { fclose(f); return 0; }
    fclose(f);
    buf[sizeof buf - 1] = '\0';
    {   /* stat: pid (comm) state ... */
        char *rp = strrchr(buf, ')');
        if (!rp || !rp[1]) return 0;
        if (rp[2] == 'Z' || rp[2] == 'X' || rp[2] == 'x') return 0;
    }
    return 1;
}

/* 把 /proc/<pid>/cmdline 拼成一行，确认框里给人看清楚是谁占着 */
void proc_cmdline(int pid, char *out, int n) {
    char p[PATHBUF], buf[1024];
    FILE *f;
    size_t rd, i;
    int len = 0;
    out[0] = '\0';
    fmt_to(p, sizeof p, "/proc/%d/cmdline", pid);
    f = fopen(p, "r");
    if (!f) return;
    rd = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[rd] = '\0';
    for (i = 0; i < rd && len < n - 2; i++) {
        char c = buf[i];
        out[len++] = (c == '\0') ? ' ' : c;
    }
    while (len > 0 && out[len - 1] == ' ') len--;
    out[len] = '\0';
}

/* 返回 0 = 可以继续启动，1 = 别启动了 */
int disk_conflict_guard(const VM *v) {
    int pid = 0, tries, alive = 0;
    if (!v->hda[0]) return 0;
    /* 刚 kill 完 / 刚退出还没被回收的进程，可能还挂在 /proc 里一会儿。
       先连看 1 秒，等它真消失，别一上来就弹“被占用”。 */
    for (tries = 0; tries < 5; tries++) {
        pid = 0;
        if (!find_qemu_on_disk(v->hda, read_pid(v->name), &pid)) return 0;
        if (!proc_really_alive(pid)) pid = 0;
        if (!pid) {   /* 已经没了或者只是残留：把旧 pid 文件清掉，直接开 */
            char pp[PATHBUF];
            pid_path_for(v->name, pp, sizeof pp);
            unlink(pp);
            return 0;
        }
        alive = pid;
        {
            struct timespec ts = { 0, 200000000L };
            nanosleep(&ts, NULL);          /* 给它一点时间自己退干净 */
        }
    }
    if (!alive) return 0;
    {
        int fp = read_pid(v->name);
        if (fp > 0 && fp == alive) {   /* 占着的是这台虚拟机自己：别杀，提示一句 */
            char m[160];
            fmt_to(m, sizeof m, "虚拟机已经在运行 [PID %d]，主页按 b 打开控制台，或先正常关机", alive);
            status_set(2, m);
            return 1;
        }
    }
    {
        /* pid 文件丢了或被清掉，但占着磁盘的确实是这台机器：
           命令行里带着它自己的 QMP socket 名。认领回来，别误报成“别人占用”。 */
        char cmd[1024], sk[PATHBUF];
        proc_cmdline(alive, cmd, sizeof cmd);
        qmp_path_for(v->name, sk, sizeof sk);
        if (sk[0] && strstr(cmd, sk)) {
            char pp[PATHBUF], m[192];
            FILE *f2;
            pid_path_for(v->name, pp, sizeof pp);
            f2 = fopen(pp, "w");
            if (f2) { fprintf(f2, "%d\n", alive); fclose(f2); }
            fmt_to(m, sizeof m, "虚拟机已在此前启动 [PID %d]，可直接打开控制台", alive);
            status_set(2, m);
            return 1;
        }
    }
    {
        /* 盘被占着就说明这台虚拟机在跑：不管 pid 文件有没有丢，直接认领，
           不再弹“是否终止”，杀掉正在运行的客户机没有意义 */
        char pp[PATHBUF], m[200];
        FILE *f2;
        pid_path_for(v->name, pp, sizeof pp);
        f2 = fopen(pp, "w");
        if (f2) { fprintf(f2, "%d\n", alive); fclose(f2); }
        fmt_to(m, sizeof m, "该镜像已在运行 [PID %d]，已接管此进程\n连不上控制台时按 m 强制断电后再启动", alive);
        status_set(2, m);
        return 1;
    }
    status_set(0, "已接管占着磁盘的进程");
    return 0;
}

/* 读 qemu 自己报错的那份日志最后一行 */
void qemu_err_line(const char *name, char *out, int n) {
    char p[PATHBUF], buf[4096], last[512];
    FILE *f;
    long sz;
    size_t len;
    char *line, *nl;

    out[0] = '\0';
    last[0] = '\0';
    { char d[PATHBUF]; runtime_dir_for(name, d, sizeof d); fmt_to(p, sizeof p, "%s/%s.qemu.log", d, name); }
    f = fopen(p, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    if (sz > (long)sizeof(buf) - 1) {
        fseek(f, sz - (long)sizeof(buf) + 1, SEEK_SET);
        /* 从文件中间切进来会切在半个汉字上，先跳到下一行开头 */
        {
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') { }
        }
    } else fseek(f, 0, SEEK_SET);
    len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[len] = '\0';

    for (line = buf; line && *line; line = nl ? nl + 1 : NULL) {
        size_t l;
        nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        if (*line == '\r') line++;
        l = strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = '\0';
        if (l) fmt_to(last, sizeof last, "%s", line);
    }
    fmt_to(out, n, "%s", last);
}

/* qemu 的报错行一般是 "qemu-system-x86_64: 真正的错在冒号后面"，
   这里统一剥一层，省得每个调用点各写一遍还各写歪一遍 */
void qemu_err_brief(const char *name, char *out, int n) {
    char line[512];

    qemu_err_line(name, line, sizeof line);
    out[0] = '\0';
    if (!line[0]) return;
    {
        const char *c = strstr(line, ": ");
        fmt_to(out, n, "%s", (c && c - line < 80) ? c + 2 : line);
    }
}
void serial_sock_path(const char *name, char *out, int n) {
    char d[PATHBUF], sn[PATHBUF];
    sock_dir_for(name, "cqemukit-", d, sizeof d);
    sock_name(name, sn, sizeof sn);
    fmt_to(out, n, "%s/cqemukit-%s.sock", d, sn);
}

int sock_connect_retry(const char *path, int ms, pid_t watch) {
    int waited = 0;
    while (1) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un sa;
        if (fd < 0) return -1;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        fmt_to(sa.sun_path, sizeof sa.sun_path, "%s", path);
        if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) return fd;
        close(fd);
        if (watch > 0 && !pid_alive(watch)) return -1;   /* qemu 已经死了就别傻等 */
        if (waited >= ms) return -1;
        usleep(20000);
        waited += 20;
    }
}

/* 这台 VM 到底有没有在跑：先看 pid 文件，pid 文件丢了/过期就按磁盘扫一遍，
   找到真正的 qemu 再把 pid 文件补回去。以前只信 pid 文件，所以残留 qemu
   运行中却显示“未启动”，按 b 会再去起一个，然后撞上镜像锁进不了控制台。 */
int vm_live_pid(VM *v) {
    int pid = read_pid(v->name), found = 0;
    char pp[PATHBUF];
    if (pid > 0 && pid_alive(pid)) return pid;
    if (v->hda[0] && find_qemu_on_disk(v->hda, 0, &found) && found > 0) {
        pid_path_for(v->name, pp, sizeof pp);
        { FILE *f = fopen(pp, "w"); if (f) { fprintf(f, "%d\n", found); fclose(f); } }
        return found;
    }
    return 0;
}
int wait_pid_gone(pid_t pid, int seconds) {
    int i;
    for (i = 0; i < seconds * 10; i++) {
        if (!pid_alive(pid)) return 1;
        {
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
    }
    return pid_alive(pid) ? 0 : 1;
}

void vm_forget_pid(const char *name) {
    { char pp[PATHBUF]; paused_path_for(name, pp, sizeof pp); unlink(pp); }
    char pidp[PATHBUF];
    pid_path_for(name, pidp, sizeof pidp);
    unlink(pidp);
}

/* 正常关机：ACPI 只是“按一下电源键”，客机没 acpid 就没人理 */
void vm_poweroff(void) {
    char reply[2048], err[256];
    int pid = read_pid(vm.name);
    if (!vm_running(vm.name)) { ui_msg("未启动"); return; }

    if (qmp_exec(vm.name, "{\"execute\":\"query-status\"}", reply, sizeof reply, err, sizeof err) == 0 &&
        strstr(reply, "\"paused\"")) {
        if (qmp_exec(vm.name, "{\"execute\":\"cont\"}", reply, sizeof reply, err, sizeof err) == 0)
            ui_msg("该虚拟机处于暂停状态，已恢复运行后发送关机");
    }

    if (qmp_exec(vm.name, "{\"execute\":\"system_powerdown\"}", reply, sizeof reply, err, sizeof err) != 0) {
        ui_msg("%s", err);
        return;
    }
    status_set(0, "已发送 ACPI 关机请求，等待客户机退出…");
    if (wait_pid_gone(pid, 12)) {
        vm_forget_pid(vm.name);
        ui_note("已关机\n客户机已退出，磁盘锁已释放");
        return;
    }
    if (ui_confirm("ACPI 关机 12 秒无响应（客户机可能未安装 acpid）。是否强制停止？")) {
        qmp_exec(vm.name, "{\"execute\":\"quit\"}", reply, sizeof reply, err, sizeof err);
        if (!wait_pid_gone(pid, 6)) kill(pid, SIGKILL);
        if (wait_pid_gone(pid, 3)) {
            vm_forget_pid(vm.name);
            ui_msg("已强制停止");
        } else ui_msg("进程 %d 无法停止，请执行 kill -9 %d", pid, pid);
    } else {
        ui_msg("关机请求已发出，客户机未退出；如需停止请使用强制断电");
    }
}

/* 强制停止：先 QMP quit，不行 SIGTERM，再不行 SIGKILL */
void vm_force_stop(void) {
    char reply[2048], err[256], sp[PATHBUF];
    int pid = read_pid(vm.name), i;
    if (!vm_running(vm.name)) { vm_forget_pid(vm.name); ui_note("虚拟机未启动\n没有可断电的进程"); return; }
    if (qmp_exec(vm.name, "{\"execute\":\"quit\"}", reply, sizeof reply, err, sizeof err) != 0 && pid > 0)
        kill(pid, SIGTERM);                        /* 连不上 QMP 才动刀 */
    if (pid > 0 && !wait_pid_gone(pid, 6)) kill(pid, SIGKILL);
    for (i = 0; pid <= 0 && i < 60 && vm_running(vm.name); i++) {   /* pid 文件丢了就盯 socket */
        struct timespec ts = { 0, 100000000L };
        nanosleep(&ts, NULL);
    }
    if (!vm_running(vm.name)) {
        vm_forget_pid(vm.name);
        ui_note("已强制停止\nQEMU 进程已退出，磁盘锁已释放");
    } else {
        qmp_path_for(vm.name, sp, sizeof sp);      /* 停不掉至少把假标记清掉，别一直锁着 */
        unlink(sp);
        vm_forget_pid(vm.name);
        ui_note("进程未退出，已清除 pid 与 socket 标记\n可用 [强制断电] 再试一次，或检查系统权限");
    }
}
int disk_is_qcow2(const char *p) {
    FILE *f;
    unsigned char m[4];
    int ok = 0;
    if (!p || !p[0]) return 0;
    f = fopen(p, "rb");
    if (!f) return 0;
    if (fread(m, 1, 4, f) == 4)
        ok = (m[0] == 'Q' && m[1] == 'F' && m[2] == 'I' && m[3] == 0xfb);
    fclose(f);
    return ok;
}
int suspend_mem_mb(void) {
    int mem = vm.mem_auto ? host_avail_mb() - 100 : vm.mem;
    if (mem < 64) mem = 64;
    if (mem > host_avail_mb()) mem = host_avail_mb() - 100 > 256 ? host_avail_mb() - 100 : 256;
    if (!strcmp(vm.arch, "ppc") && mem > 2048) mem = 2048;
    return mem;
}

/* 挂起走 QEMU 内部快照（savevm），而 pflash 设备不能进内部快照：
   UEFI 的可写变量盘就是 pflash，所以这类虚拟机挂起必然失败，提前拦下 */
int vm_suspend_supported(const VM *v, char *why, int n) {
    (void)v;
    (void)why;
    (void)n;
    return 1;      /* UEFI 走迁移方式写独立内存文件，不再受 pflash 限制 */
}

/* 这台虚拟机是不是用 pflash 装 UEFI 固件（内部快照做不了，只能用迁移） */
static int vm_uses_pflash(const VM *v) {
    if (!v) return 0;
    if (!strcmp(v->firmware, "uefi")) return 1;
    if (strcmp(v->firmware, "none") != 0 && !strcmp(v->arch, "aarch64")) return 1;
    return 0;
}

/* UEFI 挂起：QMP 迁移把内存与设备状态写到独立文件，再让 qemu 退出。
   恢复时用 -incoming 读回来。pflash 的内容走内存块迁移，不再受 savevm 限制 */
static void vm_suspend_migrate(void) {
    char mem[PATHBUF], uri[PATHBUF + 16], json[PATHBUF + 256];
    char rep[8192], err[256], sm[PATHBUF], msg[256];
    int waited = 0, done = 0, pid = read_pid(vm.name);
    FILE *f;

    suspend_mem_path(vm.name, mem, sizeof mem);
    suspend_path_for(vm.name, sm, sizeof sm);
    unlink(mem);
    fmt_to(uri, sizeof uri, "file:%s", mem);
    fmt_to(json, sizeof json,
             "{\"execute\":\"migrate\",\"arguments\":{\"uri\":\"%s\",\"blk\":false,\"inc\":false}}", uri);
    if (qmp_exec(vm.name, json, rep, sizeof rep, err, sizeof err) != 0) {
        ui_msg("挂起失败：%s", err);
        return;
    }
    fmt_to(msg, sizeof msg, "正在把 %d MB 内存写入 %s", suspend_mem_mb(), mem);
    tty_line_msg(msg);
    while (waited < 900) {                 /* 最多等 4 分半，300ms 一轮 */
        struct timespec ts = { 0, 300000000L };
        if (qmp_exec(vm.name, "{\"execute\":\"query-migrate\"}", rep, sizeof rep, err, sizeof err) != 0) break;
        if (strstr(rep, "\"completed\"")) { done = 1; break; }
        if (strstr(rep, "\"failed\"") || strstr(rep, "\"cancelled\"")) break;
        nanosleep(&ts, NULL);
        waited++;
    }
    if (!done) {
        char why[512];
        const char *p2 = strstr(rep, "\"error-desc\"");
        fmt_to(why, sizeof why, "%s", p2 ? p2 : "QEMU 没有完成内存迁移，可能该版本不支持 file 迁移");
        ui_msg("挂起失败：%s\n虚拟机仍在运行，可用 [暂停] 或 [正常关机]", why);
        return;
    }
    qmp_exec(vm.name, "{\"execute\":\"quit\"}", rep, sizeof rep, err, sizeof err);
    {
        int i;
        for (i = 0; i < 25 && pid > 0 && proc_really_alive(pid); i++) {
            struct timespec ts = { 0, 200000000L };
            nanosleep(&ts, NULL);
        }
    }
    f = fopen(sm, "w");
    if (f) { fprintf(f, "migrate\n%s\n", mem); fclose(f); }
    status_set(0, "已挂起到独立内存文件，下次启动自动恢复");
}

void vm_suspend(void) {
    char json[512], reply[2048], err[256], mk[PATHBUF];
    int pid = read_pid(vm.name), i;

    if (!pid_alive(pid)) { ui_msg("虚拟机未启动，先启动再挂起"); return; }
    if (vm_uses_pflash(&vm)) { vm_suspend_migrate(); return; }
    if (!vm.hda[0] || !disk_is_qcow2(vm.hda)) {
        ui_msg("挂起要把内存写进磁盘快照，只有 qcow2 能存\n当前磁盘不是 qcow2（或没挂盘），先正常关机再换盘");
        return;
    }
    {   /* 快照大概要写出已用内存那么大，空间不够就提前说，别写一半失败 */
        char dir[PATHBUF];
        struct statvfs vfs;
        fmt_to(dir, sizeof dir, "%s", vm.hda);
        { char *sl = strrchr(dir, '/'); if (sl) *sl = '\0'; }
        if (statvfs(dir[0] ? dir : "/", &vfs) == 0) {
            long long freesz = (long long)vfs.f_bavail * vfs.f_frsize;
            long long need = (long long)suspend_mem_mb() * 1024LL * 1024LL / 2;   /* 一般不会写满整块内存 */
            if (freesz < need) {
                char q[256];
                fmt_to(q, sizeof q, "磁盘空间可能不够：剩 %lld MB，挂起大概要 %lld MB。继续？",
                         freesz / 1048576LL, need / 1048576LL);
                if (!ui_confirm("%s", q)) return;
            }
        }
    }
    fmt_to(json, sizeof json,
             "{\"execute\":\"human-monitor-command\",\"arguments\":{\"command-line\":\"savevm suspend\"}}");
    {
        /* savevm 会把客户机暂停、把内存整块写进 qcow2，桌面虚拟机动辄几分钟，
           QMP 这条连接在整个过程中都不回应。原来就在 UI 里干等，看起来像死了。
           现在丢到子进程里去等，这边每 0.3 秒刷一行“已 N 秒”，页面和按键都还在。 */
        char resf[PATHBUF], d[PATHBUF], msg[256];
        int pfd[2] = { -1, -1 }, st = 0;
        pid_t kid;
        int mem = suspend_mem_mb();
        runtime_dir_for(vm.name, d, sizeof d);
        fmt_to(resf, sizeof resf, "%s/.suspend-res", d);
        unlink(resf);
        fmt_to(msg, sizeof msg, "正在保存 %d MB 内存到磁盘，请勿退出", mem);
        tty_line_msg(msg);
        if (pipe(pfd) != 0) { ui_msg("pipe 失败"); return; }
        kid = fork();
        if (kid == 0) {
            char r2[2048], e2[256];
            int okc;
            close(pfd[0]);
            okc = qmp_exec(vm.name, json, r2, sizeof r2, e2, sizeof e2);
            if (okc == 0 && (strstr(r2, "\"error\"") || strstr(r2, "Error:")))
                okc = -1, fmt_to(e2, sizeof e2, "%.400s", r2);
            {
                FILE *rf = fopen(resf, "w");
                if (rf) { fprintf(rf, "%d\n%s\n", okc, okc ? e2 : "ok"); fclose(rf); }
            }
            if (write(pfd[1], "x", 1) < 0) { }
            close(pfd[1]);
            _exit(okc == 0 ? 0 : 1);
        }
        close(pfd[1]);
        {
            int waited = 0;
            char t[300];
            while (1) {
                pid_t w = waitpid(kid, &st, WNOHANG);
                if (w == kid) break;
                if (w < 0) break;
                napms(300);
                waited++;
                if (waited % 3 == 0) {     /* 大约每秒刷一次 */
                    fmt_to(t, sizeof t, "%s  已 %d 秒", msg, waited / 3);
                    tty_line_msg(t);
                }
            }
            close(pfd[0]);
            { FILE *rf = fopen(resf, "r"); char e3[512]; int cod = -1;
              e3[0] = '\0';
              if (rf) { if (fscanf(rf, "%d", &cod) != 1) cod = -1; { int ch_ = fgetc(rf); (void)ch_; } if (!fgets(e3, sizeof e3, rf)) e3[0] = '\0'; fclose(rf); }
              unlink(resf);
              if (cod != 0) {
                  char *nl = strchr(e3, '\n'); if (nl) *nl = '\0';
                  tty_line_clear();
                  if (strstr(e3, "does not support snapshots")) {
                      ui_msg("这台虚拟机该虚拟机挂载了可写的 UEFI 变量盘[pflash]，\nQEMU 内部快照不支持此类设备，无法挂起\n\n请使用[正常关机]；或将固件改为不使用 UEFI 变量盘[将丢失启动项记录]\nx86 默认 BIOS 的虚拟机不受影响");
                  } else {
                      ui_msg("[保存失败] %s", e3[0] ? e3 : "qemu 没有回应");
                  }
                  return;
              }
              tty_line_msg("内存已写入磁盘，正在关闭虚拟机…");
            }
        }
    }

    qmp_exec(vm.name, "{\"execute\":\"quit\"}", reply, sizeof reply, err, sizeof err);
    for (i = 0; i < 100; i++) {
        if (!pid_alive(pid)) break;
        usleep(100000);
    }
    suspend_path_for(vm.name, mk, sizeof mk);
    { FILE *f = fopen(mk, "w"); if (f) fclose(f); }
    ui_msg("已挂起，内存已写入磁盘\n下次启动将从此处继续，可安全退出本程序");
}

/* 扔掉挂起存档 */
void vm_drop_suspend(void) {
    char mk[PATHBUF], reply[2048], err[256], json[512];
    int pid = read_pid(vm.name);

    if (pid_alive(pid)) {
        fmt_to(json, sizeof json,
                 "{\"execute\":\"human-monitor-command\",\"arguments\":{\"command-line\":\"delvm suspend\"}}");
        if (qmp_exec(vm.name, json, reply, sizeof reply, err, sizeof err) != 0) { ui_msg("%s", err); return; }
    } else if (vm.hda[0]) {
        char *a[] = {"qemu-img", "snapshot", "-d", "suspend", vm.hda, NULL};
        char out[2048];
        run_cmd(a, out, sizeof out);
    }
    suspend_path_for(vm.name, mk, sizeof mk);
    unlink(mk);
    {
        char mp[PATHBUF];
        suspend_mem_path(vm.name, mp, sizeof mp);
        unlink(mp);
    }
    ui_msg("挂起存档已删除");
}
