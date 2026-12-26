#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern int dprintf(int fd, const char *fmt, ...);
extern void *dlopen(const char *filename, int flag);
extern void *dlsym(void *handle, const char *symbol);
extern char *dlerror(void);

#define RTLD_NOW 2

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

struct camera_info {
    int facing;
    int orientation;
    uint32_t device_version;
    const void *static_camera_characteristics;
    int resource_cost;
    char **conflicting_devices;
    size_t conflicting_devices_length;
};

struct camera_module_t {
    struct hw_module_t common;
    int (*get_number_of_cameras)(void);
    int (*get_camera_info)(int camera_id, struct camera_info *info);
    int (*set_callbacks)(const void *callbacks);
    void (*get_vendor_tag_ops)(void *ops);
    int (*open_legacy)(const struct hw_module_t *module, const char *id, uint32_t halVersion, void **device);
    int (*set_torch_mode)(const char *camera_id, int enabled);
    int (*init)(void);
};

int main(void) {
    dprintf(1, "[camx-probe] dlopen /vendor/lib64/hw/camera.qcom.so...\n");
    void *h = dlopen("/vendor/lib64/hw/camera.qcom.so", RTLD_NOW);
    if (!h) {
        dprintf(1, "[camx-probe] dlopen FAILED: %s\n", dlerror());
        return 1;
    }
    struct camera_module_t *mod = (struct camera_module_t *)dlsym(h, "HMI");
    if (!mod) {
        dprintf(1, "[camx-probe] dlsym(HMI) FAILED: %s\n", dlerror());
        return 2;
    }
    dprintf(1, "[camx-probe] HMI loaded: id='%s' name='%s' api=0x%x\n",
            mod->common.id ? mod->common.id : "",
            mod->common.name ? mod->common.name : "",
            mod->common.module_api_version);
    if (mod->init) {
        int irc = mod->init();
        dprintf(1, "[camx-probe] mod->init() rc=%d\n", irc);
    }
    int n = mod->get_number_of_cameras ? mod->get_number_of_cameras() : -1;
    dprintf(1, "[camx-probe] get_number_of_cameras() = %d\n", n);
    for (int i = 0; i < n && i < 6; i++) {
        struct camera_info ci = {0};
        int rc = mod->get_camera_info(i, &ci);
        dprintf(1, "  cam[%d]: rc=%d facing=%d orient=%d dev_ver=0x%x\n",
                i, rc, ci.facing, ci.orientation, ci.device_version);
    }
    return 0;
}
