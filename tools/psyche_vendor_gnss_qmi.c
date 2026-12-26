/*
 * psyche_vendor_gnss_qmi.c -> vendorGnssAdapter.so
 *
 * OpenHarmony GNSS HDI v2.0 vendor adapter for Xiaomi 12X (psyche, SM8250 + SDX55M).
 * Bridges OHOS::HDI::Location::Gnss::V2_0 (libgnss_interface_service_2.0.z.so)
 * directly to Qualcomm SDX55M's hardware QMI_LOC (service 0x10) over AF_QIPCRTR.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <signal.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

/* ---- OpenHarmony vendorGnssAdapter.so ABI (verified against libgnss_interface_service_2.0.z.so) ---- */

typedef struct {
    size_t size;                 /* +0x00 */
    uint32_t fieldValidity;      /* +0x08 */
    uint32_t _pad;               /* +0x0c */
    double latitude;             /* +0x10 */
    double longitude;            /* +0x18 */
    double altitude;             /* +0x20 */
    float horizontalAccuracy;    /* +0x28 */
    float speed;                 /* +0x2c */
    float bearing;               /* +0x30 */
    float verticalAccuracy;      /* +0x34 */
    float speedAccuracy;         /* +0x38 */
    float bearingAccuracy;       /* +0x3c */
    int64_t timeForFix;          /* +0x40 (ms since epoch) */
    int64_t timeSinceBoot;       /* +0x48 (ns since boot) */
    int64_t timeUncertainty;     /* +0x50 */
} GnssLocation; /* 88 bytes */

typedef struct {
    size_t size;                                                              /* +0x00 */
    void (*locationUpdate)(GnssLocation *location);                           /* +0x08 */
    void (*gnssWorkingStatusUpdate)(uint16_t *status);                        /* +0x10 */
    void (*svStatusCallback)(void *svInfo);                                   /* +0x18 */
    void (*nmeaCallback)(int64_t timestamp, const char *nmea, int length);    /* +0x20 */
    void (*gnssCapabilitiesCallback)(uint32_t capabilities);                  /* +0x28 */
    void (*requestRefInfoCallback)(uint32_t type);                            /* +0x30 */
    void (*requestExtendedEphemerisCallback)(void);                           /* +0x38 */
} GnssBasicCallbackIfaces; /* 64 bytes */

typedef struct {
    size_t size;                                                              /* +0x00 */
    void (*cachedLocationUpdate)(const GnssLocation **locs, size_t count);    /* +0x08 */
} GnssCacheCallbackIfaces; /* 16 bytes */

typedef struct {
    size_t size;                                /* +0x00 */
    GnssBasicCallbackIfaces gnssCallback;       /* +0x08 */
    GnssCacheCallbackIfaces gnssCacheCallback;  /* +0x48 */
} GnssCallbackStruct; /* 88 bytes */

typedef struct {
    size_t size;                                                /* +0x00 */
    int (*enableGnss)(GnssCallbackStruct *callbacks);           /* +0x08 */
    int (*disableGnss)(void);                                   /* +0x10 */
    int (*startGnss)(uint32_t type);                            /* +0x18 */
    int (*stopGnss)(uint32_t type);                             /* +0x20 */
    int (*setGnssReferenceInfo)(const void *refInfo);           /* +0x28 */
    int (*setGnssConfigPara)(const void *para);                 /* +0x30 */
    int (*removeAuxiliaryData)(uint16_t flags);                 /* +0x38 */
    int (*injectPredictGnssData)(const char *data, size_t len); /* +0x40 */
    int (*getCachedGnssLocationsSize)(void);                    /* +0x48 */
    int (*flushCachedGnssLocations)(void);                      /* +0x50 */
    const void *(*getGnssModuleIface)(int iface);               /* +0x58 */
    int (*resetGnss)(void);                                     /* +0x60 */
} GnssVendorInterfaceT;

typedef struct {
    size_t size;                                                /* +0x00 */
    const GnssVendorInterfaceT *(*getGnssInterface)(void);      /* +0x08 */
} GnssVendorDeviceT;

/* ---- QRTR + QMI_LOC (service 0x10) definitions ---- */

struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};

struct qrtr_ctrl_pkt {
    uint32_t cmd;
    struct {
        uint32_t service;
        uint32_t instance;
        uint32_t node;
        uint32_t port;
    } server;
};

struct __attribute__((packed)) qmi_hdr {
    uint8_t type;    /* 0=REQ, 2=RESP, 4=IND */
    uint16_t txn_id;
    uint16_t msg_id;
    uint16_t len;
};

#define QMI_LOC_REG_EVENTS_REQ           0x0021
#define QMI_LOC_START_REQ                0x0022
#define QMI_LOC_STOP_REQ                 0x0023
#define QMI_LOC_EVENT_POSITION_REPORT    0x0024
#define QMI_LOC_EVENT_GNSS_SV_INFO       0x0025
#define QMI_LOC_EVENT_NMEA               0x0026
#define QMI_LOC_EVENT_ENGINE_STATE       0x002B
#define QMI_LOC_INJECT_PRED_ORBITS_REQ   0x0034
#define QMI_LOC_INJECT_UTC_TIME_REQ      0x0038
#define QMI_LOC_INJECT_POSITION_REQ      0x0039
#define QMI_LOC_SET_ENGINE_LOCK_REQ      0x003A
#define QMI_LOC_SET_NMEA_TYPES_REQ       0x003E
#define QMI_LOC_SET_OPERATION_MODE_REQ   0x004A
#define QMI_LOC_INJECT_XTRA_DATA_REQ     0x00A7
#define QMI_DMS_GET_OPERATING_MODE_REQ   0x002D
#define QMI_DMS_SET_OPERATING_MODE_REQ   0x002E

/* ---- Global state ---- */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static GnssBasicCallbackIfaces g_cb;
static int g_enabled = 0;
static int g_running = 0;       /* QMI_LOC engine is actively started */
static int g_client_active = 0; /* HDI client wants callbacks */
static time_t g_linger_until = 0;
static int g_utc_injected = 0;
static int g_pos_injected = 0;
static GnssLocation g_last_fix;
static time_t g_last_fix_ts = 0;
static int g_last_fix_src = 0;  /* 0 none, 1 GNSS, 2 network (Wi-Fi/BeaconDB) */
static int g_qrtr_fd = -1;
static uint32_t g_loc_node = 0;
static uint32_t g_loc_port = 0;
static uint16_t g_txn = 1;
static pthread_t g_rx_thread;
static volatile int g_rx_stop = 0;
static uint32_t g_fix_count = 0;

static void klog(const char *msg) {
    FILE *f = fopen("/dev/kmsg", "w");
    if (f) {
        fprintf(f, "psyche_gnss: %s\n", msg);
        fclose(f);
    }
    FILE *lf = fopen("/data/local/tmp/gnss_adapter.log", "a");
    if (lf) {
        fprintf(lf, "%lld %s\n", (long long)time(NULL), msg);
        fclose(lf);
    }
    fprintf(stderr, "psyche_gnss: %s\n", msg);
}

static size_t append_tlv(uint8_t *buf, size_t off, uint8_t type, const void *val, uint16_t len) {
    buf[off] = type;
    memcpy(buf + off + 1, &len, 2);
    memcpy(buf + off + 3, val, len);
    return off + 3 + len;
}

static int send_qmi(int s, uint32_t node, uint32_t port, uint16_t msg_id,
                    const uint8_t *payload, uint16_t plen) {
    if (s < 0 || node == 0) return -1;
    uint8_t pkt[512];
    struct qmi_hdr h = { .type = 0, .txn_id = g_txn++, .msg_id = msg_id, .len = plen };
    memcpy(pkt, &h, sizeof(h));
    if (plen > 0) memcpy(pkt + sizeof(h), payload, plen);
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    return (sendto(s, pkt, sizeof(h) + plen, 0, (struct sockaddr *)&dst, sizeof(dst)) > 0) ? 0 : -1;
}

static int lookup_qmi_loc(int s, uint32_t *out_node, uint32_t *out_port) {
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0) return -1;

    struct sockaddr_qrtr dst = {
        .sq_family = AF_QIPCRTR,
        .sq_node = me.sq_node,
        .sq_port = 0xfffffffe
    };
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = 10; /* QRTR_TYPE_NEW_LOOKUP */
    pkt.server.service = 0x10; /* QMI_LOC */
    sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));

    struct pollfd pfd = { .fd = s, .events = POLLIN };
    while (poll(&pfd, 1, 1500) > 0) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 && rx.server.service == 0x10 && rx.server.node != 0) {
            *out_node = rx.server.node;
            *out_port = rx.server.port;
            return 0;
        }
    }
    return -1;
}

static int64_t now_utc_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static int64_t now_boottime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

/* SDX55M keeps POSITION_REPORT at status=IN_PROGRESS(1) (with a bogus large hacc) even
 * after the engine has a genuine fix; the real solution is visible in the NMEA GGA/RMC
 * stream (fix quality 1, 5 satellites, HDOP 1.0).  So derive the location fix from GGA
 * so HarmonyOS actually receives positions. */
static void handle_nmea_gga(const char *nmea) {
    char buf[256];
    size_t n = strlen(nmea);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, nmea, n);
    buf[n] = '\0';

    char *f[16];
    int nf = 0;
    char *p = buf;
    while (nf < 16) {
        f[nf++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = '\0';
        p = c + 1;
    }
    if (nf < 10) return;
    char *star = strchr(f[6], '*');
    if (star) *star = '\0';
    int qual = atoi(f[6]);
    if (qual <= 0 || !f[2][0] || !f[4][0]) return;

    double latv = atof(f[2]);
    int deg = (int)(latv / 100.0);
    double lat = (double)deg + (latv - (double)deg * 100.0) / 60.0;
    if (f[3][0] == 'S') lat = -lat;

    double lonv = atof(f[4]);
    deg = (int)(lonv / 100.0);
    double lon = (double)deg + (lonv - (double)deg * 100.0) / 60.0;
    if (f[5][0] == 'W') lon = -lon;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) return;

    int sats = atoi(f[7]);
    double hdop = atof(f[8]);
    double alt = atof(f[9]);
    double acc = (hdop > 0.05 ? hdop * 5.0 : 10.0); /* rough 1-sigma from HDOP */
    if (acc < 3.0) acc = 3.0;
    if (acc > 100.0) acc = 100.0;

    GnssLocation loc;
    memset(&loc, 0, sizeof(loc));
    loc.size = sizeof(loc);
    loc.fieldValidity = (1u << 0) /* LAT_LONG */ | (1u << 1) /* ALTITUDE */ |
                        (1u << 4) /* HORIZONTAL_ACCURACY */ | (1u << 5) /* VERTICAL_ACCURACY */;
    loc.latitude = lat;
    loc.longitude = lon;
    loc.altitude = alt;
    loc.horizontalAccuracy = (float)acc;
    loc.verticalAccuracy = (float)(acc * 1.5);
    loc.timeForFix = now_utc_ms();
    loc.timeSinceBoot = now_boottime_ns();
    loc.timeUncertainty = 0;

    static uint32_t s_nmea_fix_cnt = 0;
    s_nmea_fix_cnt++;
    g_last_fix = loc;
    g_last_fix_ts = time(NULL);
    g_last_fix_src = 1;
    if (s_nmea_fix_cnt <= 5 || (s_nmea_fix_cnt % 30) == 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "NMEA_FIX #%u q=%d lat=%.6f lon=%.6f alt=%.1f acc=%.1f sats=%d hdop=%.1f",
                 s_nmea_fix_cnt, qual, lat, lon, alt, acc, sats, hdop);
        klog(msg);
    }
    if (g_client_active && g_cb.locationUpdate) {
        g_cb.locationUpdate(&loc);
    }
}

static void handle_position_report(const uint8_t *p, uint16_t len) {
    uint32_t sess_status = 99;
    double lat = 0.0, lon = 0.0;
    float alt = 0.0f, hacc = 0.0f, vacc = 0.0f, speed = 0.0f, bearing = 0.0f;
    uint64_t utc_ms = 0;
    uint32_t validity = 0;
    int has_lat = 0, has_lon = 0;

    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;

        if (t == 0x01 && l == 4) {
            memcpy(&sess_status, p + off, 4);
        } else if (t == 0x10 && l == 8) {
            memcpy(&lat, p + off, 8);
            has_lat = 1;
        } else if (t == 0x11 && l == 8) {
            memcpy(&lon, p + off, 8);
            has_lon = 1;
        } else if (t == 0x12 && l == 4) {
            memcpy(&hacc, p + off, 4);
            validity |= (1u << 4); /* HAS_HORIZONTAL_ACCURACY */
        } else if (t == 0x18 && l == 4) {
            memcpy(&alt, p + off, 4);
            validity |= (1u << 1); /* HAS_ALTITUDE */
        } else if (t == 0x1a && l == 4) {
            memcpy(&speed, p + off, 4);
            validity |= (1u << 2); /* HAS_SPEED */
        } else if (t == 0x1b && l == 4) {
            memcpy(&vacc, p + off, 4);
            validity |= (1u << 5); /* HAS_VERTICAL_ACCURACY */
        } else if (t == 0x1d && l == 4) {
            memcpy(&bearing, p + off, 4);
            validity |= (1u << 3); /* HAS_BEARING */
        } else if (t == 0x22 && l == 8) {
            memcpy(&utc_ms, p + off, 8);
        }
        off += l;
    }

    if (sess_status == 0 && has_lat && has_lon) {
        validity |= (1u << 0); /* HAS_LAT_LONG */
        GnssLocation loc;
        memset(&loc, 0, sizeof(loc));
        loc.size = sizeof(loc);
        loc.fieldValidity = validity;
        loc.latitude = lat;
        loc.longitude = lon;
        loc.altitude = (double)alt;
        loc.horizontalAccuracy = hacc;
        loc.speed = speed;
        loc.bearing = bearing;
        loc.verticalAccuracy = vacc;
        loc.timeForFix = (utc_ms > 0) ? (int64_t)utc_ms : now_utc_ms();
        loc.timeSinceBoot = now_boottime_ns();
        loc.timeUncertainty = 0;

        g_last_fix = loc;
        g_last_fix_ts = time(NULL);
        g_last_fix_src = 1;
        g_fix_count++;
        if (g_fix_count <= 5 || (g_fix_count % 30) == 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "FIX #%u lat=%.6f lon=%.6f alt=%.1f acc=%.1f",
                     g_fix_count, lat, lon, alt, hacc);
            klog(msg);
        }
        if (g_client_active && g_cb.locationUpdate) {
            g_cb.locationUpdate(&loc);
        }
    } else {
        static uint32_t s_search_cnt = 0;
        s_search_cnt++;
        if (s_search_cnt == 1 || (s_search_cnt % 10) == 0) {
            char msg[96];
            snprintf(msg, sizeof(msg), "searching... report #%u status=%u", s_search_cnt, sess_status);
            klog(msg);
        }
    }
}

static void handle_nmea_ind(const uint8_t *p, uint16_t len) {
    if (!g_cb.nmeaCallback) return;
    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;
        if (t == 0x01 && l > 0) {
            char buf[256];
            size_t n = (l < sizeof(buf) - 1) ? l : sizeof(buf) - 1;
            memcpy(buf, p + off, n);
            buf[n] = '\0';
            if (buf[0] == '$' && buf[3] == 'G' && buf[4] == 'G' && buf[5] == 'A')
                handle_nmea_gga(buf);
            g_cb.nmeaCallback(now_utc_ms(), buf, (int)n);
        }
        off += l;
    }
}

static void *rx_thread_fn(void *arg) {
    (void)arg;
    uint8_t rx[4096];
    while (!g_rx_stop) {
        int fd = g_qrtr_fd;
        if (fd < 0) {
            usleep(100000);
            continue;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 250);
        if (pr <= 0) {
            /* Check if 90s post-stop linger window expired */
            if (g_running && !g_client_active && g_linger_until > 0 && time(NULL) >= g_linger_until) {
                pthread_mutex_lock(&g_lock);
                if (g_running && !g_client_active && g_qrtr_fd >= 0) {
                    uint8_t pl[16];
                    uint8_t sid = 1;
                    size_t off = append_tlv(pl, 0, 0x01, &sid, 1);
                    send_qmi(g_qrtr_fd, g_loc_node, g_loc_port, QMI_LOC_STOP_REQ, pl, (uint16_t)off);
                    g_running = 0;
                    g_linger_until = 0;
                    klog("linger expired -> sent QMI_LOC_STOP_REQ");
                }
                pthread_mutex_unlock(&g_lock);
            }
            continue;
        }
        ssize_t n = recv(fd, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr *h = (struct qmi_hdr *)rx;
        const uint8_t *body = rx + sizeof(struct qmi_hdr);
        if (h->type == 4) {
            if (h->msg_id == QMI_LOC_EVENT_POSITION_REPORT) {
                handle_position_report(body, h->len);
            } else if (h->msg_id == QMI_LOC_EVENT_NMEA) {
                handle_nmea_ind(body, h->len);
            } else if (h->msg_id == QMI_LOC_EVENT_ENGINE_STATE && h->len >= 7) {
                uint32_t st = 0;
                memcpy(&st, body + 3, 4);
                char msg[64];
                snprintf(msg, sizeof(msg), "ENGINE_STATE=%u (%s)", st, st == 1 ? "ON" : "OFF");
                klog(msg);
            } else if (h->msg_id == QMI_LOC_EVENT_GNSS_SV_INFO) {
                static uint32_t s_sv_cnt = 0;
                s_sv_cnt++;
                int sv_n = 0, nz = 0;
                float max_cn0 = 0.0f;
                size_t o = 0;
                while (o + 3 <= h->len) {
                    uint8_t t = body[o];
                    uint16_t l; memcpy(&l, body + o + 1, 2);
                    o += 3;
                    if (o + l > h->len) break;
                    if (t == 0x10 && l >= 1) {
                        sv_n = body[o];
                        if (sv_n > 0 && l >= (uint16_t)(1 + 28)) {
                            size_t esz = (size_t)(l - 1) / (size_t)sv_n;
                            for (int i = 0; i < sv_n && 1 + (size_t)(i + 1) * esz <= l; i++) {
                                const uint8_t *e = body + o + 1 + (size_t)i * esz;
                                float snr = 0.0f;
                                if (esz >= 28) memcpy(&snr, e + 24, 4);
                                if (snr > 0.1f) { nz++; if (snr > max_cn0) max_cn0 = snr; }
                            }
                        }
                    }
                    o += l;
                }
                if (nz > 0 || s_sv_cnt == 1 || (s_sv_cnt % 15) == 0) {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "SV_INFO #%u visible=%d tracked_cn0=%d max_cn0=%.1f",
                             s_sv_cnt, sv_n, nz, max_cn0);
                    klog(msg);
                }
            }
        }
    }
    return NULL;
}

/* Blocking QMI request/response on the existing QMI_LOC client socket.
 * Only used during ensure_qmi_connected() BEFORE the rx thread is started.
 * Returns 0 on success, -1 on QMI error (err_out set), -2 on timeout/send fail. */
static int qmi_cmd_sync(int s, uint32_t node, uint32_t port, uint16_t msg_id,
                        const uint8_t *pl, uint16_t plen, int timeout_ms, uint16_t *err_out) {
    if (err_out) *err_out = 0;
    uint16_t txn = g_txn++;
    uint8_t pkt[1536];
    if ((size_t)plen + sizeof(struct qmi_hdr) > sizeof(pkt)) return -2;
    struct qmi_hdr h = { .type = 0, .txn_id = txn, .msg_id = msg_id, .len = plen };
    memcpy(pkt, &h, sizeof(h));
    if (plen) memcpy(pkt + sizeof(h), pl, plen);
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    if (sendto(s, pkt, sizeof(h) + plen, 0, (struct sockaddr *)&dst, sizeof(dst)) <= 0) return -2;

    int waited = 0;
    while (waited < timeout_ms) {
        struct pollfd pfd = { .fd = s, .events = POLLIN };
        int pr = poll(&pfd, 1, 100);
        waited += 100;
        if (pr <= 0) continue;
        uint8_t rx[2048];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr *rh = (struct qmi_hdr *)rx;
        if (rh->type != 2 || rh->txn_id != txn || rh->msg_id != msg_id) continue;
        const uint8_t *body = rx + sizeof(struct qmi_hdr);
        uint16_t blen = rh->len;
        if ((size_t)n < sizeof(struct qmi_hdr) + blen) blen = (uint16_t)(n - sizeof(struct qmi_hdr));
        size_t off = 0;
        while (off + 3 <= blen) {
            uint8_t t = body[off];
            uint16_t l;
            memcpy(&l, body + off + 1, 2);
            off += 3;
            if (off + l > blen) break;
            if (t == 0x02 && l >= 4) {
                uint16_t result = 0, err = 0;
                memcpy(&result, body + off, 2);
                memcpy(&err, body + off + 2, 2);
                if (err_out) *err_out = err;
                return (result == 0 && err == 0) ? 0 : -1;
            }
            off += l;
        }
        return 0; /* response without result TLV: treat as accepted */
    }
    return -2;
}

/* Inject an offline XTRA3 database via QMI_LOC Inject Xtra Data (0x00A7).
 * Part numbers are 1-based on SDX55M; max part data is 1024 bytes. */
static void inject_xtra_file(int s, uint32_t node, uint32_t port) {
    const char *cands[] = {
        "/compat/firmware/xtra3grc.bin",
        "/data/local/tmp/xtra3grc.bin",
        "/data/local/tmp/xtra3grc_new.bin",
    };
    /* NOTE: filesystem mtimes are unreliable on this port (busybox vs musl clocks differ),
     * so do not filter by age here: prefer the canonical refreshed copy and fall back. */
    time_t now = time(NULL);
    const char *picked = NULL;
    FILE *f = NULL;
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        struct stat st;
        if (stat(cands[i], &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 2000) continue;
        FILE *tf = fopen(cands[i], "rb");
        if (!tf) continue;
        f = tf;
        picked = cands[i];
        break;
    }
    time_t best_age = 0;
    if (f) {
        struct stat st;
        if (stat(picked, &st) == 0) {
            best_age = now - st.st_mtime;
            if (best_age < 0) best_age = 0;
        }
    }
    if (!f) {
        klog("XTRA: no fresh xtra3grc.bin found (skipped)");
        return;
    }
    fseek(f, 0, SEEK_END);
    long szl = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (szl < 2000 || szl > 1024 * 1024) {
        fclose(f);
        klog("XTRA: file size invalid (skipped)");
        return;
    }
    size_t sz = (size_t)szl;
    uint8_t *data = malloc(sz);
    if (!data || fread(data, 1, sz, f) != sz) {
        if (data) free(data);
        fclose(f);
        klog("XTRA: read failed (skipped)");
        return;
    }
    fclose(f);

    const int part_size = 1024;
    int total_parts = (int)((sz + (size_t)part_size - 1) / (size_t)part_size);
    char msg[160];
    snprintf(msg, sizeof(msg), "XTRA: injecting %s size=%zu parts=%d age=%ldh",
             picked, sz, total_parts, (long)(best_age / 3600));
    klog(msg);

    int ok = 0;
    for (int i = 0; i < total_parts; i++) {
        size_t start = (size_t)i * (size_t)part_size;
        size_t clen = sz - start;
        if (clen > (size_t)part_size) clen = (size_t)part_size;
        uint8_t tmp[1026];
        uint16_t l16 = (uint16_t)clen;
        memcpy(tmp, &l16, 2);
        memcpy(tmp + 2, data + start, clen);

        uint8_t pl[1200];
        size_t off = 0;
        uint32_t total_size = (uint32_t)sz;
        uint16_t total_parts16 = (uint16_t)total_parts;
        uint16_t part_num = (uint16_t)(i + 1); /* 1-based */
        off = append_tlv(pl, off, 0x01, &total_size, 4);
        off = append_tlv(pl, off, 0x02, &total_parts16, 2);
        off = append_tlv(pl, off, 0x03, &part_num, 2);
        off = append_tlv(pl, off, 0x04, tmp, (uint16_t)(2 + clen));

        uint16_t err = 0;
        int rc = qmi_cmd_sync(s, node, port, QMI_LOC_INJECT_XTRA_DATA_REQ, pl, (uint16_t)off, 2000, &err);
        if (rc != 0) {
            snprintf(msg, sizeof(msg), "XTRA: part %d/%d failed rc=%d err=0x%04x", i + 1, total_parts, rc, err);
            klog(msg);
            break;
        }
        ok++;
        usleep(10000);
    }
    free(data);
    snprintf(msg, sizeof(msg), "XTRA: injected %d/%d parts ok", ok, total_parts);
    klog(msg);
}

static void *inject_coarse_pos_thread(void *arg) {
    (void)arg;
    /* Fetch city-level coarse lat/lon via IP solely to assist SDX55M Doppler search (horUnc=25km).
     * Never reported to HarmonyOS as a location fix! */
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo("ip-api.com", "80", &hints, &res) != 0 || !res) return NULL;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return NULL; }
    struct timeval tv = { .tv_sec = 4, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        close(fd); freeaddrinfo(res); return NULL;
    }
    freeaddrinfo(res);

    const char *req = "GET /line/?fields=lat,lon HTTP/1.0\r\nHost: ip-api.com\r\nConnection: close\r\n\r\n";
    if (send(fd, req, strlen(req), 0) <= 0) { close(fd); return NULL; }
    char buf[1024];
    ssize_t n = 0, r;
    while (n < (ssize_t)sizeof(buf) - 1 && (r = recv(fd, buf + n, sizeof(buf) - 1 - (size_t)n, 0)) > 0) n += r;
    close(fd);
    buf[n] = '\0';

    char *body = strstr(buf, "\r\n\r\n");
    if (!body) return NULL;
    body += 4;
    double lat = 0.0, lon = 0.0;
    if (sscanf(body, "%lf\n%lf", &lat, &lon) != 2) return NULL;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0 || (lat == 0.0 && lon == 0.0)) return NULL;
    /* IP geolocation is city-level and can be wildly wrong behind proxies/VPN.
     * Only use it in mainland China, and advertise a very loose 200 km
     * uncertainty: a wrong city would otherwise mislead initial Doppler search
     * and the chip would see CN0=0 for every satellite. */
    if (lat < 18.0 || lat > 54.0 || lon < 73.0 || lon > 136.0) {
        klog("Coarse assist pos from IP outside China, skipping position injection");
        return NULL;
    }

    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) return NULL;
    uint32_t node = 0, port = 0;
    if (lookup_qmi_loc(s, &node, &port) == 0) {
        uint8_t pl[96];
        size_t off = 0;
        float hunc = 200000.0f; /* 200 km: IP geo is city-level and may be off; keep Doppler search wide */
        uint8_t hconf = 20;
        uint64_t utc_ms = (uint64_t)now_utc_ms();
        off = append_tlv(pl, off, 0x10, &lat, 8);
        off = append_tlv(pl, off, 0x11, &lon, 8);
        off = append_tlv(pl, off, 0x12, &hunc, 4);
        off = append_tlv(pl, off, 0x13, &hconf, 1);
        if (utc_ms > 1700000000000ULL) {
            off = append_tlv(pl, off, 0x1B, &utc_ms, 8); /* UTC Timestamp is TLV 0x1B (0x1A is Altitude Source) */
        }
        send_qmi(s, node, port, QMI_LOC_INJECT_POSITION_REQ, pl, (uint16_t)off);
        g_pos_injected = 1;
        char msg[128];
        snprintf(msg, sizeof(msg), "Injected coarse assist pos (%.2f, %.2f, unc=200km, conf=20) into QMI_LOC", lat, lon);
        klog(msg);
    }
    close(s);
    return NULL;
}

static void maybe_inject_utc(int s, uint32_t node, uint32_t port) {
    if (g_utc_injected || s < 0 || node == 0) return;
    int64_t utc_ms_signed = now_utc_ms();
    if (utc_ms_signed > 1700000000000LL) {
        uint8_t pl[32];
        uint64_t utc_ms = (uint64_t)utc_ms_signed;
        uint32_t utc_unc = 5000;
        size_t off = 0;
        off = append_tlv(pl, off, 0x01, &utc_ms, 8);
        off = append_tlv(pl, off, 0x02, &utc_unc, 4);
        send_qmi(s, node, port, QMI_LOC_INJECT_UTC_TIME_REQ, pl, (uint16_t)off);
        g_utc_injected = 1;
        klog("Injected real UTC time into QMI_LOC");
    }
}

/* Best-effort QMI_DMS SET_OPERATING_MODE(ONLINE) so the modem RF is enabled. */
static void ensure_dms_online(void) {
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0) { close(s); return; }
    struct sockaddr_qrtr ctrl = { .sq_family = AF_QIPCRTR, .sq_node = me.sq_node, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt lk;
    memset(&lk, 0, sizeof(lk));
    lk.cmd = 10; /* QRTR_TYPE_NEW_LOOKUP */
    lk.server.service = 0x02; /* QMI_DMS */
    sendto(s, &lk, sizeof(lk), 0, (struct sockaddr *)&ctrl, sizeof(ctrl));

    uint32_t dnode = 0, dport = 0;
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    for (int i = 0; i < 8 && poll(&pfd, 1, 200) > 0; i++) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 && rx.server.service == 0x02 && rx.server.node != 0) {
            dnode = rx.server.node; dport = rx.server.port; break;
        }
    }
    if (!dnode) { close(s); return; }

    uint8_t pl[4] = { 0x01, 0x01, 0x00, 0x00 }; /* TLV 0x01 len 1: ONLINE(0) */
    send_qmi(s, dnode, dport, QMI_DMS_SET_OPERATING_MODE_REQ, pl, sizeof(pl));
    close(s);
}

static int ensure_qmi_connected(void) {
    if (g_qrtr_fd >= 0 && g_loc_node != 0) return 0;

    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) {
        klog("socket(AF_QIPCRTR) failed");
        return -1;
    }
    uint32_t node = 0, port = 0;
    int found = 0;
    for (int i = 0; i < 5; i++) {
        if (lookup_qmi_loc(s, &node, &port) == 0) {
            found = 1;
            break;
        }
        usleep(300000);
    }
    if (!found) {
        klog("QMI_LOC (0x10) not found on QRTR");
        close(s);
        return -1;
    }

    g_qrtr_fd = s;
    g_loc_node = node;
    g_loc_port = port;

    char msg[128];
    snprintf(msg, sizeof(msg), "Connected to QMI_LOC node=%u port=%u", node, port);
    klog(msg);

    /* Ensure modem is ONLINE (not LPM/OFFLINE) so RF/GNSS front-end is active */
    ensure_dms_online();

    /* Register events: POS(0x1) | SV(0x2) | NMEA(0x4) | ENGINE(0x80) | FIX_SESSION(0x100).
     * Client String ID (0x10) + Client Type (0x11, AFW=1) + notification flag (0x12) are REQUIRED
     * on this SDX55M Gen9 LOC firmware: without them SET_ENGINE_LOCK / START fail with
     * 0x005e/0x002e or SESSION_OWNERSHIP and the engine never starts. */
    uint8_t pl[64];
    uint64_t mask = 0x01 | 0x02 | 0x04 | 0x80 | 0x100;
    uint32_t ctype = 1; /* AFW */
    uint8_t notif = 1;
    size_t off = append_tlv(pl, 0, 0x01, &mask, 8);
    off = append_tlv(pl, off, 0x10, "PSYC", 4);
    off = append_tlv(pl, off, 0x11, &ctype, 4);
    off = append_tlv(pl, off, 0x12, &notif, 1);
    uint16_t reg_err = 0;
    int reg_rc = qmi_cmd_sync(s, node, port, QMI_LOC_REG_EVENTS_REQ, pl, (uint16_t)off, 2000, &reg_err);
    snprintf(msg, sizeof(msg), "REG_EVENTS rc=%d err=0x%04x", reg_rc, reg_err);
    klog(msg);

    /* Enable all NMEA sentence types (GPS + GLO + BDS + GAL) */
    uint32_t nmea_all = 0x00FFFFFF;
    off = append_tlv(pl, 0, 0x01, &nmea_all, 4);
    send_qmi(s, node, port, QMI_LOC_SET_NMEA_TYPES_REQ, pl, (uint16_t)off);
    usleep(150000);

    /* Unlock GNSS engine (lockType = 1 = NONE) */
    uint32_t lock_none = 1;
    off = append_tlv(pl, 0, 0x01, &lock_none, 4);
    send_qmi(s, node, port, QMI_LOC_SET_ENGINE_LOCK_REQ, pl, (uint16_t)off);
    usleep(150000);

    /* Standalone operation mode (4) */
    uint32_t op_standalone = 4;
    off = append_tlv(pl, 0, 0x01, &op_standalone, 4);
    send_qmi(s, node, port, QMI_LOC_SET_OPERATION_MODE_REQ, pl, (uint16_t)off);
    usleep(100000);

    /* Inject current UTC time ONLY if wall clock is synced (after 2023; pre-1980 underflows GPS week!) */
    maybe_inject_utc(s, node, port);
    usleep(120000);

    /* Inject fresh XTRA3 predicted orbits so acquisition does not need ephemeris download */
    inject_xtra_file(s, node, port);

    usleep(200000);

    g_rx_stop = 0;
    pthread_create(&g_rx_thread, NULL, rx_thread_fn, NULL);
    if (!g_pos_injected) {
        pthread_t pt;
        if (pthread_create(&pt, NULL, inject_coarse_pos_thread, NULL) == 0) {
            pthread_detach(pt);
        }
    }
    return 0;
}

/* ---- Wi-Fi network-location fallback (no third-party API key required) ----
 * BeaconDB (Mozilla MLS-compatible) has almost no Wi-Fi coverage in China, so the
 * primary indoor source is a self-learned local AP database: whenever a REAL GNSS
 * fix is available we bind the visible BSSIDs to that coordinate; indoors we do
 * RSSI-weighted centroid over the known APs.  BeaconDB is only a fallback when the
 * local DB has no match, and IP-fallback results (>5 km) are rejected. */
#define WPA_CTRL_PATH "/data/service/el1/public/wifi/sockets/wpa/wlan0"
#define WIFI_DB_PATH  "/data/local/tmp/psyche_wifi_apdb.txt"
#define MAX_WIFI_APS  48

typedef struct { char mac[18]; int rssi; } wifi_ap_t;
typedef struct { char mac[18]; double lat, lon; float rssi; int hits; } wifi_db_ent_t;

static wifi_db_ent_t g_wifi_db[MAX_WIFI_APS];
static int g_wifi_db_n = 0;
static pthread_mutex_t g_wifi_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_net_started = 0;
static time_t g_last_beacon = 0;

static int net_wpa_cmd(int fd, const struct sockaddr_un *srv, const char *cmd, char *out, size_t outsz) {
    if (sendto(fd, cmd, strlen(cmd), 0, (const struct sockaddr *)srv, sizeof(*srv)) < 0) return -1;
    ssize_t n = recv(fd, out, outsz - 1, 0);
    if (n < 0) return -1;
    out[n] = '\0';
    return (int)n;
}

static int net_wifi_scan(wifi_ap_t *aps, int max) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un local, srv;
    memset(&local, 0, sizeof(local));
    local.sun_family = AF_UNIX;
    snprintf(local.sun_path, sizeof(local.sun_path), "/data/local/tmp/wpa_net_%d", (int)getpid());
    unlink(local.sun_path);
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) { close(fd); return -1; }
    memset(&srv, 0, sizeof(srv));
    srv.sun_family = AF_UNIX;
    snprintf(srv.sun_path, sizeof(srv.sun_path), "%s", WPA_CTRL_PATH);
    struct timeval tv = { 8, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char buf[16384];
    if (net_wpa_cmd(fd, &srv, "SCAN", buf, sizeof(buf)) < 0) goto fail;
    sleep(4);
    if (net_wpa_cmd(fd, &srv, "SCAN_RESULTS", buf, sizeof(buf)) < 0) goto fail;

    int n = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "bssid", 5) == 0) continue;
        char mac[20] = {0};
        int freq = 0, sig = 0;
        if (sscanf(line, "%17s\t%d\t%d", mac, &freq, &sig) != 3) continue;
        if (strlen(mac) != 17) continue;
        strncpy(aps[n].mac, mac, 17);
        aps[n].mac[17] = 0;
        aps[n].rssi = sig;
        n++;
    }
    unlink(local.sun_path);
    close(fd);
    return n;
fail:
    unlink(local.sun_path);
    close(fd);
    return -1;
}

static void net_db_load(void) {
    FILE *f = fopen(WIFI_DB_PATH, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f) && g_wifi_db_n < MAX_WIFI_APS) {
        wifi_db_ent_t e;
        memset(&e, 0, sizeof(e));
        if (sscanf(line, "%17s %lf %lf %f %d", e.mac, &e.lat, &e.lon, &e.rssi, &e.hits) == 5 &&
            strlen(e.mac) == 17 && e.lat > -90 && e.lat < 90 && e.lon > -180 && e.lon < 180)
            g_wifi_db[g_wifi_db_n++] = e;
    }
    fclose(f);
    char msg[64];
    snprintf(msg, sizeof(msg), "NETLOC: loaded %d known APs", g_wifi_db_n);
    klog(msg);
}

static void net_db_save(void) {
    FILE *f = fopen(WIFI_DB_PATH, "w");
    if (!f) return;
    for (int i = 0; i < g_wifi_db_n; i++) {
        fprintf(f, "%s %.8f %.8f %.1f %d\n", g_wifi_db[i].mac, g_wifi_db[i].lat,
                g_wifi_db[i].lon, g_wifi_db[i].rssi, g_wifi_db[i].hits);
    }
    fclose(f);
}

/* Learn AP positions from a trusted GNSS fix. */
static void net_db_learn(const wifi_ap_t *aps, int n, double lat, double lon) {
    pthread_mutex_lock(&g_wifi_lock);
    int added = 0;
    for (int i = 0; i < n; i++) {
        int k = -1;
        for (int j = 0; j < g_wifi_db_n; j++)
            if (!strcmp(g_wifi_db[j].mac, aps[i].mac)) { k = j; break; }
        if (k >= 0) {
            wifi_db_ent_t *e = &g_wifi_db[k];
            double w = 0.25;
            e->lat = e->lat * (1.0 - w) + lat * w;
            e->lon = e->lon * (1.0 - w) + lon * w;
            e->rssi = e->rssi * 0.75f + (float)aps[i].rssi * 0.25f;
            if (e->hits < 100000) e->hits++;
        } else if (g_wifi_db_n < MAX_WIFI_APS) {
            wifi_db_ent_t *e = &g_wifi_db[g_wifi_db_n++];
            memset(e, 0, sizeof(*e));
            strncpy(e->mac, aps[i].mac, 17);
            e->mac[17] = 0;
            e->lat = lat; e->lon = lon;
            e->rssi = (float)aps[i].rssi;
            e->hits = 1;
            added++;
        }
    }
    net_db_save();
    pthread_mutex_unlock(&g_wifi_lock);
    if (added) {
        char msg[80];
        snprintf(msg, sizeof(msg), "NETLOC: learned %d new APs from GNSS fix (db=%d)", added, g_wifi_db_n);
        klog(msg);
    }
}

/* RSSI-weighted centroid over locally known APs. Returns matched AP count. */
static int net_db_estimate(const wifi_ap_t *aps, int n, double *lat, double *lon, float *acc) {
    double sw = 0, slat = 0, slon = 0;
    int matched = 0;
    pthread_mutex_lock(&g_wifi_lock);
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < g_wifi_db_n; j++) {
            if (strcmp(g_wifi_db[j].mac, aps[i].mac)) continue;
            float w;
            int r = aps[i].rssi;
            if (r > -50) w = 8.0f;
            else if (r > -60) w = 4.0f;
            else if (r > -70) w = 2.0f;
            else if (r > -80) w = 1.0f;
            else w = 0.5f;
            sw += w;
            slat += g_wifi_db[j].lat * w;
            slon += g_wifi_db[j].lon * w;
            matched++;
            break;
        }
    }
    pthread_mutex_unlock(&g_wifi_lock);
    if (!matched || sw <= 0) return 0;
    *lat = slat / sw;
    *lon = slon / sw;
    double base = matched >= 3 ? 30.0 : (matched == 2 ? 50.0 : 100.0);
    *acc = (float)base;
    return matched;
}

/* HTTPS POST via /system/bin/openssl s_client (no TLS library in this static adapter). */
static int net_https_post(const char *host, const char *path, const char *json, char *resp, size_t respsz) {
    int pin[2], pout[2];
    if (pipe(pin) < 0 || pipe(pout) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pin[0], 0);
        dup2(pout[1], 1);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) dup2(dn, 2);
        close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]);
        char conn[128];
        snprintf(conn, sizeof(conn), "%s:443", host);
        const char *cands[] = { "/system/bin/openssl", "/vendor/bin/openssl", "/compat/bin/openssl", "openssl" };
        for (size_t i = 0; i < sizeof(cands)/sizeof(cands[0]); i++)
            execlp(cands[i], "openssl", "s_client", "-quiet", "-connect", conn, "-servername", host, (char *)NULL);
        _exit(127);
    }
    close(pin[0]); close(pout[1]);
    if (pid < 0) { close(pin[1]); close(pout[0]); return -1; }
    char hdr[512];
    int hl = snprintf(hdr, sizeof(hdr),
        "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: psyche-hmos/1.0\r\n"
        "Accept: application/json\r\nContent-Type: application/json\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n", path, host, (int)strlen(json));
    (void)!write(pin[1], hdr, (size_t)hl);
    (void)!write(pin[1], json, strlen(json));
    close(pin[1]);

    size_t total = 0;
    time_t start = time(NULL);
    while (total < respsz - 1) {
        struct pollfd pfd = { .fd = pout[0], .events = POLLIN };
        int pr = poll(&pfd, 1, 500);
        if (pr <= 0) {
            if (time(NULL) - start > 12) break;
            int st = 0;
            if (waitpid(pid, &st, WNOHANG) == pid) break;
            continue;
        }
        ssize_t r = read(pout[0], resp + total, respsz - 1 - total);
        if (r <= 0) break;
        total += (size_t)r;
    }
    resp[total] = 0;
    close(pout[0]);
    int st = 0;
    for (int i = 0; i < 20; i++) {
        if (waitpid(pid, &st, WNOHANG) == pid) break;
        usleep(100000);
    }
    if (total == 0) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
    return (int)total;
}

/* BeaconDB fallback: reject IP-fallback / coarse (>5 km) results. */
static int net_beacon_query(const wifi_ap_t *aps, int n, double *lat, double *lon, float *acc) {
    char json[8192];
    size_t off = 0;
    off += (size_t)snprintf(json + off, sizeof(json) - off, "{\"considerIp\":false,\"wifiAccessPoints\":[");
    for (int i = 0; i < n; i++)
        off += (size_t)snprintf(json + off, sizeof(json) - off, "%s{\"macAddress\":\"%s\",\"signalStrength\":%d,\"age\":0}",
                                i ? "," : "", aps[i].mac, aps[i].rssi);
    off += (size_t)snprintf(json + off, sizeof(json) - off, "]}");
    char resp[8192];
    if (net_https_post("api.beacondb.net", "/v1/geolocate", json, resp, sizeof(resp)) <= 0) return 0;
    char *body = strstr(resp, "\r\n\r\n");
    if (body) body += 4; else body = resp;
    char *plat = strstr(body, "\"lat\"");
    char *plng = strstr(body, "\"lng\"");
    char *pacc = strstr(body, "\"accuracy\"");
    if (!plat || !plng || !pacc) return 0;
    double la = 0, lo = 0; float ac = 0;
    if (sscanf(plat, "\"lat\":%lf", &la) != 1) return 0;
    if (sscanf(plng, "\"lng\":%lf", &lo) != 1) return 0;
    if (sscanf(pacc, "\"accuracy\":%f", &ac) != 1) return 0;
    if (ac <= 0 || ac > 5000.0f || la < -90 || la > 90 || lo < -180 || lo > 180) {
        char msg[96];
        snprintf(msg, sizeof(msg), "NETLOC: BeaconDB result too coarse (acc=%.0fm), ignored", ac);
        klog(msg);
        return 0;
    }
    *lat = la; *lon = lo; *acc = ac;
    return 1;
}

static void net_report_fix(double lat, double lon, float acc, const char *src, int aps) {
    GnssLocation loc;
    memset(&loc, 0, sizeof(loc));
    loc.size = sizeof(loc);
    loc.fieldValidity = (1u << 0) | (1u << 4) | (1u << 5);
    loc.latitude = lat;
    loc.longitude = lon;
    loc.horizontalAccuracy = acc;
    loc.verticalAccuracy = acc * 1.5f;
    loc.timeForFix = now_utc_ms();
    loc.timeSinceBoot = now_boottime_ns();
    loc.timeUncertainty = 0;

    pthread_mutex_lock(&g_lock);
    g_last_fix = loc;
    g_last_fix_ts = time(NULL);
    g_last_fix_src = 2;
    int active = g_client_active;
    void (*cb)(GnssLocation *) = g_cb.locationUpdate;
    pthread_mutex_unlock(&g_lock);

    static uint32_t s_net_fix = 0;
    s_net_fix++;
    if (s_net_fix <= 5 || (s_net_fix % 10) == 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "NETLOC_FIX #%u src=%s lat=%.6f lon=%.6f acc=%.1f aps=%d",
                 s_net_fix, src, lat, lon, acc, aps);
        klog(msg);
    }
    if (active && cb) cb(&loc);
}

static void *net_thread_fn(void *arg) {
    (void)arg;
    net_db_load();
    wifi_ap_t aps[MAX_WIFI_APS];
    for (;;) {
        sleep(15);
        pthread_mutex_lock(&g_lock);
        int active = g_client_active;
        GnssLocation fix = g_last_fix;
        time_t fts = g_last_fix_ts;
        int src = g_last_fix_src;
        pthread_mutex_unlock(&g_lock);
        if (!active && !g_running) continue;

        int n = net_wifi_scan(aps, MAX_WIFI_APS);
        if (n <= 0) continue;
        time_t now = time(NULL);
        int gnss_fresh = (fts > 0 && now - fts <= 20 && src == 1 && fix.horizontalAccuracy > 0 &&
                          fix.horizontalAccuracy <= 60.0f);
        if (gnss_fresh) {
            net_db_learn(aps, n, fix.latitude, fix.longitude);
            continue;
        }
        if (!active) continue;
        if (fts > 0 && now - fts <= 15 && src == 1) continue; /* GNSS still good */

        double lat = 0, lon = 0;
        float acc = 0;
        int matched = net_db_estimate(aps, n, &lat, &lon, &acc);
        if (matched > 0) {
            net_report_fix(lat, lon, acc, "localdb", matched);
            continue;
        }
        if (now - g_last_beacon > 120) {
            g_last_beacon = now;
            if (net_beacon_query(aps, n, &lat, &lon, &acc))
                net_report_fix(lat, lon, acc, "beacondb", n);
        }
    }
    return NULL;
}

static void netloc_start(void) {
    if (g_net_started) return;
    g_net_started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, net_thread_fn, NULL) == 0) pthread_detach(t);
}

/* ---- GnssVendorInterface callbacks ---- */

static int psyche_enable_gnss(GnssCallbackStruct *callbacks) {
    pthread_mutex_lock(&g_lock);
    klog("enableGnss called");
    if (callbacks) {
        memcpy(&g_cb, &callbacks->gnssCallback, sizeof(g_cb));
    }
    ensure_qmi_connected();
    g_enabled = 1;
    pthread_mutex_unlock(&g_lock);
    netloc_start();
    /* Never invoke HDI callbacks synchronously inside enableGnss: GnssInterfaceImpl holds g_mutex! */
    return 0;
}

static int psyche_disable_gnss(void) {
    pthread_mutex_lock(&g_lock);
    klog("disableGnss called");
    if (g_running && g_qrtr_fd >= 0) {
        uint8_t pl[16];
        uint8_t sid = 1;
        size_t off = append_tlv(pl, 0, 0x01, &sid, 1);
        send_qmi(g_qrtr_fd, g_loc_node, g_loc_port, QMI_LOC_STOP_REQ, pl, (uint16_t)off);
        g_running = 0;
    }
    if (g_qrtr_fd >= 0) {
        g_rx_stop = 1;
        int fd = g_qrtr_fd;
        g_qrtr_fd = -1;
        g_loc_node = 0;
        g_loc_port = 0;
        pthread_mutex_unlock(&g_lock);
        pthread_join(g_rx_thread, NULL);
        close(fd);
        pthread_mutex_lock(&g_lock);
    }
    g_enabled = 0;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int psyche_start_gnss(uint32_t type) {
    (void)type;
    pthread_mutex_lock(&g_lock);
    g_client_active = 1;
    g_linger_until = 0;
    if (ensure_qmi_connected() == 0) {
        maybe_inject_utc(g_qrtr_fd, g_loc_node, g_loc_port);
        if (!g_running) {
            klog("startGnss -> sending QMI_LOC_START_REQ");
            uint8_t pl[64];
            size_t off = 0;
            uint8_t sid = 1;
            uint32_t rec = 1; /* PERIODIC */
            uint32_t interval = 1000;
            off = append_tlv(pl, off, 0x01, &sid, 1);
            off = append_tlv(pl, off, 0x10, &rec, 4);
            off = append_tlv(pl, off, 0x13, &interval, 4);
            send_qmi(g_qrtr_fd, g_loc_node, g_loc_port, QMI_LOC_START_REQ, pl, (uint16_t)off);
            g_running = 1;
        } else {
            klog("startGnss -> reusing warm QMI_LOC session (zero tracking loss)");
        }
    }
    int deliver_cached = (g_last_fix_ts > 0 && (time(NULL) - g_last_fix_ts) <= 10 && g_cb.locationUpdate != NULL);
    GnssLocation cached = g_last_fix;
    pthread_mutex_unlock(&g_lock);
    if (deliver_cached) {
        g_cb.locationUpdate(&cached);
    }
    return 0;
}

static int psyche_stop_gnss(uint32_t type) {
    (void)type;
    pthread_mutex_lock(&g_lock);
    g_client_active = 0;
    if (g_running) {
        /* Keep SDX55M GNSS tracking warm for 90s so 5s single-shot timeouts don't abort 30s ephemeris decode */
        g_linger_until = time(NULL) + 90;
        klog("stopGnss -> lingering QMI_LOC session warm for 90s");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int psyche_set_ref_info(const void *refInfo) {
    (void)refInfo;
    return 0;
}

static int psyche_set_config_para(const void *para) {
    (void)para;
    return 0;
}

static int psyche_remove_aux_data(uint16_t flags) {
    (void)flags;
    return 0;
}

static int psyche_inject_predict_data(const char *data, size_t len) {
    (void)data;
    (void)len;
    return 0;
}

static int psyche_get_cached_size(void) {
    return 0;
}

static int psyche_flush_cached(void) {
    return 0;
}

static const void *psyche_get_module_iface(int iface) {
    (void)iface;
    return NULL;
}

static int psyche_reset_gnss(void) {
    return 0;
}

static const GnssVendorInterfaceT g_gnss_iface = {
    .size = sizeof(GnssVendorInterfaceT),
    .enableGnss = psyche_enable_gnss,
    .disableGnss = psyche_disable_gnss,
    .startGnss = psyche_start_gnss,
    .stopGnss = psyche_stop_gnss,
    .setGnssReferenceInfo = psyche_set_ref_info,
    .setGnssConfigPara = psyche_set_config_para,
    .removeAuxiliaryData = psyche_remove_aux_data,
    .injectPredictGnssData = psyche_inject_predict_data,
    .getCachedGnssLocationsSize = psyche_get_cached_size,
    .flushCachedGnssLocations = psyche_flush_cached,
    .getGnssModuleIface = psyche_get_module_iface,
    .resetGnss = psyche_reset_gnss,
};

static const GnssVendorInterfaceT *psyche_get_gnss_interface(void) {
    klog("getGnssInterface() -> returning QMI_LOC GnssVendorInterface");
    return &g_gnss_iface;
}

__attribute__((visibility("default")))
const GnssVendorDeviceT GnssVendorInterface = {
    .size = sizeof(GnssVendorDeviceT),
    .getGnssInterface = psyche_get_gnss_interface,
};
