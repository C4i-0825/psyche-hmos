#include <stdarg.h>
#include <stddef.h>

extern int vsnprintf(char *str, size_t size, const char *format, va_list ap);
extern long write(int fd, const void *buf, size_t count);

static size_t my_strlen(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

int __android_log_write(int prio, const char *tag, const char *text) {
    (void)prio;
    if (tag) {
        write(2, "[", 1);
        write(2, tag, my_strlen(tag));
        write(2, "] ", 2);
    }
    if (text) write(2, text, my_strlen(text));
    write(2, "\n", 1);
    return 0;
}

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    char buf[512];
    int n = vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    if (n > 0) __android_log_write(prio, tag, buf);
    return n;
}

int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = __android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return n;
}

int __android_log_buf_write(int bufID, int prio, const char *tag, const char *text) {
    (void)bufID;
    return __android_log_write(prio, tag, text);
}

int __android_log_buf_print(int bufID, int prio, const char *tag, const char *fmt, ...) {
    (void)bufID;
    va_list ap;
    va_start(ap, fmt);
    int n = __android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return n;
}
