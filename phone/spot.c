/* Runs in Android as root.
 *   spot make FILE GB   reserves a file on /data (f2fs) that never moves: created, pinned, then allocated
 *   spot map FILE       prints where it lies: "start length" in bytes, counted from the start of /data's device */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#define F2FS_MAGIC 0xF2F52010
#define SET_PIN _IOW(0xf5, 13, __u32)
#define GET_PIN _IOR(0xf5, 14, __u32)
static int die(const char *w) { fprintf(stderr, "spot: %s: %s\n", w, strerror(errno)); return 1; }
int main(int c, char **v) {
    struct statfs fs; struct stat st; __u32 pin = 1;
    if (c == 4 && !strcmp(v[1], "make")) {
        long long size = atoll(v[3]) << 30;
        int fd = open(v[2], O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) return die(v[2]);
        if (fstatfs(fd, &fs) || (unsigned)fs.f_type != F2FS_MAGIC) { fprintf(stderr, "spot: not on f2fs\n"); unlink(v[2]); return 1; }
        if (size <= 0 || (long long)fs.f_bavail * fs.f_bsize < size + (10LL << 30)) { fprintf(stderr, "spot: not enough room (10 GB must stay free)\n"); unlink(v[2]); return 1; }
        if (ioctl(fd, SET_PIN, &pin)) { die("pin"); unlink(v[2]); return 1; }
        if (fallocate(fd, 0, 0, size)) { die("allocate"); unlink(v[2]); return 1; }
        if (fsync(fd)) return die("fsync");
        sync(); return 0;
    }
    if (c == 3 && !strcmp(v[1], "map")) {
        int fd = open(v[2], O_RDONLY | O_CLOEXEC); enum { N = 256 };
        if (fd < 0 || fstat(fd, &st)) return die(v[2]);
        if (ioctl(fd, GET_PIN, &pin) < 0) return die("pin state");
        int flags = 0; if (ioctl(fd, FS_IOC_GETFLAGS, &flags)) return die("flags");
        struct fiemap *m = calloc(1, sizeof *m + N * sizeof *m->fm_extents);
        unsigned long long at = 0, ps = 0, pl = 0; int last = 0;
        while (!last && at < (unsigned long long)st.st_size) {
            memset(m, 0, sizeof *m); m->fm_start = at; m->fm_length = st.st_size - at; m->fm_flags = FIEMAP_FLAG_SYNC; m->fm_extent_count = N;
            if (ioctl(fd, FS_IOC_FIEMAP, m)) return die("fiemap");
            if (!m->fm_mapped_extents) break;
            for (unsigned i = 0; i < m->fm_mapped_extents; i++) {
                struct fiemap_extent *e = &m->fm_extents[i];
                if (e->fe_logical != at) { fprintf(stderr, "spot: hole at %llu\n", at); return 1; }
                if (e->fe_flags & (FIEMAP_EXTENT_UNKNOWN | FIEMAP_EXTENT_DELALLOC | FIEMAP_EXTENT_NOT_ALIGNED | FIEMAP_EXTENT_DATA_INLINE | FIEMAP_EXTENT_DATA_TAIL | FIEMAP_EXTENT_SHARED) ||
                    !e->fe_physical || e->fe_physical % 4096 || e->fe_length % 4096) { fprintf(stderr, "spot: unusable part at %llu, flags %x\n", at, e->fe_flags); return 1; }
                if (pl && ps + pl == e->fe_physical) pl += e->fe_length;
                else { if (pl) printf("%llu %llu\n", ps, pl); ps = e->fe_physical; pl = e->fe_length; }
                at += e->fe_length; last = !!(e->fe_flags & FIEMAP_EXTENT_LAST);
            }
        }
        if (pl) printf("%llu %llu\n", ps, pl);
        fprintf(stderr, "spot: %llu of %lld bytes mapped, moved %u times since pinning, flags %x\n", at, (long long)st.st_size, pin, flags);
        return at == (unsigned long long)st.st_size ? 0 : 1;
    }
    fprintf(stderr, "say: spot make FILE GB | spot map FILE\n"); return 2;
}
