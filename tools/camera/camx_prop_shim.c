#include <stddef.h>
#include <stdarg.h>

extern long write(int fd, const void *buf, size_t count);
extern int vdprintf(int fd, const char *fmt, va_list ap);
extern int dprintf(int fd, const char *fmt, ...);

static int my_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static int copy_str(char *dst, const char *src) {
    int n = 0;
    while (src[n]) { dst[n] = src[n]; n++; }
    dst[n] = 0;
    return n;
}

struct kv { const char *k; const char *v; };
static const struct kv kProps[] = {
    { "ro.board.platform", "kona" },
    { "ro.hardware", "qcom" },
    { "ro.boot.hardware", "qcom" },
    { "ro.product.board", "kona" },
    { "ro.product.device", "psyche" },
    { "ro.product.vendor.device", "psyche" },
    { "ro.product.name", "psyche" },
    { "ro.soc.manufacturer", "QTI" },
    { "ro.soc.model", "SM8250" },
    { "ro.hardware.chipname", "SM8250" },
    { "ro.boot.hwc", "CN" },
    { "ro.build.version.sdk", "33" },
    { "ro.build.version.release", "13" },
    { "ro.build.version.codename", "REL" },
    { "ro.product.manufacturer", "Xiaomi" },
    { "ro.product.model", "2112123AC" },
    { "persist.vendor.camera.expose.aux", "1" },
    { NULL, NULL }
};

static const struct kv *find_kv(const char *name) {
    if (!name) return NULL;
    for (int i = 0; kProps[i].k; i++) {
        if (my_strcmp(name, kProps[i].k) == 0) return &kProps[i];
    }
    return NULL;
}

const void *__system_property_find(const char *name) {
    return (const void *)find_kv(name);
}

void __system_property_read_callback(const void *pi,
        void (*cb)(void *cookie, const char *name, const char *value, unsigned serial),
        void *cookie) {
    const struct kv *p = (const struct kv *)pi;
    if (p && cb) cb(cookie, p->k, p->v, 1);
}

int __system_property_read(const void *pi, char *name, char *value) {
    const struct kv *p = (const struct kv *)pi;
    if (!p) return 0;
    if (name) copy_str(name, p->k);
    if (value) return copy_str(value, p->v);
    return 0;
}

int __system_property_get(const char *name, char *value) {
    const struct kv *p = find_kv(name);
    if (p && value) return copy_str(value, p->v);
    if (value) value[0] = 0;
    return 0;
}

int property_get(const char *key, char *value, const char *default_value) {
    const struct kv *p = find_kv(key);
    if (p && value) return copy_str(value, p->v);
    if (default_value && value) return copy_str(value, default_value);
    if (value) value[0] = 0;
    return 0;
}

int symphony_is_snapdragon(void) { return 1; }

int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    if (prio < 6) return 0; /* only ERROR/FATAL */
    dprintf(2, "[LOG %d/%s] ", prio, tag ? tag : "?");
    va_list ap;
    va_start(ap, fmt);
    vdprintf(2, fmt, ap);
    va_end(ap);
    dprintf(2, "\n");
    return 0;
}

int __android_log_write(int prio, const char *tag, const char *text) {
    if (prio < 6) return 0;
    dprintf(2, "[LOG %d/%s] %s\n", prio, tag ? tag : "?", text ? text : "");
    return 0;
}

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    if (prio < 6) return 0;
    dprintf(2, "[LOG %d/%s] ", prio, tag ? tag : "?");
    vdprintf(2, fmt, ap);
    dprintf(2, "\n");
    return 0;
}

int __android_log_buf_print(int bufID, int prio, const char *tag, const char *fmt, ...) {
    (void)bufID;
    if (prio < 6) return 0;
    dprintf(2, "[LOG %d/%s] ", prio, tag ? tag : "?");
    va_list ap;
    va_start(ap, fmt);
    vdprintf(2, fmt, ap);
    va_end(ap);
    dprintf(2, "\n");
    return 0;
}
