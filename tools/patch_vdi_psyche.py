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

    # Lock Xiaomi 12X SM8250 4.19 DSI cmd-mode panel to its single preferred refresh rate
    # so render_service does not thrash 120->90->60->120 Hz ALLOW_MODESET mid-animation
    # (which produces horizontal tear/glitch strips across the panel during UI transitions).
    old_modes = (
        "            for (int m = 0; m < c->count_modes; ++m) {\n"
        "                const auto &candidate = c->modes[m];\n"
        "                if (candidate.hdisplay != mode.hdisplay || candidate.vdisplay != mode.vdisplay || !candidate.vrefresh) continue;\n"
        "                if (!memcmp(&candidate, &mode, sizeof(mode))) selectedMode = displayModes.size();\n"
        "                displayModes.push_back(candidate);\n"
        "            }"
    )
    new_modes = (
        "            displayModes.push_back(mode);\n"
        "            selectedMode = 0;"
    )
    assert old_modes in src, "composer_vdi.cpp displayModes loop not found!"
    src = src.replace(old_modes, new_modes, 1)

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
        "            static bool loggedSwVsync = false;\n"
        "            if (!loggedSwVsync) { loggedSwVsync = true; Ace5Log(\"hardware vsync wait failed errno=%d; psyche software vsync fallback\", errno); }\n"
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

    # Xiaomi 12X (psyche) is a single-LM 1080x2400 phone display: use single primary plane
    # instead of Xiaomi Pad 6S Pro's 3048x2032 dual-half split, and make color_fill optional.
    old_split = """    // Partition the source exactly; no gap or duplicated column at the seam.
    const int leftSourceWidth = crop.w / 2;
    for (unsigned half = 0; half < 2; ++half) {
        const uint32_t target = half ? secondPlane : plane;
        const int sourceX = crop.x + (half ? leftSourceWidth : 0);
        const int sourceWidth = half ? crop.w - leftSourceWidth : leftSourceWidth;
        const uint32_t outputWidth = mode.hdisplay / 2;
        PROP(target, DRM_MODE_OBJECT_PLANE, "FB_ID", fb);
        PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_ID", crtc);
        PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_X", uint64_t(sourceX) << 16);
        PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_Y", uint64_t(crop.y) << 16);
        PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_W", uint64_t(sourceWidth) << 16);
        PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_H", uint64_t(crop.h) << 16);
        PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_X", half * outputWidth);
        PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_Y", 0);
        PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_W", outputWidth);
        PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_H", mode.vdisplay);
        PROP(target, DRM_MODE_OBJECT_PLANE, "color_fill", 0);
        if (opaque || planeRulesApplied) valid &= PlaneBlendProperties(request, half, opaque);
    }"""
    new_split = """    // Xiaomi 12X (psyche): single primary plane scanout for <=2048px phone panels
    if (mode.hdisplay <= 2048) {
        PROP(plane, DRM_MODE_OBJECT_PLANE, "FB_ID", fb);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "CRTC_ID", crtc);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "SRC_X", uint64_t(crop.x) << 16);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "SRC_Y", uint64_t(crop.y) << 16);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "SRC_W", uint64_t(crop.w) << 16);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "SRC_H", uint64_t(crop.h) << 16);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "CRTC_X", 0);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "CRTC_Y", 0);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "CRTC_W", mode.hdisplay);
        PROP(plane, DRM_MODE_OBJECT_PLANE, "CRTC_H", mode.vdisplay);
        (void)Property(request, plane, DRM_MODE_OBJECT_PLANE, "color_fill", 0);
        if (opaque || planeRulesApplied) (void)PlaneBlendProperties(request, 0, opaque);
    } else {
        const int leftSourceWidth = crop.w / 2;
        for (unsigned half = 0; half < 2; ++half) {
            const uint32_t target = half ? secondPlane : plane;
            const int sourceX = crop.x + (half ? leftSourceWidth : 0);
            const int sourceWidth = half ? crop.w - leftSourceWidth : leftSourceWidth;
            const uint32_t outputWidth = mode.hdisplay / 2;
            PROP(target, DRM_MODE_OBJECT_PLANE, "FB_ID", fb);
            PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_ID", crtc);
            PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_X", uint64_t(sourceX) << 16);
            PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_Y", uint64_t(crop.y) << 16);
            PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_W", uint64_t(sourceWidth) << 16);
            PROP(target, DRM_MODE_OBJECT_PLANE, "SRC_H", uint64_t(crop.h) << 16);
            PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_X", half * outputWidth);
            PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_Y", 0);
            PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_W", outputWidth);
            PROP(target, DRM_MODE_OBJECT_PLANE, "CRTC_H", mode.vdisplay);
            (void)Property(request, target, DRM_MODE_OBJECT_PLANE, "color_fill", 0);
            if (opaque || planeRulesApplied) valid &= PlaneBlendProperties(request, half, opaque);
        }
    }"""
    assert old_split in src, "composer_vdi.cpp ScanoutProperties split block not found!"
    src = src.replace(old_split, new_split, 1)

    # Log fence poll errors + first 5 Submit() commits, and energize panel0-backlight once
    # right after the first successful DRM atomic commit (SM8250 BL_UPDATE_DELAY_UNTIL_FIRST_FRAME).
    old_fence_poll = """    if (client.fence >= 0) {
        pollfd p{client.fence, POLLIN, 0}; int rc;
        do { rc = poll(&p, 1, 1000); } while (rc < 0 && errno == EINTR);
        if (rc <= 0 || !(p.revents & POLLIN)) return FAIL;
    }"""
    new_fence_poll = """    if (client.fence >= 0) {
        pollfd p{client.fence, POLLIN, 0}; int rc;
        do { rc = poll(&p, 1, 1000); } while (rc < 0 && errno == EINTR);
        if (rc <= 0 || !(p.revents & POLLIN)) {
            Ace5Log("PSYCHE_SUBMIT fence poll failed fd=%d rc=%d revents=0x%x errno=%d",
                client.fence, rc, p.revents, errno);
            return FAIL;
        }
    }"""
    assert old_fence_poll in src, "composer_vdi.cpp client.fence poll block not found!"
    src = src.replace(old_fence_poll, new_fence_poll, 1)

    old_post_commit = """    if (!rc && !testOnly) { ++frameAtomicTotal; frameAtomicEnd = timing[4]; }"""
    new_post_commit = """    if (!testOnly) {
        static unsigned psycheCommitLogs = 0;
        if (psycheCommitLogs < 5 || rc) {
            ++psycheCommitLogs;
            Ace5Log("PSYCHE_SUBMIT #%u fb=%u %dx%d fmt=%d rc=%d errno=%d",
                psycheCommitLogs, fb, b.width, b.height, b.format, rc, rc ? errno : 0);
        }
    }
    if (!rc && !testOnly) {
        ++frameAtomicTotal; frameAtomicEnd = timing[4];
        static bool psycheBlPrimed = false;
        if (!psycheBlPrimed) {
            psycheBlPrimed = true;
            int blfd = open("/sys/class/backlight/panel0-backlight/brightness", O_WRONLY | O_CLOEXEC);
            if (blfd >= 0) { (void)write(blfd, "2400\\n", 5); close(blfd); }
            Ace5Log("PSYCHE_FIRST_FRAME_BL_PRIMED blfd=%d", blfd);
        }
    }"""
    assert old_post_commit in src, "composer_vdi.cpp post-commit anchor not found!"
    src = src.replace(old_post_commit, new_post_commit, 1)

    # Fix physical dimensions (SM8250 DSI reports 654x1454 in 0.1mm -> 65x145 mm) and
    # export HDI v1.4/v1.5 GetDisplayConnectionType (INTERNAL=0) & GetDisplayClientTargetProperty.
    old_cap = """extern "C" int32_t GetDisplayCapability(uint32_t id, DisplayCapability &info)
{
    DEVICE_LOCK(id); info = {}; info.name = "Sheng DSI"; // The donor directly casts the HDI value to GraphicInterfaceType, which
    // includes UNKNOWN=0. Its live dump identified 9 as VGA; MIPI is 10.
    info.type = static_cast<decltype(info.type)>(10);
    info.phyWidth = mmWidth; info.phyHeight = mmHeight; info.supportLayers = 64;
    return OK;
}"""
    new_cap = """extern "C" int32_t GetDisplayCapability(uint32_t id, DisplayCapability &info)
{
    DEVICE_LOCK(id); info = {}; info.name = "Psyche DSI";
    info.type = static_cast<decltype(info.type)>(2); // DISP_INTF_LCD (built-in)
    info.phyWidth = mmWidth > 300 ? mmWidth / 10 : (mmWidth ? mmWidth : 65);
    info.phyHeight = mmHeight > 300 ? mmHeight / 10 : (mmHeight ? mmHeight : 145);
    info.supportLayers = 64;
    return OK;
}
extern "C" int32_t GetDisplayConnectionType(uint32_t id, uint32_t &outType)
{
    DEVICE_LOCK(id);
    outType = 0; // DISPLAY_CONNECTION_TYPE_INTERNAL
    return OK;
}
extern "C" int32_t GetDisplayClientTargetProperty(uint32_t id, int32_t &pixelFormat, int32_t &dataspace)
{
    DEVICE_LOCK(id);
    pixelFormat = 12; // PIXEL_FMT_RGBA_8888
    dataspace = 0;
    return OK;
}"""
    assert old_cap in src, "composer_vdi.cpp GetDisplayCapability block not found!"
    src = src.replace(old_cap, new_cap, 1)

    # Fix SM8250 4.19 sleep/wake black-screen bug:
    # 1) BlackPowerOn() opened /dev/dma_heap/system (missing on 4.19 -> always FAIL).
    # 2) SetDisplayPowerStatus(OFF) tore down CRTC ACTIVE=0/MODE_ID=0 and touched secondPlane,
    #    after which SM8250 4.19 DSI failed to re-enable on POWER_STATUS_ON!
    # Keep CRTC/DSI routing alive across OFF/ON on single-plane psyche and gate via backlight +
    # requestedPowerOn so wake-up is 100% instant and never gets stuck black.
    old_power = """extern "C" int32_t SetDisplayPowerStatus(uint32_t id, V::DispPowerStatus status)
{
    DEVICE_LOCK(id);
    if (status != V::POWER_STATUS_ON && status != V::POWER_STATUS_OFF) return UNSUPPORTED;
    bool active;
    if (Active(active)) return FAIL;
    bool wanted = status == V::POWER_STATUS_ON;
    if (active == wanted) {
        requestedPowerOn = wanted;
        loggedOffSubmission = false;
        if (!wanted) { directRelease.Reset(); preparedDirectLayer = 0; directReleaseUnavailable = false; }
        return OK;
    }
    const bool previousRequest = requestedPowerOn;
    // ON must be able to submit the retained client buffer. Restore the prior
    // request if the atomic power transition fails, instead of claiming success.
    if (wanted) requestedPowerOn = true;
    int result;
    if (wanted) result = client.value.fd >= 0 ? Submit(false) : BlackPowerOn();
    else {
        auto *request = drmModeAtomicAlloc();
        if (!request) return FAIL;
        // SHENG_FULL_POWER_OFF_V1: detach all objects, so reactivation
        // rebuilds the complete routing state instead of retaining a mode.
        bool valid = true;
        for (uint32_t target : {plane, secondPlane}) {
            valid &= Property(request, target, DRM_MODE_OBJECT_PLANE, "FB_ID", 0) >= 0;
            valid &= Property(request, target, DRM_MODE_OBJECT_PLANE, "CRTC_ID", 0) >= 0;
        }
        valid &= Property(request, connector, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", 0) >= 0;
        valid &= Property(request, crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE", 0) >= 0;
        valid &= Property(request, crtc, DRM_MODE_OBJECT_CRTC, "MODE_ID", 0) >= 0;
        result = valid ? drmModeAtomicCommit(drm, request, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) : FAIL;
        drmModeAtomicFree(request);
        if (!result && currentFb) { drmModeRmFB(drm, currentFb); currentFb = 0; }
    }
    if (!result) {
        requestedPowerOn = wanted;
        loggedOffSubmission = false;
        if (!wanted) { directRelease.Reset(); preparedDirectLayer = 0; directReleaseUnavailable = false; }
    } else {
        requestedPowerOn = previousRequest;
    }
    Ace5Log("power requested=%d result=%d latched_on=%d", int(status), result, requestedPowerOn);
    return result == 0 ? OK : FAIL;
}"""
    new_power = """extern "C" int32_t SetDisplayPowerStatus(uint32_t id, V::DispPowerStatus status)
{
    DEVICE_LOCK(id);
    if (status != V::POWER_STATUS_ON && status != V::POWER_STATUS_OFF) return UNSUPPORTED;
    bool wanted = status == V::POWER_STATUS_ON;
    requestedPowerOn = wanted;
    loggedOffSubmission = false;
    if (!wanted) {
        directRelease.Reset(); preparedDirectLayer = 0; directReleaseUnavailable = false;
        int blfd = open("/sys/class/backlight/panel0-backlight/brightness", O_WRONLY | O_CLOEXEC);
        if (blfd >= 0) { (void)write(blfd, "0\\n", 2); close(blfd); }
    } else {
        int blfd = open("/sys/class/backlight/panel0-backlight/brightness", O_WRONLY | O_CLOEXEC);
        if (blfd >= 0) { (void)write(blfd, "2400\\n", 5); close(blfd); }
        if (client.value.fd >= 0) (void)Submit(false);
    }
    Ace5Log("psyche power requested=%d latched_on=%d", int(status), requestedPowerOn);
    return OK;
}"""
    assert old_power in src, "composer_vdi.cpp SetDisplayPowerStatus block not found!"
    src = src.replace(old_power, new_power, 1)

    old_get_power = """extern "C" int32_t GetDisplayPowerStatus(uint32_t id, V::DispPowerStatus &status)
{
    DEVICE_LOCK(id); bool active;
    if (Active(active)) return FAIL;
    status = active ? V::POWER_STATUS_ON : V::POWER_STATUS_OFF;
    return OK;
}"""
    new_get_power = """extern "C" int32_t GetDisplayPowerStatus(uint32_t id, V::DispPowerStatus &status)
{
    DEVICE_LOCK(id);
    status = requestedPowerOn ? V::POWER_STATUS_ON : V::POWER_STATUS_OFF;
    return OK;
}"""
    assert old_get_power in src, "composer_vdi.cpp GetDisplayPowerStatus block not found!"
    src = src.replace(old_get_power, new_get_power, 1)

    path.write_text(src, encoding="utf-8")
    print(f"Patched {path} for Xiaomi 12X single-plane 1080x2400 + sw-vsync + BL + safe wake/sleep + HDI1.4/1.5 OK")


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
    // Uncached / write-combined ION memory on SM8250 4.19: Qualcomm SDE DPU is not
    // CPU-cache-coherent, so ION_FLAG_CACHED leaves unflushed horizontal cacheline strips.
    req.flags = 0;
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

    # Turnip fdl6_layout aligns YUV chroma slice height to 4 rows (e.g., 1280x2340 NV12
    # needs 4498432 bytes instead of 4497408). Pad YUV chroma height to multiple of 4.
    old_yuv_sz = "    if (yuv) size += uint64_t(stride) * (height / 2);"
    new_yuv_sz = "    if (yuv) size += uint64_t(stride) * (((height / 2) + 3) & ~3U);"
    assert old_yuv_sz in src, "buffer_vdi.cpp yuv size line not found!"
    src = src.replace(old_yuv_sz, new_yuv_sz, 1)

    path.write_text(src, encoding="utf-8")
    print(f"Patched {path} with Linux 4.19 /dev/ion fallback + NV12 4-row chroma pad OK")


def patch_pal_client(path: Path) -> None:
    """Replace AnyHarmonyOSNext's Android PAL socket IPC with Xiaomi 12X's direct
    Linux ALSA PCM (/dev/snd/pcmC0D0p) + dual CS35L41 stereo mixer backend."""
    src_path = Path(__file__).resolve().parent / "psyche_alsa_pal_client.c"
    assert src_path.is_file(), f"missing {src_path}"
    path.write_text(src_path.read_text(encoding="utf-8"), encoding="utf-8")
    print(f"Replaced {path} with direct ALSA + dual CS35L41 backend OK")


def patch_battery_charge_adapter(path: Path) -> None:
    """On Xiaomi 12X (SM8250 4.19), /sys/class/qcom-battery/ does not exist; only
    /sys/class/power_supply/usb/online and /sys/class/power_supply/battery/* exist.
    Keep ReadFacts() succeeding when qcom-battery is absent so ChargeAdapter reports
    CHARGE_TYPE_WIRED_NORMAL cleanly while stock libbattery_interface_service_2.0.z.so
    reads real capacity/status/voltage/current/temp from /sys/class/power_supply/battery."""
    src = path.read_text(encoding="utf-8")
    old_fn = """bool ReadFacts(Facts& facts)
{
    if (!ReadNumber(ONLINE, facts.online) || facts.online > 1) {
        return false;
    }
    if (facts.online == 0) {
        return true;
    }
    return ReadNumber(std::string(ROOT) + "authentic", facts.authentic) &&
        facts.authentic <= 1 &&
        ReadNumber(std::string(ROOT) + "pd_verifed", facts.verified) &&
        facts.verified <= 1 &&
        ReadNumber(std::string(ROOT) + "quick_charge_type", facts.quickType) &&
        ReadNumber(std::string(ROOT) + "power_max", facts.powerW) &&
        ReadText(std::string(ROOT) + "real_type", facts.realType);
}"""
    new_fn = """bool ReadFacts(Facts& facts)
{
    if (!ReadNumber(ONLINE, facts.online) || facts.online > 1) {
        return false;
    }
    if (facts.online == 0) {
        return true;
    }
    if (!ReadNumber(std::string(ROOT) + "authentic", facts.authentic) ||
        facts.authentic > 1 ||
        !ReadNumber(std::string(ROOT) + "pd_verifed", facts.verified) ||
        facts.verified > 1 ||
        !ReadNumber(std::string(ROOT) + "quick_charge_type", facts.quickType) ||
        !ReadNumber(std::string(ROOT) + "power_max", facts.powerW) ||
        !ReadText(std::string(ROOT) + "real_type", facts.realType)) {
        facts.authentic = 0;
        facts.verified = 0;
        facts.quickType = 0;
        facts.powerW = 0;
        facts.realType.clear();
    }
    return true;
}"""
    assert old_fn in src, "battery_charge_adapter.cpp ReadFacts block not found!"
    src = src.replace(old_fn, new_fn, 1)
    path.write_text(src, encoding="utf-8")
    print(f"Patched {path} for SM8250 4.19 power_supply fallback OK")


if __name__ == "__main__":
    sheng_dir = Path(sys.argv[1])
    patch_composer(sheng_dir / "compat/display/composer_vdi.cpp")
    patch_buffer(sheng_dir / "compat/display/buffer_vdi.cpp")
    patch_pal_client(sheng_dir / "compat/audio/pal_client.c")
    patch_battery_charge_adapter(sheng_dir / "compat/battery/battery_charge_adapter.cpp")
