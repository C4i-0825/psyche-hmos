#!/usr/bin/env bash
set -euo pipefail
CC=/root/ohos-sdk/linux/native/llvm/bin/clang
DIR=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos/tools/camera

cat > /root/bionic-stubs/libc_stub.c << 'EOF'
void __libc_init(void) {}
int dprintf(int fd, const char *fmt, ...) { return 0; }
int vdprintf(int fd, const char *fmt, __builtin_va_list ap) { return 0; }
int usleep(unsigned int usec) { return 0; }
void _exit(int status) { for(;;) {} }
int close(int fd) { return 0; }
void *memset(void *s, int c, unsigned long n) { return s; }
void *memcpy(void *d, const void *s, unsigned long n) { return d; }
int open(const char *p, int f, ...) { return 0; }
long read(int fd, void *b, unsigned long c) { return 0; }
long write(int fd, const void *b, unsigned long c) { return 0; }
int ftruncate(int fd, long len) { return 0; }
void *mmap(void *a, unsigned long l, int p, int f, int fd, long o) { return 0; }
int munmap(void *a, unsigned long l) { return 0; }
int unlink(const char *p) { return 0; }
int chmod(const char *p, unsigned int m) { return 0; }
EOF

$CC --target=aarch64-linux-android29 -fuse-ld=lld -nostdlib -shared -fPIC \
  -Wl,-soname,libc.so /root/bionic-stubs/libc_stub.c -o /root/bionic-stubs/libc.so

cd "$DIR"
$CC --target=aarch64-linux-android29 -fuse-ld=lld -nostdlib -shared -fPIC \
  camx_prop_shim.c /root/bionic-stubs/libc.so -o libcamx_prop_shim.so
base64 -w 76 libcamx_prop_shim.so > libcamx_prop_shim.so.b64

$CC --target=aarch64-linux-android29 -fuse-ld=lld -nostdlib -fPIE -pie \
  --sysroot=/root/ohos-sdk/linux/native/sysroot \
  -isystem /root/ohos-sdk/linux/native/sysroot/usr/include/aarch64-linux-ohos \
  -Wl,--dynamic-linker=/system/bin/linker64 \
  /root/bionic-stubs/crt.S psyche_camx_capture.c \
  /root/bionic-stubs/libc.so /root/bionic-stubs/libdl.so \
  -o psyche_camx_capture
base64 -w 76 psyche_camx_capture > psyche_camx_capture.b64
ls -la libcamx_prop_shim.so psyche_camx_capture
