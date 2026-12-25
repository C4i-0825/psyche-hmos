/*
 * psyche_dms_probe.c
 *
 * Minimal QMI_DMS (service 0x02) diagnostic tool:
 *   - query operating mode (0x002D)
 *   - optionally set operating mode (0x002E) to a caller-provided mode
 *   - query operating mode again
 * Built with zig for aarch64-linux-musl (static) when WSL is unavailable.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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

static int find_service(int s, uint32_t service, uint32_t *node, uint32_t *port) {
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0) return -1;
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = me.sq_node, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = 10; /* QRTR_TYPE_NEW_LOOKUP */
    pkt.server.service = service;
    sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    for (int i = 0; i < 20 && poll(&pfd, 1, 200) > 0; i++) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 && rx.server.service == service && rx.server.node != 0) {
            *node = rx.server.node;
            *port = rx.server.port;
            return 0;
        }
    }
    return -1;
}

static int send_qmi(int s, uint32_t node, uint32_t port, uint16_t txn, uint16_t msg_id,
                    const uint8_t *payload, uint16_t plen) {
    uint8_t pkt[256];
    struct qmi_hdr h = { .type = 0, .txn_id = txn, .msg_id = msg_id, .len = plen };
    memcpy(pkt, &h, sizeof(h));
    if (plen) memcpy(pkt + sizeof(h), payload, plen);
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    return sendto(s, pkt, sizeof(h) + plen, 0, (struct sockaddr *)&dst, sizeof(dst));
}

static uint16_t g_txn = 1;

static int xact(int s, uint32_t node, uint32_t port, uint16_t msg_id, const uint8_t *pl, uint16_t plen,
                uint8_t *out, uint16_t *out_len) {
    uint16_t txn = g_txn++;
    send_qmi(s, node, port, txn, msg_id, pl, plen);
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    for (int i = 0; i < 30 && poll(&pfd, 1, 100) > 0; i++) {
        uint8_t rx[512];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr *h = (struct qmi_hdr *)rx;
        if (h->type == 2 && h->txn_id == txn && h->msg_id == msg_id) {
            uint16_t copy = h->len < *out_len ? h->len : *out_len;
            memcpy(out, rx + sizeof(*h), copy);
            *out_len = copy;
            return 0;
        }
    }
    return -1;
}

/* Extract QMI result TLV (0x02) or a payload TLV of interest */
static int get_tlv(const uint8_t *p, uint16_t len, uint8_t type, uint8_t *out, uint16_t maxlen) {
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

static void print_hex(const char *tag, const uint8_t *p, uint16_t len) {
    printf("%s (len=%u):", tag, len);
    for (uint16_t i = 0; i < len && i < 48; i++) printf(" %02x", p[i]);
    printf("\n");
    fflush(stdout);
}

static int query_mode(int s, uint32_t node, uint32_t port) {
    uint8_t body[64]; uint16_t blen = sizeof(body);
    if (xact(s, node, port, 0x002D, NULL, 0, body, &blen) != 0) {
        printf("GET_OP_MODE (0x002D) timeout\n");
        return -1;
    }
    uint8_t res[8]; uint8_t mode = 0xff;
    int rl = get_tlv(body, blen, 0x02, res, sizeof(res));
    uint16_t ml = get_tlv(body, blen, 0x01, &mode, 1);
    printf("GET_OP_MODE: result_tlv=%d err=0x%04x mode_len=%d mode=0x%02x\n",
           rl, rl >= 2 ? (uint16_t)(res[0] | (res[1] << 8)) : 0xffff, ml, mode);
    fflush(stdout);
    return ml > 0 ? mode : -1;
}

static int set_mode(int s, uint32_t node, uint32_t port, uint8_t mode) {
    uint8_t pl[8];
    pl[0] = 0x01; pl[1] = 0x01; pl[2] = 0x00; pl[3] = mode;
    uint8_t body[64]; uint16_t blen = sizeof(body);
    if (xact(s, node, port, 0x002E, pl, 4, body, &blen) != 0) {
        printf("SET_OP_MODE(%u) timeout\n", mode);
        return -1;
    }
    print_hex("SET_OP_MODE resp", body, blen);
    uint8_t res[8];
    int rl = get_tlv(body, blen, 0x02, res, sizeof(res));
    uint16_t err = (rl >= 2) ? (uint16_t)(res[0] | (res[1] << 8)) : 0xffff;
    printf("SET_OP_MODE(%u): err=0x%04x\n", mode, err);
    fflush(stdout);
    return (int)err;
}

int main(int argc, char **argv) {
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) { fprintf(stderr, "socket(AF_QIPCRTR): %s\n", strerror(errno)); return 1; }
    uint32_t node = 0, port = 0;
    if (find_service(s, 0x02, &node, &port) != 0) {
        fprintf(stderr, "QMI_DMS (0x02) not found\n");
        return 2;
    }
    printf("QMI_DMS at node=%u port=%u\n", node, port);

    query_mode(s, node, port);

    if (argc > 1) {
        uint8_t mode = (uint8_t)strtoul(argv[1], NULL, 0);
        int err = set_mode(s, node, port, mode);
        (void)err;
        usleep(500000);
        query_mode(s, node, port);
    }
    close(s);
    return 0;
}
