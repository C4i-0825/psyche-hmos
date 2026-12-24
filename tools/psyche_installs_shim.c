/* SPDX-License-Identifier: MIT
 * Xiaomi 12X (psyche, Linux 4.19) installs preload shim:
 * 1. Report absent EL5 key service without long retries (from sheng).
 * 2. Emulate faccessat(..., AT_SYMLINK_NOFOLLOW) on Linux 4.19 where SYS_faccessat2
 *    does not exist (added in Linux 5.8) and HarmonyOS musl returns EINVAL, breaking
 *    libutils.z.so ForceRemoveDirectory / installd RenameDir on apps with resfile/.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int sheng_el5_app(uint32_t uid, const void *name, void *key)
    __asm__("_ZN4OHOS8Security11AccessToken20El5FilekeyManagerKit14GenerateAppKeyEjRKNSt3__h12basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEERS9_");
int sheng_el5_group(uint32_t uid, const void *name, void *key)
    __asm__("_ZN4OHOS8Security11AccessToken20El5FilekeyManagerKit18GenerateGroupIDKeyEjRKNSt3__h12basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEERS9_");

static int unavailable(uint32_t uid)
{
    static unsigned count;
    if (count++ < 4) {
        fprintf(stderr, "SHENG: EL5 service unavailable, uid=%u; no key or encryption policy created\n", uid);
    }
    errno = ENOTSUP;
    return -ENOTSUP;
}

int sheng_el5_app(uint32_t uid, const void *name, void *key)
{
    (void)name;
    (void)key;
    return unavailable(uid);
}

int sheng_el5_group(uint32_t uid, const void *name, void *key)
{
    (void)name;
    (void)key;
    return unavailable(uid);
}

int faccessat(int dirfd, const char *pathname, int mode, int flags)
{
    if (flags & AT_SYMLINK_NOFOLLOW) {
        struct stat st;
        if (fstatat(dirfd, pathname, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            return -1;
        }
        if (mode == F_OK || S_ISLNK(st.st_mode)) {
            return 0;
        }
        return (int)syscall(SYS_faccessat, dirfd, pathname, mode);
    }
    return (int)syscall(SYS_faccessat, dirfd, pathname, mode);
}
