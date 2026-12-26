#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>

extern int dprintf(int fd, const char *fmt, ...);
extern void *dlopen(const char *filename, int flag);
extern void *dlsym(void *handle, const char *symbol);
extern char *dlerror(void);
extern int usleep(unsigned int usec);
extern void _exit(int status);
extern int close(int fd);

#define RTLD_NOW 2

#define HAL_PIXEL_FORMAT_YCbCr_420_888           0x23
#define GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN   (1ULL << 1)
#define GRALLOC1_PRODUCER_USAGE_CPU_READ_OFTEN   (1ULL << 1)
#define GRALLOC1_PRODUCER_USAGE_CAMERA           (1ULL << 17)
#define GRALLOC_USAGE_SW_READ_OFTEN              0x00000003U

#define PSYCHE_CAM_SHM_MAGIC 0x5043414DU
#define PSYCHE_CAM_MAX_DATA  (1920U * 1080U * 3U / 2U)

struct PsycheCamShm {
    volatile uint32_t magic;
    volatile uint32_t cmd_active;
    volatile uint32_t req_width;
    volatile uint32_t req_height;
    volatile uint32_t cur_width;
    volatile uint32_t cur_height;
    volatile uint32_t state;       /* 0=idle, 1=streaming, 2=error */
    volatile uint32_t write_seq;   /* odd while writing, even when stable */
    volatile uint64_t frame_seq;
    volatile uint64_t timestamp_ns;
    volatile uint32_t format;      /* 1=NV21 (Y + VU) */
    volatile uint32_t y_size;
    volatile uint32_t uv_size;
    volatile uint32_t req_cam_id;  /* 0=rear IMX766, 1=front OV32B40 */
    uint8_t data[PSYCHE_CAM_MAX_DATA];
};

struct hw_module_methods_t {
    int (*open)(const void *module, const char *id, void **device);
};

struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    struct hw_module_methods_t *methods;
    void *dso;
    uint64_t reserved[32 - 7];
};

struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t *module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t *device);
};

typedef uint64_t gralloc1_buffer_descriptor_t;
typedef void (*gralloc1_function_pointer_t)(void);

struct gralloc1_rect_t {
    int32_t left;
    int32_t top;
    int32_t width;
    int32_t height;
};

struct android_flex_plane_t {
    uint8_t *top_left;
    int32_t component;
    int32_t bits_per_component;
    int32_t bits_used;
    int32_t h_increment;
    int32_t v_increment;
    int32_t h_subsampling;
    int32_t v_subsampling;
};

struct android_flex_layout_t {
    int32_t format;
    uint32_t num_planes;
    struct android_flex_plane_t *planes;
};

struct gralloc1_device_t {
    struct hw_device_t common;
    void (*getCapabilities)(struct gralloc1_device_t *, uint32_t *, int32_t *);
    gralloc1_function_pointer_t (*getFunction)(struct gralloc1_device_t *, int32_t);
};

typedef int32_t (*PFN_CREATE_DESC)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t *);
typedef int32_t (*PFN_DESTROY_DESC)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t);
typedef int32_t (*PFN_SET_USAGE)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t, uint64_t);
typedef int32_t (*PFN_SET_DIMS)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t, uint32_t, uint32_t);
typedef int32_t (*PFN_SET_FMT)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t, int32_t);
typedef int32_t (*PFN_ALLOCATE)(struct gralloc1_device_t *, uint32_t, const gralloc1_buffer_descriptor_t *, const void **);
typedef int32_t (*PFN_RELEASE)(struct gralloc1_device_t *, const void *);
typedef int32_t (*PFN_LOCK_FLEX)(struct gralloc1_device_t *, const void *, uint64_t, uint64_t,
                                 const struct gralloc1_rect_t *, struct android_flex_layout_t *, int32_t);
typedef int32_t (*PFN_UNLOCK)(struct gralloc1_device_t *, const void *, int32_t *);

struct camera_info {
    int facing;
    int orientation;
    uint32_t device_version;
    const void *static_camera_characteristics;
    int resource_cost;
    char **conflicting_devices;
    size_t conflicting_devices_length;
};

struct camera_module_callbacks_t {
    void (*camera_device_status_change)(const struct camera_module_callbacks_t *, int, int);
    void (*torch_mode_status_change)(const struct camera_module_callbacks_t *, const char *, int);
};

struct camera_module_t {
    struct hw_module_t common;
    int (*get_number_of_cameras)(void);
    int (*get_camera_info)(int camera_id, struct camera_info *info);
    int (*set_callbacks)(const struct camera_module_callbacks_t *callbacks);
    void (*get_vendor_tag_ops)(void *ops);
    int (*open_legacy)(const struct hw_module_t *module, const char *id, uint32_t halVersion, void **device);
    int (*set_torch_mode)(const char *camera_id, int enabled);
    int (*init)(void);
};

struct camera3_stream_t {
    int stream_type;
    uint32_t width;
    uint32_t height;
    int format;
    uint32_t usage;
    uint32_t max_buffers;
    void *priv;
    int data_space;
    int rotation;
    const char *physical_camera_id;
    uint64_t reserved[4];
};

struct camera3_stream_configuration_t {
    uint32_t num_streams;
    struct camera3_stream_t **streams;
    uint32_t operation_mode;
    const void *session_parameters;
};

struct camera3_stream_buffer_t {
    struct camera3_stream_t *stream;
    const void **buffer;
    int status;
    int acquire_fence;
    int release_fence;
};

struct camera3_capture_request_t {
    uint32_t frame_number;
    const void *settings;
    struct camera3_stream_buffer_t *input_buffer;
    uint32_t num_output_buffers;
    const struct camera3_stream_buffer_t *output_buffers;
    uint32_t num_physcam_settings;
    const char **physcam_id;
    const void **physcam_settings;
};

struct camera3_capture_result_t {
    uint32_t frame_number;
    const void *result;
    uint32_t num_output_buffers;
    const struct camera3_stream_buffer_t *output_buffers;
    const struct camera3_stream_buffer_t *input_buffer;
    uint32_t partial_result;
    uint32_t num_physcam_metadata;
    const char **physcam_ids;
    const void **physcam_metadata;
};

struct camera3_notify_msg_t {
    int type;
    union {
        struct { uint32_t frame_number; uint64_t timestamp; } shutter;
        struct { uint32_t frame_number; struct camera3_stream_t *error_stream; int error_code; } error;
        uint8_t generic[32];
    } message;
};

struct camera3_callback_ops_t {
    void (*process_capture_result)(const struct camera3_callback_ops_t *, const struct camera3_capture_result_t *);
    void (*notify)(const struct camera3_callback_ops_t *, const struct camera3_notify_msg_t *);
};

struct camera3_device_t;
struct camera3_device_ops_t {
    int (*initialize)(const struct camera3_device_t *, const struct camera3_callback_ops_t *);
    int (*configure_streams)(const struct camera3_device_t *, struct camera3_stream_configuration_t *);
    int (*register_stream_buffers)(const struct camera3_device_t *, const void *);
    const void *(*construct_default_request_settings)(const struct camera3_device_t *, int);
    int (*process_capture_request)(const struct camera3_device_t *, struct camera3_capture_request_t *);
    void (*get_metadata_vendor_tag_ops)(const struct camera3_device_t *, void *);
    void (*dump)(const struct camera3_device_t *, int);
    int (*flush)(const struct camera3_device_t *);
    void *reserved[8];
};

struct camera3_device_t {
    struct hw_device_t common;
    struct camera3_device_ops_t *ops;
    void *priv;
};

static struct gralloc1_device_t *g_g1 = NULL;
static PFN_LOCK_FLEX g_lock_flex = NULL;
static PFN_UNLOCK g_unlock = NULL;
static struct PsycheCamShm *g_shm = NULL;
static volatile uint32_t g_cur_w = 640;
static volatile uint32_t g_cur_h = 480;
static volatile uint64_t g_last_ts = 0;

static void on_cam_status(const struct camera_module_callbacks_t *cb, int id, int st) {
    (void)cb; (void)id; (void)st;
}
static void on_torch_status(const struct camera_module_callbacks_t *cb, const char *id, int st) {
    (void)cb; (void)id; (void)st;
}

static void on_notify(const struct camera3_callback_ops_t *cb, const struct camera3_notify_msg_t *msg) {
    (void)cb;
    if (msg && msg->type == 2) {
        g_last_ts = msg->message.shutter.timestamp;
    }
}

static void on_capture_result(const struct camera3_callback_ops_t *cb, const struct camera3_capture_result_t *res) {
    (void)cb;
    if (!res || !g_shm || !g_g1 || !g_lock_flex || !g_unlock) return;
    if (res->num_output_buffers == 0 || !res->output_buffers) return;

    const struct camera3_stream_buffer_t *sb = &res->output_buffers[0];
    if (sb->release_fence >= 0) close(sb->release_fence);
    if (sb->status != 0 || !sb->buffer || !*sb->buffer) return;

    uint32_t w = g_cur_w;
    uint32_t h = g_cur_h;
    if (w == 0 || h == 0 || (size_t)w * h * 3 / 2 > PSYCHE_CAM_MAX_DATA) return;

    struct gralloc1_rect_t rect = { 0, 0, (int32_t)w, (int32_t)h };
    struct android_flex_plane_t planes[4];
    memset(planes, 0, sizeof(planes));
    struct android_flex_layout_t flex;
    flex.format = 0;
    flex.num_planes = 4;
    flex.planes = planes;

    int32_t lrc = g_lock_flex(g_g1, *sb->buffer, 0, GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN, &rect, &flex, -1);
    if (lrc == 0 && flex.num_planes >= 3 && planes[0].top_left && planes[1].top_left && planes[2].top_left) {
        /* flex planes: 0=Y, 1=Cb(U), 2=Cr(V) in Android flex layout */
        const uint8_t *yp = planes[0].top_left;
        const uint8_t *up = planes[1].top_left;
        const uint8_t *vp = planes[2].top_left;
        int32_t ystride = planes[0].v_increment;
        int32_t ustride = planes[1].v_increment;
        int32_t vstride = planes[2].v_increment;
        int32_t ustep = planes[1].h_increment;
        int32_t vstep = planes[2].h_increment;

        uint32_t seq = g_shm->write_seq + 1;
        g_shm->write_seq = seq; /* odd = writing */
        __sync_synchronize();

        uint8_t *dst_y = g_shm->data;
        if ((uint32_t)ystride == w) {
            memcpy(dst_y, yp, (size_t)w * h);
        } else {
            for (uint32_t r = 0; r < h; r++) {
                memcpy(dst_y + (size_t)r * w, yp + (size_t)r * (size_t)ystride, w);
            }
        }

        /* Pack NV21: V, U interleaved */
        uint8_t *dst_vu = dst_y + (size_t)w * h;
        uint32_t ch = h / 2;
        uint32_t cw = w / 2;
        if (vstep == 2 && ustep == 2 && (vp + 1 == up) && (uint32_t)vstride == w) {
            /* Already contiguous NV21! Fast single memcpy! */
            memcpy(dst_vu, vp, (size_t)w * ch);
        } else if (vstep == 2 && ustep == 2 && (vp + 1 == up)) {
            for (uint32_t r = 0; r < ch; r++) {
                memcpy(dst_vu + (size_t)r * w, vp + (size_t)r * (size_t)vstride, w);
            }
        } else {
            for (uint32_t r = 0; r < ch; r++) {
                const uint8_t *vr = vp + (size_t)r * (size_t)vstride;
                const uint8_t *ur = up + (size_t)r * (size_t)ustride;
                uint8_t *dr = dst_vu + (size_t)r * w;
                for (uint32_t c = 0; c < cw; c++) {
                    dr[c * 2]     = vr[(size_t)c * (size_t)vstep];
                    dr[c * 2 + 1] = ur[(size_t)c * (size_t)ustep];
                }
            }
        }

        g_shm->cur_width = w;
        g_shm->cur_height = h;
        g_shm->format = 1; /* NV21 */
        g_shm->y_size = w * h;
        g_shm->uv_size = w * ch;
        g_shm->timestamp_ns = g_last_ts;
        g_shm->frame_seq = g_shm->frame_seq + 1;
        __sync_synchronize();
        g_shm->write_seq = seq + 1; /* even = stable */

        int32_t rfence = -1;
        g_unlock(g_g1, *sb->buffer, &rfence);
        if (rfence >= 0) close(rfence);
    }
}

int main(void) {
    int fd = open("/ipc/cam_shm.bin", O_RDWR | O_CREAT, 0666);
    if (fd < 0) {
        dprintf(2, "[camx-daemon] open /ipc/cam_shm.bin failed\n");
        _exit(1);
    }
    if (ftruncate(fd, (long)sizeof(struct PsycheCamShm)) != 0) {
        dprintf(2, "[camx-daemon] ftruncate failed\n");
        _exit(1);
    }
    chmod("/ipc/cam_shm.bin", 0666);
    g_shm = (struct PsycheCamShm *)mmap(NULL, sizeof(struct PsycheCamShm),
                                        PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (!g_shm || g_shm == (void *)-1) {
        dprintf(2, "[camx-daemon] mmap failed\n");
        _exit(1);
    }
    g_shm->magic = PSYCHE_CAM_SHM_MAGIC;
    g_shm->state = 0;
    if (g_shm->req_width == 0) g_shm->req_width = 640;
    if (g_shm->req_height == 0) g_shm->req_height = 480;

    void *gh = dlopen("/vendor/lib64/hw/gralloc.kona.so", RTLD_NOW);
    if (!gh) { dprintf(2, "[camx-daemon] gralloc dlopen failed: %s\n", dlerror()); _exit(2); }
    struct hw_module_t *gm = (struct hw_module_t *)dlsym(gh, "HMI");
    if (!gm || gm->methods->open(gm, "gralloc", (void **)&g_g1) != 0 || !g_g1) _exit(2);

    PFN_CREATE_DESC fn_create = (PFN_CREATE_DESC)dlsym(gh, "_ZN7gralloc11GrallocImpl22CreateBufferDescriptorEP15gralloc1_devicePm");
    PFN_DESTROY_DESC fn_destroy = (PFN_DESTROY_DESC)dlsym(gh, "_ZN7gralloc11GrallocImpl23DestroyBufferDescriptorEP15gralloc1_devicem");
    PFN_SET_USAGE fn_cusage = (PFN_SET_USAGE)dlsym(gh, "_ZN7gralloc11GrallocImpl16SetConsumerUsageEP15gralloc1_devicemm");
    PFN_SET_USAGE fn_pusage = (PFN_SET_USAGE)dlsym(gh, "_ZN7gralloc11GrallocImpl16SetProducerUsageEP15gralloc1_devicemm");
    PFN_SET_DIMS fn_dims = (PFN_SET_DIMS)dlsym(gh, "_ZN7gralloc11GrallocImpl19SetBufferDimensionsEP15gralloc1_devicemjj");
    PFN_SET_FMT fn_fmt = (PFN_SET_FMT)dlsym(gh, "_ZN7gralloc11GrallocImpl14SetColorFormatEP15gralloc1_devicemi");
    PFN_ALLOCATE fn_alloc = (PFN_ALLOCATE)dlsym(gh, "_ZN7gralloc11GrallocImpl15AllocateBuffersEP15gralloc1_devicejPKmPPK13native_handle");
    PFN_RELEASE fn_release = (PFN_RELEASE)dlsym(gh, "_ZN7gralloc11GrallocImpl13ReleaseBufferEP15gralloc1_devicePK13native_handle");
    g_lock_flex = (PFN_LOCK_FLEX)dlsym(gh, "_ZN7gralloc11GrallocImpl8LockFlexEP15gralloc1_devicePK13native_handlemmPK13gralloc1_rectP19android_flex_layouti");
    g_unlock = (PFN_UNLOCK)dlsym(gh, "_ZN7gralloc11GrallocImpl12UnlockBufferEP15gralloc1_devicePK13native_handlePi");

    void *ch = dlopen("/vendor/lib64/hw/camera.qcom.so", RTLD_NOW);
    if (!ch) { dprintf(2, "[camx-daemon] camera dlopen failed: %s\n", dlerror()); _exit(3); }
    struct camera_module_t *mod = (struct camera_module_t *)dlsym(ch, "HMI");
    if (!mod) _exit(3);
    if (mod->init) mod->init();
    static struct camera_module_callbacks_t mcb = { on_cam_status, on_torch_status };
    if (mod->set_callbacks) mod->set_callbacks(&mcb);
    int n = mod->get_number_of_cameras ? mod->get_number_of_cameras() : 0;
    dprintf(1, "[camx-daemon] READY num_cameras=%d\n", n);

    for (;;) {
        while (g_shm->cmd_active == 0) {
            g_shm->state = 0;
            usleep(30000);
        }

        uint32_t w = g_shm->req_width;
        uint32_t h = g_shm->req_height;
        uint32_t cid = g_shm->req_cam_id;
        if (w < 160 || w > 1920 || h < 120 || h > 1080) { w = 640; h = 480; }
        const char *cid_str = (cid == 1) ? "1" : "0";
        g_cur_w = w;
        g_cur_h = h;
        dprintf(1, "[camx-daemon] START cam=%s streaming %ux%u\n", cid_str, w, h);

        struct camera3_device_t *dev = NULL;
        int rc = mod->common.methods->open(&mod->common, cid_str, (void **)&dev);
        if (rc != 0 || !dev || !dev->ops) {
            dprintf(2, "[camx-daemon] open(0) failed rc=%d\n", rc);
            g_shm->state = 2;
            usleep(500000);
            continue;
        }
        static struct camera3_callback_ops_t cb = { on_capture_result, on_notify };
        rc = dev->ops->initialize(dev, &cb);
        if (rc != 0) {
            dprintf(2, "[camx-daemon] initialize failed rc=%d\n", rc);
            if (dev->common.close) dev->common.close(&dev->common);
            g_shm->state = 2;
            usleep(500000);
            continue;
        }

        struct camera3_stream_t stream;
        memset(&stream, 0, sizeof(stream));
        stream.stream_type = 0;
        stream.width = w;
        stream.height = h;
        stream.format = HAL_PIXEL_FORMAT_YCbCr_420_888;
        stream.usage = GRALLOC_USAGE_SW_READ_OFTEN;
        stream.physical_camera_id = "";

        struct camera3_stream_t *streams[1] = { &stream };
        struct camera3_stream_configuration_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.num_streams = 1;
        cfg.streams = streams;

        rc = dev->ops->configure_streams(dev, &cfg);
        if (rc != 0) {
            dprintf(2, "[camx-daemon] configure_streams(%ux%u) failed rc=%d\n", w, h, rc);
            if (dev->common.close) dev->common.close(&dev->common);
            g_shm->state = 2;
            usleep(500000);
            continue;
        }

        const void *settings = dev->ops->construct_default_request_settings(dev, 1);
        gralloc1_buffer_descriptor_t desc = 0;
        fn_create(g_g1, &desc);
        fn_dims(g_g1, desc, w, h);
        fn_fmt(g_g1, desc, HAL_PIXEL_FORMAT_YCbCr_420_888);
        fn_pusage(g_g1, desc, (uint64_t)stream.usage | GRALLOC1_PRODUCER_USAGE_CAMERA | GRALLOC1_PRODUCER_USAGE_CPU_READ_OFTEN);
        fn_cusage(g_g1, desc, GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN);

        const int kBufs = 4;
        const void *handles[4] = {0};
        int alloc_ok = 1;
        for (int i = 0; i < kBufs; i++) {
            if (fn_alloc(g_g1, 1, &desc, &handles[i]) != 0 || !handles[i]) {
                alloc_ok = 0;
                break;
            }
        }
        fn_destroy(g_g1, desc);

        if (alloc_ok && settings) {
            g_shm->state = 1;
            uint32_t f = 0;
            while (g_shm->cmd_active != 0 && g_shm->req_width == w && g_shm->req_height == h && g_shm->req_cam_id == cid) {
                struct camera3_stream_buffer_t sb;
                memset(&sb, 0, sizeof(sb));
                sb.stream = &stream;
                sb.buffer = &handles[f % kBufs];
                sb.acquire_fence = -1;
                sb.release_fence = -1;

                struct camera3_capture_request_t req;
                memset(&req, 0, sizeof(req));
                req.frame_number = f;
                req.settings = (f == 0) ? settings : NULL;
                req.num_output_buffers = 1;
                req.output_buffers = &sb;

                rc = dev->ops->process_capture_request(dev, &req);
                if (rc != 0) {
                    dprintf(2, "[camx-daemon] request #%u failed rc=%d\n", f, rc);
                    break;
                }
                f++;
                usleep(40000); /* ~25 fps */
            }
        }

        dprintf(1, "[camx-daemon] STOP streaming\n");
        g_shm->state = 0;
        if (dev->ops->flush) dev->ops->flush(dev);
        usleep(100000);
        if (dev->common.close) dev->common.close(&dev->common);
        if (fn_release) {
            for (int i = 0; i < kBufs; i++) {
                if (handles[i]) fn_release(g_g1, handles[i]);
            }
        }
        usleep(100000);
    }
    _exit(0);
}
