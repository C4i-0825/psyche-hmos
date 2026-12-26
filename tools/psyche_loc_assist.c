/*
 * psyche_loc_assist.c
 *
 * Inject A-GPS assistance into SDX55M QMI_LOC (QRTR service 0x10):
 *   0x0021 Register Events (client id)
 *   0x0038 Inject UTC Time
 *   0x0039 Inject Position (corrected TLV 0x1B UTC timestamp)
 *   0x00A7 Inject Xtra Data (XTRA3 file, split into <=1024B parts)
 *
 * Usage:
 *   psyche_loc_assist --utc <epoch_ms> --lat <deg> --lon <deg> --xtra <file>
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
    uint8_t type;
    uint16_t txn_id;
    uint16_t msg_id;
    uint16_t len;
};

#define MSG_LOC_REG_EVENTS        0x0021
#define MSG_LOC_START             0x0022
#define MSG_LOC_STOP              0x0023
#define MSG_LOC_POS_IND           0x0024
#define MSG_LOC_SV_IND            0x0025
#define MSG_LOC_NMEA_IND          0x0026
#define MSG_LOC_ENGINE_IND        0x002B
#define MSG_LOC_INJECT_UTC        0x0038
#define MSG_LOC_INJECT_POS        0x0039
#define MSG_LOC_INJECT_ORBITS     0x0035
#define MSG_LOC_INJECT_XTRA       0x00A7

static uint16_t g_xtra_msg_id = MSG_LOC_INJECT_XTRA;

static int find_qmi_loc(int s, uint32_t *out_node, uint32_t *out_port) {
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0) return -1;

    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = me.sq_node, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = 10; /* NEW_LOOKUP */
    pkt.server.service = 0x10;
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
    if (len) memcpy(buf + off + 3, val, len);
    return off + 3 + len;
}

static int send_req(int s, uint32_t node, uint32_t port, uint16_t txn, uint16_t msg_id,
                    const uint8_t *payload, uint16_t plen) {
    static uint8_t pkt[2048];
    if ((size_t)plen + sizeof(struct qmi_hdr) > sizeof(pkt)) {
        fprintf(stderr, "payload too large: %u\n", plen);
        return -1;
    }
    struct qmi_hdr h = { .type = 0, .txn_id = txn, .msg_id = msg_id, .len = plen };
    memcpy(pkt, &h, sizeof(h));
    if (plen) memcpy(pkt + sizeof(h), payload, plen);
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    return (sendto(s, pkt, sizeof(h) + plen, 0, (struct sockaddr *)&dst, sizeof(dst)) > 0) ? 0 : -1;
}

static int parse_tlv(const uint8_t *p, uint16_t len, uint8_t type, uint8_t *out, uint16_t maxlen) {
    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l;
        memcpy(&l, p + off + 1, 2);
        off += 3;
        if (off + l > len) break;
        if (t == type) {
            uint16_t c = l < maxlen ? l : maxlen;
            memcpy(out, p + off, c);
            return c;
        }
        off += l;
    }
    return -1;
}

/* Wait for response to (txn,msg_id); also log any 0x00A7 indications seen meanwhile.
 * Returns 0 on response received (result/err filled), -1 on timeout. */
static int read_response(int s, uint16_t txn, uint16_t msg_id, uint32_t timeout_ms,
                         int *result, int *err, int *xtra_ind_seen, uint32_t *xtra_status, uint16_t *xtra_part) {
    int waited = 0;
    while (waited < (int)timeout_ms) {
        struct pollfd pfd = { .fd = s, .events = POLLIN };
        int pr = poll(&pfd, 1, 100);
        waited += 100;
        if (pr <= 0) continue;
        uint8_t rx[2048];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr *h = (struct qmi_hdr *)rx;
        const uint8_t *body = rx + sizeof(struct qmi_hdr);
        uint16_t blen = h->len;
        if ((size_t)n < sizeof(struct qmi_hdr) + blen) blen = (uint16_t)(n - sizeof(struct qmi_hdr));
        if (h->type == 4 && h->msg_id == g_xtra_msg_id) {
            uint32_t st = 0;
            uint16_t pn = 0xffff;
            uint8_t tmp[8];
            if (parse_tlv(body, blen, 0x01, tmp, sizeof(tmp)) >= 4) memcpy(&st, tmp, 4);
            if (parse_tlv(body, blen, 0x10, tmp, sizeof(tmp)) >= 2) memcpy(&pn, tmp, 2);
            printf("  [IND 0x%04X] status=%u part=%u\n", g_xtra_msg_id, st, pn);
            fflush(stdout);
            if (xtra_ind_seen) *xtra_ind_seen = 1;
            if (xtra_status) *xtra_status = st;
            if (xtra_part) *xtra_part = pn;
        } else if (h->type == 2 && h->txn_id == txn && h->msg_id == msg_id) {
            uint8_t res[4] = {0, 0, 0, 0};
            int rl = parse_tlv(body, blen, 0x02, res, sizeof(res));
            if (rl >= 4) {
                *result = res[0] | (res[1] << 8);
                *err = res[2] | (res[3] << 8);
            } else if (rl >= 2) {
                *result = res[0] | (res[1] << 8);
                *err = 0;
            } else {
                *result = -1; *err = 0;
            }
            return 0;
        }
    }
    return -1;
}

static int do_request(const char *name, int s, uint32_t node, uint32_t port, uint16_t *txn,
                      uint16_t msg_id, const uint8_t *pl, uint16_t plen) {
    uint16_t t = (*txn)++;
    int result = -1, err = 0;
    if (send_req(s, node, port, t, msg_id, pl, plen) != 0) {
        printf("%s: send failed\n", name);
        return -1;
    }
    if (read_response(s, t, msg_id, 3000, &result, &err, NULL, NULL, NULL) != 0) {
        printf("%s: timeout\n", name);
        return -1;
    }
    printf("%s: result=%d err=0x%04x\n", name, result, err);
    fflush(stdout);
    return (result == 0) ? 0 : -1;
}

static uint8_t *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

int main(int argc, char **argv) {
    int64_t utc_ms = -1;
    double lat = 0.0, lon = 0.0;
    int has_lat = 0, has_lon = 0;
    const char *xtra_path = NULL;
    int part_size = 1024;
    int part_base = 0; /* 0-based first part; override with --part-base 1 if needed */
    uint32_t g_fmt_type = 0;
    int g_has_fmt_type = 0;
    int do_reg = 0;
    int start_secs = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--utc") && i + 1 < argc) utc_ms = strtoll(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--lat") && i + 1 < argc) { lat = atof(argv[++i]); has_lat = 1; }
        else if (!strcmp(argv[i], "--lon") && i + 1 < argc) { lon = atof(argv[++i]); has_lon = 1; }
        else if (!strcmp(argv[i], "--xtra") && i + 1 < argc) xtra_path = argv[++i];
        else if (!strcmp(argv[i], "--part-size") && i + 1 < argc) part_size = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--part-base") && i + 1 < argc) part_base = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--reg")) do_reg = 1;
        else if (!strcmp(argv[i], "--start") && i + 1 < argc) { start_secs = atoi(argv[++i]); do_reg = 1; }
        else if (!strcmp(argv[i], "--orbits")) g_xtra_msg_id = MSG_LOC_INJECT_ORBITS;
        else if (!strcmp(argv[i], "--fmt-type") && i + 1 < argc) {
            g_xtra_msg_id = MSG_LOC_INJECT_ORBITS;
            g_fmt_type = (uint32_t)strtoul(argv[++i], NULL, 0);
            g_has_fmt_type = 1;
        }
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 2; }
    }
    if (part_size < 16 || part_size > 1024) part_size = 1024;

    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) { perror("socket(AF_QIPCRTR)"); return 1; }
    uint32_t node = 0, port = 0;
    if (find_qmi_loc(s, &node, &port) != 0) {
        fprintf(stderr, "QMI_LOC not found\n");
        return 1;
    }
    printf("QMI_LOC node=%u port=%u\n", node, port);

    uint16_t txn = 1;
    uint8_t pl[1536];

    /* Optional client registration; skip by default so we never claim AFW session ownership. */
    if (do_reg) {
        size_t off = 0;
        uint64_t mask = 0x01 | 0x02 | 0x04 | 0x80; /* pos|sv|nmea|engine */
        uint32_t ctype = 1; /* AFW */
        uint8_t notif = 1;
        off = append_tlv(pl, off, 0x01, &mask, 8);
        off = append_tlv(pl, off, 0x10, "PSY1", 4);
        off = append_tlv(pl, off, 0x11, &ctype, 4);
        off = append_tlv(pl, off, 0x12, &notif, 1);
        do_request("REG_EVENTS", s, node, port, &txn, MSG_LOC_REG_EVENTS, pl, (uint16_t)off);
    }

    if (utc_ms > 0) {
        size_t off = 0;
        uint64_t u = (uint64_t)utc_ms;
        uint32_t unc = 2000;
        off = append_tlv(pl, off, 0x01, &u, 8);
        off = append_tlv(pl, off, 0x02, &unc, 4);
        do_request("INJECT_UTC", s, node, port, &txn, MSG_LOC_INJECT_UTC, pl, (uint16_t)off);
    }

    if (has_lat && has_lon) {
        size_t off = 0;
        float hunc = 25000.0f;
        uint8_t hconf = 50;
        off = append_tlv(pl, off, 0x10, &lat, 8);
        off = append_tlv(pl, off, 0x11, &lon, 8);
        off = append_tlv(pl, off, 0x12, &hunc, 4);
        off = append_tlv(pl, off, 0x13, &hconf, 1);
        if (utc_ms > 0) {
            uint64_t u = (uint64_t)utc_ms;
            off = append_tlv(pl, off, 0x1B, &u, 8); /* UTC Timestamp (0x1B, not 0x1A) */
        }
        do_request("INJECT_POS", s, node, port, &txn, MSG_LOC_INJECT_POS, pl, (uint16_t)off);
    }

    if (xtra_path) {
        size_t sz = 0;
        uint8_t *data = read_file(xtra_path, &sz);
        if (!data) { close(s); return 1; }
        int total_parts = (int)((sz + (size_t)part_size - 1) / (size_t)part_size);
        printf("XTRA %s size=%zu part_size=%d total_parts=%d base=%d\n",
               xtra_path, sz, part_size, total_parts, part_base);
        fflush(stdout);
        int ok_parts = 0, failed = 0;
        for (int i = 0; i < total_parts; i++) {
            size_t start = (size_t)i * (size_t)part_size;
            size_t clen = sz - start;
            if (clen > (size_t)part_size) clen = (size_t)part_size;
            uint8_t tmp[1026];
            uint16_t l16 = (uint16_t)clen;
            memcpy(tmp, &l16, 2);
            memcpy(tmp + 2, data + start, clen);
            size_t off = 0;
            uint32_t total_size = (uint32_t)sz;
            uint16_t total_parts16 = (uint16_t)total_parts;
            uint16_t part_num = (uint16_t)(i + part_base);
            off = append_tlv(pl, off, 0x01, &total_size, 4);
            off = append_tlv(pl, off, 0x02, &total_parts16, 2);
            off = append_tlv(pl, off, 0x03, &part_num, 2);
            off = append_tlv(pl, off, 0x04, tmp, (uint16_t)(2 + clen));
            if (g_has_fmt_type) {
                off = append_tlv(pl, off, 0x10, &g_fmt_type, 4);
            }

            uint16_t t = txn++;
            int result = -1, err = 0, ind_seen = 0;
            uint32_t ind_st = 0;
            uint16_t ind_pn = 0xffff;
            if (send_req(s, node, port, t, g_xtra_msg_id, pl, (uint16_t)off) != 0) {
                printf("part %d send failed\n", i);
                failed++;
                break;
            }
            if (read_response(s, t, g_xtra_msg_id, 4000, &result, &err,
                              &ind_seen, &ind_st, &ind_pn) != 0) {
                printf("part %d: timeout\n", i);
                failed++;
                break;
            }
            printf("part %d/%d (%zu bytes): result=%d err=0x%04x ind=[st=%u part=%u]\n",
                   i + 1, total_parts, clen, result, err, ind_st, ind_pn);
            fflush(stdout);
            if (result != 0 || err != 0) { failed++; break; }
            if (ind_seen && ind_st != 0) {
                printf("  part %d indication status=%u (non-zero)\n", i, ind_st);
            }
            ok_parts++;
            usleep(30000);
        }
        printf("XTRA injection done: ok=%d failed=%d\n", ok_parts, failed);
        free(data);
    }

    if (start_secs > 0) {
        /* Enable all NMEA types */
        size_t off = 0;
        uint32_t nmea_all = 0x00FFFFFF;
        off = append_tlv(pl, off, 0x01, &nmea_all, 4);
        do_request("SET_NMEA_TYPES", s, node, port, &txn, 0x003E, pl, (uint16_t)off);
        /* Unlock engine */
        off = 0;
        uint32_t lock_type = 1;
        off = append_tlv(pl, off, 0x01, &lock_type, 4);
        do_request("SET_ENGINE_LOCK", s, node, port, &txn, 0x003A, pl, (uint16_t)off);
        /* Standalone */
        off = 0;
        uint32_t opmode = 4;
        off = append_tlv(pl, off, 0x01, &opmode, 4);
        do_request("SET_OP_MODE", s, node, port, &txn, 0x004A, pl, (uint16_t)off);
        /* Start session */
        off = 0;
        uint8_t sid = 1;
        uint32_t rec = 1;
        uint32_t interval = 1000;
        off = append_tlv(pl, off, 0x01, &sid, 1);
        off = append_tlv(pl, off, 0x10, &rec, 4);
        off = append_tlv(pl, off, 0x13, &interval, 4);
        uint16_t t = txn++;
        int result = -1, err = 0;
        send_req(s, node, port, t, MSG_LOC_START, pl, (uint16_t)off);
        if (read_response(s, t, MSG_LOC_START, 4000, &result, &err, NULL, NULL, NULL) != 0)
            printf("START: timeout\n");
        else
            printf("START: result=%d err=0x%04x\n", result, err);
        fflush(stdout);

        for (int tick = 0; tick < start_secs * 10; tick++) {
            struct pollfd pfd = { .fd = s, .events = POLLIN };
            if (poll(&pfd, 1, 100) <= 0) continue;
            uint8_t rx[4096];
            ssize_t n = recv(s, rx, sizeof(rx), 0);
            if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
            struct qmi_hdr *h = (struct qmi_hdr *)rx;
            const uint8_t *body = rx + sizeof(struct qmi_hdr);
            uint16_t blen = h->len;
            if ((size_t)n < sizeof(struct qmi_hdr) + blen) blen = (uint16_t)(n - sizeof(struct qmi_hdr));
            if (h->type == 2) {
                uint8_t res[4] = {0};
                int rl = parse_tlv(body, blen, 0x02, res, sizeof(res));
                if (rl >= 4) {
                    uint16_t rr = res[0] | (res[1] << 8);
                    uint16_t ee = res[2] | (res[3] << 8);
                    if (rr || ee) printf("RESP 0x%04x: result=%u err=0x%04x\n", h->msg_id, rr, ee);
                }
            } else if (h->type == 4) {
                if (h->msg_id == MSG_LOC_ENGINE_IND) {
                    uint8_t tmp[8];
                    uint32_t st = 0;
                    if (parse_tlv(body, blen, 0x01, tmp, sizeof(tmp)) >= 4) memcpy(&st, tmp, 4);
                    printf("[ENGINE] state=%u\n", st);
                } else if (h->msg_id == MSG_LOC_POS_IND) {
                    uint8_t tmp[64];
                    uint32_t st = 99;
                    double lat = 0, lon = 0;
                    float hacc = -1, vunc = -1, speed = -1, alt = 0;
                    int hl = 0, ho = 0;
                    uint64_t utc = 0; uint32_t tech = 0;
                    float pdop = -1, hdop = -1, vdop = -1;
                    int sats = -1;
                    if (parse_tlv(body, blen, 0x01, tmp, sizeof(tmp)) >= 4) memcpy(&st, tmp, 4);
                    if (parse_tlv(body, blen, 0x10, tmp, sizeof(tmp)) >= 8) { memcpy(&lat, tmp, 8); hl = 1; }
                    if (parse_tlv(body, blen, 0x11, tmp, sizeof(tmp)) >= 8) { memcpy(&lon, tmp, 8); ho = 1; }
                    if (parse_tlv(body, blen, 0x12, tmp, sizeof(tmp)) >= 4) memcpy(&hacc, tmp, 4);
                    if (parse_tlv(body, blen, 0x18, tmp, sizeof(tmp)) >= 4) memcpy(&speed, tmp, 4);
                    if (parse_tlv(body, blen, 0x1A, tmp, sizeof(tmp)) >= 4) memcpy(&alt, tmp, 4);
                    if (parse_tlv(body, blen, 0x1C, tmp, sizeof(tmp)) >= 4) memcpy(&vunc, tmp, 4);
                    if (parse_tlv(body, blen, 0x23, tmp, sizeof(tmp)) >= 4) memcpy(&tech, tmp, 4);
                    if (parse_tlv(body, blen, 0x24, tmp, sizeof(tmp)) >= 12) {
                        memcpy(&pdop, tmp, 4); memcpy(&hdop, tmp + 4, 4); memcpy(&vdop, tmp + 8, 4);
                    }
                    if (parse_tlv(body, blen, 0x25, tmp, sizeof(tmp)) >= 8) memcpy(&utc, tmp, 8);
                    {
                        int sl = parse_tlv(body, blen, 0x2C, tmp, sizeof(tmp));
                        if (sl >= 1) sats = tmp[0];
                    }
                    printf("[POS] status=%u fix=%d lat=%.6f lon=%.6f hacc=%.1f sats=%d pdop=%.1f hdop=%.1f vdop=%.1f tech=0x%x utc=%llu spd=%.1f alt=%.1f vunc=%.1f\n",
                           st, (hl && ho && st == 0), lat, lon, hacc, sats, pdop, hdop, vdop,
                           tech, (unsigned long long)utc, speed, alt, vunc);
                } else if (h->msg_id == MSG_LOC_SV_IND) {
                    int cnt = 0; float maxcn0 = 0;
                    size_t o = 0; uint8_t svbuf[4096]; int svl = -1;
                    while (o + 3 <= blen) {
                        uint8_t tt = body[o]; uint16_t ll; memcpy(&ll, body + o + 1, 2);
                        o += 3; if (o + ll > blen) break;
                        if (tt == 0x10 && ll >= 1) {
                            int copy = ll < (int)sizeof(svbuf) ? (int)ll : (int)sizeof(svbuf);
                            memcpy(svbuf, body + o, (size_t)copy);
                            svl = copy;
                            break;
                        }
                        o += ll;
                    }
                    if (svl >= 1) {
                        cnt = svbuf[0];
                        if (cnt > 0 && svl >= 1 + 28) {
                            int esz = (svl - 1) / cnt;
                            int nz = 0;
                            int shown = 0;
                            for (int i = 0; i < cnt && 1 + (i + 1) * esz <= svl; i++) {
                                const uint8_t *ep = svbuf + 1 + i * esz;
                                float snr = 0;
                                if (esz >= 28) memcpy(&snr, ep + 24, 4);
                                if (snr > 0.1f) nz++;
                                if (snr > maxcn0) maxcn0 = snr;
                                if (shown < 6) {
                                    uint32_t valid = 0, sys = 0, sst = 0;
                                    uint16_t sid = 0;
                                    uint8_t health = 0, nav = 0;
                                    float elev = 0, azim = 0;
                                    if (esz >= 28) {
                                        memcpy(&valid, ep + 0, 4);
                                        memcpy(&sys, ep + 4, 4);
                                        memcpy(&sid, ep + 8, 2);
                                        health = ep[10];
                                        memcpy(&sst, ep + 11, 4);
                                        nav = ep[15];
                                        memcpy(&elev, ep + 16, 4);
                                        memcpy(&azim, ep + 20, 4);
                                    }
                                    printf("[SVd] sys=%u id=%u snr=%.1f el=%.0f az=%.0f st=0x%x v=0x%x h=%u nav=%u\n",
                                           (unsigned)sys, (unsigned)sid, snr, elev, azim,
                                           (unsigned)sst, (unsigned)valid, (unsigned)health, (unsigned)nav);
                                    shown++;
                                }
                            }
                            printf("[SV] count=%d nz=%d max_cn0=%.1f esz=%d\n", cnt, nz, maxcn0, esz);
                        } else {
                            printf("[SV] count=%d rawlen=%d\n", cnt, svl);
                        }
                    }
                } else if (h->msg_id == MSG_LOC_NMEA_IND) {
                    uint8_t tmp[256];
                    int l = parse_tlv(body, blen, 0x01, tmp, sizeof(tmp) - 1);
                    if (l > 0) {
                        tmp[l] = 0;
                        if (strncmp((char *)tmp, "$GPGSV", 6) == 0 || strncmp((char *)tmp, "$GPGGA", 6) == 0 ||
                            strncmp((char *)tmp, "$GPRMC", 6) == 0)
                            printf("[NMEA] %s", tmp);
                    }
                }
                fflush(stdout);
            }
        }
        /* Stop session */
        uint8_t stop_pl[8];
        uint8_t stop_sid = 1;
        size_t soff = append_tlv(stop_pl, 0, 0x01, &stop_sid, 1);
        do_request("STOP", s, node, port, &txn, MSG_LOC_STOP, stop_pl, (uint16_t)soff);
    }

    close(s);
    return 0;
}
