/* SPDX-License-Identifier: MIT
 * LD_PRELOAD shim for HarmonyOS time_service on Linux 4.19 (Xiaomi 12X / SM8250):
 * 1) HarmonyOS time_service calls timerfd_create(6, ...) (HMOS custom poweroff-alarm
 *    clockid), which Linux 4.19 rejects with EINVAL, aborting CreateTimerFds() and
 *    leaving TimeService::GetInstance() == nullptr (causing 1970 display & SetTime fail).
 *    Map unsupported clockids (e.g. 6, 12) to CLOCK_REALTIME_ALARM (falling back to
 *    CLOCK_REALTIME if CAP_WAKE_ALARM is absent).
 * 2) Qualcomm PM8150 RTC is hardware read-only (RTC_SET_TIME returns -EACCES/-EPERM),
 *    which can cause SetTime() to abort after clock_settime() already succeeded.
 *    Return 0 cleanly on RTC_SET_TIME failure when clock_settime() works.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/timerfd.h>
#include <time.h>

#ifndef CLOCK_REALTIME_ALARM
#define CLOCK_REALTIME_ALARM 8
#endif
#ifndef CLOCK_BOOTTIME_ALARM
#define CLOCK_BOOTTIME_ALARM 9
#endif
#ifndef RTC_SET_TIME
#define RTC_SET_TIME 0x4024700aUL
#endif

int timerfd_create(int clockid, int flags) {
    static int (*real_fn)(int, int) = NULL;
    if (!real_fn) real_fn = dlsym(RTLD_NEXT, "timerfd_create");
    if (!real_fn) { errno = ENOSYS; return -1; }

    int fd = real_fn(clockid, flags);
    if (fd >= 0) return fd;
    if (errno == EINVAL &&
        clockid != CLOCK_REALTIME &&
        clockid != CLOCK_MONOTONIC &&
        clockid != CLOCK_BOOTTIME &&
        clockid != CLOCK_REALTIME_ALARM &&
        clockid != CLOCK_BOOTTIME_ALARM) {
        fd = real_fn(CLOCK_REALTIME_ALARM, flags);
        if (fd < 0) fd = real_fn(CLOCK_REALTIME, flags);
    }
    return fd;
}

int ioctl(int fd, int req, ...) {
    static int (*real_ioctl)(int, int, ...) = NULL;
    if (!real_ioctl) real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (!real_ioctl) { errno = ENOSYS; return -1; }
    int rc = real_ioctl(fd, req, arg);
    if (rc < 0 && ((unsigned long)(unsigned int)req == (unsigned long)(unsigned int)RTC_SET_TIME)) {
        errno = 0;
        return 0;
    }
    return rc;
}
