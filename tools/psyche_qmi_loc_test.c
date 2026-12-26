/*
 * psyche_qmi_loc_test.c
 *
 * Minimal QMI_LOC (service_id = 0x10) client over AF_QIPCRTR to verify real
 * hardware GNSS satellite reception and position fixes from Xiaomi 12X's SDX55M.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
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

struct __attribute__((packed)) qmi_tlv {
    uint8_t type;
    uint16_t len;
};

/* QMI_LOC message IDs */
#define QMI_LOC_REG_EVENTS_REQ           0x0021
#define QMI_LOC_START_REQ                0x0022
#define QMI_LOC_STOP_REQ                 0x0023
#define QMI_LOC_EVENT_POSITION_REPORT    0x0024
#define QMI_LOC_EVENT_GNSS_SV_INFO       0x0025
#define QMI_LOC_EVENT_NMEA               0x0026
#define QMI_LOC_EVENT_ENGINE_STATE       0x002B

static int find_qmi_loc(int s, uint32_t *out_node, uint32_t *out_port) {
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
    while (poll(&pfd, 1, 2000) > 0) {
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

static size_t append_tlv(uint8_t *buf, size_t off, uint8_t type, const void *val, uint16_t len) {
    buf[off] = type;
    memcpy(buf + off + 1, &len, 2);
    memcpy(buf + off + 3, val, len);
    return off + 3 + len;
}

static int send_qmi(int s, uint32_t node, uint32_t port, uint16_t txn, uint16_t msg_id,
                    const uint8_t *payload, uint16_t plen) {
    uint8_t pkt[512];
    struct qmi_hdr h = { .type = 0, .txn_id = txn, .msg_id = msg_id, .len = plen };
    memcpy(pkt, &h, sizeof(h));
    if (plen > 0) memcpy(pkt + sizeof(h), payload, plen);
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    return (sendto(s, pkt, sizeof(h) + plen, 0, (struct sockaddr *)&dst, sizeof(dst)) > 0) ? 0 : -1;
}

static void parse_position_ind(const uint8_t *p, uint16_t len) {
    uint32_t sess_status = 99;
    double lat = 0, lon = 0;
    float alt = 0, hacc = 0;
    int has_lat = 0, has_lon = 0;

    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;
        if (t == 0x01 && l == 4) memcpy(&sess_status, p + off, 4);
        else if (t == 0x10 && l == 8) { memcpy(&lat, p + off, 8); has_lat = 1; }
        else if (t == 0x11 && l == 8) { memcpy(&lon, p + off, 8); has_lon = 1; }
        else if (t == 0x12 && l == 4) memcpy(&hacc, p + off, 4);
        else if (t == 0x13 && l == 4) memcpy(&alt, p + off, 4);
        off += l;
    }
    printf("[QMI_LOC POS] status=%u has_fix=%d lat=%.6f lon=%.6f alt=%.1fm acc=%.1fm\n",
           sess_status, (has_lat && has_lon), lat, lon, alt, hacc);
    fflush(stdout);
}

static void parse_sv_ind(const uint8_t *p, uint16_t len) {
    size_t off = 0;
    int printed = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;
        if ((t == 0x10 || t == 0x11) && l >= 1) {
            uint8_t cnt = p[off];
            printf("[QMI_LOC SV] TLV=0x%02x len=%u cnt=%u", t, l, cnt);
            if (cnt > 0 && l >= 1 + 25) {
                size_t esz = (l - 1) / cnt;
                int shown = 0, nz = 0;
                float max_cn0 = 0.0f;
                int sys_cnt[8] = {0};
                for (uint8_t i = 0; i < cnt && 1 + (size_t)(i + 1) * esz <= l; i++) {
                    const uint8_t *e = p + off + 1 + i * esz;
                    uint32_t sys = 0; uint16_t svid = 0; uint8_t st = 0; float snr = 0.0f;
                    if (esz >= 28) {
                        memcpy(&sys, e + 4, 4);
                        memcpy(&svid, e + 8, 2);
                        st = e[11];
                        memcpy(&snr, e + 24, 4);
                    }
                    if (sys < 8) sys_cnt[sys]++;
                    if (snr > 0.1f) { nz++; if (snr > max_cn0) max_cn0 = snr; }
                    if (shown < 3 && t == 0x10) {
                        printf(" [s=%u id=%u st=%u cn0=%.1f]", sys, svid, st, snr);
                        shown++;
                    }
                }
                printf(" nz_cn0=%d max_cn0=%.1f sys(G=%d,R=%d,S=%d,B=%d,E=%d) (esz=%zu)",
                       nz, max_cn0, sys_cnt[1], sys_cnt[2], sys_cnt[3], sys_cnt[4], sys_cnt[5], esz);
                if (t == 0x10) {
                    const uint8_t *e0 = p + off + 1;
                    printf("\n  SV0 hex:");
                    for (size_t k = 0; k < esz && k < 32; k++) printf(" %02x", e0[k]);
                }
            } else {
                printf(" raw:");
                for (uint16_t k = 0; k < l && k < 16; k++) printf(" %02x", p[off + k]);
            }
            printf("\n");
            printed = 1;
        }
        off += l;
    }
    if (!printed) {
        printf("[QMI_LOC SV] raw_len=%u:", len);
        for (uint16_t i = 0; i < len && i < 24; i++) printf(" %02x", p[i]);
        printf("\n");
    }
    fflush(stdout);
}

static void parse_nmea_ind(const uint8_t *p, uint16_t len) {
    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;
        if (t == 0x01 && l > 0) {
            char line[256];
            size_t n = (l < sizeof(line) - 1) ? l : sizeof(line) - 1;
            memcpy(line, p + off, n);
            line[n] = '\0';
            while (n > 0 && (line[n-1] == '\r' || line[n-1] == '\n')) line[--n] = '\0';
            printf("[NMEA] %s\n", line);
            fflush(stdout);
        }
        off += l;
    }
}

static void dump_hex(const char *tag, uint16_t msg_id, const uint8_t *b, uint16_t len) {
    printf("[%s] msg=0x%04x len=%u:", tag, msg_id, len);
    for (uint16_t i = 0; i < len && i < 32; i++) printf(" %02x", b[i]);
    printf("\n");
    fflush(stdout);
}

static void check_dms_mode(int s) {
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0) return;
    struct sockaddr_qrtr ctrl = { .sq_family = AF_QIPCRTR, .sq_node = me.sq_node, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt pkt = {0};
    pkt.cmd = 10;
    pkt.server.service = 0x02; /* QMI_DMS */
    sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl));
    uint32_t dnode = 0, dport = 0;
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    while (poll(&pfd, 1, 1000) > 0) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 && rx.server.service == 0x02 && rx.server.node != 0) {
            dnode = rx.server.node; dport = rx.server.port; break;
        }
    }
    if (!dnode) { printf("QMI_DMS not found\n"); return; }
    printf("Found QMI_DMS at node=%u port=%u\n", dnode, dport);
    /* Query: 0x0023 (SW rev), 0x0025 (serials/IMEI), 0x002D (op mode), then ensure ONLINE */
    send_qmi(s, dnode, dport, 50, 0x0023, NULL, 0);
    send_qmi(s, dnode, dport, 51, 0x0025, NULL, 0);
    send_qmi(s, dnode, dport, 52, 0x002D, NULL, 0);
    uint8_t pl[16];
    uint8_t mode_online = 0x00;
    size_t off = append_tlv(pl, 0, 0x01, &mode_online, 1);
    send_qmi(s, dnode, dport, 53, 0x002E, pl, (uint16_t)off);
    send_qmi(s, dnode, dport, 54, 0x002D, NULL, 0);
    for (int i = 0; i < 8 && poll(&pfd, 1, 300) > 0; i++) {
        uint8_t rx[512];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n >= (ssize_t)sizeof(struct qmi_hdr)) {
            struct qmi_hdr *h = (struct qmi_hdr *)rx;
            if (h->type == 2) {
                printf("[QMI_DMS RESP] msg=0x%04x len=%u:", h->msg_id, h->len);
                for (uint16_t k = 0; k < h->len && k < 64; k++) printf(" %02x", rx[sizeof(*h) + k]);
                printf("\n");
            }
        }
    }
}

static void check_nas_rf(int s) {
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0) return;
    struct sockaddr_qrtr ctrl = { .sq_family = AF_QIPCRTR, .sq_node = me.sq_node, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt pkt = {0};
    pkt.cmd = 10;
    pkt.server.service = 0x03; /* QMI_NAS */
    sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl));
    uint32_t nnode = 0, nport = 0;
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    while (poll(&pfd, 1, 1000) > 0) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 && rx.server.service == 0x03 && rx.server.node != 0) {
            nnode = rx.server.node; nport = rx.server.port; break;
        }
    }
    if (!nnode) { printf("QMI_NAS not found\n"); return; }
    printf("Found QMI_NAS at node=%u port=%u\n", nnode, nport);
    /* 0x0031 = GET_RF_BAND_INFO, 0x004F = GET_SIGNAL_INFO */
    send_qmi(s, nnode, nport, 60, 0x0031, NULL, 0);
    send_qmi(s, nnode, nport, 61, 0x004F, NULL, 0);
    for (int i = 0; i < 6 && poll(&pfd, 1, 400) > 0; i++) {
        uint8_t rx[512];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n >= (ssize_t)sizeof(struct qmi_hdr)) {
            struct qmi_hdr *h = (struct qmi_hdr *)rx;
            if (h->type == 2) dump_hex("QMI_NAS RESP", h->msg_id, rx + sizeof(*h), h->len);
        }
    }
}

int main(int argc, char **argv) {
    int seconds = (argc > 1) ? atoi(argv[1]) : 8;
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) {
        fprintf(stderr, "socket(AF_QIPCRTR) failed: %s\n", strerror(errno));
        return 1;
    }

    check_dms_mode(s);
    check_nas_rf(s);

    uint32_t node = 0, port = 0;
    if (find_qmi_loc(s, &node, &port) != 0) {
        fprintf(stderr, "QMI_LOC (0x10) not found on QRTR!\n");
        close(s);
        return 2;
    }
    printf("Found QMI_LOC at node=%u port=%u\n", node, port);

    /* 0. Query QMI_GET_SUPPORTED_MSGS_REQ (0x001E) to list EVERY supported QMI_LOC msg ID! */
    send_qmi(s, node, port, 99, 0x001E, NULL, 0);
    {
        struct pollfd spfd = { .fd = s, .events = POLLIN };
        uint8_t srx[1024];
        for (int tries = 0; tries < 5 && poll(&spfd, 1, 500) > 0; tries++) {
            ssize_t sn = recv(s, srx, sizeof(srx), 0);
            if (sn >= (ssize_t)sizeof(struct qmi_hdr)) {
                struct qmi_hdr *sh = (struct qmi_hdr *)srx;
                if (sh->msg_id != 0x001E) continue;
                printf("[QMI_LOC 0x001E] msg=0x%04x len=%u\n", sh->msg_id, sh->len);
                const uint8_t *sp = srx + sizeof(*sh);
                size_t so = 0;
                while (so + 3 <= sh->len) {
                    uint8_t t = sp[so];
                    uint16_t l; memcpy(&l, sp + so + 1, 2);
                    so += 3;
                    if (so + l > sh->len) break;
                    if (t == 0x10 && l >= 2) {
                        uint16_t blen; memcpy(&blen, sp + so, 2);
                        printf("[QMI_LOC SUPPORTED MSGS] (%u bytes):", blen);
                        for (uint16_t b = 0; b < blen && 2 + b < l; b++) {
                            for (int bit = 0; bit < 8; bit++) {
                                if (sp[so + 2 + b] & (1u << bit)) {
                                    uint16_t mid = (uint16_t)(b * 8 + bit);
                                    if (mid >= 0x30) printf(" 0x%04x", mid);
                                }
                            }
                        }
                        printf("\n");
                    }
                    so += l;
                }
                fflush(stdout);
                break;
            }
        }
    }

    /* 1. Register events: POS(0x1) | SV(0x2) | NMEA(0x4) | ENGINE(0x80) | FIX_SESSION(0x100) | MEAS(1<<17) | MEAS_SV(1<<26) */
    uint8_t pl[128];
    size_t off = 0;
    uint64_t mask = 0x01 | 0x02 | 0x04 | 0x80 | 0x100 | (1ULL << 17) | (1ULL << 26);
    off = append_tlv(pl, off, 0x01, &mask, 8);
    /* Client String ID + Client Type (AFW=1) + notification: required on SDX55M Gen9,
     * otherwise SET_ENGINE_LOCK / START fail (0x005e / 0x002e) and engine stays off. */
    uint32_t client_type_afw = 1;
    uint8_t notif = 1;
    off = append_tlv(pl, off, 0x10, "TEST", 4);
    off = append_tlv(pl, off, 0x11, &client_type_afw, 4);
    off = append_tlv(pl, off, 0x12, &notif, 1);
    send_qmi(s, node, port, 1, QMI_LOC_REG_EVENTS_REQ, pl, (uint16_t)off);

    /* 1a. Enable ALL NMEA sentence types including BDS/GLONASS: QMI_LOC_SET_NMEA_TYPES_REQ (0x003E) */
    uint32_t nmea_all = 0x00FFFFFF;
    off = append_tlv(pl, 0, 0x01, &nmea_all, 4);
    send_qmi(s, node, port, 9, 0x003E, pl, (uint16_t)off);
    usleep(150000);

    /* 1b. Unlock GNSS engine: QMI_LOC_SET_ENGINE_LOCK_REQ (0x003A), lockType=1 (NONE) */
    uint32_t lock_none = 1;
    off = append_tlv(pl, 0, 0x01, &lock_none, 4);
    send_qmi(s, node, port, 10, 0x003A, pl, (uint16_t)off);
    usleep(150000);

    /* 1c. Set operation mode: QMI_LOC_SET_OPERATION_MODE_REQ (0x004A), mode=4 (STANDALONE) */
    uint32_t op_standalone = 4;
    off = append_tlv(pl, 0, 0x01, &op_standalone, 4);
    send_qmi(s, node, port, 11, 0x004A, pl, (uint16_t)off);
    usleep(150000);

    /* 1d. Inject real UTC time (2026-12-26) */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t utc_ms = (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
    uint32_t time_unc_ms = 5000;
    off = 0;
    off = append_tlv(pl, off, 0x01, &utc_ms, 8);
    off = append_tlv(pl, off, 0x02, &time_unc_ms, 4);
    send_qmi(s, node, port, 12, 0x0038, pl, (uint16_t)off);
    usleep(150000);

    /* 2. Start periodic GNSS session: sessionId=1, recurrence=1 (periodic), minInterval=1000ms */
    off = 0;
    uint8_t sid = 1;
    uint32_t rec = 1; /* PERIODIC */
    uint32_t interval = 1000;
    off = append_tlv(pl, off, 0x01, &sid, 1);
    off = append_tlv(pl, off, 0x10, &rec, 4);
    off = append_tlv(pl, off, 0x13, &interval, 4);
    send_qmi(s, node, port, 2, QMI_LOC_START_REQ, pl, (uint16_t)off);
    printf("Sent REG_EVENTS + UNLOCK + STANDALONE + UTC + START_REQ, listening for %ds...\n", seconds);
    fflush(stdout);

    uint8_t rx[4096];
    for (int t = 0; t < seconds * 10; t++) {
        struct pollfd pfd = { .fd = s, .events = POLLIN };
        if (poll(&pfd, 1, 100) <= 0) continue;
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr *h = (struct qmi_hdr *)rx;
        const uint8_t *body = rx + sizeof(struct qmi_hdr);
        if (h->type == 2) {
            dump_hex("QMI_LOC RESP", h->msg_id, body, h->len);
        } else if (h->type == 4) {
            if (h->msg_id == QMI_LOC_EVENT_POSITION_REPORT) {
                static int pos_dumped = 0;
                if (pos_dumped < 1) {
                    printf("[POS_TLVS] total_len=%u:\n", h->len);
                    size_t o = 0;
                    while (o + 3 <= h->len) {
                        uint8_t t = body[o];
                        uint16_t l; memcpy(&l, body + o + 1, 2);
                        o += 3;
                        if (o + l > h->len) break;
                        printf("  TLV 0x%02x (len=%u):", t, l);
                        for (uint16_t k = 0; k < l && k < 16; k++) printf(" %02x", body[o + k]);
                        printf("\n");
                        o += l;
                    }
                    fflush(stdout);
                    pos_dumped++;
                }
                parse_position_ind(body, h->len);
            }
            else if (h->msg_id == QMI_LOC_EVENT_GNSS_SV_INFO) parse_sv_ind(body, h->len);
            else if (h->msg_id == QMI_LOC_EVENT_NMEA) parse_nmea_ind(body, h->len);
            else {
                dump_hex("QMI_LOC IND", h->msg_id, body, h->len);
            }
        }
    }

    /* Stop session cleanly */
    off = append_tlv(pl, 0, 0x01, &sid, 1);
    send_qmi(s, node, port, 3, QMI_LOC_STOP_REQ, pl, (uint16_t)off);
    close(s);
    return 0;
}
