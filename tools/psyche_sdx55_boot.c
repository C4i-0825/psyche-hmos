/*
 * psyche_sdx55_boot.c
 *
 * Powers on Xiaomi 12X's external Qualcomm SDX55M modem via /dev/esoc-0,
 * runs the Sahara v2 image transfer protocol over MHI SAHARA channel using
 * read-only firmware from /compat/firmware/sdx55m/ and read-only EFS copies
 * from /compat/firmware/modem_efs/, and verifies QMI_LOC (0x10) on AF_QIPCRTR.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/* ESOC ioctls (from kernel include/uapi/linux/esoc_ctrl.h) */
#define ESOC_CODE 0xCC
#define ESOC_CMD_EXE       _IOW(ESOC_CODE, 1, unsigned int)
#define ESOC_WAIT_FOR_REQ  _IOR(ESOC_CODE, 2, unsigned int)
#define ESOC_NOTIFY        _IOW(ESOC_CODE, 3, unsigned int)
#define ESOC_GET_STATUS    _IOR(ESOC_CODE, 4, unsigned int)
#define ESOC_REG_REQ_ENG   _IO(ESOC_CODE, 7)
#define ESOC_REG_CMD_ENG   _IO(ESOC_CODE, 8)

enum {
    ESOC_PWR_ON = 1,
    ESOC_PWR_OFF = 2,
    ESOC_RESET = 4,
};

enum {
    ESOC_IMG_XFER_DONE = 1,
    ESOC_BOOT_DONE = 2,
    ESOC_BOOT_FAIL = 3,
};

/* Sahara v2 protocol constants */
#define SAHARA_HELLO_ID             0x01
#define SAHARA_HELLO_RESP_ID        0x02
#define SAHARA_READ_DATA_ID         0x03
#define SAHARA_END_IMAGE_TX_ID      0x04
#define SAHARA_DONE_ID              0x05
#define SAHARA_DONE_RESP_ID         0x06
#define SAHARA_RESET_ID             0x07
#define SAHARA_CMD_READY_ID         0x0b
#define SAHARA_SWITCH_MODE_ID       0x0c
#define SAHARA_64_BITS_READ_DATA_ID 0x12

struct __attribute__((packed)) sahara_hdr {
    uint32_t cmd;
    uint32_t len;
};

struct __attribute__((packed)) sahara_hello {
    struct sahara_hdr hdr;
    uint32_t version;
    uint32_t version_min;
    uint32_t max_cmd_len;
    uint32_t mode;
    uint32_t reserved[6];
};

struct __attribute__((packed)) sahara_hello_resp {
    struct sahara_hdr hdr;
    uint32_t version;
    uint32_t version_min;
    uint32_t status;
    uint32_t mode;
    uint32_t reserved[6];
};

struct __attribute__((packed)) sahara_read_data {
    struct sahara_hdr hdr;
    uint32_t image_id;
    uint32_t offset;
    uint32_t data_len;
};

struct __attribute__((packed)) sahara_read_data_64 {
    struct sahara_hdr hdr;
    uint64_t image_id;
    uint64_t offset;
    uint64_t data_len;
};

struct __attribute__((packed)) sahara_end_tx {
    struct sahara_hdr hdr;
    uint32_t image_id;
    uint32_t status;
};

struct __attribute__((packed)) sahara_done_resp {
    struct sahara_hdr hdr;
    uint32_t image_tx_status;
};

struct __attribute__((packed)) sahara_switch_mode {
    struct sahara_hdr hdr;
    uint32_t mode;
};

/* Standard Qualcomm SDX55M Sahara Image ID mapping */
struct img_map {
    uint32_t id;
    const char *path;
};

static const struct img_map g_sdx55_imgs[] = {
    { 5,  "/compat/firmware/sdx55m/devcfg.mbn" },
    { 6,  "/compat/firmware/sdx55m/apps.mbn" },
    { 8,  "/compat/firmware/sdx55m/qdsp6sw.mbn" },
    { 10, "/compat/firmware/sdx55m/tz.mbn" },
    { 16, "/compat/firmware/modem_efs/modemst1.bin" },
    { 17, "/compat/firmware/modem_efs/modemst2.bin" },
    { 20, "/compat/firmware/modem_efs/fsg.bin" },
    { 21, "/compat/firmware/sdx55m/sbl1.mbn" },
    { 23, "/compat/firmware/sdx55m/aop.mbn" },
    { 25, "/compat/firmware/sdx55m/tz.mbn" },
    { 28, "/compat/firmware/sdx55m/qdsp6sw.mbn" },
    { 29, "/compat/firmware/sdx55m/acdb.mbn" },
    { 31, "/compat/firmware/sdx55m/modemr.jsn" },
    { 32, "/compat/firmware/sdx55m/xbl_cfg.elf" },
    { 33, "/compat/firmware/sdx55m/hyp.mbn" },
    { 34, "/compat/firmware/sdx55m/mdmddr.mbn" },
    { 35, "/compat/firmware/sdx55m/sec.elf" },
    { 36, "/compat/firmware/sdx55m/multi_image_qti.mbn" },
    { 37, "/compat/firmware/sdx55m/multi_image.mbn" },
    { 38, "/compat/firmware/sdx55m/xbl_cfg.elf" },
    { 39, "/compat/firmware/sdx55m/devcfg.mbn" },
    { 40, "/compat/firmware/sdx55m/apdp.mbn" },
    { 41, "/compat/firmware/sdx55m/devcfg.mbn" },
    { 0, NULL }
};

static const char *lookup_image(uint32_t id) {
    for (int i = 0; g_sdx55_imgs[i].path != NULL; i++) {
        if (g_sdx55_imgs[i].id == id) {
            return g_sdx55_imgs[i].path;
        }
    }
    return NULL;
}

static int ensure_char_dev(const char *sys_dev_file, const char *dev_path) {
    struct stat st;
    if (stat(dev_path, &st) == 0) {
        return 0;
    }
    FILE *fp = fopen(sys_dev_file, "r");
    if (!fp) {
        return -1;
    }
    unsigned int maj = 0, min = 0;
    int ok = (fscanf(fp, "%u:%u", &maj, &min) == 2);
    fclose(fp);
    if (!ok) {
        return -1;
    }
    if (mknod(dev_path, S_IFCHR | 0600, makedev(maj, min)) != 0 && errno != EEXIST) {
        fprintf(stderr, "mknod %s (%u:%u) failed: %s\n", dev_path, maj, min, strerror(errno));
        return -1;
    }
    printf("Created %s (%u:%u)\n", dev_path, maj, min);
    return 0;
}

static int find_sahara_dev(char *out_path, size_t out_sz) {
    /* Only return a SAHARA device when its active sysfs entry exists */
    const char *classes[] = { "/sys/class/mhi_uci", "/sys/class/mhi", NULL };
    for (int c = 0; classes[c]; c++) {
        DIR *d = opendir(classes[c]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strstr(de->d_name, "pipe_2") || strstr(de->d_name, "SAHARA")) {
                char sysdev[256], devnode[256];
                snprintf(sysdev, sizeof(sysdev), "%s/%s/dev", classes[c], de->d_name);
                snprintf(devnode, sizeof(devnode), "/dev/%s", de->d_name);
                unlink(devnode);
                if (ensure_char_dev(sysdev, devnode) == 0) {
                    snprintf(out_path, out_sz, "%s", devnode);
                    closedir(d);
                    return 0;
                }
            }
        }
        closedir(d);
    }
    return -1;
}

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 0x8000) chunk = 0x8000;
        ssize_t n = write(fd, p + off, chunk);
        if (n <= 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "write failed at %zu/%zu: %s\n", off, len, strerror(errno));
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int run_sahara(const char *sahara_dev) {
    printf("Opening Sahara device: %s\n", sahara_dev);
    fflush(stdout);
    int fd = -1;
    for (int tries = 0; tries < 50; tries++) {
        fd = open(sahara_dev, O_RDWR);
        if (fd >= 0) break;
        usleep(100000);
    }
    if (fd < 0) {
        fprintf(stderr, "open %s failed: %s\n", sahara_dev, strerror(errno));
        return -1;
    }

    uint8_t rxbuf[4096];
    uint8_t *txbuf = (uint8_t *)malloc(2 * 1024 * 1024);
    if (!txbuf) {
        close(fd);
        return -1;
    }

    int img_fd = -1;
    uint32_t cur_img_id = 0xFFFFFFFF;
    uint64_t total_sent = 0;
    int done = 0;

    while (!done) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 15000);
        if (pr <= 0) {
            fprintf(stderr, "Sahara poll timeout/err: pr=%d errno=%d\n", pr, errno);
            break;
        }
        ssize_t n = read(fd, rxbuf, sizeof(rxbuf));
        if (n < (ssize_t)sizeof(struct sahara_hdr)) {
            fprintf(stderr, "Sahara short read: n=%zd errno=%d\n", n, errno);
            break;
        }
        struct sahara_hdr *hdr = (struct sahara_hdr *)rxbuf;
        switch (hdr->cmd) {
        case SAHARA_HELLO_ID: {
            struct sahara_hello *h = (struct sahara_hello *)rxbuf;
            printf("Sahara HELLO: ver=%u min=%u max_cmd=%u mode=%u\n",
                   h->version, h->version_min, h->max_cmd_len, h->mode);
            struct sahara_hello_resp resp;
            memset(&resp, 0, sizeof(resp));
            resp.hdr.cmd = SAHARA_HELLO_RESP_ID;
            resp.hdr.len = sizeof(resp);
            resp.version = 2;
            resp.version_min = 1;
            resp.status = 0;
            resp.mode = h->mode;
            if (write_all(fd, &resp, sizeof(resp)) != 0) goto out_err;
            break;
        }
        case SAHARA_READ_DATA_ID:
        case SAHARA_64_BITS_READ_DATA_ID: {
            uint32_t img_id;
            uint64_t offset, data_len;
            if (hdr->cmd == SAHARA_READ_DATA_ID) {
                struct sahara_read_data *r = (struct sahara_read_data *)rxbuf;
                img_id = r->image_id;
                offset = r->offset;
                data_len = r->data_len;
            } else {
                struct sahara_read_data_64 *r = (struct sahara_read_data_64 *)rxbuf;
                img_id = (uint32_t)r->image_id;
                offset = r->offset;
                data_len = r->data_len;
            }
            if (img_id != cur_img_id) {
                if (img_fd >= 0) close(img_fd);
                const char *path = lookup_image(img_id);
                printf("Sahara REQUEST image_id=%u -> %s\n", img_id, path ? path : "UNKNOWN!");
                fflush(stdout);
                if (!path) {
                    fprintf(stderr, "ERROR: Unmapped Sahara image_id=%u!\n", img_id);
                    goto out_err;
                }
                img_fd = open(path, O_RDONLY);
                if (img_fd < 0) {
                    fprintf(stderr, "ERROR: open %s failed: %s\n", path, strerror(errno));
                    goto out_err;
                }
                cur_img_id = img_id;
            }
            if (data_len > 2 * 1024 * 1024) {
                uint8_t *nb = (uint8_t *)realloc(txbuf, (size_t)data_len);
                if (!nb) goto out_err;
                txbuf = nb;
            }
            memset(txbuf, 0, (size_t)data_len);
            ssize_t rn = pread(img_fd, txbuf, (size_t)data_len, (off_t)offset);
            if (rn < 0) {
                fprintf(stderr, "pread img %u off=%llu len=%llu failed: %s\n",
                        img_id, (unsigned long long)offset, (unsigned long long)data_len, strerror(errno));
                goto out_err;
            }
            if (write_all(fd, txbuf, (size_t)data_len) != 0) goto out_err;
            total_sent += data_len;
            break;
        }
        case SAHARA_END_IMAGE_TX_ID: {
            struct sahara_end_tx *e = (struct sahara_end_tx *)rxbuf;
            printf("Sahara END_IMAGE_TX: image_id=%u status=%u (total_sent=%llu B)\n",
                   e->image_id, e->status, (unsigned long long)total_sent);
            fflush(stdout);
            if (e->status != 0) {
                fprintf(stderr, "Sahara END_IMAGE_TX error status=%u\n", e->status);
                goto out_err;
            }
            struct sahara_hdr d = { .cmd = SAHARA_DONE_ID, .len = sizeof(d) };
            if (write_all(fd, &d, sizeof(d)) != 0) goto out_err;
            break;
        }
        case SAHARA_DONE_RESP_ID: {
            struct sahara_done_resp *dr = (struct sahara_done_resp *)rxbuf;
            printf("Sahara DONE_RESP: image_tx_status=%u\n", dr->image_tx_status);
            fflush(stdout);
            /* image_tx_status: 0 = more images pending, 1 = all transfers complete */
            if (dr->image_tx_status != 0) {
                done = 1;
            } else {
                if (img_fd >= 0) { close(img_fd); img_fd = -1; }
                cur_img_id = 0xFFFFFFFF;
            }
            break;
        }
        case SAHARA_CMD_READY_ID: {
            printf("Sahara CMD_READY (0x0b) -> sending SWITCH_MODE(0)\n");
            fflush(stdout);
            struct sahara_switch_mode sw;
            sw.hdr.cmd = SAHARA_SWITCH_MODE_ID;
            sw.hdr.len = sizeof(sw);
            sw.mode = 0; /* SAHARA_MODE_IMAGE_TX_PENDING */
            if (write_all(fd, &sw, sizeof(sw)) != 0) goto out_err;
            break;
        }
        case 0x09: /* SAHARA_MEMORY_DEBUG_ID */
        case 0x10: /* SAHARA_64_BITS_MEMORY_DEBUG_ID */ {
            printf("Sahara MEMORY_DEBUG (0x%x) -> sending SAHARA_RESET (0x07) and returning for clean retry\n", hdr->cmd);
            fflush(stdout);
            struct sahara_hdr rst = { .cmd = 0x07, .len = sizeof(rst) };
            (void)write_all(fd, &rst, sizeof(rst));
            /* Wait briefly (up to 500ms) for RESET_RESP (0x08), then immediately close & return 2 */
            struct pollfd rpfd = { .fd = fd, .events = POLLIN };
            if (poll(&rpfd, 1, 500) > 0) {
                (void)read(fd, rxbuf, sizeof(rxbuf));
            }
            if (img_fd >= 0) close(img_fd);
            free(txbuf);
            close(fd);
            return 2;
        }
        case 0x08: /* SAHARA_RESET_RESP_ID */ {
            printf("Sahara RESET_RESP (0x08) received -> returning for clean retry\n");
            fflush(stdout);
            if (img_fd >= 0) close(img_fd);
            free(txbuf);
            close(fd);
            return 2;
        }
        default:
            printf("Sahara unhandled cmd=0x%x len=%u\n", hdr->cmd, hdr->len);
            goto out_err;
        }
    }

    if (img_fd >= 0) close(img_fd);
    free(txbuf);
    close(fd);
    return done ? 0 : -1;

out_err:
    if (img_fd >= 0) close(img_fd);
    free(txbuf);
    close(fd);
    return -1;
}

/* QRTR service lookup to verify QMI_LOC (0x10) */
#define AF_QIPCRTR 42
struct sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};
struct qrtr_ctrl_pkt {
    uint32_t cmd;
    union {
        struct {
            uint32_t service;
            uint32_t instance;
            uint32_t node;
            uint32_t port;
        } server;
    };
};

static void probe_qrtr_services(void) {
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) {
        fprintf(stderr, "socket(AF_QIPCRTR) failed: %s\n", strerror(errno));
        return;
    }
    struct sockaddr_qrtr sq;
    socklen_t sl = sizeof(sq);
    memset(&sq, 0, sizeof(sq));
    if (getsockname(s, (struct sockaddr *)&sq, &sl) != 0) {
        fprintf(stderr, "getsockname QRTR failed: %s\n", strerror(errno));
        close(s);
        return;
    }
    /* Send QRTR_TYPE_NEW_LOOKUP (10) to control port (0xfffffffe) on local node */
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = sq.sq_node, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = 10; /* QRTR_TYPE_NEW_LOOKUP (0=all services) */
    sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));

    printf("=== QRTR Services ===\n");
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    int count = 0;
    while (poll(&pfd, 1, 1500) > 0) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 /* QRTR_TYPE_NEW_SERVER */) {
            if (rx.server.service == 0 && rx.server.instance == 0 && rx.server.node == 0 && rx.server.port == 0) {
                break;
            }
            printf("  service=0x%04x (%u) instance=0x%x node=%u port=%u%s\n",
                   rx.server.service, rx.server.service, rx.server.instance,
                   rx.server.node, rx.server.port,
                   (rx.server.service == 0x10) ? "  <-- QMI_LOC (GPS)!" :
                   (rx.server.service == 0x0e) ? "  <-- RMTFS" :
                   (rx.server.service == 0x1002) ? "  <-- TFTP" : "");
            count++;
        }
    }
    printf("Total QRTR services: %d\n", count);
    close(s);
}

/* ---- QMI_DMS: bring modem to ONLINE once it finishes modem_pr/MCFG BOOT ---- */
struct __attribute__((packed)) dms_qmi_hdr {
    uint8_t type;    /* 0=REQ, 2=RESP, 4=IND */
    uint16_t txn_id;
    uint16_t msg_id;
    uint16_t len;
};

static int dms_find_service(int s, uint32_t service, uint32_t *out_node, uint32_t *out_port) {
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
    for (int i = 0; i < 10 && poll(&pfd, 1, 200) > 0; i++) {
        struct qrtr_ctrl_pkt rx;
        ssize_t n = recv(s, &rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(rx)) break;
        if (rx.cmd == 4 && rx.server.service == service && rx.server.node != 0) {
            *out_node = rx.server.node;
            *out_port = rx.server.port;
            return 0;
        }
    }
    return -1;
}

static int dms_set_mode(int s, uint32_t node, uint32_t port, uint8_t mode, uint16_t txn) {
    uint8_t pl[4] = { 0x01, 0x01, 0x00, mode };
    uint8_t pkt[16];
    struct dms_qmi_hdr h = { .type = 0, .txn_id = txn, .msg_id = 0x002E, .len = sizeof(pl) };
    memcpy(pkt, &h, sizeof(h));
    memcpy(pkt + sizeof(h), pl, sizeof(pl));
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    sendto(s, pkt, sizeof(h) + sizeof(pl), 0, (struct sockaddr *)&dst, sizeof(dst));
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    for (int i = 0; i < 10 && poll(&pfd, 1, 200) > 0; i++) {
        uint8_t rx[256];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct dms_qmi_hdr)) continue;
        struct dms_qmi_hdr *rh = (struct dms_qmi_hdr *)rx;
        if (rh->type == 2 && rh->msg_id == 0x002E && rh->txn_id == txn) {
            /* result TLV 0x02 len 4: result(2) + error(2) */
            if (rh->len >= 7 && rx[sizeof(*rh)] == 0x02 && rx[sizeof(*rh) + 4] == 0x00 && rx[sizeof(*rh) + 5] == 0x00)
                return 0;
            return -1;
        }
    }
    return -1;
}

static int dms_get_mode(int s, uint32_t node, uint32_t port, uint16_t txn) {
    uint8_t pkt[16];
    struct dms_qmi_hdr h = { .type = 0, .txn_id = txn, .msg_id = 0x002D, .len = 0 };
    memcpy(pkt, &h, sizeof(h));
    struct sockaddr_qrtr dst = { .sq_family = AF_QIPCRTR, .sq_node = node, .sq_port = port };
    sendto(s, pkt, sizeof(h), 0, (struct sockaddr *)&dst, sizeof(dst));
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    for (int i = 0; i < 10 && poll(&pfd, 1, 200) > 0; i++) {
        uint8_t rx[256];
        ssize_t n = recv(s, rx, sizeof(rx), 0);
        if (n < (ssize_t)sizeof(struct dms_qmi_hdr)) continue;
        struct dms_qmi_hdr *rh = (struct dms_qmi_hdr *)rx;
        if (rh->type == 2 && rh->msg_id == 0x002D && rh->txn_id == txn) {
            for (uint16_t off = 0; off + 3 <= rh->len; ) {
                uint8_t t = rx[sizeof(*rh) + off];
                uint16_t l = (uint16_t)(rx[sizeof(*rh) + off + 1] | (rx[sizeof(*rh) + off + 2] << 8));
                if (off + 3 + l > rh->len) break;
                if (t == 0x01 && l == 1) return rx[sizeof(*rh) + off + 3];
                off += 3 + l;
            }
            return -2;
        }
    }
    return -1;
}

static void *dms_online_thread(void *arg) {
    (void)arg;
    for (int attempt = 0; attempt < 120; attempt++) {
        usleep(1000000);
        int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
        if (s < 0) continue;
        uint32_t node = 0, port = 0;
        if (dms_find_service(s, 0x02, &node, &port) != 0) {
            close(s);
            continue;
        }
        int rc = dms_set_mode(s, node, port, 0x00, 0x1234);
        int mode = dms_get_mode(s, node, port, 0x1235);
        close(s);
        if (rc == 0) {
            printf("[DMS] SET_OPERATING_MODE(ONLINE) OK, mode=0x%x (node=%u port=%u, attempt %d)\n",
                   mode, node, port, attempt + 1);
            fflush(stdout);
            return NULL;
        }
        if ((attempt % 5) == 0) {
            printf("[DMS] attempt %d: set ONLINE failed (mode=0x%x), retrying...\n", attempt + 1, mode);
            fflush(stdout);
        }
    }
    printf("[DMS] gave up bringing DMS ONLINE after retries\n");
    fflush(stdout);
    return NULL;
}

static volatile int g_subsys_fd = -1;

static void *subsys_open_thread(void *arg) {
    (void)arg;
    printf("[subsys] Opening /dev/subsys_esoc0 (triggers SDX55M power-on)...\n");
    fflush(stdout);
    int fd = open("/dev/subsys_esoc0", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "[subsys] open /dev/subsys_esoc0 failed: %s\n", strerror(errno));
    } else {
        printf("[subsys] /dev/subsys_esoc0 OPENED (fd=%d, SDX55M ONLINE)!\n", fd);
        fflush(stdout);
        g_subsys_fd = fd;
    }
    return NULL;
}

static void set_esoc0_restart_related(void) {
    DIR *d = opendir("/sys/bus/msm_subsys/devices");
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "subsys", 6) != 0) continue;
        char npath[256], name[64] = {0};
        snprintf(npath, sizeof(npath), "/sys/bus/msm_subsys/devices/%s/name", ent->d_name);
        FILE *f = fopen(npath, "r");
        if (!f) continue;
        if (fgets(name, sizeof(name), f)) {
            name[strcspn(name, "\r\n")] = 0;
        }
        fclose(f);
        if (strcmp(name, "esoc0") == 0) {
            char rpath[256];
            snprintf(rpath, sizeof(rpath), "/sys/bus/msm_subsys/devices/%s/restart_level", ent->d_name);
            FILE *rf = fopen(rpath, "w");
            if (rf) {
                fputs("related\n", rf);
                fclose(rf);
                printf("Set %s = related (prevents system reboot on modem SSR)\n", rpath);
            }
            break;
        }
    }
    closedir(d);
}

static void tftp_send_error(int s, const struct sockaddr_qrtr *dst, uint16_t code, const char *msg) {
    uint8_t pkt[128];
    pkt[0] = 0; pkt[1] = 5; /* ERROR */
    pkt[2] = (uint8_t)(code >> 8); pkt[3] = (uint8_t)(code & 0xff);
    size_t ml = strlen(msg);
    if (ml > sizeof(pkt) - 5) ml = sizeof(pkt) - 5;
    memcpy(pkt + 4, msg, ml + 1);
    sendto(s, pkt, 4 + ml + 1, 0, (const struct sockaddr *)dst, sizeof(*dst));
}

static int tftp_map_path(const char *req, char *out, size_t outsz, int *is_ro) {
    *is_ro = 0;
    if (strstr(req, "..")) return -1;
    if (strncmp(req, "/readwrite/", 11) == 0) {
        snprintf(out, outsz, "/compat/firmware/rfs_mdm_mpss/%s", req + 11);
        return 0;
    }
    if (strncmp(req, "/readonly/firmware/image/", 25) == 0) {
        *is_ro = 1;
        snprintf(out, outsz, "/compat/firmware/sdx55m/%s", req + 25);
        return 0;
    }
    if (strncmp(req, "/readonly/vendor/firmware_mnt/image/", 36) == 0) {
        *is_ro = 1;
        snprintf(out, outsz, "/compat/firmware/sdx55m/%s", req + 36);
        return 0;
    }
    if (strncmp(req, "/readonly/", 10) == 0) {
        *is_ro = 1;
        snprintf(out, outsz, "/compat/firmware/sdx55m/%s", req + 10);
        if (access(out, R_OK) == 0) return 0;
        snprintf(out, outsz, "/compat/firmware/sdx55m/modem_pr/%s", req + 10);
        return 0;
    }
    if (strncmp(req, "/shared/", 8) == 0) {
        snprintf(out, outsz, "/compat/firmware/rfs_mdm_mpss/%s", req + 8);
        return 0;
    }
    snprintf(out, outsz, "/compat/firmware/rfs_mdm_mpss/%s", (req[0] == '/') ? (req + 1) : req);
    return 0;
}

static void tftp_handle_req(const uint8_t *req, size_t rlen, const struct sockaddr_qrtr *src) {
    if (rlen < 4) return;
    uint16_t op = ((uint16_t)req[0] << 8) | req[1];
    if (op != 1 && op != 2) return;
    const char *fname = (const char *)(req + 2);
    size_t pos = 2 + strlen(fname) + 1;
    if (pos >= rlen) return;
    const char *mode = (const char *)(req + pos);
    pos += strlen(mode) + 1;

    size_t blksize = 512;
    int has_blksize = 0, has_tsize = 0;
    while (pos < rlen) {
        const char *k = (const char *)(req + pos);
        pos += strlen(k) + 1;
        if (pos >= rlen) break;
        const char *v = (const char *)(req + pos);
        pos += strlen(v) + 1;
        if (strcasecmp(k, "blksize") == 0) {
            int b = atoi(v);
            if (b >= 8 && b <= 16384) { blksize = (size_t)b; has_blksize = 1; }
        } else if (strcasecmp(k, "tsize") == 0) {
            has_tsize = 1;
        }
    }

    int tx = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (tx < 0) return;

    char path[512];
    int is_ro = 0;
    if (tftp_map_path(fname, path, sizeof(path), &is_ro) != 0) {
        tftp_send_error(tx, src, 2, "Access violation");
        close(tx);
        return;
    }

    if (op == 1) { /* RRQ */
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            printf("[TFTP] RRQ %s -> ENOENT (sending ERROR 1)\n", fname);
            fflush(stdout);
            tftp_send_error(tx, src, 1, "File not found");
            close(tx);
            return;
        }
        struct stat st;
        size_t fsize = (fstat(fd, &st) == 0) ? (size_t)st.st_size : 0;
        printf("[TFTP] RRQ %s -> %s (%zu B, blksize=%zu)\n", fname, path, fsize, blksize);
        fflush(stdout);

        struct pollfd pfd = { .fd = tx, .events = POLLIN };
        uint8_t ack[64];
        if (has_blksize || has_tsize) {
            uint8_t oack[256];
            size_t o = 0;
            oack[o++] = 0; oack[o++] = 6; /* OACK */
            if (has_blksize) {
                o += (size_t)snprintf((char *)oack + o, sizeof(oack) - o, "blksize") + 1;
                o += (size_t)snprintf((char *)oack + o, sizeof(oack) - o, "%zu", blksize) + 1;
            }
            if (has_tsize) {
                o += (size_t)snprintf((char *)oack + o, sizeof(oack) - o, "tsize") + 1;
                o += (size_t)snprintf((char *)oack + o, sizeof(oack) - o, "%zu", fsize) + 1;
            }
            sendto(tx, oack, o, 0, (const struct sockaddr *)src, sizeof(*src));
            if (poll(&pfd, 1, 2000) <= 0 || recv(tx, ack, sizeof(ack), 0) < 4) {
                close(fd); close(tx); return;
            }
        }
        uint8_t *pkt = malloc(4 + blksize);
        if (pkt) {
            uint16_t blk = 1;
            while (1) {
                ssize_t nr = read(fd, pkt + 4, blksize);
                if (nr < 0) nr = 0;
                pkt[0] = 0; pkt[1] = 3; /* DATA */
                pkt[2] = (uint8_t)(blk >> 8); pkt[3] = (uint8_t)(blk & 0xff);
                sendto(tx, pkt, (size_t)nr + 4, 0, (const struct sockaddr *)src, sizeof(*src));
                if (poll(&pfd, 1, 2000) <= 0 || recv(tx, ack, sizeof(ack), 0) < 4) break;
                if ((size_t)nr < blksize) break;
                blk++;
            }
            free(pkt);
        }
        close(fd);
    } else if (op == 2) { /* WRQ */
        if (is_ro) {
            tftp_send_error(tx, src, 2, "Read-only");
            close(tx);
            return;
        }
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            tftp_send_error(tx, src, 2, "Cannot create");
            close(tx);
            return;
        }
        printf("[TFTP] WRQ %s -> %s (blksize=%zu)\n", fname, path, blksize);
        fflush(stdout);
        if (has_blksize) {
            uint8_t oack[128];
            size_t o = 0;
            oack[o++] = 0; oack[o++] = 6;
            o += (size_t)snprintf((char *)oack + o, sizeof(oack) - o, "blksize") + 1;
            o += (size_t)snprintf((char *)oack + o, sizeof(oack) - o, "%zu", blksize) + 1;
            sendto(tx, oack, o, 0, (const struct sockaddr *)src, sizeof(*src));
        } else {
            uint8_t ack0[4] = { 0, 4, 0, 0 };
            sendto(tx, ack0, 4, 0, (const struct sockaddr *)src, sizeof(*src));
        }
        uint8_t *pkt = malloc(4 + blksize);
        struct pollfd pfd = { .fd = tx, .events = POLLIN };
        if (pkt) {
            while (poll(&pfd, 1, 2000) > 0) {
                ssize_t nr = recv(tx, pkt, 4 + blksize, 0);
                if (nr < 4) break;
                uint16_t dop = ((uint16_t)pkt[0] << 8) | pkt[1];
                uint16_t blk = ((uint16_t)pkt[2] << 8) | pkt[3];
                if (dop != 3) break;
                if (nr > 4) (void)write(fd, pkt + 4, (size_t)(nr - 4));
                uint8_t ackp[4] = { 0, 4, (uint8_t)(blk >> 8), (uint8_t)(blk & 0xff) };
                sendto(tx, ackp, 4, 0, (const struct sockaddr *)src, sizeof(*src));
                if ((size_t)(nr - 4) < blksize) break;
            }
            free(pkt);
        }
        close(fd);
    }
    close(tx);
}

static void *tftp_sniffer_thread(void *arg) {
    (void)arg;
    int s = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (s < 0) return NULL;
    struct sockaddr_qrtr me;
    socklen_t ml = sizeof(me);
    memset(&me, 0, sizeof(me));
    /* First send a dummy lookup to control port so kernel af_qrtr assigns a real non-zero ephemeral port */
    struct sockaddr_qrtr ctrl = { .sq_family = AF_QIPCRTR, .sq_node = 1, .sq_port = 0xfffffffe };
    struct qrtr_ctrl_pkt lkp;
    memset(&lkp, 0, sizeof(lkp));
    lkp.cmd = 10; /* QRTR_TYPE_NEW_LOOKUP */
    lkp.server.service = 0x1000;
    sendto(s, &lkp, sizeof(lkp), 0, (struct sockaddr *)&ctrl, sizeof(ctrl));
    /* Drain lookup reply */
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    uint8_t buf[1024];
    while (poll(&pfd, 1, 200) > 0) recv(s, buf, sizeof(buf), 0);

    if (getsockname(s, (struct sockaddr *)&me, &ml) != 0 || me.sq_port == 0) {
        printf("[TFTP] Failed to get non-zero QRTR port (node=%u port=%u)\n", me.sq_node, me.sq_port);
        fflush(stdout);
        close(s);
        return NULL;
    }
    ctrl.sq_node = me.sq_node;
    /* Announce TFTP (4096 = 0x1000) for instances 0, 1, 2, 3, 4 */
    for (uint32_t inst = 0; inst <= 4; inst++) {
        struct qrtr_ctrl_pkt pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.cmd = 4; /* QRTR_TYPE_NEW_SERVER */
        pkt.server.service = 4096;
        pkt.server.instance = inst;
        pkt.server.node = me.sq_node;
        pkt.server.port = me.sq_port;
        sendto(s, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl));
    }
    printf("[TFTP] REAL PORT bound: service=4096 (0x1000) node=%u port=%u\n", me.sq_node, me.sq_port);
    fflush(stdout);
    while (1) {
        if (poll(&pfd, 1, 5000) <= 0) continue;
        struct sockaddr_qrtr src;
        socklen_t sl = sizeof(src);
        ssize_t n = recvfrom(s, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&src, &sl);
        if (n > 0) {
            buf[n] = 0;
            uint16_t op = (n >= 2) ? ((uint16_t)buf[0] << 8 | buf[1]) : 0;
            if (src.sq_port == 0xfffffffe) continue; /* ignore QRTR control msgs */
            printf("[TFTP] RX %zd B from node=%u port=%u op=%u file=%s\n",
                   n, src.sq_node, src.sq_port, op, (n > 2) ? (char *)(buf + 2) : "");
            fflush(stdout);
            if (op == 1 || op == 2) {
                tftp_handle_req(buf, (size_t)n, &src);
            }
        }
    }
    close(s);
    return NULL;
}

static void *efs_sync_thread(void *arg) {
    (void)arg;
    /* Wait up to 10s for mhi_0306_02.01.00_pipe_10 (EFS) to appear in Mission Mode */
    const char *sys_dev = "/sys/class/mhi_uci/mhi_0306_02.01.00_pipe_10/dev";
    const char *dev_path = "/dev/mhi_0306_02.01.00_pipe_10";
    for (int i = 0; i < 100; i++) {
        if (access(sys_dev, R_OK) == 0) break;
        usleep(100000);
    }
    if (ensure_char_dev(sys_dev, dev_path) != 0) {
        fprintf(stderr, "[EFS] pipe_10 not found\n");
        return NULL;
    }
    int fd = -1;
    for (int i = 0; i < 50; i++) {
        fd = open(dev_path, O_RDWR);
        if (fd >= 0) break;
        usleep(100000);
    }
    if (fd < 0) {
        fprintf(stderr, "[EFS] open %s failed: %s\n", dev_path, strerror(errno));
        return NULL;
    }
    printf("[EFS] Opened %s (fd=%d), listening for EFS sync / Sahara...\n", dev_path, fd);
    fflush(stdout);

    uint8_t rx[4096];
    while (1) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 5000);
        if (pr <= 0) continue;
        ssize_t n = read(fd, rx, sizeof(rx));
        if (n <= 0) {
            printf("[EFS] read returned %zd errno=%d\n", n, errno);
            fflush(stdout);
            break;
        }
        uint32_t cmd = (n >= 4) ? *(uint32_t *)rx : 0;
        uint32_t len = (n >= 8) ? *(uint32_t *)(rx + 4) : 0;
        printf("[EFS] RX %zd bytes: cmd=0x%x len=%u\n", n, cmd, len);
        fflush(stdout);
        /* Handle Sahara HELLO (1) -> HELLO_RESP (2) */
        if (cmd == SAHARA_HELLO_ID && n >= (ssize_t)sizeof(struct sahara_hello)) {
            struct sahara_hello *h = (struct sahara_hello *)rx;
            printf("[EFS] Sahara HELLO ver=%u mode=%u\n", h->version, h->mode);
            struct sahara_hello_resp resp;
            memset(&resp, 0, sizeof(resp));
            resp.hdr.cmd = SAHARA_HELLO_RESP_ID;
            resp.hdr.len = sizeof(resp);
            resp.version = 2;
            resp.version_min = 1;
            resp.status = 0;
            resp.mode = h->mode;
            write_all(fd, &resp, sizeof(resp));
        } else if (cmd == SAHARA_READ_DATA_ID || cmd == SAHARA_64_BITS_READ_DATA_ID) {
            uint32_t img_id = (cmd == SAHARA_READ_DATA_ID) ? *(uint32_t *)(rx + 8) : (uint32_t)*(uint64_t *)(rx + 8);
            uint64_t off = (cmd == SAHARA_READ_DATA_ID) ? *(uint32_t *)(rx + 12) : *(uint64_t *)(rx + 16);
            uint64_t dlen = (cmd == SAHARA_READ_DATA_ID) ? *(uint32_t *)(rx + 16) : *(uint64_t *)(rx + 24);
            const char *path = lookup_image(img_id);
            printf("[EFS] READ img=%u off=%llu len=%llu -> %s\n", img_id, (unsigned long long)off, (unsigned long long)dlen, path ? path : "NONE");
            uint8_t *tmp = calloc(1, (size_t)dlen);
            if (path && tmp) {
                int afd = open(path, O_RDONLY);
                if (afd >= 0) { pread(afd, tmp, (size_t)dlen, (off_t)off); close(afd); }
            }
            if (tmp) { write_all(fd, tmp, (size_t)dlen); free(tmp); }
        } else if (cmd == SAHARA_END_IMAGE_TX_ID) {
            struct sahara_hdr d = { .cmd = SAHARA_DONE_ID, .len = sizeof(d) };
            write_all(fd, &d, sizeof(d));
        } else if (cmd == 0x09 || cmd == 0x10) {
            /* EFS sync upload (MEMORY_DEBUG): MUST read table + all entries before sending RESET,
             * otherwise SDX55M remotefs_sahara.c:850 asserts SAHARA_END_OF_IMG_TRANSFER! */
            int is64 = (cmd == 0x10);
            uint64_t taddr = is64 ? *(uint64_t *)(rx + 8) : *(uint32_t *)(rx + 8);
            uint64_t tlen  = is64 ? *(uint64_t *)(rx + 16) : *(uint32_t *)(rx + 12);
            printf("[EFS] EFS SYNC MEM_DEBUG is64=%d table=0x%llx len=%llu\n",
                   is64, (unsigned long long)taddr, (unsigned long long)tlen);
            fflush(stdout);
            if (tlen > 0 && tlen <= 65536) {
                if (is64) {
                    struct __attribute__((packed)) { uint32_t c, l; uint64_t a, s; } rq = { 0x11, 24, taddr, tlen };
                    write_all(fd, &rq, sizeof(rq));
                } else {
                    struct __attribute__((packed)) { uint32_t c, l, a, s; } rq = { 0x0a, 16, (uint32_t)taddr, (uint32_t)tlen };
                    write_all(fd, &rq, sizeof(rq));
                }
                uint8_t *tbl = malloc((size_t)tlen);
                size_t got = 0;
                while (tbl && got < tlen) {
                    ssize_t rn = read(fd, tbl + got, (size_t)(tlen - got));
                    if (rn <= 0) break;
                    got += (size_t)rn;
                }
                size_t esz = is64 ? 64 : 52;
                size_t cnt = got / esz;
                uint8_t *sink = malloc(65536);
                for (size_t i = 0; i < cnt && sink; i++) {
                    uint64_t base = is64 ? *(uint64_t *)(tbl + i * esz + 8) : *(uint32_t *)(tbl + i * esz + 4);
                    uint64_t elen = is64 ? *(uint64_t *)(tbl + i * esz + 16) : *(uint32_t *)(tbl + i * esz + 8);
                    const char *fn = (const char *)(tbl + i * esz + (is64 ? 44 : 32));
                    printf("[EFS]   sync entry[%zu] base=0x%llx len=%llu file=%.20s\n",
                           i, (unsigned long long)base, (unsigned long long)elen, fn);
                    fflush(stdout);
                    /* Drain entry in <=64KB chunks (read-only: discard to RAM, never touch UFS) */
                    uint64_t rem = elen, cur = base;
                    while (rem > 0) {
                        uint64_t chunk = (rem > 65536) ? 65536 : rem;
                        if (is64) {
                            struct __attribute__((packed)) { uint32_t c, l; uint64_t a, s; } rq = { 0x11, 24, cur, chunk };
                            write_all(fd, &rq, sizeof(rq));
                        } else {
                            struct __attribute__((packed)) { uint32_t c, l, a, s; } rq = { 0x0a, 16, (uint32_t)cur, (uint32_t)chunk };
                            write_all(fd, &rq, sizeof(rq));
                        }
                        size_t cg = 0;
                        while (cg < chunk) {
                            ssize_t rn = read(fd, sink, (size_t)(chunk - cg));
                            if (rn <= 0) break;
                            cg += (size_t)rn;
                        }
                        cur += chunk;
                        rem -= chunk;
                    }
                }
                free(sink);
                free(tbl);
            }
            printf("[EFS] EFS SYNC drained -> sending SAHARA_RESET (0x07)\n");
            fflush(stdout);
            struct sahara_hdr rst = { .cmd = 0x07, .len = sizeof(rst) };
            write_all(fd, &rst, sizeof(rst));
        }
    }
    close(fd);
    return NULL;
}

static void dump_mhi_0306(void) {
    printf("=== MHI 0306 devices ===\n");
    DIR *d = opendir("/sys/bus/mhi/devices");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strncmp(e->d_name, "0306", 4) == 0) printf("  bus: %s\n", e->d_name);
        }
        closedir(d);
    }
    d = opendir("/sys/class/mhi_uci");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strncmp(e->d_name, "mhi_0306", 8) == 0) printf("  uci: %s\n", e->d_name);
        }
        closedir(d);
    }
    fflush(stdout);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--qrtr-only") == 0) {
        probe_qrtr_services();
        return 0;
    }

    if (argc > 1 && strcmp(argv[1], "--sahara-only") == 0) {
        char sahara_dev[256];
        if (find_sahara_dev(sahara_dev, sizeof(sahara_dev)) != 0) {
            fprintf(stderr, "No MHI SAHARA device found\n");
            return 2;
        }
        int rc = run_sahara(sahara_dev);
        printf("run_sahara rc=%d\n", rc);
        fflush(stdout);
        if (rc == 0) {
            sleep(3);
            dump_mhi_0306();
            probe_qrtr_services();
        }
        return rc;
    }

    set_esoc0_restart_related();

    if (ensure_char_dev("/sys/bus/esoc/devices/esoc0/esoc-dev/esoc-0/dev", "/dev/esoc-0") != 0) {
        fprintf(stderr, "Failed to create /dev/esoc-0\n");
        return 1;
    }
    if (ensure_char_dev("/sys/class/subsys/subsys_esoc0/dev", "/dev/subsys_esoc0") != 0) {
        fprintf(stderr, "Failed to create /dev/subsys_esoc0\n");
        return 1;
    }

    int efd = open("/dev/esoc-0", O_RDWR);
    if (efd < 0) {
        fprintf(stderr, "open /dev/esoc-0 failed: %s\n", strerror(errno));
        return 1;
    }

    if (ioctl(efd, ESOC_REG_REQ_ENG) != 0) {
        fprintf(stderr, "ESOC_REG_REQ_ENG failed: %s\n", strerror(errno));
    }

    for (int boot_try = 0; boot_try < 4; boot_try++) {
        if (boot_try > 0) {
            printf("Retrying SDX55M boot (attempt %d/4) after clean reset...\n", boot_try + 1);
            fflush(stdout);
            /* Wait up to 6s for stale MHI SAHARA channel to disappear before power-on */
            char tmp_dev[256];
            for (int w = 0; w < 30; w++) {
                if (find_sahara_dev(tmp_dev, sizeof(tmp_dev)) != 0) break;
                usleep(200000);
            }
            sleep(2);
        }
        if (g_subsys_fd >= 0) {
            close(g_subsys_fd);
            g_subsys_fd = -1;
        }
        pthread_t th;
        int th_created = (pthread_create(&th, NULL, subsys_open_thread, NULL) == 0);

        /* Wait for ESOC_REQ_IMG or MHI SAHARA device */
        unsigned int req = 0;
        printf("Waiting for ESOC_WAIT_FOR_REQ (attempt %d/4)...\n", boot_try + 1);
        fflush(stdout);
        if (ioctl(efd, ESOC_WAIT_FOR_REQ, &req) == 0) {
            printf("Received ESOC req=%u\n", req);
            fflush(stdout);
        } else {
            fprintf(stderr, "ESOC_WAIT_FOR_REQ failed: %s\n", strerror(errno));
        }

        /* Wait up to 15s for MHI SAHARA channel to appear */
        char sahara_dev[256];
        int found = 0;
        for (int i = 0; i < 150; i++) {
            if (find_sahara_dev(sahara_dev, sizeof(sahara_dev)) == 0) {
                found = 1;
                break;
            }
            usleep(100000);
        }

        if (!found) {
            fprintf(stderr, "Timed out waiting for MHI SAHARA device!\n");
            unsigned int nf = ESOC_BOOT_FAIL;
            ioctl(efd, ESOC_NOTIFY, &nf);
            if (th_created) pthread_join(th, NULL);
            continue;
        }

        int rc = run_sahara(sahara_dev);
        if (rc == 0) {
            unsigned int n1 = ESOC_IMG_XFER_DONE;
            unsigned int n2 = ESOC_BOOT_DONE;
            ioctl(efd, ESOC_NOTIFY, &n1);
            printf("Sent ESOC_IMG_XFER_DONE, waiting 2s...\n");
            fflush(stdout);
            sleep(2);
            ioctl(efd, ESOC_NOTIFY, &n2);
            printf("Sent ESOC_BOOT_DONE! Waiting 3s for Mission Mode & QRTR...\n");
            fflush(stdout);
            if (th_created) pthread_detach(th);
            sleep(3);
            pthread_t eth, tth;
            pthread_create(&eth, NULL, efs_sync_thread, NULL);
            pthread_create(&tth, NULL, tftp_sniffer_thread, NULL);
            dump_mhi_0306();
            probe_qrtr_services();
            if (argc > 1 && strcmp(argv[1], "--daemon") == 0) {
                printf("Staying alive to hold /dev/subsys_esoc0 open...\n");
                fflush(stdout);
                pthread_t dth;
                pthread_create(&dth, NULL, dms_online_thread, NULL);
                while (1) sleep(3600);
            }
            close(efd);
            return 0;
        } else {
            fprintf(stderr, "Sahara transfer returned rc=%d (%s) -> notifying ESOC_BOOT_FAIL and joining subsys_open_thread\n",
                    rc, rc == 2 ? "ramdump reset" : "error");
            unsigned int nf = ESOC_BOOT_FAIL;
            ioctl(efd, ESOC_NOTIFY, &nf);
            if (th_created) pthread_join(th, NULL);
            if (g_subsys_fd >= 0) {
                close(g_subsys_fd);
                g_subsys_fd = -1;
            }
        }
    }

    close(efd);
    return 3;
}
