/* ------------------------------------------------------------------
 * 截图：优先让 qemu 直接吐 PNG；老版本 qemu 只给 PPM，就在本进程里转成 PNG，
 * 不依赖 python / PIL / ImageMagick 之类的外部工具。
 * ------------------------------------------------------------------ */
#include "cqemukit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------- PNG 需要的两个校验 ---------------- */
static unsigned long crc_table[256];
static int crc_ready = 0;

static void crc_init(void) {
    unsigned long c;
    int n, k;
    for (n = 0; n < 256; n++) {
        c = (unsigned long)n;
        for (k = 0; k < 8; k++)
            c = (c & 1) ? 0xedb88320UL ^ (c >> 1) : (c >> 1);
        crc_table[n] = c;
    }
    crc_ready = 1;
}

static unsigned long crc32_buf(const unsigned char *p, size_t n) {
    unsigned long c = 0xffffffffUL;
    size_t i;
    if (!crc_ready) crc_init();
    for (i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffUL;
}

static unsigned long adler32_buf(const unsigned char *p, size_t n) {
    unsigned long a = 1, b = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        a = (a + p[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

static void put_be32(unsigned char *p, unsigned long v) {
    p[0] = (unsigned char)((v >> 24) & 0xff);
    p[1] = (unsigned char)((v >> 16) & 0xff);
    p[2] = (unsigned char)((v >> 8) & 0xff);
    p[3] = (unsigned char)(v & 0xff);
}

static int png_chunk(FILE *f, const char *type, const unsigned char *data, size_t n) {
    unsigned char len[4], crcb[4];
    unsigned char *tmp = malloc(n + 4);
    if (!tmp) return -1;
    put_be32(len, (unsigned long)n);
    memcpy(tmp, type, 4);
    if (n) memcpy(tmp + 4, data, n);
    put_be32(crcb, crc32_buf(tmp, n + 4));
    free(tmp);
    if (fwrite(len, 1, 4, f) != 4) return -1;
    if (fwrite(type, 1, 4, f) != 4) return -1;
    if (n && fwrite(data, 1, n, f) != n) return -1;
    if (fwrite(crcb, 1, 4, f) != 4) return -1;
    return 0;
}

/* zlib 的最简形式：不压缩，全是 stored 块，任何 PNG 解码器都认 */
static int write_idat(FILE *f, const unsigned char *raw, size_t n) {
    size_t blocks = (n + 65534) / 65535, off = 0, i;
    size_t zlen = 2 + blocks * 5 + n + 4;
    unsigned char *z = malloc(zlen), *p;
    if (!z) return -1;
    p = z;
    *p++ = 0x78; *p++ = 0x01;
    for (i = 0; i < blocks; i++) {
        size_t take = n - off > 65535 ? 65535 : n - off;
        *p++ = (i + 1 == blocks) ? 1 : 0;
        *p++ = (unsigned char)(take & 0xff);
        *p++ = (unsigned char)(take >> 8);
        *p++ = (unsigned char)(~take & 0xff);
        *p++ = (unsigned char)((~take >> 8) & 0xff);
        memcpy(p, raw + off, take);
        p += take;
        off += take;
    }
    put_be32(p, adler32_buf(raw, n));
    p += 4;
    i = (size_t)(p - z);
    if (png_chunk(f, "IDAT", z, i) != 0) { free(z); return -1; }
    free(z);
    return 0;
}

/* ---------------- PPM(P6) -> PNG ---------------- */
static int ppm_read(const char *path, unsigned char **rgb, int *w, int *h, char *err, int errn) {
    FILE *f = fopen(path, "rb");
    int vals[3], got = 0;
    long sz;
    if (!f) { fmt_to(err, errn, "打不开 %s", path); return -1; }
    if (fgetc(f) != 'P' || fgetc(f) != '6') {
        fclose(f);
        fmt_to(err, errn, "不是 P6 格式的 PPM");
        return -1;
    }
    {
        /* 手工跳过注释和空白 */
        int c = fgetc(f);
        while (got < 3) {
            if (c == '#') { while (c != '\n' && c != EOF) c = fgetc(f); continue; }
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { c = fgetc(f); continue; }
            if (c >= '0' && c <= '9') {
                int v = 0;
                while (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); c = fgetc(f); }
                vals[got++] = v;
                continue;
            }
            if (c == EOF) break;
            c = fgetc(f);
        }
    }
    if (got != 3) { fclose(f); fmt_to(err, errn, "PPM 文件头不完整"); return -1; }
    *w = vals[0];
    *h = vals[1];
    if (*w <= 0 || *h <= 0 || *w > 16384 || *h > 16384) {
        fclose(f);
        fmt_to(err, errn, "PPM 尺寸异常 [%dx%d]", *w, *h);
        return -1;
    }
    sz = (long)*w * *h * 3;
    *rgb = malloc((size_t)sz);
    if (!*rgb) { fclose(f); fmt_to(err, errn, "内存不足"); return -1; }
    if (fread(*rgb, 1, (size_t)sz, f) != (size_t)sz) {
        free(*rgb);
        *rgb = NULL;
        fclose(f);
        fmt_to(err, errn, "PPM 数据不完整");
        return -1;
    }
    fclose(f);
    return 0;
}

int png_from_ppm(const char *ppm, const char *png, char *err, int errn) {
    unsigned char *rgb = NULL, *raw;
    int w = 0, h = 0, y;
    FILE *f;
    unsigned char ihdr[13];

    if (ppm_read(ppm, &rgb, &w, &h, err, errn) != 0) return -1;
    raw = malloc((size_t)w * 3 * h + h);
    if (!raw) { free(rgb); fmt_to(err, errn, "内存不足"); return -1; }
    for (y = 0; y < h; y++) {
        unsigned char *dst = raw + (size_t)y * (w * 3 + 1);
        dst[0] = 0;                                    /* 每行过滤方式：不过滤 */
        memcpy(dst + 1, rgb + (size_t)y * w * 3, (size_t)w * 3);
    }
    free(rgb);

    f = fopen(png, "wb");
    if (!f) { free(raw); fmt_to(err, errn, "写不了 %s", png); return -1; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    put_be32(ihdr, (unsigned long)w);
    put_be32(ihdr + 4, (unsigned long)h);
    ihdr[8] = 8;        /* 位深 */
    ihdr[9] = 2;        /* 真彩色 RGB */
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    if (png_chunk(f, "IHDR", ihdr, 13) != 0 ||
        write_idat(f, raw, (size_t)w * 3 * h + h) != 0 ||
        png_chunk(f, "IEND", NULL, 0) != 0) {
        fclose(f);
        free(raw);
        unlink(png);
        fmt_to(err, errn, "写 PNG 失败");
        return -1;
    }
    fclose(f);
    free(raw);
    return 0;
}

/* ---------------- 对外：截一张图 ---------------- */
int shot_take(const char *name, char *out, int outn, char *err, int errn) {
    char dir[PATHBUF], png[PATHBUF], ppm[PATHBUF];
    char json[PATHBUF + 256], reply[2048], e2[256];
    int ok = 0;

    runtime_dir_for(name, dir, sizeof dir);
    fmt_to(png, sizeof png, "%s/%s.png", dir, name);
    fmt_to(ppm, sizeof ppm, "%s/%s.ppm", dir, name);
    unlink(png);
    unlink(ppm);

    /* qemu 7.1 之后 screendump 支持直接出 PNG */
    fmt_to(json, sizeof json,
           "{\"execute\":\"screendump\",\"arguments\":{\"filename\":\"%s\",\"format\":\"png\"}}",
           png);
    if (qmp_exec(name, json, reply, sizeof reply, e2, sizeof e2) == 0 &&
        access(png, R_OK) == 0) ok = 1;

    if (!ok) {                                  /* 老版本只认 ppm，本地转一份 */
        fmt_to(json, sizeof json,
               "{\"execute\":\"screendump\",\"arguments\":{\"filename\":\"%s\"}}", ppm);
        if (qmp_exec(name, json, reply, sizeof reply, err, sizeof err) != 0) return -1;
        if (png_from_ppm(ppm, png, err, errn) != 0) { unlink(ppm); return -1; }
        unlink(ppm);
    }
    fmt_to(out, outn, "%s", png);
    return 0;
}