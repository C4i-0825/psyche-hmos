/* Minimal userspace QRTR Name Service (qrtr-ns) for Linux 4.19 SM8250 (psyche).
 * Linux 4.19 net/qrtr lacks the in-kernel name server (added in Linux 5.7+),
 * so QCA6390 cnss2 QMI (1101_00.01.00_IPCR) times out waiting for FW_READY
 * unless a userspace daemon binds AF_QIPCRTR port QRTR_PORT_CTRL (-2).
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define QRTR_NODE_BCAST 0xffffffffu
#define QRTR_PORT_CTRL  0xfffffffeu

struct sockaddr_qrtr {
    uint16_t sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};

enum qrtr_pkt_type {
    QRTR_TYPE_DATA       = 1,
    QRTR_TYPE_HELLO      = 2,
    QRTR_TYPE_BYE        = 3,
    QRTR_TYPE_NEW_SERVER = 4,
    QRTR_TYPE_DEL_SERVER = 5,
    QRTR_TYPE_DEL_CLIENT = 6,
    QRTR_TYPE_RESUME_TX  = 7,
    QRTR_TYPE_EXIT       = 8,
    QRTR_TYPE_PING       = 9,
    QRTR_TYPE_NEW_LOOKUP = 10,
    QRTR_TYPE_DEL_LOOKUP = 11,
    QRTR_TYPE_DEL_PROC   = 13,
};

struct __attribute__((packed)) qrtr_ctrl_pkt {
    uint32_t cmd;
    union {
        struct {
            uint32_t service;
            uint32_t instance;
            uint32_t node;
            uint32_t port;
        } server;
        struct {
            uint32_t node;
            uint32_t port;
        } client;
        struct {
            uint32_t rsvd;
            uint32_t node;
        } proc;
    };
};

struct entry {
    int used;
    uint32_t service;
    uint32_t instance;
    uint32_t node;
    uint32_t port;
};

#define MAX_ENTRIES 256
static struct entry g_servers[MAX_ENTRIES];
static struct entry g_lookups[MAX_ENTRIES];
static uint32_t g_local_node = 1;

static int send_ctrl(int fd, uint32_t node, uint32_t port, const struct qrtr_ctrl_pkt *pkt)
{
    struct sockaddr_qrtr dst;
    memset(&dst, 0, sizeof(dst));
    dst.sq_family = AF_QIPCRTR;
    dst.sq_node = node;
    dst.sq_port = port;
    ssize_t rc = sendto(fd, pkt, sizeof(*pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
    return rc == (ssize_t)sizeof(*pkt) ? 0 : -1;
}

static int matches(const struct entry *srv, const struct entry *lkp)
{
    if (lkp->service && srv->service != lkp->service) return 0;
    if (lkp->instance && srv->instance != lkp->instance) return 0;
    return 1;
}

static void notify_lookup(int fd, const struct entry *lkp, uint32_t cmd, const struct entry *srv)
{
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = cmd;
    pkt.server.service = srv->service;
    pkt.server.instance = srv->instance;
    pkt.server.node = srv->node;
    pkt.server.port = srv->port;
    send_ctrl(fd, lkp->node, lkp->port, &pkt);
}

static void handle_hello(int fd, uint32_t remote_node)
{
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = QRTR_TYPE_HELLO;
    send_ctrl(fd, remote_node, QRTR_PORT_CTRL, &pkt);

    /* Advertise all local servers to the newly appeared remote node */
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (!g_servers[i].used || g_servers[i].node != g_local_node) continue;
        memset(&pkt, 0, sizeof(pkt));
        pkt.cmd = QRTR_TYPE_NEW_SERVER;
        pkt.server.service = g_servers[i].service;
        pkt.server.instance = g_servers[i].instance;
        pkt.server.node = g_servers[i].node;
        pkt.server.port = g_servers[i].port;
        send_ctrl(fd, remote_node, QRTR_PORT_CTRL, &pkt);
    }
}

static void handle_new_server(int fd, uint32_t from_node, const struct qrtr_ctrl_pkt *in)
{
    struct entry s = {
        1,
        in->server.service,
        in->server.instance,
        in->server.node ? in->server.node : from_node,
        in->server.port
    };
    if (!s.service && !s.port) return;

    int slot = -1;
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (g_servers[i].used && g_servers[i].node == s.node && g_servers[i].port == s.port &&
            g_servers[i].service == s.service && g_servers[i].instance == s.instance) {
            return;
        }
        if (!g_servers[i].used && slot < 0) slot = i;
    }
    if (slot >= 0) g_servers[slot] = s;

    fprintf(stderr, "qrtr-ns: NEW_SERVER svc=0x%x inst=0x%x node=%u port=%u\n",
            s.service, s.instance, s.node, s.port);

    /* Notify all matching lookups */
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (g_lookups[i].used && matches(&s, &g_lookups[i])) {
            notify_lookup(fd, &g_lookups[i], QRTR_TYPE_NEW_SERVER, &s);
        }
    }

    /* Broadcast local server registration to remote nodes */
    if (s.node == g_local_node) {
        struct qrtr_ctrl_pkt bcast;
        memset(&bcast, 0, sizeof(bcast));
        bcast.cmd = QRTR_TYPE_NEW_SERVER;
        bcast.server.service = s.service;
        bcast.server.instance = s.instance;
        bcast.server.node = s.node;
        bcast.server.port = s.port;
        send_ctrl(fd, QRTR_NODE_BCAST, QRTR_PORT_CTRL, &bcast);
    }
}

static void remove_servers_matching(int fd, uint32_t node, int match_port, uint32_t port,
                                    int match_svc, uint32_t svc, uint32_t inst)
{
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (!g_servers[i].used) continue;
        if (g_servers[i].node != node) continue;
        if (match_port && g_servers[i].port != port) continue;
        if (match_svc && (g_servers[i].service != svc || g_servers[i].instance != inst)) continue;

        struct entry old = g_servers[i];
        g_servers[i].used = 0;
        for (int j = 0; j < MAX_ENTRIES; ++j) {
            if (g_lookups[j].used && matches(&old, &g_lookups[j])) {
                notify_lookup(fd, &g_lookups[j], QRTR_TYPE_DEL_SERVER, &old);
            }
        }
        if (old.node == g_local_node) {
            struct qrtr_ctrl_pkt bcast;
            memset(&bcast, 0, sizeof(bcast));
            bcast.cmd = QRTR_TYPE_DEL_SERVER;
            bcast.server.service = old.service;
            bcast.server.instance = old.instance;
            bcast.server.node = old.node;
            bcast.server.port = old.port;
            send_ctrl(fd, QRTR_NODE_BCAST, QRTR_PORT_CTRL, &bcast);
        }
    }
}

static void handle_new_lookup(int fd, uint32_t from_node, uint32_t from_port, const struct qrtr_ctrl_pkt *in)
{
    struct entry l = {1, in->server.service, in->server.instance, from_node, from_port};
    int slot = -1;
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (g_lookups[i].used && g_lookups[i].node == l.node && g_lookups[i].port == l.port &&
            g_lookups[i].service == l.service && g_lookups[i].instance == l.instance) {
            slot = i;
            break;
        }
        if (!g_lookups[i].used && slot < 0) slot = i;
    }
    if (slot >= 0) g_lookups[slot] = l;

    /* Reply with all currently known matching servers */
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (g_servers[i].used && matches(&g_servers[i], &l)) {
            notify_lookup(fd, &l, QRTR_TYPE_NEW_SERVER, &g_servers[i]);
        }
    }
    /* End-of-dump sentinel packet */
    struct entry zero;
    memset(&zero, 0, sizeof(zero));
    notify_lookup(fd, &l, QRTR_TYPE_NEW_SERVER, &zero);
}

static void handle_del_lookup(uint32_t from_node, uint32_t from_port, const struct qrtr_ctrl_pkt *in)
{
    for (int i = 0; i < MAX_ENTRIES; ++i) {
        if (!g_lookups[i].used) continue;
        if (g_lookups[i].node == from_node && g_lookups[i].port == from_port &&
            g_lookups[i].service == in->server.service && g_lookups[i].instance == in->server.instance) {
            g_lookups[i].used = 0;
        }
    }
}

int main(void)
{
    setvbuf(stderr, NULL, _IOLBF, 0);
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (fd < 0) {
        fprintf(stderr, "qrtr-ns: socket(AF_QIPCRTR) failed: %s\n", strerror(errno));
        return 1;
    }

    struct sockaddr_qrtr sq;
    memset(&sq, 0, sizeof(sq));
    socklen_t sl = sizeof(sq);
    if (getsockname(fd, (struct sockaddr *)&sq, &sl) < 0) {
        fprintf(stderr, "qrtr-ns: getsockname() failed: %s\n", strerror(errno));
        close(fd);
        return 2;
    }
    sq.sq_family = AF_QIPCRTR;
    sq.sq_port = QRTR_PORT_CTRL;
    if (bind(fd, (struct sockaddr *)&sq, sizeof(sq)) < 0) {
        fprintf(stderr, "qrtr-ns: bind(node=%u port=0x%x) failed: %s\n",
                sq.sq_node, sq.sq_port, strerror(errno));
        close(fd);
        return 2;
    }

    g_local_node = sq.sq_node ? sq.sq_node : 1;
    fprintf(stderr, "qrtr-ns: bound node=%u port=0x%x\n", g_local_node, sq.sq_port);

    /* Announce ourselves to all connected endpoints (MHI/SMD/etc.) */
    struct qrtr_ctrl_pkt hello;
    memset(&hello, 0, sizeof(hello));
    hello.cmd = QRTR_TYPE_HELLO;
    send_ctrl(fd, QRTR_NODE_BCAST, QRTR_PORT_CTRL, &hello);

    for (;;) {
        struct qrtr_ctrl_pkt pkt;
        struct sockaddr_qrtr from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(fd, &pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &from_len);
        if (n < 4) {
            if (n < 0 && errno == EINTR) continue;
            continue;
        }
        switch (pkt.cmd) {
        case QRTR_TYPE_HELLO:
            if (from.sq_node != g_local_node) {
                fprintf(stderr, "qrtr-ns: HELLO from node=%u\n", from.sq_node);
                handle_hello(fd, from.sq_node);
            }
            break;
        case QRTR_TYPE_BYE:
            remove_servers_matching(fd, from.sq_node, 0, 0, 0, 0, 0);
            for (int i = 0; i < MAX_ENTRIES; ++i) {
                if (g_lookups[i].used && g_lookups[i].node == from.sq_node) g_lookups[i].used = 0;
            }
            break;
        case QRTR_TYPE_NEW_SERVER:
            handle_new_server(fd, from.sq_node, &pkt);
            break;
        case QRTR_TYPE_DEL_SERVER:
            remove_servers_matching(fd, pkt.server.node ? pkt.server.node : from.sq_node,
                                    1, pkt.server.port, 1, pkt.server.service, pkt.server.instance);
            break;
        case QRTR_TYPE_DEL_CLIENT:
            remove_servers_matching(fd, pkt.client.node, 1, pkt.client.port, 0, 0, 0);
            for (int i = 0; i < MAX_ENTRIES; ++i) {
                if (g_lookups[i].used && g_lookups[i].node == pkt.client.node &&
                    g_lookups[i].port == pkt.client.port) {
                    g_lookups[i].used = 0;
                }
            }
            break;
        case QRTR_TYPE_DEL_PROC:
            remove_servers_matching(fd, pkt.proc.node, 0, 0, 0, 0, 0);
            break;
        case QRTR_TYPE_NEW_LOOKUP:
            handle_new_lookup(fd, from.sq_node, from.sq_port, &pkt);
            break;
        case QRTR_TYPE_DEL_LOOKUP:
            handle_del_lookup(from.sq_node, from.sq_port, &pkt);
            break;
        default:
            break;
        }
    }
}
