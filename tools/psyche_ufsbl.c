/* Test tool: switch UFS bBootLunEn (UFS boot LUN A/B) from Linux via UFS BSG.
 * Usage:
 *   psyche_ufsbl show          - show sysfs boot_lun_enabled + BSG READ_ATTR on all bsg nodes
 *   psyche_ufsbl set 1|2       - BSG WRITE_ATTR bBootLunEn on the node that answers, verify
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#define SYSFS_BOOTLUN "/sys/devices/platform/soc/1d84000.ufshc/attributes/boot_lun_enabled"

#ifndef SG_IO
#define SG_IO 0x2285
#endif

struct sg_io_v4 {
    int32_t guard;
    uint32_t protocol;
    uint32_t subprotocol;
    uint32_t request_len;
    uint64_t request;
    uint64_t request_tag;
    uint32_t request_attr;
    uint32_t request_priority;
    uint32_t request_extra;
    uint32_t max_response_len;
    uint64_t response;
    uint32_t dout_iovec_count;
    uint32_t dout_xfer_len;
    uint32_t din_iovec_count;
    uint32_t din_xfer_len;
    uint64_t dout_xferp;
    uint64_t din_xferp;
    uint32_t timeout;
    uint32_t flags;
    uint64_t usr_ptr;
    uint32_t spare_in;
    uint32_t driver_status;
    uint32_t transport_status;
    uint32_t device_status;
    uint32_t retry_delay;
    uint32_t info;
    uint32_t duration;
    uint32_t response_len;
    int32_t din_resid;
    int32_t dout_resid;
    uint64_t generated_tag;
    uint32_t spare_out;
    uint32_t padding;
};

static int read_sysfs_bl(void) {
    FILE *f = fopen(SYSFS_BOOTLUN, "r");
    if (!f) return -1;
    char b[64] = {0};
    if (!fgets(b, sizeof(b), f)) { fclose(f); return -1; }
    fclose(f);
    return (int)strtol(b, 0, 0);
}

#define MAX_NODES 24
static struct { char name[64]; char path[128]; int major, minor; } nodes[MAX_NODES];
static int nnodes;

static void discover_bsg(void) {
    nnodes = 0;
    DIR *d = opendir("/sys/class/bsg");
    if (!d) { perror("opendir /sys/class/bsg"); return; }
    struct dirent *e;
    while ((e = readdir(d)) && nnodes < MAX_NODES) {
        if (e->d_name[0] == '.') continue;
        char p[160];
        snprintf(p, sizeof(p), "/sys/class/bsg/%s/dev", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        unsigned ma = 0, mi = 0;
        if (fscanf(f, "%u:%u", &ma, &mi) != 2) { fclose(f); continue; }
        fclose(f);
        snprintf(nodes[nnodes].name, sizeof(nodes[nnodes].name), "%s", e->d_name);
        snprintf(nodes[nnodes].path, sizeof(nodes[nnodes].path), "/tmp/.psyche_bsg%d", nnodes);
        nodes[nnodes].major = (int)ma; nodes[nnodes].minor = (int)mi;
        unlink(nodes[nnodes].path);
        if (mknod(nodes[nnodes].path, S_IFCHR | 0600, makedev(ma, mi)) != 0) {
            perror("mknod bsg"); continue;
        }
        nnodes++;
    }
    closedir(d);
}

/* returns 0 on success; fills *out_val on READ_ATTR */
static int ufs_bsg_query(const char *path, uint32_t opcode, uint8_t idn, uint32_t value,
                         uint32_t *out_val, int verbose) {
    int fd = open(path, O_RDWR);
    if (fd < 0) { if (verbose) perror("open bsg"); return -1; }
    uint8_t req[32];
    memset(req, 0, sizeof(req));
    req[0] = 0x16;                 /* msgcode = UPIU_TRANSACTION_QUERY_REQ (LE u32) */
    req[4] = 0x16;                 /* header.transaction_code */
    req[5] = 0x00;                 /* flags */
    req[6] = 0x00;                 /* lun */
    req[7] = 0x00;                 /* task_tag */
    req[8] = 0x00;                 /* command_set_type|iid */
    req[9] = (opcode == 0x04) ? 0x81 : 0x01; /* query_function: STD_WRITE / STD_READ */
    req[10] = 0; req[11] = 0;
    req[12] = 0; req[13] = 0; req[14] = 0; req[15] = 0;
    req[16] = (uint8_t)opcode;     /* qr.opcode: 0x03 READ_ATTR / 0x04 WRITE_ATTR */
    req[17] = idn;                 /* qr.idn: 0x00 bBootLunEn */
    req[24] = (uint8_t)(value >> 24); req[25] = (uint8_t)(value >> 16);
    req[26] = (uint8_t)(value >> 8);  req[27] = (uint8_t)value;

    uint8_t rsp[40];
    memset(rsp, 0, sizeof(rsp));
    struct sg_io_v4 sg;
    memset(&sg, 0, sizeof(sg));
    sg.guard = 'Q';
    sg.protocol = 0;
    sg.subprotocol = 2;
    sg.request_len = sizeof(req);
    sg.request = (uint64_t)(uintptr_t)req;
    sg.max_response_len = sizeof(rsp);
    sg.response = (uint64_t)(uintptr_t)rsp;
    sg.timeout = 2000;
    int rc = ioctl(fd, SG_IO, &sg);
    int err = errno;
    close(fd);
    int32_t result;
    memcpy(&result, rsp, 4);
    if (verbose)
        printf("  ioctl=%d errno=%d drv_st=%u transp_st=%u dev_st=%u info=%u result=%d rcv_len=%u\n",
               rc, rc ? err : 0, sg.driver_status, sg.transport_status, sg.device_status,
               sg.info, result, *(uint32_t *)(rsp + 4));
    if (rc != 0 || result != 0) return -1;
    if (out_val) {
        uint32_t v = ((uint32_t)rsp[28] << 24) | ((uint32_t)rsp[29] << 16) |
                     ((uint32_t)rsp[30] << 8) | ((uint32_t)rsp[31]);
        *out_val = v;
    }
    if (verbose) {
        printf("  rsp:");
        for (int i = 0; i < 40; i++) printf(" %02x", rsp[i]);
        printf("\n");
    }
    return 0;
}

static int open_sg_node(void) {
    DIR *d = opendir("/sys/block/sdb/device/scsi_generic");
    if (!d) { perror("opendir scsi_generic"); return -1; }
    struct dirent *e;
    char name[32] = {0};
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "sg", 2) == 0) { snprintf(name, sizeof(name), "%s", e->d_name); break; }
    }
    closedir(d);
    if (!name[0]) { fprintf(stderr, "no sg node for sdb\n"); return -1; }
    int mi = atoi(name + 2);
    const char *p = "/tmp/.psyche_sg";
    unlink(p);
    if (mknod(p, S_IFCHR | 0600, makedev(21, mi)) != 0) { perror("mknod sg"); return -1; }
    printf("sg node: /sys/block/sdb/device/scsi_generic/%s -> char 21:%d\n", name, mi);
    return open(p, O_RDWR);
}

static void hexdump(const char *tag, const uint8_t *b, int n) {
    printf("%s:", tag);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}

/* Qualcomm UFS_IOCTL_QUERY (0x5388) on the sg node.
 * Verified struct layout on this kernel (msm-4.19 style):
 *   struct ufs_ioctl_query_data { __u32 opcode; __u8 idn; __u8 index; __u16 buf_size; __u8 buffer[0]; }
 *   -> value lives at offset 8 as host-endian u32; kernel updates buf_size on return.
 * opcode: 0x03 READ_ATTR, 0x04 WRITE_ATTR; idn 0x00 = bBootLunEn (value 1 = boot LU A / LUN1, 2 = boot LU B / LUN2). */
static int ufs_query_attr(int fd, uint32_t opcode, uint8_t idn, uint32_t *val) {
    uint8_t b[12];
    memset(b, 0, sizeof(b));
    memcpy(b, &opcode, 4);
    b[4] = idn;
    b[5] = 0;
    uint16_t bs = 4;
    memcpy(b + 6, &bs, 2);
    if (opcode == 0x04 && val) memcpy(b + 8, val, 4);
    errno = 0;
    int rc = ioctl(fd, 0x5388, b);
    if (rc != 0) {
        fprintf(stderr, "UFS_IOCTL_QUERY opcode=%u idn=%u failed: rc=%d errno=%d (%s)\n",
                opcode, idn, rc, errno, strerror(errno));
        return -1;
    }
    uint32_t v = 0;
    memcpy(&v, b + 8, 4);
    uint16_t rbs = 0;
    memcpy(&rbs, b + 6, 2);
    printf("UFS_IOCTL_QUERY opcode=%u idn=%u -> rc=0 buf_size=%u value=%u\n", opcode, idn, rbs, v);
    if (val) *val = v;
    return 0;
}

static void probe_ufs_ioctl(int fd) {
    printf("--- probe READ_ATTR ---\n");
    uint32_t v = 0;
    ufs_query_attr(fd, 0x03, 0x00, &v);
}

int main(int argc, char **argv) {
    int sys = read_sysfs_bl();
    printf("sysfs boot_lun_enabled=0x%08x (%d)\n", sys, sys);
    if (argc >= 2 && strcmp(argv[1], "sgtest") == 0) {
        int fd = open_sg_node();
        if (fd < 0) return 1;
        probe_ufs_ioctl(fd);
        close(fd);
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "setq") == 0) {
        uint32_t nv = (uint32_t)strtoul(argv[2], 0, 0);
        if (nv != 1 && nv != 2) { fprintf(stderr, "refuse: only 1 or 2 allowed\n"); return 1; }
        int fd = open_sg_node();
        if (fd < 0) return 1;
        uint32_t cur = 0;
        if (ufs_query_attr(fd, 0x03, 0x00, &cur) != 0) { close(fd); return 1; }
        printf("before: bBootLunEn=%u\n", cur);
        if (cur != nv) {
            printf("--- WRITE_ATTR bBootLunEn=%u ---\n", nv);
            if (ufs_query_attr(fd, 0x04, 0x00, &nv) != 0) { close(fd); return 1; }
            uint32_t after = 0;
            if (ufs_query_attr(fd, 0x03, 0x00, &after) == 0) printf("after: bBootLunEn=%u\n", after);
        } else {
            printf("already %u, no write\n", cur);
        }
        close(fd);
        printf("sysfs after=0x%08x (%d)\n", read_sysfs_bl(), read_sysfs_bl());
        return 0;
    }
    discover_bsg();
    printf("found %d bsg nodes\n", nnodes);
    int do_set = 0; uint32_t nv = 0;
    if (argc >= 3 && strcmp(argv[1], "set") == 0) {
        do_set = 1;
        nv = (uint32_t)strtoul(argv[2], 0, 0);
        if (nv != 1 && nv != 2) { fprintf(stderr, "refuse: only 1 or 2 allowed\n"); return 1; }
    }
    int good = -1;
    for (int i = 0; i < nnodes; i++) {
        uint32_t rv = 0;
        printf("node %s (%d:%d):\n", nodes[i].name, nodes[i].major, nodes[i].minor);
        if (ufs_bsg_query(nodes[i].path, 0x03, 0x00, 0, &rv, 1) == 0) {
            printf("  READ bBootLunEn = %u OK\n", rv);
            if (good < 0) good = i;
        }
    }
    if (do_set) {
        if (good < 0) { fprintf(stderr, "no working bsg node\n"); return 1; }
        printf("--- WRITE_ATTR bBootLunEn = %u via node %s ---\n", nv, nodes[good].name);
        if (ufs_bsg_query(nodes[good].path, 0x04, 0x00, nv, 0, 1) == 0) printf("write ok\n");
        printf("sysfs after=0x%08x\n", read_sysfs_bl());
        uint32_t rv = 0;
        if (ufs_bsg_query(nodes[good].path, 0x03, 0x00, 0, &rv, 1) == 0) printf("READ after = %u\n", rv);
    }
    return 0;
}
