/* /init for mainline on the S23 Ultra: mounts, automatic login on tty1, and a
 * report to /proc/qkx_log (Samsung's log buffer, read later in Android). */
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <linux/kd.h>
#include "splash.c"

static void say(const char *f, ...) {
    char b[512]; va_list a; va_start(a, f);
    int n = vsnprintf(b, sizeof b - 1, f, a); va_end(a);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    int fd = open("/proc/qkx_log", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) { if (write(fd, b, n) < 0) {} close(fd); }
}
static void domount(const char *src, const char *at, const char *type, const char *opt) {
    mkdir(at, 0755);
    int r = mount(src, at, type, 0, opt);
    say("init: mount %s on %s: %s", type, at, r ? strerror(errno) : "ok");
}
static void show(const char *path) {
    char b[400]; int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { say("init: %s: %s", path, strerror(errno)); return; }
    int n = read(fd, b, sizeof b - 1); close(fd);
    if (n < 0) n = 0;
    b[n] = 0; while (n && b[n-1] == '\n') b[--n] = 0;
    for (char *p = b; *p; p++) if (*p == '\n') *p = ';';
    say("init: %s = %s", path, b);
}
static void screen(void) {
    unsigned char h[4]; static unsigned char c[2 * 65536];
    int fd = open("/dev/vcsa1", O_RDONLY | O_CLOEXEC);
    if (fd < 0) { say("scr: %s", strerror(errno)); return; }
    if (read(fd, h, 4) != 4) { close(fd); return; }
    int rows = h[0], cols = h[1], want = rows * cols * 2, got = 0, n;
    while (got < want && (n = read(fd, c + got, want - got)) > 0) got += n;
    close(fd); say("scr: tty1 %d columns %d rows, cursor %d,%d", cols, rows, h[2], h[3]);
    for (int y = 0; y < rows; y++) {
        char l[300]; int last = 0;
        for (int x = 0; x < cols && x < 299; x++) {
            unsigned char ch = c[(y * cols + x) * 2];
            l[x] = ch < 32 || ch > 126 ? '?' : ch;
            if (ch != ' ') last = x + 1;
        }
        l[last] = 0; if (last) say("scr|%s", l);
    }
}
/* What really is in the framebuffer: how many pixels are lit. */
static void pixels(void) {
    int fd = open("/dev/fb0", O_RDONLY | O_CLOEXEC); static unsigned b[65536];
    if (fd < 0) { say("fb0: %s", strerror(errno)); return; }
    long lit = 0, all = 0; int n;
    while ((n = read(fd, b, sizeof b)) > 0) for (int i = 0; i < n / 4; i++) { all++; lit += (b[i] & 0xffffff) != 0; }
    close(fd); say("fb0: %ld of %ld pixels lit", lit, all);
}
/* Test only (qkx.cpus on the command line): start the other CPUs one at a time. */
static void cpus(void) {
    char b[1024] = "", f[64]; int fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) { if (read(fd, b, sizeof b - 1) < 0) {} close(fd); }
    if (!strstr(b, "qkx.cpus")) return;
    for (int i = 1; i < 8; i++) {
        snprintf(f, sizeof f, "/sys/devices/system/cpu/cpu%d/online", i);
        say("cpus: starting cpu%d", i); fd = open(f, O_WRONLY);
        int r = fd < 0 ? -1 : write(fd, "1", 1); say("cpus: cpu%d: %s", i, r == 1 ? "ok" : strerror(errno));
        if (fd >= 0) close(fd);
        sleep(1);
    }
    show("/sys/devices/system/cpu/online");
}
static pid_t login(const char *tty) {
    pid_t p = fork();
    if (p) return p;
    setsid();
    int fd = open(tty, O_RDWR);
    if (fd < 0) { say("init: %s: %s", tty, strerror(errno)); _exit(126); }
    if (ioctl(fd, TIOCSCTTY, 1)) say("init: controlling terminal: %s", strerror(errno));
    dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd);
    if (chdir("/root")) {}
    execl("/bin/bash", "-bash", "--login", (char *)0);
    say("init: bash: %s", strerror(errno)); _exit(127);
}
/* Bring USB up as a serial port; see qkx_s23.c. Returns 1 when the laptop has configured it. */
static int usb_wait(int secs) {
    char b[64] = "", old[64] = "";
    for (int i = 0; i < secs * 4; i++) {
        int fd = open("/sys/class/udc/a600000.usb/state", O_RDONLY), n = 0;
        if (fd >= 0) { n = read(fd, b, sizeof b - 1); close(fd); }
        b[n > 0 ? n : 0] = 0; b[strcspn(b, "\n")] = 0;
        if (strcmp(b, old)) { say("usb: state '%s' after %d ms", b, i * 250); strcpy(old, b); }
        if (!strcmp(b, "configured")) return 1;
        usleep(250000);
    }
    return 0;
}
static void put(const char *path, const char *v) {
    int fd = open(path, O_WRONLY | O_CLOEXEC); if (fd < 0) { say("init: %s: %s", path, strerror(errno)); return; }
    if (write(fd, v, strlen(v)) < 0) say("init: %s: %s", path, strerror(errno)); close(fd);
}
static int wanted(const char *word) { /* on the kernel's command line? */
    char b[2048] = ""; int f = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (f >= 0) { if (read(f, b, sizeof b - 1) < 0) {} close(f); }
    return strstr(b, word) != 0;
}
static void mark(const char *path) { int f = open(path, O_CREAT | O_WRONLY, 0600); if (f >= 0) close(f); }
#define CMD(c) put("/proc/qkx_log", "!" c)
/* Is output leaving the phone? The queue only empties while the laptop has the port open. */
static int usb_sends(int secs) {
    int fd = open("/dev/ttyGS0", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC), q = -1, old = -2, sent = 0;
    if (fd < 0) { say("usb: ttyGS0: %s", strerror(errno)); return 0; }
    for (int i = 0; i < secs * 2 && !sent; i++) {
        if (i % 4 == 0 && write(fd, "qkx: hello from linux 7.4\r\n", 27) < 0) say("usb: write: %s", strerror(errno));
        usleep(500000); ioctl(fd, TIOCOUTQ, &q);
        if (q != old) { say("usb: %d bytes waiting to be sent after %d ms", q, (i + 1) * 500); old = q; }
        sent = q == 0;
    }
    close(fd); return sent;
}
static void usb(void) {
    CMD("usb-clocks"); CMD("usb-smmu"); CMD("usb-state");
    CMD("usb-a"); int ok = usb_wait(12); if (ok) ok = usb_sends(20); CMD("usb-state");
    if (!ok) { CMD("usb-a-off"); CMD("usb-b"); ok = usb_wait(12); if (ok) ok = usb_sends(20); CMD("usb-state"); }
    say("usb: %s", ok ? "WORKS both ways" : "no working connection");
    if (!ok) mark("/run/usb-bad");
    if (ok) { int f = open("/run/usb-ok", O_CREAT | O_WRONLY, 0600); if (f >= 0) close(f); }
    if (ok) put("/sys/module/qkx_s23/parameters/pet_seconds", "0"); /* no reset at the end of the test */
}
/* ---- the place reserved for Arch on Android's /data ---- */
#define TREE "/proc/device-tree/qkx-ufs/"
static long number(const char *path) { char b[32] = ""; int f = open(path, O_RDONLY | O_CLOEXEC); if (f < 0) return -1; int n = read(f, b, 31); close(f); return n > 0 ? atol(b) : -1; }
static int dm(int fd, unsigned long cmd, struct dm_ioctl *d, size_t size, unsigned flags) {
    d->version[0] = DM_VERSION_MAJOR; d->data_size = size; d->data_start = sizeof *d; d->flags = flags; strcpy(d->name, "arch");
    int r = ioctl(fd, cmd, d); if (r) say("arch: dm %lx: %s", cmd, strerror(errno)); return r;
}
/* The parts joined into one disk, /dev/dm-0. Returns 1 if a filesystem of ours is on it and got mounted on /arch. */
static int arch_disk(void) {
    static uint64_t map[2048], lim[2]; char b[4096] = "";
    int f = open(TREE "qkx,write-map", O_RDONLY | O_CLOEXEC); if (f < 0) { say("arch: no place reserved"); return 0; }
    /* one read returns at most a page */
    size_t got = 0; for (ssize_t r; got < sizeof map && (r = read(f, (char *)map + got, sizeof map - got)) > 0; ) got += r;
    close(f); int n = got / 16; if (got % 16 || got == sizeof map) { say("arch: odd map, %zu bytes", got); return 0; }
    f = open(TREE "qkx,write-limits", O_RDONLY | O_CLOEXEC); if (f < 0 || read(f, lim, 16) != 16) { say("arch: no limits"); return 0; } close(f);
    /* Android wrote the map; the partition table read here must agree before anything may be written */
    long start = number("/sys/class/block/sda41/start"), size = number("/sys/class/block/sda41/size");
    f = open("/sys/class/block/sda41/uevent", O_RDONLY | O_CLOEXEC); if (f >= 0) { if (read(f, b, sizeof b - 1) < 0) {} close(f); }
    if (n < 1 || start <= 0 || (uint64_t)start != be64toh(lim[0]) * 8 || (uint64_t)size != be64toh(lim[1]) * 8 || !strstr(b, "PARTNAME=userdata")) {
        say("arch: the map does not fit userdata (%ld %ld), nothing opened", start, size); return 0; }
    size_t each = sizeof(struct dm_target_spec) + 40, all = sizeof(struct dm_ioctl) + n * each; char *m = calloc(1, all);
    struct dm_ioctl *d = (void *)m; uint64_t at = 0; int c = open("/dev/mapper/control", O_RDWR | O_CLOEXEC);
    if (!m || c < 0) { say("arch: device mapper: %s", strerror(errno)); return 0; }
    if (!access("/dev/dm-0", F_OK)) { dm(c, DM_DEV_REMOVE, d, sizeof *d, 0); memset(m, 0, all); } /* left by a failed try */
    if (dm(c, DM_DEV_CREATE, d, sizeof *d, 0)) return 0;
    memset(m, 0, all); d->target_count = n;
    for (int i = 0; i < n; i++) {
        struct dm_target_spec *t = (void *)(m + sizeof *d + i * each); uint64_t len = be64toh(map[2*i+1]) * 8;
        t->sector_start = at; t->length = len; t->next = each; strcpy(t->target_type, "linear");
        snprintf((char *)(t + 1), 40, "8:0 %llu", (unsigned long long)be64toh(map[2*i]) * 8); at += len;
    }
    if (dm(c, DM_TABLE_LOAD, d, all, 0)) return 0;
    memset(m, 0, sizeof *d); if (dm(c, DM_DEV_SUSPEND, d, sizeof *d, 0)) return 0; /* without the suspend flag: start */
    close(c); free(m);
    f = open("/dev/dm-0", O_RDONLY | O_CLOEXEC); if (f < 0 || pread(f, b, 4096, 0) != 4096) { say("arch: dm-0: %s", strerror(errno)); return 0; } close(f);
    if ((unsigned char)b[1080] != 0x53 || (unsigned char)b[1081] != 0xef || strncmp(b + 1144, "arch-s23", 16)) { say("arch: no filesystem of ours there"); return 0; }
    CMD("ufs-write"); mkdir("/arch", 0755);
    if (mount("/dev/dm-0", "/arch", "ext4", MS_NOATIME, "nodiscard,noinit_itable" /* the write lock refuses both */)) { say("arch: mount: %s", strerror(errno)); return 0; }
    const char *to[] = {"/dev", "/dev/pts", "/proc", "/sys", "/run", "/tmp"}; char p[64];
    for (int i = 0; i < 6; i++) { snprintf(p, sizeof p, "/arch%s", to[i]); mkdir(p, 0755); if (mount(to[i], p, 0, MS_BIND, 0)) say("arch: %s: %s", p, strerror(errno)); }
    say("arch: mounted, %d parts, %llu MB", n, (unsigned long long)at >> 11); mark(getpid() != 1 && !wanted("qkx.chroot") && access("/run/no-boot", F_OK) ? "/run/arch-go" : "/run/arch-ok"); return 1;
}
/* The phone has no clock of its own here: the laptop's time comes along on the command line. */
static void set_clock(void) {
    char b[2048] = "", *p; int f = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (f >= 0) { if (read(f, b, sizeof b - 1) < 0) {} close(f); }
    if (!(p = strstr(b, "qkx.time="))) return;
    struct timespec t = { .tv_sec = atoll(p + 9) };
    say("init: clock: %s", clock_settime(CLOCK_REALTIME, &t) ? strerror(errno) : "set from the laptop");
}
/* Network over the same usb cable; the settings are in /usr/local/bin/net-on. */
static void network(void) {
    pid_t p = fork(); int st = -1;
    if (!p) { int f = open("/run/net.log", O_CREAT | O_WRONLY | O_TRUNC, 0644); dup2(f, 1); dup2(f, 2); execl("/usr/local/bin/net-on", "net-on", (char *)0); _exit(127); }
    for (int i = 0; i < 50 && waitpid(p, &st, WNOHANG) != p; i++) usleep(100000);
    say("net: %s, status 0x%x", st ? "NOT up" : "usb0 is up", st); if (!st) mark("/run/net-ok");
    show("/run/net.log");
}
/* Storage comes last, when the usb shell is already there to look into a failure. */
static void storage(void) {
    if (access("/run/usb-ok", F_OK)) { say("storage: not tried without usb"); mark("/run/storage-bad"); return; }
    char b[2048] = ""; int c = open("/proc/cmdline", O_RDONLY);
    if (c >= 0) { if (read(c, b, sizeof b - 1) < 0) {} close(c); }
    if (strstr(b, "qkx.nostorage")) { say("storage: left out"); mark("/run/storage-off"); return; }
    sleep(2); say("storage: starting");
    pid_t p = fork(); int st = -1, got = 0;
    if (!p) { int f = open("/run/storage.log", O_CREAT | O_WRONLY | O_TRUNC, 0644); dup2(f, 1); dup2(f, 2); execl("/usr/local/bin/storage-on", "storage-on", (char *)0); _exit(127); }
    for (int i = 0; i < 100 && !got; i++) { got = waitpid(p, &st, WNOHANG) == p; usleep(300000); }
    int found = !access("/sys/class/block/sda41", F_OK);
    say("storage: script %s, status 0x%x, sda41 %s", got ? "ended" : "still running", st, found ? "FOUND" : "not found");
    if (found) arch_disk();
    mark(found ? "/run/storage-ok" : "/run/storage-bad");
    klogctl(8, 0, 1); show("/run/storage.log");
}
/* A driver that crashes takes the process that started it along: not this one, then. */
static void apart(const char *cmd) {
    pid_t p = fork(); int st = -1, i = 0;
    if (!p) { put("/proc/qkx_log", cmd); _exit(0); }
    while (i++ < 50 && waitpid(p, &st, WNOHANG) != p) usleep(100000);
    if (st) say("init: %s did not end well (0x%x)", cmd, st);
}
/* Arch takes over: its own systemd becomes process 1. What is special here lives in /run (see boot-arch), not on its disk. */
static void boot_arch(void) {
    static const char *old[] = {"/arch/tmp", "/arch/run", "/arch/sys", "/arch/proc", "/arch/dev/pts", "/arch/dev"}, *mv[] = {"/dev", "/proc", "/sys", "/run"};
    char b[64]; int st = -1; pid_t p = fork();
    unlink("/run/arch-go");
    if (!p) { execl("/usr/local/bin/boot-arch", "boot-arch", (char *)0); _exit(127); }
    waitpid(p, &st, 0);
    if (st || access("/arch/usr/lib/systemd/systemd", X_OK)) { say("boot: not possible (0x%x), staying here", st); mark("/run/arch-ok"); return; }
    /* a stuck start brings Android back; qkx-ok.service lifts this */
    snprintf(b, sizeof b, "%ld", number("/proc/uptime") + 240); put("/sys/module/qkx_s23/parameters/pet_seconds", b);
    say("boot: handing over to arch"); sync(); kill(-1, SIGTERM); usleep(300000); kill(-1, SIGKILL); while (waitpid(-1, 0, 0) > 0) {}
    int f = open("/dev/tty1", O_RDWR | O_CLOEXEC | O_NOCTTY); if (f >= 0) { ioctl(f, KDSETMODE, KD_TEXT); if (write(f, "\033[2J\033[H", 7) < 0) {} close(f); }
    for (int i = 0; i < 6; i++) if (umount2(old[i], MNT_DETACH)) say("boot: umount %s: %s", old[i], strerror(errno));
    for (int i = 0; i < 4; i++) { snprintf(b, sizeof b, "/arch%s", mv[i]); if (mount(mv[i], b, 0, MS_MOVE, 0)) mount(mv[i], b, 0, MS_BIND | MS_REC, 0); }
    if (chdir("/arch") || mount(".", "/", 0, MS_MOVE, 0) || chroot(".") || chdir("/")) say("boot: changing root: %s", strerror(errno));
    clearenv(); setenv("PATH", "/usr/bin", 1); setenv("TERM", "linux", 1);
    execl("/usr/lib/systemd/systemd", "/usr/lib/systemd/systemd", "--unit=multi-user.target", (char *)0);
    say("boot: systemd: %s", strerror(errno));
    for (;;) { pid_t q = login("/dev/ttyGS0"); while (waitpid(-1, 0, 0) != q) {} sleep(1); }
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "restart")) { sync(); if (mount(0, "/arch", 0, MS_REMOUNT | MS_RDONLY, 0) && errno != EINVAL && errno != ENOENT) perror("/arch stays writable"); sync(); int fd = open("/proc/qkx_log", O_WRONLY); if (fd >= 0 && write(fd, "!reset", 6) < 0) {} return reboot(RB_AUTOBOOT); } /* "qkx-init restart" */
    if (argc == 2 && !strcmp(argv[1], "arch")) return !(!access("/run/arch-ok", F_OK) || arch_disk()); /* another try by hand */
    if (getpid() != 1) return 2;
    mount("proc", "/proc", "proc", 0, 0);
    say("init: started");
    domount("sysfs", "/sys", "sysfs", 0); domount("devtmpfs", "/dev", "devtmpfs", 0);
    domount("devpts", "/dev/pts", "devpts", "gid=5,mode=620"); domount("tmpfs", "/run", "tmpfs", 0); domount("tmpfs", "/tmp", "tmpfs", 0);
    set_clock();
    if (sethostname("archlinux", 9)) say("init: hostname: %s", strerror(errno));
    show("/proc/cmdline"); show("/proc/fb"); show("/proc/consoles"); show("/sys/class/graphics/fb0/virtual_size");
    show("/sys/class/graphics/fb0/stride"); show("/sys/class/vtconsole/vtcon0/name"); show("/sys/class/vtconsole/vtcon0/bind");
    show("/sys/class/vtconsole/vtcon1/name"); show("/sys/class/vtconsole/vtcon1/bind"); show("/sys/devices/system/cpu/online");
    clearenv(); setenv("TERM", "linux", 1); setenv("LANG", "C.UTF-8", 1); setenv("HOME", "/root", 1); setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1); setenv("SHELL", "/bin/bash", 1); setenv("PATH", "/usr/local/bin:/usr/bin:/usr/lib/busybox", 1);
    klogctl(8, 0, 1); /* from here on only a panic may write over the login */
    if (fork() == 0) { int t[] = {1, 7, 40, 60}; for (int i = 0; i < 4; i++) { sleep(t[i]); screen(); pixels(); show("/proc/uptime"); if (i == 0) { usb(); network(); apart("!temps-on"); apart("!cpufreq-on"); storage(); } if (i == 2) cpus(); } _exit(0); }
    pid_t sp = fork(), p = -1, q = -1;
    if (!sp) _exit(splash(75));
    time_t t0 = time(0); say("init: boot screen is pid %d", (int)sp);
    for (;;) {
        if (!access("/run/arch-go", F_OK) && !access("/run/storage-ok", F_OK)) { boot_arch(); }
        /* The serial port only appears once USB is up. */
        if (q < 0 && !access("/run/usb-ok", F_OK) && !access("/dev/ttyGS0", F_OK)) { q = login("/dev/ttyGS0"); say("init: usb login is pid %d", (int)q); }
        int st; pid_t d = waitpid(-1, &st, WNOHANG);
        if (sp > 0 && (d == sp || time(0) - t0 > 90)) { /* ended, crashed or stuck: the login comes in any case */
            if (d != sp) { kill(sp, SIGKILL); say("init: boot screen was stuck"); } else say("init: boot screen ended, status 0x%x", st);
            sp = -1; int f = open("/dev/tty1", O_RDWR | O_CLOEXEC); if (f >= 0) { ioctl(f, KDSETMODE, KD_TEXT); if (write(f, "\033[2J\033[H", 7) < 0) {} close(f); }
            p = login("/dev/tty1"); say("init: login is pid %d", (int)p);
        } else if (d > 0 && d == p) { say("init: login ended, status 0x%x", st); sleep(1); p = login("/dev/tty1"); }
        else if (d == q && d > 0) { say("init: usb login ended, status 0x%x", st); q = -1; sleep(1); }
        else if (d <= 0) usleep(300000);
    }
}
