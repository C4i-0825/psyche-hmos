#!/usr/bin/env python3
"""Patch AnyHarmonyOSNext display VDI sources for Xiaomi 12X (psyche):
1) composer_vdi.cpp: remove hardcoded 3048x2032 tablet check -> support 1080x2400 OLED
2) buffer_vdi.cpp: add Linux 4.19 /dev/ion (ION_IOC_HEAP_QUERY + ION_IOC_ALLOC) fallback when /dev/dma_heap/system is absent
"""
import sys
from pathlib import Path


def patch_composer(path: Path) -> None:
    src = path.read_text(encoding="utf-8")
    old_check = "if (!connector || !crtc || !plane || !secondPlane || mode.hdisplay != 3048 || mode.vdisplay != 2032 || drmModeCreatePropertyBlob(drm, &mode, sizeof(mode), &modeBlob))"
    new_check = "if (!connector || !crtc || !plane || mode.hdisplay == 0 || mode.vdisplay == 0 || drmModeCreatePropertyBlob(drm, &mode, sizeof(mode), &modeBlob))"
    assert old_check in src, "composer_vdi.cpp resolution check not found!"
    src = src.replace(old_check, new_check, 1)

    src = src.replace("client.value.width = 3048; client.value.height = 2032;",
                      "client.value.width = 1080; client.value.height = 2400;")
    src = src.replace("client.value.stride = 12288; client.value.size = 12288 * 2032;",
                      "client.value.stride = 4352; client.value.size = 4352 * 2400;")
    src = src.replace("clientCrop = {0, 0, 3048, 2032};",
                      "clientCrop = {0, 0, 1080, 2400};")
    src = src.replace("mode = {}; mode.hdisplay = 3048; mode.vdisplay = 2032; mode.vrefresh = 120;",
                      "mode = {}; mode.hdisplay = 1080; mode.vdisplay = 2400; mode.vrefresh = 120;")
    # msm 4.19 cmd-mode DSI: drmWaitVBlank returns EINVAL until the CRTC is enabled by the
    # first atomic commit, but render_service only commits after a vsync -> deadlock.
    # Fall back to a CLOCK_MONOTONIC software vsync until hardware vblank becomes available.
    old_vsync = (
        "        if (rc) {\n"
        "            if (++errors <= 4) Ace5Log(\"hardware vsync wait failed errno=%d\", errno);\n"
        "            usleep(20000); continue;\n"
        "        }\n"
        "        errors = 0;\n"
        "        uint64_t timestamp = uint64_t(wait.reply.tval_sec) * 1000000000ULL +\n"
        "            uint64_t(wait.reply.tval_usec) * 1000ULL;\n"
    )
    new_vsync = (
        "        uint64_t timestamp;\n"
        "        if (rc) {\n"
        "            if (++errors <= 4) Ace5Log(\"hardware vsync wait failed errno=%d; psyche software vsync fallback\", errno);\n"
        "            uint64_t softPeriod;\n"
        "            { std::lock_guard<std::mutex> state(vsyncMutex); softPeriod = vsyncPeriod ? vsyncPeriod : 16666667ULL; }\n"
        "            static uint64_t softNext = 0;\n"
        "            uint64_t nowNs = MonotonicNs();\n"
        "            if (!softNext || softNext + softPeriod < nowNs) softNext = nowNs;\n"
        "            softNext += softPeriod;\n"
        "            timespec ts{ time_t(softNext / 1000000000ULL), long(softNext % 1000000000ULL) };\n"
        "            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}\n"
        "            timestamp = softNext;\n"
        "            wait.reply.sequence = previousHardwareSequence + 1;\n"
        "        } else {\n"
        "            errors = 0;\n"
        "            timestamp = uint64_t(wait.reply.tval_sec) * 1000000000ULL +\n"
        "                uint64_t(wait.reply.tval_usec) * 1000ULL;\n"
        "        }\n"
    )
    assert old_vsync in src, "composer_vdi.cpp VsyncLoop block not found!"
    src = src.replace(old_vsync, new_vsync, 1)
    if "#include <time.h>" not in src:
        src = "#include <time.h>\n" + src

    path.write_text(src, encoding="utf-8")
    print(f"Patched {path} for Xiaomi 12X 1080x2400 + software vsync fallback OK")


ION_HELPER = r'''
// Linux 4.19 Qualcomm SM8250 /dev/ion fallback when /dev/dma_heap/system is absent
struct PsycheIonAllocData {
    uint64_t len;
    uint32_t heap_id_mask;
    uint32_t flags;
    uint32_t fd;
    uint32_t unused;
};
struct PsycheIonHeapData {
    char name[32];
    uint32_t type;
    uint32_t heap_id;
    uint32_t reserved0;
    uint32_t reserved1;
    uint32_t reserved2;
};
struct PsycheIonHeapQuery {
    uint32_t cnt;
    uint32_t reserved0;
    uint64_t heaps;
    uint32_t reserved1;
    uint32_t reserved2;
};
#define PSYCHE_ION_IOC_ALLOC      _IOWR('I', 0, PsycheIonAllocData)
#define PSYCHE_ION_IOC_HEAP_QUERY _IOWR('I', 8, PsycheIonHeapQuery)
#define PSYCHE_ION_FLAG_CACHED    1U

static int PsycheAllocDmaBufFd(uint64_t size)
{
    int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    if (heap >= 0) {
        dma_heap_allocation_data request{};
        request.len = size;
        request.fd_flags = O_RDWR | O_CLOEXEC;
        int rc = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &request);
        int allocError = errno;
        close(heap);
        if (rc == 0) return static_cast<int>(request.fd);
        Ace5Log("AllocMem dma_heap ioctl errno=%d size=%llu", allocError, (unsigned long long)size);
        return -1;
    }

    int ion = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (ion < 0) {
        Ace5Log("AllocMem open /dev/ion failed errno=%d", errno);
        return -1;
    }
    uint32_t heapMask = 1U << 25; // QCOM 4.19 ION_SYSTEM_HEAP_ID default
    PsycheIonHeapQuery q{};
    if (ioctl(ion, PSYCHE_ION_IOC_HEAP_QUERY, &q) == 0 && q.cnt > 0 && q.cnt <= 32) {
        PsycheIonHeapData heaps[32]{};
        q.heaps = reinterpret_cast<uint64_t>(heaps);
        if (ioctl(ion, PSYCHE_ION_IOC_HEAP_QUERY, &q) == 0) {
            for (uint32_t i = 0; i < q.cnt; ++i) {
                if (heaps[i].type == 0) { // ION_HEAP_TYPE_SYSTEM
                    heapMask = 1U << heaps[i].heap_id;
                    break;
                }
            }
        }
    }
    PsycheIonAllocData req{};
    req.len = size;
    req.heap_id_mask = heapMask;
    req.flags = PSYCHE_ION_FLAG_CACHED;
    int rc = ioctl(ion, PSYCHE_ION_IOC_ALLOC, &req);
    int allocErr = errno;
    close(ion);
    if (rc != 0) {
        Ace5Log("AllocMem ION_IOC_ALLOC failed errno=%d mask=0x%x size=%llu",
            allocErr, heapMask, (unsigned long long)size);
        return -1;
    }
    return static_cast<int>(req.fd);
}
'''


def patch_buffer(path: Path) -> None:
    src = path.read_text(encoding="utf-8")
    anchor_inc = "#include <unistd.h>\n"
    assert anchor_inc in src, "buffer_vdi.cpp include anchor not found!"
    src = src.replace(anchor_inc, anchor_inc + "#include <cstdint>\n", 1)

    anchor_cls = "class LinearBuffer final : public IDisplayBufferVdi {"
    assert anchor_cls in src, "buffer_vdi.cpp LinearBuffer anchor not found!"
    src = src.replace(anchor_cls, ION_HELPER + "\n" + anchor_cls, 1)

    old_alloc = """        int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (heap < 0) {
            const int openError = errno;
            struct stat st{};
            const int statResult = stat("/dev/dma_heap/system", &st);
            const int statError = statResult ? errno : 0;
            char context[160]{};
            const ssize_t contextLength = getxattr("/dev/dma_heap/system", "security.selinux", context, sizeof(context)-1);
            const int contextError = contextLength < 0 ? errno : 0;
            Ace5Log("AllocMem heap open errno=%d stat=%d stat_errno=%d uid=%u gid=%u mode=%o context=%s context_errno=%d",
                openError, statResult, statError, st.st_uid, st.st_gid, st.st_mode & 07777, context, contextError);
            return FAIL;
        }
        dma_heap_allocation_data request{};
        request.len = size; request.fd_flags = O_RDWR | O_CLOEXEC;
        int rc = ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &request);
        int allocError = errno;
        close(heap);
        if (rc) { Ace5Log("AllocMem heap ioctl errno=%d size=%llu", allocError,
            (unsigned long long)size); return FAIL; }
        auto *h = static_cast<BufferHandle *>(calloc(1, sizeof(BufferHandle)));
        if (!h) { close(request.fd); return FAIL; }
        h->fd = request.fd;"""

    new_alloc = """        int bufFd = PsycheAllocDmaBufFd(size);
        if (bufFd < 0) return FAIL;
        auto *h = static_cast<BufferHandle *>(calloc(1, sizeof(BufferHandle)));
        if (!h) { close(bufFd); return FAIL; }
        h->fd = bufFd;"""

    assert old_alloc in src, "buffer_vdi.cpp alloc block not found!"
    src = src.replace(old_alloc, new_alloc, 1)
    path.write_text(src, encoding="utf-8")
    print(f"Patched {path} with Linux 4.19 /dev/ion fallback OK")


if __name__ == "__main__":
    sheng_dir = Path(sys.argv[1])
    patch_composer(sheng_dir / "compat/display/composer_vdi.cpp")
    patch_buffer(sheng_dir / "compat/display/buffer_vdi.cpp")
