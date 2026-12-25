/*
 * psyche_tqftpserv.c
 *
 * Minimal TFTP-over-QRTR server (QRTR service 0x1000 / 4096, version 1) for
 * Xiaomi 12X (psyche) SDX55M modem bring-up.  Logs every RRQ/WRQ, serves
 * files read-only from /compat/firmware/... and keeps WRQ under /tmp/tqftpserv.
 *
 * Protocol reference: linux-msm/tqftpserv (BSD-3-Clause).
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define QRTR_PORT_CTRL  0xfffffffeu
#define QRTR_NODE_BCAST 0xffffffffu

#define TFTP_SERVICE_ID 4096
/* Wire value of the QRTR "instance" field for the modem TFTP client.
 * r8q/SDX55M notes: libqrtr packs (instance << 8) | version, but MPSS TFTP
 * looks up raw wire instance 0x0003; register 0x0003 (and legacy 0x0001). */
#define TFTP_WIRE_INSTANCE 0x0003
#define TFTP_WIRE_INSTANCE_LEGACY 0x0001

#define OP_RRQ   1
#define OP_WRQ   2
#define OP_DATA  3
#define OP_ACK   4
#define OP_ERROR 5
#define OP_OACK  6

#define DEFAULT_BLKSIZE 512
#define MIN_BLKSIZE 8
#define MAX_BLKSIZE 65464
#define MAX_RSIZE (100 * 1024 * 1024)

struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};

struct __attribute__((packed)) qrtr_ctrl_pkt {
    uint32_t cmd;
    struct {
        uint32_t service;
        uint32_t instance;
        uint32_t node;
        uint32_t port;
    } server;
};

static FILE *g_log;
static int g_debug = 1;

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
    if (g_debug) fprintf(stderr, "%s\n", buf);
}

static uint16_t rd_be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static void wr_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

static int tftp_send_error(int sock, uint16_t code, const char *msg)
{
    uint8_t buf[256];
    size_t mlen = strlen(msg);
    if (mlen > 200) mlen = 200;
    wr_be16(buf, OP_ERROR);
    wr_be16(buf + 2, code);
    memcpy(buf + 4, msg, mlen);
    buf[4 + mlen] = '\0';
    return (int)send(sock, buf, 5 + mlen, 0);
}

struct session {
    int used;
    int is_writer;
    int sock;
    struct sockaddr_qrtr peer;
    int fd;
    char path[256];
    size_t blksize;
    size_t wsize;
    size_t effective_len;
    off_t seek;
    uint32_t last_acked;     /* reader: highest acked block */
    uint32_t total_blocks;   /* reader: number of blocks for effective_len */
    uint32_t last_sent;      /* reader: highest block sent */
    uint32_t expected_block; /* writer: next expected block */
    size_t written;
    time_t last_activity;
};

#define MAX_SESSIONS 16
static struct session g_sess[MAX_SESSIONS];

static void session_close(struct session *s)
{
    if (s->sock >= 0) close(s->sock);
    if (s->fd >= 0) close(s->fd);
    memset(s, 0, sizeof(*s));
    s->sock = -1;
    s->fd = -1;
}

static void sanitize(const char *in, char *out, size_t outsz)
{
    /* keep only a safe relative suffix: strip leading '/', reject ".." */
    size_t o = 0;
    const char *p = in;
    while (*p == '/') p++;
    while (*p && o + 1 < outsz) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\0')) {
            /* drop the ".." component */
            p += 2;
            if (*p == '/') p++;
            continue;
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
}

static int has_dotdot(const char *in)
{
    const char *p = in;
    while ((p = strstr(p, "..")) != NULL) {
        if ((p == in || p[-1] == '/') && (p[2] == '/' || p[2] == '\0')) return 1;
        p += 2;
    }
    return 0;
}

static int translate_rrq(const char *req, char *out, size_t outsz)
{
    char rest[256];
    if (req[0] != '/' || has_dotdot(req)) return -1;

    if (strncmp(req, "/readonly/firmware/image/", 25) == 0) {
        const char *r = req + 25;
        const char *base = strrchr(r, '/');
        base = base ? base + 1 : r;
        const char *cands[8];
        char p0[300], p1[300], p2[300], p3[300], p4[300], p5[300];
        snprintf(p0, sizeof(p0), "/compat/firmware/sdx55m/%s", r);
        snprintf(p1, sizeof(p1), "/compat/firmware/sdx55m/%s", base);
        snprintf(p2, sizeof(p2), "/compat/firmware/%s", r);
        snprintf(p3, sizeof(p3), "/compat/firmware/%s", base);
        snprintf(p4, sizeof(p4), "/vendor/firmware_mnt/image/%s", r);
        snprintf(p5, sizeof(p5), "/vendor/firmware_mnt/image/%s", base);
        cands[0] = p0; cands[1] = p1; cands[2] = p2; cands[3] = p3; cands[4] = p4; cands[5] = p5; cands[6] = NULL;
        for (int i = 0; cands[i]; i++) {
            if (access(cands[i], R_OK) == 0) {
                snprintf(out, outsz, "%s", cands[i]);
                return 0;
            }
        }
        snprintf(out, outsz, "%s", p0);
        return 0;
    }
    if (strncmp(req, "/readwrite/", 11) == 0) {
        sanitize(req + 11, rest, sizeof(rest));
        snprintf(out, outsz, "/tmp/tqftpserv/%s", rest);
        return 0;
    }
    if (strncmp(req, "/readonly/", 10) == 0) {
        sanitize(req + 10, rest, sizeof(rest));
        char c1[300], c2[300];
        snprintf(c1, sizeof(c1), "/compat/firmware/%s", rest);
        snprintf(c2, sizeof(c2), "/compat/firmware/sdx55m/%s", rest);
        if (access(c1, R_OK) == 0) { snprintf(out, outsz, "%s", c1); return 0; }
        if (access(c2, R_OK) == 0) { snprintf(out, outsz, "%s", c2); return 0; }
        snprintf(out, outsz, "%s", c1);
        return 0;
    }
    /* Unknown prefix: try under sdx55m by basename */
    {
        const char *base = strrchr(req, '/');
        base = base ? base + 1 : req;
        snprintf(out, outsz, "/compat/firmware/sdx55m/%s", base);
        return 0;
    }
}

static int mkdir_parents(const char *path)
{
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char *p = tmp + 1;
    while ((p = strchr(p, '/')) != NULL) {
        *p = '\0';
        mkdir(tmp, 0755);
        *p = '/';
        p++;
    }
    return 0;
}

static int new_session_socket(const struct sockaddr_qrtr *peer)
{
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_qrtr p = *peer;
    p.sq_family = AF_QIPCRTR;
    if (connect(s, (struct sockaddr *)&p, sizeof(p)) != 0) {
        close(s);
        return -1;
    }
    return s;
}

static void reader_send_window(struct session *s)
{
    uint8_t *buf = malloc(s->blksize + 4);
    if (!buf) return;
    uint32_t start = s->last_acked + 1;
    uint32_t end = s->last_acked + (uint32_t)s->wsize;
    if (end > s->total_blocks) end = s->total_blocks;
    for (uint32_t blk = start; blk <= end; blk++) {
        off_t off = s->seek + (off_t)(blk - 1) * (off_t)s->blksize;
        size_t remain = (blk - 1) * s->blksize < s->effective_len ? s->effective_len - (size_t)((blk - 1) * s->blksize) : 0;
        size_t chunk = remain > s->blksize ? s->blksize : remain;
        ssize_t rn = chunk ? pread(s->fd, buf + 4, chunk, off) : 0;
        if (rn < 0) rn = 0;
        wr_be16(buf, OP_DATA);
        wr_be16(buf + 2, (uint16_t)blk);
        if (send(s->sock, buf, (size_t)rn + 4, 0) < 0)
            logmsg("[TQFTP] send DATA blk=%u failed: %s", blk, strerror(errno));
        s->last_sent = blk;
    }
    free(buf);
    s->last_activity = time(NULL);
}

static int send_oack_reader(struct session *s, size_t blksize, off_t tsize, int has_tsize,
                            unsigned timeoutms, int has_timeout, size_t wsize, int has_wsize,
                            size_t rsize, int has_rsize, off_t seek, int has_seek)
{
    uint8_t buf[512];
    size_t o = 0;
    wr_be16(buf, OP_OACK);
    o = 2;
#define ADD_OPT(name, val) do { \
        const char *nm_ = (name); size_t nl_ = strlen(nm_) + 1; \
        char vv_[32]; int vl_ = snprintf(vv_, sizeof(vv_), "%lld", (long long)(val)); \
        if (o + nl_ + (size_t)vl_ + 1 > sizeof(buf)) break; \
        memcpy(buf + o, nm_, nl_); o += nl_; \
        memcpy(buf + o, vv_, (size_t)vl_ + 1); o += (size_t)vl_ + 1; \
    } while (0)
    ADD_OPT("blksize", blksize);
    if (has_timeout) ADD_OPT("timeoutms", timeoutms);
    if (has_tsize) ADD_OPT("tsize", tsize);
    if (has_wsize) ADD_OPT("wsize", wsize);
    if (has_rsize) ADD_OPT("rsize", rsize);
    if (has_seek) ADD_OPT("seek", seek);
#undef ADD_OPT
    return (int)send(s->sock, buf, o, 0);
}

struct opts {
    int has_blksize, has_timeout, has_tsize, has_wsize, has_rsize, has_seek;
    size_t blksize, wsize, rsize;
    unsigned timeoutms;
    off_t tsize, seek;
};

static void parse_options(const uint8_t *p, const uint8_t *end, struct opts *o)
{
    memset(o, 0, sizeof(*o));
    o->blksize = DEFAULT_BLKSIZE;
    o->wsize = 1;
    o->timeoutms = 1000;
    while (p < end) {
        const char *name = (const char *)p;
        size_t nlen = strnlen(name, (size_t)(end - p));
        if (p + nlen >= end) break;
        p += nlen + 1;
        const char *val = (const char *)p;
        size_t vlen = strnlen(val, (size_t)(end - p));
        if (p + vlen > end) break;
        p += vlen + 1;
        if (vlen == 0) continue;
        long long num = strtoll(val, NULL, 10);
        if (strcmp(name, "blksize") == 0) {
            if (num < MIN_BLKSIZE) num = MIN_BLKSIZE;
            if (num > MAX_BLKSIZE) num = MAX_BLKSIZE;
            o->blksize = (size_t)num; o->has_blksize = 1;
        } else if (strcmp(name, "timeoutms") == 0) {
            if (num < 1) num = 1;
            if (num > 255000) num = 255000;
            o->timeoutms = (unsigned)num; o->has_timeout = 1;
        } else if (strcmp(name, "tsize") == 0) {
            if (num < 0) num = 0;
            o->tsize = (off_t)num; o->has_tsize = 1;
        } else if (strcmp(name, "wsize") == 0) {
            if (num < 1) num = 1;
            if (num > 64) num = 64;
            o->wsize = (size_t)num; o->has_wsize = 1;
        } else if (strcmp(name, "rsize") == 0) {
            if (num < 1) num = 1;
            if (num > MAX_RSIZE) num = MAX_RSIZE;
            o->rsize = (size_t)num; o->has_rsize = 1;
        } else if (strcmp(name, "seek") == 0) {
            if (num < 0) num = 0;
            o->seek = (off_t)num; o->has_seek = 1;
        } else {
            logmsg("[TQFTP] unknown option '%s' = '%s'", name, val);
        }
    }
}

static void handle_rrq(const struct sockaddr_qrtr *peer, const uint8_t *buf, size_t len)
{
    char reqpath[256];
    char resolved[300];
    struct opts o;
    /* buf: opcode(2), filename\0, mode\0, options... */
    const uint8_t *p = buf + 2;
    const uint8_t *end = buf + len;

    size_t flen = strnlen((const char *)p, (size_t)(end - p));
    if (p + flen >= end) { goto bad; }
    if (flen >= sizeof(reqpath)) flen = sizeof(reqpath) - 1;
    memcpy(reqpath, p, flen); reqpath[flen] = '\0';
    p += strnlen((const char *)p, (size_t)(end - p)) + 1;

    char mode[16] = "octet";
    if (p < end) {
        size_t mlen = strnlen((const char *)p, (size_t)(end - p));
        if (mlen >= sizeof(mode)) mlen = sizeof(mode) - 1;
        memcpy(mode, p, mlen); mode[mlen] = '\0';
        p += strnlen((const char *)p, (size_t)(end - p)) + 1;
    }
    if (p < end) parse_options(p, end, &o);
    else { memset(&o, 0, sizeof(o)); o.blksize = DEFAULT_BLKSIZE; o.wsize = 1; o.timeoutms = 1000; }

    if (strcmp(mode, "octet") != 0) {
        logmsg("[TQFTP] RRQ from %u:%u: %s mode=%s -> EBADOP (non-octet)", peer->sq_node, peer->sq_port, reqpath, mode);
        int ts = new_session_socket(peer);
        if (ts >= 0) { tftp_send_error(ts, 4, "Only octet mode supported"); close(ts); }
        return;
    }

    logmsg("[TQFTP] RRQ from %u:%u: %s (blksize=%zu%s timeoutms=%u%s tsize=%lld%s wsize=%zu%s rsize=%zu%s seek=%lld%s)",
           peer->sq_node, peer->sq_port, reqpath,
           o.blksize, o.has_blksize ? "" : "(def)",
           o.timeoutms, o.has_timeout ? "" : "(def)",
           (long long)o.tsize, o.has_tsize ? "" : "(def)",
           o.wsize, o.has_wsize ? "" : "(def)",
           o.rsize, o.has_rsize ? "" : "(def)",
           (long long)o.seek, o.has_seek ? "" : "(def)");

    if (translate_rrq(reqpath, resolved, sizeof(resolved)) != 0) {
        logmsg("[TQFTP] reject %s (bad path)", reqpath);
        int ts = new_session_socket(peer);
        if (ts >= 0) { tftp_send_error(ts, 2, "Access violation"); close(ts); }
        return;
    }

    int fd = open(resolved, O_RDONLY);
    if (fd < 0) {
        logmsg("[TQFTP] RRQ MISS %s -> %s: %s", reqpath, resolved, strerror(errno));
        int ts = new_session_socket(peer);
        if (ts >= 0) { tftp_send_error(ts, 1, "File not found"); close(ts); }
        return;
    }
    off_t fsize = lseek(fd, 0, SEEK_END);
    if (fsize < 0) fsize = 0;

    int slot = -1;
    for (int i = 0; i < MAX_SESSIONS; i++) if (!g_sess[i].used) { slot = i; break; }
    if (slot < 0) { close(fd); return; }
    struct session *s = &g_sess[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1; s->is_writer = 0; s->fd = fd; s->peer = *peer; s->sock = -1;
    s->blksize = o.blksize;
    s->wsize = o.wsize ? o.wsize : 1;
    s->seek = o.seek;
    s->effective_len = (size_t)fsize;
    if (o.has_rsize && o.rsize > 0 && o.rsize < s->effective_len) s->effective_len = o.rsize;
    if ((off_t)s->effective_len > fsize) s->effective_len = (size_t)fsize > (size_t)o.seek ? (size_t)fsize - (size_t)o.seek : 0;
    if (o.seek >= fsize) s->effective_len = 0;
    s->total_blocks = s->effective_len ? (uint32_t)((s->effective_len + s->blksize - 1) / s->blksize) : 1;
    snprintf(s->path, sizeof(s->path), "%s", reqpath);
    s->last_activity = time(NULL);

    s->sock = new_session_socket(peer);
    if (s->sock < 0) { session_close(s); return; }

    int any_opt = o.has_blksize || o.has_timeout || o.has_tsize || o.has_wsize || o.has_rsize || o.has_seek;
    if (any_opt) {
        s->last_acked = 0;
        s->last_sent = 0;
        logmsg("[TQFTP] serve %s -> %s size=%lld (blksize=%zu wsize=%zu eff=%zu)",
               reqpath, resolved, (long long)fsize, s->blksize, s->wsize, s->effective_len);
        send_oack_reader(s, s->blksize, fsize, o.has_tsize ? 1 : 0,
                         o.timeoutms, o.has_timeout ? 1 : 0,
                         o.has_wsize ? s->wsize : 0, o.has_wsize ? 1 : 0,
                         o.has_rsize ? o.rsize : 0, o.has_rsize ? 1 : 0,
                         o.seek, o.has_seek ? 1 : 0);
    } else {
        s->last_acked = 0;
        s->last_sent = 0;
        logmsg("[TQFTP] serve %s -> %s size=%lld (no options, blksize=%zu)",
               reqpath, resolved, (long long)fsize, s->blksize);
        reader_send_window(s);
    }
    return;
bad:
    logmsg("[TQFTP] malformed RRQ len=%zu", len);
}

static void handle_wrq(const struct sockaddr_qrtr *peer, const uint8_t *buf, size_t len)
{
    char reqpath[256];
    char resolved[300];
    struct opts o;
    const uint8_t *p = buf + 2;
    const uint8_t *end = buf + len;

    size_t flen = strnlen((const char *)p, (size_t)(end - p));
    if (p + flen >= end) { logmsg("[TQFTP] malformed WRQ"); return; }
    if (flen >= sizeof(reqpath)) flen = sizeof(reqpath) - 1;
    memcpy(reqpath, p, flen); reqpath[flen] = '\0';
    p += strnlen((const char *)p, (size_t)(end - p)) + 1;

    char mode[16] = "octet";
    if (p < end) {
        size_t mlen = strnlen((const char *)p, (size_t)(end - p));
        if (mlen >= sizeof(mode)) mlen = sizeof(mode) - 1;
        memcpy(mode, p, mlen); mode[mlen] = '\0';
        p += strnlen((const char *)p, (size_t)(end - p)) + 1;
    }
    if (p < end) parse_options(p, end, &o);
    else { memset(&o, 0, sizeof(o)); o.blksize = DEFAULT_BLKSIZE; o.wsize = 1; o.timeoutms = 1000; }

    logmsg("[TQFTP] WRQ from %u:%u: %s mode=%s blksize=%zu%s wsize=%zu%s",
           peer->sq_node, peer->sq_port, reqpath, mode,
           o.blksize, o.has_blksize ? "" : "(def)",
           o.wsize, o.has_wsize ? "" : "(def)");

    if (has_dotdot(reqpath)) {
        int ts = new_session_socket(peer);
        if (ts >= 0) { tftp_send_error(ts, 2, "Access violation"); close(ts); }
        return;
    }
    if (strncmp(reqpath, "/readwrite/", 11) == 0)
        sanitize(reqpath + 11, resolved, sizeof(resolved));
    else
        sanitize(reqpath, resolved, sizeof(resolved));
    if (!resolved[0]) { strcpy(resolved, "unnamed.bin"); }

    char full[320];
    snprintf(full, sizeof(full), "/tmp/tqftpserv/%s", resolved);
    mkdir("/tmp/tqftpserv", 0755);
    mkdir_parents(full);
    int fd = open(full, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        logmsg("[TQFTP] WRQ cannot create %s: %s", full, strerror(errno));
        int ts = new_session_socket(peer);
        if (ts >= 0) { tftp_send_error(ts, 2, "Access violation"); close(ts); }
        return;
    }

    int slot = -1;
    for (int i = 0; i < MAX_SESSIONS; i++) if (!g_sess[i].used) { slot = i; break; }
    if (slot < 0) { close(fd); return; }
    struct session *s = &g_sess[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1; s->is_writer = 1; s->fd = fd; s->peer = *peer; s->sock = -1;
    s->blksize = o.blksize ? o.blksize : DEFAULT_BLKSIZE;
    s->wsize = 1;
    s->expected_block = 1;
    snprintf(s->path, sizeof(s->path), "%s", full);
    s->last_activity = time(NULL);
    s->sock = new_session_socket(peer);
    if (s->sock < 0) { session_close(s); return; }

    int any_opt = o.has_blksize || o.has_timeout || o.has_tsize || o.has_wsize || o.has_rsize || o.has_seek;
    if (any_opt) {
        uint8_t ob[128];
        size_t oo = 0;
        wr_be16(ob, OP_OACK); oo = 2;
        const char *nm = "blksize"; size_t nl = strlen(nm) + 1;
        memcpy(ob + oo, nm, nl); oo += nl;
        int vl = snprintf((char *)ob + oo, sizeof(ob) - oo, "%zu", s->blksize);
        oo += (size_t)vl + 1;
        if (o.has_timeout) {
            nm = "timeoutms"; nl = strlen(nm) + 1; memcpy(ob + oo, nm, nl); oo += nl;
            vl = snprintf((char *)ob + oo, sizeof(ob) - oo, "%u", o.timeoutms);
            oo += (size_t)vl + 1;
        }
        send(s->sock, ob, oo, 0);
    } else {
        uint8_t ack[4];
        wr_be16(ack, OP_ACK);
        wr_be16(ack + 2, 0);
        send(s->sock, ack, 4, 0);
    }
}

static void handle_reader_packet(struct session *s, const uint8_t *buf, size_t len)
{
    s->last_activity = time(NULL);
    if (len < 4) return;
    uint16_t op = rd_be16(buf);
    if (op == OP_ERROR) {
        logmsg("[TQFTP] client ERROR %s: code=%u", s->path, rd_be16(buf + 2));
        session_close(s);
        return;
    }
    if (op != OP_ACK) {
        logmsg("[TQFTP] unexpected op=%u on reader %s", op, s->path);
        return;
    }
    uint16_t blk = rd_be16(buf + 2);
    if (blk == 0 && s->last_sent == 0) {
        /* ACK of OACK -> start sending */
        reader_send_window(s);
        return;
    }
    if (blk <= s->last_acked) return; /* duplicate ACK */
    s->last_acked = blk;
    if (s->last_acked >= s->total_blocks) {
        logmsg("[TQFTP] DONE %s (%u blocks)", s->path, s->total_blocks);
        session_close(s);
        return;
    }
    reader_send_window(s);
}

static void handle_writer_packet(struct session *s, const uint8_t *buf, size_t len)
{
    s->last_activity = time(NULL);
    if (len < 4) return;
    uint16_t op = rd_be16(buf);
    if (op == OP_ERROR) {
        logmsg("[TQFTP] writer ERROR %s: code=%u", s->path, rd_be16(buf + 2));
        session_close(s);
        return;
    }
    if (op != OP_DATA) return;
    uint16_t blk = rd_be16(buf + 2);
    size_t payload = len - 4;
    if (blk != (uint16_t)s->expected_block) {
        logmsg("[TQFTP] writer bad block %u != %u", blk, s->expected_block);
        return;
    }
    if (s->written + payload > 8 * 1024 * 1024) {
        logmsg("[TQFTP] writer %s exceeds 8MB cap, dropping", s->path);
        session_close(s);
        return;
    }
    if (payload > 0) {
        if (write(s->fd, buf + 4, payload) != (ssize_t)payload)
            logmsg("[TQFTP] writer write error %s: %s", s->path, strerror(errno));
        s->written += payload;
    }
    uint8_t ack[4];
    wr_be16(ack, OP_ACK);
    wr_be16(ack + 2, blk);
    send(s->sock, ack, 4, 0);
    s->expected_block++;
    if (payload < s->blksize) {
        logmsg("[TQFTP] WRQ DONE %s (%zu bytes)", s->path, s->written);
        session_close(s);
    }
}

int main(int argc, char **argv)
{
    const char *logpath = "/data/local/tmp/tqftpserv.log";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0) g_debug = 0;
        else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) logpath = argv[++i];
    }
    g_log = fopen(logpath, "a");
    if (g_log) setvbuf(g_log, NULL, _IOLBF, 0);

    for (int i = 0; i < MAX_SESSIONS; i++) { g_sess[i].used = 0; g_sess[i].sock = -1; g_sess[i].fd = -1; }

    int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (fd < 0) { logmsg("[TQFTP] socket: %s", strerror(errno)); return 1; }

    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(fd, (struct sockaddr *)&me, &ml) != 0) { logmsg("[TQFTP] getsockname: %s", strerror(errno)); return 1; }
    logmsg("[TQFTP] initial local node=%u port=%u", me.sq_node, me.sq_port);

    /* Force kernel autobind of a non-zero ephemeral port: send NEW_LOOKUP to local NS */
    struct qrtr_ctrl_pkt lk;
    memset(&lk, 0, sizeof(lk));
    lk.cmd = 10; /* QRTR_TYPE_NEW_LOOKUP */
    lk.server.service = TFTP_SERVICE_ID;
    lk.server.instance = TFTP_WIRE_INSTANCE;
    struct sockaddr_qrtr ns = { .sq_family = AF_QIPCRTR, .sq_node = me.sq_node ? me.sq_node : 1, .sq_port = QRTR_PORT_CTRL };
    sendto(fd, &lk, sizeof(lk), 0, (struct sockaddr *)&ns, sizeof(ns));

    usleep(200000);
    ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    if (getsockname(fd, (struct sockaddr *)&me, &ml) != 0) { logmsg("[TQFTP] getsockname2: %s", strerror(errno)); return 1; }
    if (me.sq_port == 0) {
        /* retry with a direct data send to the NS port in case lookup didn't autobind */
        uint8_t dummy[2] = {0, 0};
        sendto(fd, dummy, sizeof(dummy), 0, (struct sockaddr *)&ns, sizeof(ns));
        usleep(200000);
        ml = sizeof(me); memset(&me, 0, sizeof(me));
        getsockname(fd, (struct sockaddr *)&me, &ml);
    }
    if (me.sq_node == 0) me.sq_node = 1;
    logmsg("[TQFTP] bound local node=%u port=%u", me.sq_node, me.sq_port);
    if (me.sq_port == 0) {
        logmsg("[TQFTP] FATAL: kernel did not assign a local QRTR port");
        return 1;
    }

    /* Publish service 4096 with wire instance 0x0003 (what MPSS TFTP looks up) and legacy 0x0001 */
    for (int k = 0; k < 2; k++) {
        struct qrtr_ctrl_pkt reg;
        memset(&reg, 0, sizeof(reg));
        reg.cmd = 4; /* QRTR_TYPE_NEW_SERVER */
        reg.server.service = TFTP_SERVICE_ID;
        reg.server.instance = k == 0 ? TFTP_WIRE_INSTANCE : TFTP_WIRE_INSTANCE_LEGACY;
        reg.server.node = me.sq_node;
        reg.server.port = me.sq_port;
        sendto(fd, &reg, sizeof(reg), 0, (struct sockaddr *)&ns, sizeof(ns));
        logmsg("[TQFTP] published service=%u instance=0x%x node=%u port=%u",
               TFTP_SERVICE_ID, reg.server.instance, me.sq_node, me.sq_port);
    }

    /* Drain the lookup response we triggered */
    struct pollfd pfds[MAX_SESSIONS + 1];
    for (;;) {
        int nfds = 0;
        pfds[nfds].fd = fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++;
        for (int i = 0; i < MAX_SESSIONS; i++) {
            if (!g_sess[i].used) continue;
            pfds[nfds].fd = g_sess[i].sock; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++;
        }
        int pr = poll(pfds, (nfds_t)nfds, 1000);
        if (pr < 0) { if (errno == EINTR) continue; break; }

        if (pfds[0].revents & POLLIN) {
            uint8_t buf[65536];
            struct sockaddr_qrtr from;
            socklen_t fl = sizeof(from);
            ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
            if (n >= 2 && from.sq_port != QRTR_PORT_CTRL && !(from.sq_node == me.sq_node && from.sq_port == ns.sq_port)) {
                uint16_t op = rd_be16(buf);
                if (op == OP_RRQ) handle_rrq(&from, buf, (size_t)n);
                else if (op == OP_WRQ) handle_wrq(&from, buf, (size_t)n);
                else if (op == OP_ERROR) logmsg("[TQFTP] control ERROR from %u:%u", from.sq_node, from.sq_port);
                /* ignore ctrl packets (NEW_LOOKUP notifications etc.) */
            }
        }
        /* check session sockets */
        time_t now = time(NULL);
        for (int i = 0; i < MAX_SESSIONS; i++) {
            if (!g_sess[i].used) continue;
            int idx = -1;
            for (int k = 1; k < nfds; k++) if (pfds[k].fd == g_sess[i].sock) { idx = k; break; }
            if (idx > 0 && (pfds[idx].revents & POLLIN)) {
                uint8_t sbuf[66000];
                ssize_t sn = recv(g_sess[i].sock, sbuf, sizeof(sbuf), 0);
                if (sn > 0) {
                    if (g_sess[i].is_writer) handle_writer_packet(&g_sess[i], sbuf, (size_t)sn);
                    else handle_reader_packet(&g_sess[i], sbuf, (size_t)sn);
                }
            }
            if (g_sess[i].used && now - g_sess[i].last_activity > 30) {
                logmsg("[TQFTP] timeout %s", g_sess[i].path);
                session_close(&g_sess[i]);
            }
        }
    }
    return 0;
}
