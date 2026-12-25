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
    int sv_cnt = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;
        if (t == 0x10 && l >= 1) {
            sv_cnt = p[off];
        }
        off += l;
    }
    printf("[QMI_LOC SV] visible_sats=%d (raw_len=%u)\n", sv_cnt, len);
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

int main(int argc, char **argv) {
    int seconds = (argc > 1) ? atoi(argv[1]) : 8;
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) {
        fprintf(stderr, "socket(AF_QIPCRTR) failed: %s\n", strerror(errno));
        return 1;
    }

    uint32_t node = 0, port = 0;
    if (find_qmi_loc(s, &node, &port) != 0) {
        fprintf(stderr, "QMI_LOC (0x10) not found on QRTR!\n");
        close(s);
        return 2;
    }
    printf("Found QMI_LOC at node=%u port=%u\n", node, port);

    /* 1. Register events: POS(0x1) | SV(0x2) | NMEA(0x4) | ENGINE(0x80) */
    uint8_t pl[128];
    size_t off = 0;
    uint64_t mask = 0x01 | 0x02 | 0x04 | 0x80;
    off = append_tlv(pl, off, 0x01, &mask, 8);
    send_qmi(s, node, port, 1, QMI_LOC_REG_EVENTS_REQ, pl, (uint16_t)off);

    /* 1b. Unlock GNSS engine: QMI_LOC_SET_ENGINE_LOCK_REQ (0x003A), lockType=1 (NONE) */
    uint32_t lock_none = 1;
    off = append_tlv(pl, 0, 0x01, &lock_none, 4);
    send_qmi(s, node, port, 10, 0x003A, pl, (uint16_t)off);

    /* 1c. Set operation mode: QMI_LOC_SET_OPERATION_MODE_REQ (0x004A), mode=4 (STANDALONE) */
    uint32_t op_standalone = 4;
    off = append_tlv(pl, 0, 0x01, &op_standalone, 4);
    send_qmi(s, node, port, 11, 0x004A, pl, (uint16_t)off);

    /* 1d. Inject UTC time: QMI_LOC_INJECT_UTC_TIME_REQ (0x0038) */
    uint64_t utc_ms = (uint64_t)time(NULL) * 1000ULL;
    uint32_t utc_unc = 5000;
    off = 0;
    off = append_tlv(pl, off, 0x01, &utc_ms, 8);
    off = append_tlv(pl, off, 0x02, &utc_unc, 4);
    send_qmi(s, node, port, 12, 0x0038, pl, (uint16_t)off);

    usleep(300000);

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
            printf("[QMI_LOC RESP] msg=0x%04x txn=%u len=%u\n", h->msg_id, h->txn_id, h->len);
            fflush(stdout);
        } else if (h->type == 4) {
            if (h->msg_id == QMI_LOC_EVENT_POSITION_REPORT) parse_position_ind(body, h->len);
            else if (h->msg_id == QMI_LOC_EVENT_GNSS_SV_INFO) parse_sv_ind(body, h->len);
            else if (h->msg_id == QMI_LOC_EVENT_NMEA) parse_nmea_ind(body, h->len);
            else {
                printf("[QMI_LOC IND] msg=0x%04x len=%u\n", h->msg_id, h->len);
                fflush(stdout);
            }
        }
    }

    /* Stop session cleanly */
    off = append_tlv(pl, 0, 0x01, &sid, 1);
    send_qmi(s, node, port, 3, QMI_LOC_STOP_REQ, pl, (uint16_t)off);
    close(s);
    return 0;
}
