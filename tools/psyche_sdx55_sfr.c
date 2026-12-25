/*
 * psyche_sdx55_sfr.c
 * Reads the Sahara v2 MEMORY_DEBUG table from /dev/mhi_0306_02.01.00_pipe_2
 * and prints the Subsystem Failure Reason (SFR / err_fatal) string.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct __attribute__((packed)) sahara_hdr { uint32_t cmd, len; };
struct __attribute__((packed)) sahara_hello {
    struct sahara_hdr hdr;
    uint32_t ver, ver_min, max_cmd, mode, r[6];
};
struct __attribute__((packed)) sahara_hello_resp {
    struct sahara_hdr hdr;
    uint32_t ver, ver_min, status, mode, r[6];
};
struct __attribute__((packed)) sahara_mem_dbg32 {
    struct sahara_hdr hdr;
    uint32_t addr, len;
};
struct __attribute__((packed)) sahara_mem_dbg64 {
    struct sahara_hdr hdr;
    uint64_t addr, len;
};
struct __attribute__((packed)) dbg_entry32 {
    uint32_t save_pref, mem_base, length;
    char desc[20];
    char filename[20];
};
struct __attribute__((packed)) dbg_entry64 {
    uint64_t save_pref, mem_base, length;
    char desc[20];
    char filename[20];
};

static int read_exact(int fd, uint8_t *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 5000) <= 0) return -1;
        ssize_t r = read(fd, buf + got, n - got);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int mem_read(int fd, int is64, uint64_t addr, uint64_t len, uint8_t *out) {
    if (is64) {
        struct sahara_mem_dbg64 req = { .hdr = { 0x11, sizeof(req) }, .addr = addr, .len = len };
        if (write(fd, &req, sizeof(req)) != sizeof(req)) return -1;
    } else {
        struct sahara_mem_dbg32 req = { .hdr = { 0x0a, sizeof(req) }, .addr = (uint32_t)addr, .len = (uint32_t)len };
        if (write(fd, &req, sizeof(req)) != sizeof(req)) return -1;
    }
    return read_exact(fd, out, (size_t)len);
}

static void dump_strings(const char *tag, const uint8_t *buf, size_t len) {
    printf("--- %s (%zu B) ---\n", tag, len);
    size_t i = 0;
    while (i < len) {
        while (i < len && !isprint(buf[i])) i++;
        size_t s = i;
        while (i < len && isprint(buf[i])) i++;
        if (i - s >= 6) {
            printf("  [0x%zx] %.*s\n", s, (int)(i - s), (const char *)(buf + s));
        }
    }
}

static void scan_sfr(int fd, int is64) {
    uint8_t *buf = malloc(65536);
    /* Find SMEM ($TOC at end of SMEM or 0x434f5424 at 1MB boundaries) */
    uint64_t smem_base = 0;
    for (uint64_t a = 0x80000000ULL; a < 0x90000000ULL; a += 0x100000ULL) {
        if (mem_read(fd, is64, a, 4096, buf) != 0) break;
        /* SMEM header starts with 0x00000001 or version, or check $TOC at +0x1ff000 / +0xff000 */
        uint32_t w0 = *(uint32_t *)buf, w1 = *(uint32_t *)(buf + 4);
        if (w0 == 0x434f5424 || w1 == 0x434f5424) {
            printf("Found $TOC at 0x%llx\n", (unsigned long long)a);
        }
        if (mem_read(fd, is64, a + 0xff000, 4096, buf) == 0) {
            if (*(uint32_t *)buf == 0x434f5424) {
                smem_base = a;
                printf("Found SMEM (1MB) at 0x%llx!\n", (unsigned long long)a);
            }
        }
        if (a + 0x1ff000 < 0x90000000ULL && mem_read(fd, is64, a + 0x1ff000, 4096, buf) == 0) {
            if (*(uint32_t *)buf == 0x434f5424) {
                smem_base = a;
                printf("Found SMEM (2MB) at 0x%llx!\n", (unsigned long long)a);
            }
        }
    }
    if (smem_base) {
        /* Read SMEM TOC (first 64KB of SMEM has legacy items, item 605 = SSR_REASON_MSS0) */
        if (mem_read(fd, is64, smem_base, 65536, buf) == 0) {
            /* Legacy table at offset 0x200: each entry is {uint32 allocated, offset, size, aux_base} */
            /* Item 605 = 0x200 + 605*16 = 0x27d0 */
            uint32_t *ent = (uint32_t *)(buf + 0x200 + 605 * 16);
            printf("SMEM[605] alloc=%u off=0x%x size=%u\n", ent[0], ent[1], ent[2]);
            if (ent[0] && ent[2] > 0 && ent[2] < 4096) {
                uint8_t sfr[4096] = {0};
                if (mem_read(fd, is64, smem_base + ent[1], ent[2], sfr) == 0) {
                    printf("=== SMEM[605] SFR ===\n%.*s\n", (int)ent[2], (char *)sfr);
                }
            }
            /* Also dump any printable strings in SMEM that contain .c or EX: or ERR or dog or fatal */
            printf("=== SMEM crash strings ===\n");
            for (uint64_t off = 0; off < 0x100000; off += 65536) {
                if (mem_read(fd, is64, smem_base + off, 65536, buf) != 0) break;
                for (size_t i = 0; i + 6 < 65536; i++) {
                    if (memcmp(buf + i, "EX:", 3) == 0 || memcmp(buf + i, "ERR", 3) == 0 ||
                        memcmp(buf + i, "dog", 3) == 0 || memcmp(buf + i, "Dog", 3) == 0 ||
                        memcmp(buf + i, ".c:", 3) == 0 || memcmp(buf + i, "fatal", 5) == 0 ||
                        memcmp(buf + i, "FATAL", 5) == 0 || memcmp(buf + i, "Assertion", 9) == 0) {
                        size_t s = i; while (s > 0 && isprint(buf[s-1]) && i - s < 80) s--;
                        size_t e = i; while (e < 65536 && isprint(buf[e]) && e - s < 220) e++;
                        if (e - s >= 10) printf("  +0x%llx: %.*s\n", (unsigned long long)(off + s), (int)(e - s), (char *)(buf + s));
                        i = e;
                    }
                }
            }
        }
    }
    free(buf);
}

int main(int argc, char **argv) {
    int fd = open("/dev/mhi_0306_02.01.00_pipe_2", O_RDWR);
    if (fd < 0) { perror("open pipe_2"); return 1; }
    if (argc > 1 && strcmp(argv[1], "--direct") == 0) {
        scan_sfr(fd, 0);
        close(fd);
        return 0;
    }

    uint8_t rx[4096];
    for (int step = 0; step < 10; step++) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 5000) <= 0) { printf("poll timeout\n"); break; }
        ssize_t n = read(fd, rx, sizeof(rx));
        if (n < 8) break;
        struct sahara_hdr *h = (struct sahara_hdr *)rx;
        printf("CMD=0x%x len=%u\n", h->cmd, h->len);
        if (h->cmd == 1) { /* HELLO */
            struct sahara_hello *hl = (struct sahara_hello *)rx;
            printf("HELLO mode=%u\n", hl->mode);
            struct sahara_hello_resp resp = {0};
            resp.hdr.cmd = 2; resp.hdr.len = sizeof(resp);
            resp.ver = 2; resp.ver_min = 1; resp.mode = hl->mode;
            write(fd, &resp, sizeof(resp));
        } else if (h->cmd == 3 || h->cmd == 0x12) { /* READ_DATA (apdp.mbn) */
            uint32_t img_id = (h->cmd == 3) ? *(uint32_t *)(rx + 8) : (uint32_t)*(uint64_t *)(rx + 8);
            uint64_t off = (h->cmd == 3) ? *(uint32_t *)(rx + 12) : *(uint64_t *)(rx + 16);
            uint64_t dlen = (h->cmd == 3) ? *(uint32_t *)(rx + 16) : *(uint64_t *)(rx + 24);
            int afd = open("/compat/firmware/sdx55m/apdp.mbn", O_RDONLY);
            uint8_t *tmp = calloc(1, dlen);
            if (afd >= 0) { pread(afd, tmp, dlen, off); close(afd); }
            (void)img_id;
            write(fd, tmp, dlen);
            free(tmp);
        } else if (h->cmd == 4) { /* END_IMAGE_TX */
            struct sahara_hdr d = { 5, 8 };
            write(fd, &d, sizeof(d));
        } else if (h->cmd == 6) { /* DONE_RESP */
            continue;
        } else if (h->cmd == 0x09 || h->cmd == 0x10) {
            int is64 = (h->cmd == 0x10);
            uint64_t taddr = is64 ? ((struct sahara_mem_dbg64 *)rx)->addr : ((struct sahara_mem_dbg32 *)rx)->addr;
            uint64_t tlen  = is64 ? ((struct sahara_mem_dbg64 *)rx)->len  : ((struct sahara_mem_dbg32 *)rx)->len;
            printf("MEM_DEBUG is64=%d table=0x%llx len=%llu\n", is64, (unsigned long long)taddr, (unsigned long long)tlen);
            uint8_t *tbl = malloc(tlen);
            if (mem_read(fd, is64, taddr, tlen, tbl) != 0) { printf("table read failed\n"); break; }
            size_t esz = is64 ? sizeof(struct dbg_entry64) : sizeof(struct dbg_entry32);
            size_t cnt = tlen / esz;
            for (size_t i = 0; i < cnt; i++) {
                uint64_t base, len;
                const char *desc, *fname;
                if (is64) {
                    struct dbg_entry64 *e = (struct dbg_entry64 *)(tbl + i * esz);
                    base = e->mem_base; len = e->length; desc = e->desc; fname = e->filename;
                } else {
                    struct dbg_entry32 *e = (struct dbg_entry32 *)(tbl + i * esz);
                    base = e->mem_base; len = e->length; desc = e->desc; fname = e->filename;
                }
                printf("  [%2zu] base=0x%08llx len=0x%08llx desc=%.20s file=%.20s\n",
                       i, (unsigned long long)base, (unsigned long long)len, desc, fname);
            }
            /* Scan OCIMEM (0x14680000, 64KB) and SMEM (0x80900000, 2MB) for SFR / ERR_FATAL strings */
            uint8_t *buf = malloc(65536);
            if (mem_read(fd, is64, 0x14680000, 65536, buf) == 0) {
                printf("=== OCIMEM strings ===\n");
                for (size_t i = 0; i + 8 < 65536; i++) {
                    if (memcmp(buf + i, "ERR", 3) == 0 || memcmp(buf + i, "SFR", 3) == 0 ||
                        memcmp(buf + i, "fatal", 5) == 0 || memcmp(buf + i, "FATAL", 5) == 0 ||
                        memcmp(buf + i, "gnss", 4) == 0 || memcmp(buf + i, "GNSS", 4) == 0) {
                        size_t s = i; while (s > 0 && isprint(buf[s-1]) && i - s < 64) s--;
                        size_t e = i; while (e < 65536 && isprint(buf[e]) && e - s < 200) e++;
                        if (e - s >= 8) printf("  OCIMEM+0x%zx: %.*s\n", s, (int)(e - s), (char *)(buf + s));
                        i = e;
                    }
                }
            }
            /* Check SMEM regions (0x80900000..0x80b00000 and 0x86000000..0x86200000) */
            uint64_t bases[] = { 0x80900000ULL, 0x86000000ULL, 0x8fc00000ULL };
            for (int b = 0; b < 3; b++) {
                printf("=== Scanning 0x%llx (2MB) ===\n", (unsigned long long)bases[b]);
                for (uint64_t off = 0; off < 2 * 1024 * 1024; off += 65536) {
                    if (mem_read(fd, is64, bases[b] + off, 65536, buf) != 0) break;
                    for (size_t i = 0; i + 8 < 65536; i++) {
                        if (memcmp(buf + i, "ERR_FATAL", 9) == 0 || memcmp(buf + i, "err_fatal", 9) == 0 ||
                            memcmp(buf + i, "Assertion", 9) == 0 || memcmp(buf + i, "ASSERT", 6) == 0 ||
                            memcmp(buf + i, "Kernel panic", 12) == 0 || memcmp(buf + i, "watchdog", 8) == 0 ||
                            memcmp(buf + i, "Dog bite", 8) == 0 || memcmp(buf + i, "EFS", 3) == 0 ||
                            memcmp(buf + i, "mgp", 3) == 0 || memcmp(buf + i, "EX: ", 4) == 0 ||
                            memcmp(buf + i, "SFR:", 4) == 0 || memcmp(buf + i, "qmi_loc", 7) == 0) {
                            size_t s = i; while (s > 0 && isprint(buf[s-1]) && i - s < 64) s--;
                            size_t e = i; while (e < 65536 && isprint(buf[e]) && e - s < 200) e++;
                            if (e - s >= 10) {
                                printf("  0x%llx: %.*s\n", (unsigned long long)(bases[b] + off + s), (int)(e - s), (char *)(buf + s));
                            }
                            i = e;
                        }
                    }
                }
            }
            free(buf);
            free(tbl);
            break;
        }
    }
    close(fd);
    return 0;
}
