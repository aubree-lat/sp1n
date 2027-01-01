#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/dma-heap.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include "logo.h"

#define W 1080
#define H 2316
#define STRIDE 4352
#define BYTES ((size_t)STRIDE * H)

static int fail(const char *what) { fprintf(stderr, "FAIL %s: %s\n", what, strerror(errno)); return 1; }

/* Black with the boot logo, exactly where mainline's boot screen draws it: no visible change at the jump. */
static void picture(uint32_t *p) {
    memset(p, 0, BYTES);
    for (int y = 0; y < LH; y++) for (int x = 0; x < LW; x++) p[(size_t)(LCY + y) * (STRIDE/4) + LX + x] = logo[y * LW + x] * 0x010101u;
}

int main(int argc, char **argv) {
    int animate = 0;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--animate")) animate = 1;
    int heap = open("/dev/dma_heap/qcom,display", O_RDONLY|O_CLOEXEC);
    if (heap < 0) return fail("open heap");
    struct dma_heap_allocation_data a = {0}, b = {0};
    a.len = BYTES; a.fd_flags = O_RDWR|O_CLOEXEC;
    b.len = BYTES; b.fd_flags = O_RDWR|O_CLOEXEC;
    if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &a)) return fail("alloc A");
    if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &b)) return fail("alloc B");
    uint32_t *pa = mmap(NULL, BYTES, PROT_READ|PROT_WRITE, MAP_SHARED, a.fd, 0);
    uint32_t *pb = mmap(NULL, BYTES, PROT_READ|PROT_WRITE, MAP_SHARED, b.fd, 0);
    if (pa == MAP_FAILED || pb == MAP_FAILED) return fail("mmap");
    picture(pa); picture(pb);
    printf("alloc A fd=%u B fd=%u len=%llu\n", a.fd, b.fd, (unsigned long long)b.len);

    int fd = open("/dev/dri/card0", O_RDWR|O_CLOEXEC);
    if (fd < 0) return fail("open card0");
    if (drmSetMaster(fd)) return fail("drmSetMaster");
    drmModeRes *res = drmModeGetResources(fd);
    if (!res) return fail("resources");
    drmModeConnector *conn = NULL;
    for (int i = 0; i < res->count_connectors && !conn; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (c && c->connector_type == DRM_MODE_CONNECTOR_DSI && c->connection == DRM_MODE_CONNECTED && c->count_modes)
            conn = c;
        else if (c) drmModeFreeConnector(c);
    }
    if (!conn) return fail("no DSI connector");
    uint32_t crtc = 0; drmModeModeInfo mode = {0};
    drmModeEncoder *cur = conn->encoder_id ? drmModeGetEncoder(fd, conn->encoder_id) : NULL;
    if (cur && cur->crtc_id) {
        crtc = cur->crtc_id;
        drmModeCrtc *c = drmModeGetCrtc(fd, crtc);
        if (c && c->mode_valid) mode = c->mode;
        if (c) drmModeFreeCrtc(c);
    }
    if (!crtc) {
        for (int i = 0; i < conn->count_encoders && !crtc; i++) {
            drmModeEncoder *e = drmModeGetEncoder(fd, conn->encoders[i]);
            for (int j = 0; e && j < res->count_crtcs && !crtc; j++)
                if (e->possible_crtcs & (1u << j)) crtc = res->crtcs[j];
            if (e) drmModeFreeEncoder(e);
        }
    }
    if (!mode.vdisplay) {
        for (int i = 0; i < conn->count_modes; i++)
            if (conn->modes[i].hdisplay == W && conn->modes[i].vdisplay == H) {
                mode = conn->modes[i]; break;
            }
    }
    if (!crtc || mode.hdisplay != W || mode.vdisplay != H) {
        fprintf(stderr, "FAIL crtc/mode %u %dx%d\n", crtc, mode.hdisplay, mode.vdisplay); return 1;
    }
    printf("conn=%u crtc=%u mode=%s\n", conn->connector_id, crtc, mode.name);

    uint32_t hA = 0, hB = 0, fbA = 0, fbB = 0;
    if (drmPrimeFDToHandle(fd, a.fd, &hA)) return fail("prime A");
    if (drmPrimeFDToHandle(fd, b.fd, &hB)) return fail("prime B");
    uint32_t ha[4] = {hA}, hb[4] = {hB}, pitch[4] = {STRIDE}, off[4] = {0};
    if (drmModeAddFB2(fd, W, H, DRM_FORMAT_XRGB8888, ha, pitch, off, &fbA, 0)) return fail("addfb A");
    if (drmModeAddFB2(fd, W, H, DRM_FORMAT_XRGB8888, hb, pitch, off, &fbB, 0)) return fail("addfb B");
    printf("handles A=%u B=%u fbA=%u fbB=%u\n", hA, hB, fbA, fbB);

    if (drmModeSetCrtc(fd, crtc, fbA, 0, 0, &conn->connector_id, 1, &mode)) return fail("setcrtc A");
    printf("setcrtc A ok\n"); fflush(stdout);

    drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1);
    uint32_t auto_id = 0, auto_val = 0;
    drmModeObjectProperties *props = drmModeObjectGetProperties(fd, conn->connector_id, DRM_MODE_OBJECT_CONNECTOR);
    for (unsigned i = 0; props && i < props->count_props; i++) {
        drmModePropertyRes *pr = drmModeGetProperty(fd, props->props[i]);
        if (pr && !strcmp(pr->name, "autorefresh")) {
            auto_id = pr->prop_id;
            auto_val = props->prop_values[i];
        }
        if (pr) drmModeFreeProperty(pr);
    }
    printf("autorefresh prop=%u current=%u\n", auto_id, auto_val);
    if (auto_id) {
        drmModeAtomicReq *req = drmModeAtomicAlloc();
        if (req && drmModeAtomicAddProperty(req, conn->connector_id, auto_id, 2) >= 0) {
            int rc = drmModeAtomicCommit(fd, req, 0, NULL);
            printf("autorefresh set rc=%d errno=%d\n", rc, errno);
        }
        if (req) drmModeAtomicFree(req);
    } else {
        printf("autorefresh property not found\n");
    }
    if (drmModeSetCrtc(fd, crtc, fbB, 0, 0, &conn->connector_id, 1, &mode)) return fail("setcrtc B");
    printf("setcrtc B ok\n"); fflush(stdout);

    if (dup2(b.fd, 100) != 100) return fail("dup2 100");
    fcntl(100, F_SETFD, 0);
    int rc = system("/system/bin/sh -c '/system/bin/insmod /data/local/tmp/fbprobe.ko fb_fd=100'");
    printf("fbprobe rc=%d\n", rc); fflush(stdout);
    printf("READY pid=%d crtc=%u fb=%u\n", getpid(), crtc, fbB); fflush(stdout);

    if (animate) {
        /* Memory-only animation, no more DRM calls: proves whether autorefresh
           keeps scanning the framebuffer memory. */
        int flip = 0;
        for (;;) {
            usleep(500000);
            /* invert whole buffer crudely by drawing a big moving band */
            flip ^= 1;
            int top = flip ? 1200 : 200;
            for (int y = top; y < top + 180 && y < H; y++) {
                uint32_t *row = pb + (size_t)y * (STRIDE/4);
                for (int x = 100; x < W-100; x++) row[x] = flip ? 0x00ff0000 : 0x0000ff00;
            }
            for (int y = 0; y < 40; y++) {
                uint32_t *row = pb + (size_t)y * (STRIDE/4);
                for (int x = 0; x < W; x++) row[x] = flip ? 0x00ffff00 : 0x0000ffff;
            }
        }
    }
    for (;;) sleep(3600);
    return 0;
}
