/* Boot screen: the phone's own logo in the middle, dimmed once the live kernel log runs over it.
 * "kernel", "usb" and "storage" light up when they really work; "jackpot!" itself is said by
 * the menu on the laptop. Included by qkx-init.c; "cc -DPREVIEW splash.c" draws pictures of it. */
#include <errno.h>
#include <fcntl.h>
#include <linux/kd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include "logo.h"
#include "ter16x32.h"

enum { SW = 1080, SH = 2316, COLS = 65, LOGN = 70, TITLE = 50, NAMES = 130, LOGY = 230 };
#define WHITE 0xffffff
#define GREY 0xb4b4b4
#define DIM 0x4a4a4a
static unsigned *px; static int STRIDE = 1080; /* pixels from one line to the next */
static int dirty0 = SH, dirty1;

static void touch(int y0, int y1) {
    if (y0 < 0) y0 = 0;
    if (y1 > SH) y1 = SH;
    if (y0 < dirty0) dirty0 = y0;
    if (y1 > dirty1) dirty1 = y1;
}
static void box(int x, int y, int w, int h, unsigned c) {
    for (int j = y; j < y + h; j++) if (j >= 0 && j < SH) for (int i = x; i < x + w; i++) if (i >= 0 && i < SW) px[j * STRIDE + i] = c;
    touch(y, y + h);
}
/* one character, z times as large, drawn only between the rows top and bottom */
static void glyph(int x, int y, int z, unsigned char ch, unsigned c, int top, int bottom) {
    for (int j = 0; j < 32 * z; j++) {
        int yy = y + j;
        if (yy < top || yy >= bottom || yy < 0 || yy >= SH) continue;
        unsigned bits = ter[ch * 64 + j / z * 2] << 8 | ter[ch * 64 + j / z * 2 + 1];
        for (int i = 0; i < 16 * z; i++) if (bits >> (15 - i / z) & 1 && x + i >= 0 && x + i < SW) px[yy * STRIDE + x + i] = c;
    }
    touch(y > top ? y : top, y + 32 * z < bottom ? y + 32 * z : bottom);
}
static void text(int x, int y, int z, const char *s, unsigned c) { for (; *s; s++, x += 16 * z) glyph(x, y, z, *s, c, 0, SH); }
static void centre(int cx, int y, int z, const char *s, unsigned c) { text(cx - (int)strlen(s) * 8 * z, y, z, s, c); }

/* 0 waiting, 1 works, 2 failed, 3 left out */
static const char *names[3] = {"kernel", "usb", "storage"};
static int state[3];
static void label(int i) {
    int cx = SW / 6 + i * SW / 3; char b[20];
    snprintf(b, sizeof b, state[i] == 2 ? "no %s" : "%s", names[i]);
    box(cx - SW / 6, NAMES, SW / 3, 64, 0); centre(cx, NAMES, 2, b, state[i] == 1 ? WHITE : DIM);
}
static void drawlogo(int percent) {
    int y = LCY;
    for (int j = 0; j < LH; j++) for (int i = 0; i < LW; i++) px[(y + j) * STRIDE + LX + i] = (unsigned)(logo[j * LW + i] * percent / 100) * 0x010101;
    touch(y, y + LH);
}
/* The log: each entry has a size, 1 for ordinary lines. */
static struct { char s[COLS + 1]; int z; } lines[LOGN]; static int nline, logdirty = 1;
static void addbig(const char *s, int z) { snprintf(lines[nline % LOGN].s, COLS + 1, "%s", s); lines[nline++ % LOGN].z = z; logdirty = 1; }
static void addline(const char *s) { addbig(s, 1); }
static void drawlog(void) {
    if (!logdirty) return;
    logdirty = 0; box(0, LOGY, SW, SH - LOGY, 0); drawlogo(28);
    int n = nline < LOGN ? nline : LOGN, first = nline, h = 0;
    while (nline - first < n && h + lines[(first - 1) % LOGN].z * 32 <= SH - LOGY - 12) h += lines[--first % LOGN].z * 32;
    for (int i = first, y = LOGY; i < nline; i++) {
        int z = lines[i % LOGN].z; text((SW - COLS * 16) / 2, y, z, lines[i % LOGN].s, z > 1 || i == nline - 1 ? WHITE : GREY); y += z * 32;
    }
}
static void base(void) {
    box(0, 0, SW, SH, 0); centre(SW / 2, TITLE, 2, "android > linux 7.4", WHITE);
    for (int i = 0; i < 3; i++) label(i);
    box(20, LOGY - 20, SW - 40, 2, DIM); logdirty = 1; drawlog();
}
static void finish(void) {
    char b[80] = "so close:";
    if (state[0] != 2 && state[1] != 2 && state[2] != 2) return;
    for (int i = 0; i < 3; i++) if (state[i] == 2) { strcat(b, " no "); strcat(b, names[i]); }
    addbig(b, 2);
}

#ifndef PREVIEW
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void flush(int fb) {
    if (dirty1 > dirty0) { off_t o = (off_t)dirty0 * STRIDE * 4; size_t n = (size_t)(dirty1 - dirty0) * STRIDE * 4;
        if (pwrite(fb, (char *)px + o, n, o) < 0) {} }
    dirty0 = SH; dirty1 = 0;
}
static void readlog(int k) {
    char b[1100], l[COLS + 1]; int n;
    for (int max = 60; max && (n = read(k, b, sizeof b - 1)) != 0; max--) {
        if (n < 0) { if (errno == EPIPE) continue; break; }
        b[n] = 0; unsigned long long us = 0; char *m = strchr(b, ';');
        sscanf(b, "%*d,%*d,%llu", &us);
        if (!m) continue;
        m++; m[strcspn(m, "\n")] = 0;
        if (!*m) continue;
        for (char *p = m; *p; p++) if (*p < 32 || *p > 126) *p = ' ';
        snprintf(l, sizeof l, "[%7.3f] %s", us / 1e6, m); addline(l);
    }
}
/* Runs as its own process; the login follows when it ends, whatever the reason. */
static int splash(int limit) {
    static const char *ok[3] = {"/proc/version", "/run/usb-ok", "/run/storage-ok"}, *bad[3] = {"/none", "/run/usb-bad", "/run/storage-bad"};
    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC), k = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC), t = open("/dev/tty1", O_RDWR | O_CLOEXEC);
    int f = open("/sys/class/graphics/fb0/stride", O_RDONLY); char b[32] = "";
    if (f >= 0) { if (read(f, b, sizeof b - 1) > 0 && atoi(b) / 4 >= SW) STRIDE = atoi(b) / 4; close(f); }
    if (fb < 0 || t < 0 || !(px = malloc(STRIDE * SH * 4))) return 1;
    if (nice(5)) {}
    ioctl(t, KDSETMODE, KD_GRAPHICS);
    /* the logo alone first, where Android shows it */
    memset(px, 0, STRIDE * SH * 4); touch(0, SH); drawlogo(100); flush(fb);
    if (k >= 0) readlog(k);
    usleep(1500000);
    base(); flush(fb);
    double t0 = now();
    for (int busy = 1; busy; usleep(30000)) {
        busy = 0;
        for (int i = 0; i < 3; i++) {
            if (state[i]) continue;
            if (!access(ok[i], F_OK)) state[i] = 1;
            else if (i == 2 && !access("/run/storage-off", F_OK)) state[i] = 3;
            else if (!access(bad[i], F_OK) || now() - t0 > limit) state[i] = 2;
            else { busy = 1; continue; }
            label(i);
        }
        if (k >= 0) readlog(k);
        drawlog(); flush(fb);
    }
    finish(); drawlog(); flush(fb); sleep(4);
    ioctl(t, KDSETMODE, KD_TEXT);
    return 0;
}
#else
static void save(const char *name) {
    FILE *f = fopen(name, "wb"); fprintf(f, "P6 %d %d 255\n", SW, SH);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { unsigned c = px[y * STRIDE + x]; fputc(c >> 16, f); fputc(c >> 8, f); fputc(c, f); }
    fclose(f);
}
int main(int c, char **v) {
    char b[300]; FILE *f = fopen(v[1], "r"); px = malloc(STRIDE * SH * 4);
    while (f && fgets(b, sizeof b, f)) { b[strcspn(b, "\n")] = 0; if (*b) addline(b); }
    memset(px, 0, STRIDE * SH * 4); drawlogo(100); save("a.ppm");
    state[0] = state[1] = 1; base(); save("b.ppm");
    state[2] = 1; base(); finish(); drawlog(); save("c.ppm");
    nline--; state[2] = 2; base(); finish(); drawlog(); save("d.ppm");
}
#endif
