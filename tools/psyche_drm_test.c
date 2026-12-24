// Standalone Xiaomi 12X (psyche) 1080x2400 OLED DRM/KMS + /dev/ion scanout verifier.
// Draws 8 vivid vertical color bars directly to /dev/dri/card0 via atomic modeset
// (single primary plane, no HarmonyOS framework needed) to prove physical panel light-up in 1s.
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>

struct psyche_ion_alloc_data {
    uint64_t len;
    uint32_t heap_id_mask;
    uint32_t flags;
    uint32_t fd;
    uint32_t unused;
};
struct psyche_ion_heap_data {
    char name[32];
    uint32_t type;
    uint32_t heap_id;
    uint32_t reserved[3];
};
struct psyche_ion_heap_query {
    uint32_t cnt;
    uint32_t reserved0;
    uint64_t heaps;
    uint32_t reserved1;
    uint32_t reserved2;
};
#define PSYCHE_ION_IOC_ALLOC      _IOWR('I', 0, struct psyche_ion_alloc_data)
#define PSYCHE_ION_IOC_HEAP_QUERY _IOWR('I', 8, struct psyche_ion_heap_query)

static int add_prop(int fd, drmModeAtomicReqPtr req, uint32_t obj_id, uint32_t obj_type,
                    const char *name, uint64_t val, int optional) {
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd, obj_id, obj_type);
    if (!props) return -1;
    int rc = -1;
    for (uint32_t i = 0; i < props->count_props; ++i) {
        drmModePropertyPtr p = drmModeGetProperty(fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, name)) {
            rc = drmModeAtomicAddProperty(req, obj_id, p->prop_id, val);
            drmModeFreeProperty(p);
            break;
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
    if (rc < 0 && !optional) {
        fprintf(stderr, "[psyche_drm_test] MISSING required prop %s on obj %u\n", name, obj_id);
    }
    return rc < 0 && optional ? 0 : rc;
}

static int alloc_ion_fd(uint64_t size) {
    int ion = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (ion < 0) { perror("open /dev/ion"); return -1; }
    uint32_t mask = 1U << 25;
    struct psyche_ion_heap_query q = {0};
    if (ioctl(ion, PSYCHE_ION_IOC_HEAP_QUERY, &q) == 0 && q.cnt > 0 && q.cnt <= 32) {
        struct psyche_ion_heap_data heaps[32];
        memset(heaps, 0, sizeof(heaps));
        q.heaps = (uint64_t)(uintptr_t)heaps;
        if (ioctl(ion, PSYCHE_ION_IOC_HEAP_QUERY, &q) == 0) {
            for (uint32_t i = 0; i < q.cnt; ++i) {
                if (heaps[i].type == 0) { mask = 1U << heaps[i].heap_id; break; }
            }
        }
    }
    struct psyche_ion_alloc_data req = { .len = size, .heap_id_mask = mask, .flags = 1 };
    if (ioctl(ion, PSYCHE_ION_IOC_ALLOC, &req) != 0) {
        perror("ION_IOC_ALLOC"); close(ion); return -1;
    }
    close(ion);
    return (int)req.fd;
}

int main(int argc, char **argv) {
    int hold_sec = (argc > 1) ? atoi(argv[1]) : 5;
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open /dev/dri/card0"); return 1; }
    if (drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) ||
        drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1)) {
        perror("drmSetClientCap"); return 2;
    }
    if (drmSetMaster(fd)) perror("drmSetMaster (continuing)");

    drmModeResPtr res = drmModeGetResources(fd);
    if (!res) { perror("drmModeGetResources"); return 3; }

    uint32_t conn_id = 0, crtc_id = 0, plane_id = 0, crtc_idx = 0;
    drmModeModeInfo mode;
    memset(&mode, 0, sizeof(mode));

    for (int i = 0; i < res->count_connectors && !conn_id; ++i) {
        drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c) continue;
        if (c->connection == DRM_MODE_CONNECTED && c->connector_type == DRM_MODE_CONNECTOR_DSI && c->count_modes > 0) {
            mode = c->modes[0];
            for (int m = 0; m < c->count_modes; ++m)
                if (c->modes[m].type & DRM_MODE_TYPE_PREFERRED) { mode = c->modes[m]; break; }
            conn_id = c->connector_id;
            for (int e = 0; e < c->count_encoders && !crtc_id; ++e) {
                drmModeEncoderPtr enc = drmModeGetEncoder(fd, c->encoders[e]);
                if (!enc) continue;
                for (int k = 0; k < res->count_crtcs; ++k)
                    if (enc->possible_crtcs & (1U << k)) { crtc_id = res->crtcs[k]; crtc_idx = k; break; }
                drmModeFreeEncoder(enc);
            }
        }
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(res);

    drmModePlaneResPtr pres = drmModeGetPlaneResources(fd);
    if (pres) {
        for (uint32_t i = 0; i < pres->count_planes && !plane_id; ++i) {
            drmModePlanePtr p = drmModeGetPlane(fd, pres->planes[i]);
            if (!p) continue;
            int has_abgr = 0, is_primary = 0;
            for (uint32_t j = 0; j < p->count_formats; ++j)
                if (p->formats[j] == DRM_FORMAT_ABGR8888) has_abgr = 1;
            drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd, p->plane_id, DRM_MODE_OBJECT_PLANE);
            if (props) {
                for (uint32_t j = 0; j < props->count_props; ++j) {
                    drmModePropertyPtr pr = drmModeGetProperty(fd, props->props[j]);
                    if (pr) {
                        if (!strcmp(pr->name, "type") && props->prop_values[j] == DRM_PLANE_TYPE_PRIMARY) is_primary = 1;
                        drmModeFreeProperty(pr);
                    }
                }
                drmModeFreeObjectProperties(props);
            }
            if (has_abgr && is_primary && (p->possible_crtcs & (1U << crtc_idx))) plane_id = p->plane_id;
            drmModeFreePlane(p);
        }
        drmModeFreePlaneResources(pres);
    }

    printf("[psyche_drm_test] DSI=%u CRTC=%u PLANE=%u mode=%ux%u@%u\n",
           conn_id, crtc_id, plane_id, mode.hdisplay, mode.vdisplay, mode.vrefresh);
    if (!conn_id || !crtc_id || !plane_id) return 4;

    uint32_t stride = ((mode.hdisplay * 4) + 255U) & ~255U;
    uint64_t size = ((uint64_t)stride * mode.vdisplay + 4095ULL) & ~4095ULL;
    int dmabuf = alloc_ion_fd(size);
    if (dmabuf < 0) return 5;

    uint32_t *pix = (uint32_t *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf, 0);
    if (pix == MAP_FAILED) { perror("mmap dmabuf"); return 6; }
    static const uint32_t bars[8] = {
        0xFFFFFFFF, 0xFF00FFFF, 0xFFFFFF00, 0xFF00FF00,
        0xFFFF00FF, 0xFF0000FF, 0xFFFF0000, 0xFF202020
    };
    for (uint32_t y = 0; y < mode.vdisplay; ++y) {
        uint32_t *row = (uint32_t *)((uint8_t *)pix + (size_t)y * stride);
        for (uint32_t x = 0; x < mode.hdisplay; ++x)
            row[x] = bars[(x * 8) / mode.hdisplay];
    }
    munmap(pix, size);

    uint32_t handle = 0, fb = 0, blob = 0;
    if (drmPrimeFDToHandle(fd, dmabuf, &handle)) { perror("drmPrimeFDToHandle"); return 7; }
    uint32_t handles[4] = { handle, 0, 0, 0 }, pitches[4] = { stride, 0, 0, 0 }, offsets[4] = { 0, 0, 0, 0 };
    if (drmModeAddFB2(fd, mode.hdisplay, mode.vdisplay, DRM_FORMAT_ABGR8888, handles, pitches, offsets, &fb, 0)) {
        perror("drmModeAddFB2"); return 8;
    }
    if (drmModeCreatePropertyBlob(fd, &mode, sizeof(mode), &blob)) { perror("CreatePropertyBlob"); return 9; }

    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    add_prop(fd, req, conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", crtc_id, 0);
    add_prop(fd, req, crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID", blob, 0);
    add_prop(fd, req, crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE", 1, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID", fb, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_ID", crtc_id, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "SRC_X", 0, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "SRC_Y", 0, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "SRC_W", (uint64_t)mode.hdisplay << 16, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "SRC_H", (uint64_t)mode.vdisplay << 16, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_X", 0, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_Y", 0, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_W", mode.hdisplay, 0);
    add_prop(fd, req, plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_H", mode.vdisplay, 0);

    int rc = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);
    printf("[psyche_drm_test] drmModeAtomicCommit rc=%d errno=%d (%s)\n", rc, rc ? errno : 0, rc ? strerror(errno) : "OK");
    if (rc == 0) {
        int bl = open("/sys/class/backlight/panel0-backlight/brightness", O_WRONLY);
        if (bl >= 0) { (void)write(bl, "2400\n", 5); close(bl); }
        printf("[psyche_drm_test] COLOR_BARS_DISPLAYED hold=%ds\n", hold_sec);
        fflush(stdout);
        sleep(hold_sec > 0 ? hold_sec : 1);
    }
    drmModeAtomicFree(req);
    drmModeRmFB(fd, fb);
    drmModeDestroyPropertyBlob(fd, blob);
    close(dmabuf);
    close(fd);
    return rc ? 10 : 0;
}
