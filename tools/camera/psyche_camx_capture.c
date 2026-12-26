#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int dprintf(int fd, const char *fmt, ...);
extern void *dlopen(const char *filename, int flag);
extern void *dlsym(void *handle, const char *symbol);
extern char *dlerror(void);
extern int usleep(unsigned int usec);
extern void _exit(int status);
extern int close(int fd);

#define RTLD_NOW 2

#define HAL_PIXEL_FORMAT_YCbCr_420_888 0x23
#define GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN   (1ULL << 1)
#define GRALLOC1_PRODUCER_USAGE_CPU_READ_OFTEN   (1ULL << 1)
#define GRALLOC1_PRODUCER_USAGE_CAMERA           (1ULL << 17)
#define GRALLOC_USAGE_SW_READ_OFTEN              0x00000003U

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
    void (*getCapabilities)(struct gralloc1_device_t *device, uint32_t *outCount, int32_t *outCapabilities);
    gralloc1_function_pointer_t (*getFunction)(struct gralloc1_device_t *device, int32_t descriptor);
};

enum {
    G1_DUMP = 1,
    G1_CREATE_DESCRIPTOR = 2,
    G1_DESTROY_DESCRIPTOR = 3,
    G1_SET_CONSUMER_USAGE = 4,
    G1_SET_DIMENSIONS = 5,
    G1_SET_FORMAT = 6,
    G1_SET_PRODUCER_USAGE = 7,
    G1_ALLOCATE = 14,
    G1_LOCK = 15,
    G1_LOCK_FLEX = 16,
    G1_RELEASE = 17,
    G1_RETAIN = 18,
    G1_UNLOCK = 19,
    G1_GET_NUM_FLEX_PLANES = 21,
};

typedef int32_t (*PFN_CREATE_DESC)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t *);
typedef int32_t (*PFN_DESTROY_DESC)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t);
typedef int32_t (*PFN_SET_USAGE)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t, uint64_t);
typedef int32_t (*PFN_SET_DIMS)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t, uint32_t, uint32_t);
typedef int32_t (*PFN_SET_FMT)(struct gralloc1_device_t *, gralloc1_buffer_descriptor_t, int32_t);
typedef int32_t (*PFN_ALLOCATE)(struct gralloc1_device_t *, uint32_t, const gralloc1_buffer_descriptor_t *, const void **);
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
    void (*camera_device_status_change)(const struct camera_module_callbacks_t *, int camera_id, int new_status);
    void (*torch_mode_status_change)(const struct camera_module_callbacks_t *, const char *camera_id, int new_status);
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
    int (*initialize)(const struct camera3_device_t *, const struct camera3_callback_ops_t *callback_ops);
    int (*configure_streams)(const struct camera3_device_t *, struct camera3_stream_configuration_t *stream_list);
    int (*register_stream_buffers)(const struct camera3_device_t *, const void *buffer_set);
    const void *(*construct_default_request_settings)(const struct camera3_device_t *, int type);
    int (*process_capture_request)(const struct camera3_device_t *, struct camera3_capture_request_t *request);
    void (*get_metadata_vendor_tag_ops)(const struct camera3_device_t *, void *ops);
    void (*dump)(const struct camera3_device_t *, int fd);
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
static volatile int g_frames_got = 0;
static const int g_width = 640;
static const int g_height = 480;

static void on_cam_status(const struct camera_module_callbacks_t *cb, int id, int st) {
    (void)cb; (void)id; (void)st;
}
static void on_torch_status(const struct camera_module_callbacks_t *cb, const char *id, int st) {
    (void)cb; (void)id; (void)st;
}

static void on_notify(const struct camera3_callback_ops_t *cb, const struct camera3_notify_msg_t *msg) {
    (void)cb;
    if (!msg) return;
    if (msg->type == 2) {
        dprintf(1, "[camx-cap] SHUTTER frame=%u ts=%llu\n",
                msg->message.shutter.frame_number,
                (unsigned long long)msg->message.shutter.timestamp);
    } else if (msg->type == 1) {
        dprintf(1, "[camx-cap] ERROR frame=%u code=%d\n",
                msg->message.error.frame_number, msg->message.error.error_code);
    }
}

static void on_capture_result(const struct camera3_callback_ops_t *cb, const struct camera3_capture_result_t *res) {
    (void)cb;
    if (!res) return;
    if (res->num_output_buffers > 0 && res->output_buffers) {
        const struct camera3_stream_buffer_t *sb = &res->output_buffers[0];
        if (sb->release_fence >= 0) close(sb->release_fence);
        int fnum = (int)res->frame_number;
        g_frames_got++;
        if (sb->buffer && *sb->buffer && g_g1 && g_lock_flex && g_unlock) {
            struct gralloc1_rect_t rect = { 0, 0, g_width, g_height };
            struct android_flex_plane_t planes[4];
            memset(planes, 0, sizeof(planes));
            struct android_flex_layout_t flex;
            flex.format = 0;
            flex.num_planes = 4;
            flex.planes = planes;
            int32_t lrc = g_lock_flex(g_g1, *sb->buffer,
                                      0, GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN,
                                      &rect, &flex, -1);
            if (lrc == 0 && flex.num_planes >= 1 && planes[0].top_left) {
                const uint8_t *yp = planes[0].top_left;
                int32_t ystride = planes[0].v_increment;
                uint64_t sum = 0;
                uint32_t nz = 0;
                uint8_t mn = 255, mx = 0;
                for (int r = 0; r < g_height; r += 4) {
                    const uint8_t *row = yp + (size_t)r * (size_t)ystride;
                    for (int c = 0; c < g_width; c += 4) {
                        uint8_t v = row[c];
                        sum += v;
                        if (v) nz++;
                        if (v < mn) mn = v;
                        if (v > mx) mx = v;
                    }
                }
                uint32_t samples = (g_height / 4) * (g_width / 4);
                dprintf(1, "[camx-cap] FRAME #%d st=%d planes=%u ystride=%d cstride=%d Y[min=%u max=%u mean=%llu nz=%u/%u]\n",
                        fnum, sb->status, flex.num_planes, ystride,
                        flex.num_planes > 1 ? planes[1].v_increment : 0,
                        mn, mx, (unsigned long long)(sum / samples), nz, samples);
                int32_t rfence = -1;
                g_unlock(g_g1, *sb->buffer, &rfence);
                if (rfence >= 0) close(rfence);
            } else {
                dprintf(1, "[camx-cap] FRAME #%d st=%d lock_flex rc=%d\n", fnum, sb->status, lrc);
            }
        }
    }
}

int main(void) {
    dprintf(1, "[camx-cap] 1. dlopen gralloc.kona.so...\n");
    void *gh = dlopen("/vendor/lib64/hw/gralloc.kona.so", RTLD_NOW);
    if (!gh) { dprintf(1, "gralloc dlopen failed: %s\n", dlerror()); _exit(1); }
    struct hw_module_t *gm = (struct hw_module_t *)dlsym(gh, "HMI");
    if (!gm) _exit(1);

    int rc = gm->methods->open(gm, "gralloc", (void **)&g_g1);
    dprintf(1, "[camx-cap] gralloc1 open(\"gralloc\") rc=%d g1=%p\n", rc, (void *)g_g1);
    if (rc != 0 || !g_g1) _exit(2);

    PFN_CREATE_DESC fn_create = (PFN_CREATE_DESC)dlsym(gh, "_ZN7gralloc11GrallocImpl22CreateBufferDescriptorEP15gralloc1_devicePm");
    PFN_DESTROY_DESC fn_destroy = (PFN_DESTROY_DESC)dlsym(gh, "_ZN7gralloc11GrallocImpl23DestroyBufferDescriptorEP15gralloc1_devicem");
    PFN_SET_USAGE fn_cusage = (PFN_SET_USAGE)dlsym(gh, "_ZN7gralloc11GrallocImpl16SetConsumerUsageEP15gralloc1_devicemm");
    PFN_SET_USAGE fn_pusage = (PFN_SET_USAGE)dlsym(gh, "_ZN7gralloc11GrallocImpl16SetProducerUsageEP15gralloc1_devicemm");
    PFN_SET_DIMS fn_dims = (PFN_SET_DIMS)dlsym(gh, "_ZN7gralloc11GrallocImpl19SetBufferDimensionsEP15gralloc1_devicemjj");
    PFN_SET_FMT fn_fmt = (PFN_SET_FMT)dlsym(gh, "_ZN7gralloc11GrallocImpl14SetColorFormatEP15gralloc1_devicemi");
    PFN_ALLOCATE fn_alloc = (PFN_ALLOCATE)dlsym(gh, "_ZN7gralloc11GrallocImpl15AllocateBuffersEP15gralloc1_devicejPKmPPK13native_handle");
    g_lock_flex = (PFN_LOCK_FLEX)dlsym(gh, "_ZN7gralloc11GrallocImpl8LockFlexEP15gralloc1_devicePK13native_handlemmPK13gralloc1_rectP19android_flex_layouti");
    g_unlock = (PFN_UNLOCK)dlsym(gh, "_ZN7gralloc11GrallocImpl12UnlockBufferEP15gralloc1_devicePK13native_handlePi");
    dprintf(1, "[camx-cap] g1 funcs: create=%p alloc=%p lock_flex=%p unlock=%p\n",
            (void *)fn_create, (void *)fn_alloc, (void *)g_lock_flex, (void *)g_unlock);

    dprintf(1, "[camx-cap] 2. dlopen camera.qcom.so...\n");
    void *ch = dlopen("/vendor/lib64/hw/camera.qcom.so", RTLD_NOW);
    if (!ch) { dprintf(1, "camera dlopen failed: %s\n", dlerror()); _exit(3); }
    struct camera_module_t *mod = (struct camera_module_t *)dlsym(ch, "HMI");
    if (!mod) _exit(3);
    if (mod->init) {
        rc = mod->init();
        dprintf(1, "[camx-cap] mod->init() rc=%d\n", rc);
    }
    static struct camera_module_callbacks_t mcb = { on_cam_status, on_torch_status };
    if (mod->set_callbacks) mod->set_callbacks(&mcb);
    int n = mod->get_number_of_cameras ? mod->get_number_of_cameras() : 0;
    dprintf(1, "[camx-cap] num_cameras=%d\n", n);
    if (n <= 0) _exit(4);

    struct camera3_device_t *dev = NULL;
    rc = mod->common.methods->open(&mod->common, "0", (void **)&dev);
    dprintf(1, "[camx-cap] open(\"0\") rc=%d dev=%p ver=0x%x\n", rc, (void *)dev, dev ? dev->common.version : 0);
    if (rc != 0 || !dev || !dev->ops) _exit(5);

    static struct camera3_callback_ops_t cb = { on_capture_result, on_notify };
    rc = dev->ops->initialize(dev, &cb);
    dprintf(1, "[camx-cap] initialize() rc=%d\n", rc);
    if (rc != 0) _exit(6);

    struct camera3_stream_t stream;
    memset(&stream, 0, sizeof(stream));
    stream.stream_type = 0;
    stream.width = (uint32_t)g_width;
    stream.height = (uint32_t)g_height;
    stream.format = HAL_PIXEL_FORMAT_YCbCr_420_888;
    stream.usage = GRALLOC_USAGE_SW_READ_OFTEN;
    stream.physical_camera_id = "";

    struct camera3_stream_t *streams[1] = { &stream };
    struct camera3_stream_configuration_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.num_streams = 1;
    cfg.streams = streams;

    rc = dev->ops->configure_streams(dev, &cfg);
    dprintf(1, "[camx-cap] configure_streams(640x480 YCbCr_420_888) rc=%d usage=0x%x max_buf=%u\n",
            rc, stream.usage, stream.max_buffers);
    if (rc != 0) _exit(7);

    const void *settings = dev->ops->construct_default_request_settings(dev, 1);
    dprintf(1, "[camx-cap] construct_default_request_settings(PREVIEW) = %p\n", settings);
    if (!settings) _exit(8);

    gralloc1_buffer_descriptor_t desc = 0;
    fn_create(g_g1, &desc);
    fn_dims(g_g1, desc, (uint32_t)g_width, (uint32_t)g_height);
    fn_fmt(g_g1, desc, HAL_PIXEL_FORMAT_YCbCr_420_888);
    fn_pusage(g_g1, desc, (uint64_t)stream.usage | GRALLOC1_PRODUCER_USAGE_CAMERA | GRALLOC1_PRODUCER_USAGE_CPU_READ_OFTEN);
    fn_cusage(g_g1, desc, GRALLOC1_CONSUMER_USAGE_CPU_READ_OFTEN);

    const int kBufs = 4;
    const void *handles[4] = {0};
    for (int i = 0; i < kBufs; i++) {
        int32_t arc = fn_alloc(g_g1, 1, &desc, &handles[i]);
        dprintf(1, "[camx-cap] g1 alloc[%d] rc=%d handle=%p\n", i, arc, handles[i]);
        if (arc != 0 || !handles[i]) _exit(9);
    }
    fn_destroy(g_g1, desc);

    for (uint32_t f = 0; f < 10; f++) {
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
        dprintf(1, "[camx-cap] request(#%u) rc=%d\n", f, rc);
        if (rc != 0) break;
        usleep(120000);
    }

    for (int w = 0; w < 30 && g_frames_got < 8; w++) usleep(100000);
    dprintf(1, "[camx-cap] DONE total_frames_got=%d\n", g_frames_got);
    if (dev->ops->flush) dev->ops->flush(dev);
    if (dev->common.close) dev->common.close(&dev->common);
    _exit(0);
}
