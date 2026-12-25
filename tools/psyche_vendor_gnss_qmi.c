/*
 * psyche_vendor_gnss_qmi.c -> vendorGnssAdapter.so
 *
 * OpenHarmony GNSS HDI v2.0 vendor adapter for Xiaomi 12X (psyche, SM8250 + SDX55M).
 * Bridges OHOS::HDI::Location::Gnss::V2_0 (libgnss_interface_service_2.0.z.so)
 * directly to Qualcomm SDX55M's hardware QMI_LOC (service 0x10) over AF_QIPCRTR.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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
#define QMI_LOC_INJECT_UTC_TIME_REQ      0x0038
#define QMI_LOC_SET_ENGINE_LOCK_REQ      0x003A
#define QMI_LOC_SET_NMEA_TYPES_REQ       0x003E
#define QMI_LOC_SET_OPERATION_MODE_REQ   0x004A
#define QMI_DMS_GET_OPERATING_MODE_REQ   0x002D
#define QMI_DMS_SET_OPERATING_MODE_REQ   0x002E

/* ---- Global state ---- */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static GnssBasicCallbackIfaces g_cb;
static int g_enabled = 0;
static int g_running = 0;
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
        } else if (t == 0x13 && l == 4) {
            memcpy(&hacc, p + off, 4);
            validity |= (1u << 4); /* HAS_HORIZONTAL_ACCURACY */
        } else if (t == 0x15 && l == 4) {
            memcpy(&alt, p + off, 4);
            validity |= (1u << 1); /* HAS_ALTITUDE */
        } else if (t == 0x17 && l == 4) {
            memcpy(&vacc, p + off, 4);
            validity |= (1u << 5); /* HAS_VERTICAL_ACCURACY */
        } else if (t == 0x18 && l == 4) {
            memcpy(&speed, p + off, 4);
            validity |= (1u << 2); /* HAS_SPEED */
        } else if (t == 0x1a && l == 4) {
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

        g_fix_count++;
        if (g_fix_count <= 5 || (g_fix_count % 30) == 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "FIX #%u lat=%.6f lon=%.6f alt=%.1f acc=%.1f",
                     g_fix_count, lat, lon, alt, hacc);
            klog(msg);
        }
        if (g_cb.locationUpdate) {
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
        if (pr <= 0) continue;
        ssize_t n = recv(fd, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr *h = (struct qmi_hdr *)rx;
        const uint8_t *body = rx + sizeof(struct qmi_hdr);
        if (h->type == 4) {
            if (h->msg_id == QMI_LOC_EVENT_POSITION_REPORT) {
                handle_position_report(body, h->len);
            } else if (h->msg_id == QMI_LOC_EVENT_NMEA) {
                handle_nmea_ind(body, h->len);
            }
        }
    }
    return NULL;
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

    /* Register events: POS(0x1) | SV(0x2) | NMEA(0x4) | ENGINE(0x80) | FIX_SESSION(0x100) */
    uint8_t pl[64];
    uint64_t mask = 0x01 | 0x02 | 0x04 | 0x80 | 0x100;
    size_t off = append_tlv(pl, 0, 0x01, &mask, 8);
    send_qmi(s, node, port, QMI_LOC_REG_EVENTS_REQ, pl, (uint16_t)off);

    /* Enable all NMEA sentence types */
    uint32_t nmea_all = 0x0000FFFF;
    off = append_tlv(pl, 0, 0x01, &nmea_all, 4);
    send_qmi(s, node, port, QMI_LOC_SET_NMEA_TYPES_REQ, pl, (uint16_t)off);

    /* Unlock GNSS engine (lockType = 1 = NONE) */
    uint32_t lock_none = 1;
    off = append_tlv(pl, 0, 0x01, &lock_none, 4);
    send_qmi(s, node, port, QMI_LOC_SET_ENGINE_LOCK_REQ, pl, (uint16_t)off);

    /* Standalone operation mode (4) */
    uint32_t op_standalone = 4;
    off = append_tlv(pl, 0, 0x01, &op_standalone, 4);
    send_qmi(s, node, port, QMI_LOC_SET_OPERATION_MODE_REQ, pl, (uint16_t)off);

    /* Inject current UTC time ONLY if wall clock is synced (after 2023; pre-1980 underflows GPS week!) */
    int64_t utc_ms_signed = now_utc_ms();
    if (utc_ms_signed > 1700000000000LL) {
        uint64_t utc_ms = (uint64_t)utc_ms_signed;
        uint32_t utc_unc = 5000;
        off = 0;
        off = append_tlv(pl, off, 0x01, &utc_ms, 8);
        off = append_tlv(pl, off, 0x02, &utc_unc, 4);
        send_qmi(s, node, port, QMI_LOC_INJECT_UTC_TIME_REQ, pl, (uint16_t)off);
    }

    usleep(200000);

    g_rx_stop = 0;
    pthread_create(&g_rx_thread, NULL, rx_thread_fn, NULL);
    return 0;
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
    klog("startGnss called -> sending QMI_LOC_START_REQ");
    if (ensure_qmi_connected() == 0) {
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
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int psyche_stop_gnss(uint32_t type) {
    (void)type;
    pthread_mutex_lock(&g_lock);
    klog("stopGnss called -> sending QMI_LOC_STOP_REQ");
    if (g_qrtr_fd >= 0) {
        uint8_t pl[16];
        uint8_t sid = 1;
        size_t off = append_tlv(pl, 0, 0x01, &sid, 1);
        send_qmi(g_qrtr_fd, g_loc_node, g_loc_port, QMI_LOC_STOP_REQ, pl, (uint16_t)off);
    }
    g_running = 0;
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
