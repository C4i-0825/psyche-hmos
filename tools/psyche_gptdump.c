/*
 * psyche_gptdump.c - read-only dump of the UFS LUN4 (sde) GPT for slot debugging
 * Prints every non-empty partition entry with attribute bits and type GUID,
 * plus primary/backup consistency info. Never writes to the disk.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define SEC 4096

struct __attribute__((packed)) gpt_header {
    char sig[8];
    uint32_t rev, hsize, hcrc, rsv;
    uint64_t my_lba, alt_lba, first_lba, last_lba;
    uint8_t disk_guid[16];
    uint64_t entries_lba;
    uint32_t num_entries, entry_size, arr_crc;
};

struct __attribute__((packed)) gpt_entry {
    uint8_t type_guid[16];
    uint8_t unique_guid[16];
    uint64_t start_lba, end_lba, attrs;
    uint16_t name[36];
};

static uint32_t crc32_ieee(const uint8_t *d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320u & (-(c & 1u)));
    }
    return ~c;
}

static void guid_str(const uint8_t *g, char out[37]) {
    snprintf(out, 37, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             (unsigned)(g[0] | g[1] << 8 | g[2] << 16 | (uint32_t)g[3] << 24),
             (unsigned)(g[4] | g[5] << 8),
             (unsigned)(g[6] | g[7] << 8),
             g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}

static int open_sde(void) {
    const char *c[] = { "/dev/sde", "/dev/block/sde", NULL };
    for (int i = 0; c[i]; i++) {
        int fd = open(c[i], O_RDONLY | O_CLOEXEC);
        if (fd >= 0) return fd;
    }
    const char *tmp = "/tmp/.psyche_sde_ro";
    unlink(tmp);
    if (mknod(tmp, S_IFBLK | 0600, makedev(8, 64)) == 0) {
        int fd = open(tmp, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) return fd;
        unlink(tmp);
    }
    return -1;
}

static int read_hdr(int fd, uint64_t lba, struct gpt_header *h, uint8_t *raw) {
    if (pread(fd, raw, SEC, (off_t)(lba * SEC)) != SEC) return -1;
    memcpy(h, raw, sizeof(*h));
    if (memcmp(h->sig, "EFI PART", 8) != 0) return -2;
    return 0;
}

static int dump_table(int fd, const char *tag, struct gpt_header *h, uint8_t *raw) {
    uint32_t saved = h->hcrc;
    uint8_t tmpsec[SEC];
    memcpy(tmpsec, raw, SEC);
    struct gpt_header *th = (struct gpt_header *)tmpsec;
    th->hcrc = 0;
    uint32_t calc = crc32_ieee(tmpsec, h->hsize);
    printf("[%s] hdr my_lba=%llu alt_lba=%llu entries_lba=%llu num=%u esz=%u hcrc=%08x (%s) arr_crc=%08x\n",
           tag, (unsigned long long)h->my_lba, (unsigned long long)h->alt_lba,
           (unsigned long long)h->entries_lba, h->num_entries, h->entry_size,
           saved, calc == saved ? "OK" : "BAD", h->arr_crc);

    size_t bytes = (size_t)h->num_entries * h->entry_size;
    size_t alloc = (bytes + SEC - 1) & ~(size_t)(SEC - 1);
    uint8_t *ents = calloc(1, alloc);
    if (!ents) return -1;
    if (pread(fd, ents, alloc, (off_t)(h->entries_lba * SEC)) != (ssize_t)alloc) {
        printf("[%s] read entries failed: %s\n", tag, strerror(errno));
        free(ents);
        return -1;
    }
    printf("[%s] arr_crc=%s (%08x)\n", tag,
           crc32_ieee(ents, bytes) == h->arr_crc ? "OK" : "BAD",
           crc32_ieee(ents, bytes));
    struct gpt_entry *e = (struct gpt_entry *)ents;
    for (uint32_t i = 0; i < h->num_entries; i++) {
        uint8_t *te = e[i].type_guid;
        int nz = 0;
        for (int k = 0; k < 16; k++) if (te[k]) nz = 1;
        if (!nz) continue;
        char name[37], tguid[37], uguid[37];
        int n = 0;
        for (int k = 0; k < 36 && e[i].name[k]; k++) {
            name[n++] = (char)(e[i].name[k] & 0xFF);
            if (n >= 36) break;
        }
        name[n] = 0;
        guid_str(te, tguid);
        guid_str(e[i].unique_guid, uguid);
        uint64_t a = e[i].attrs;
        unsigned b6 = (unsigned)((a >> 48) & 0xFF);
        printf("%s %2u %-18s attr=%016llx b6=%02x act=%u ok=%u unb=%u type=%s uniq=%s lba=%llu-%llu\n",
               tag, i, name, (unsigned long long)a, b6,
               (b6 & 0x04) ? 1 : 0, (b6 & 0x40) ? 1 : 0, (b6 & 0x80) ? 1 : 0,
               tguid, uguid,
               (unsigned long long)e[i].start_lba, (unsigned long long)e[i].end_lba);
    }
    free(ents);
    return 0;
}

int main(void) {
    int fd = open_sde();
    if (fd < 0) {
        printf("open sde failed: %s\n", strerror(errno));
        return 1;
    }
    uint8_t raw[SEC];
    struct gpt_header h;
    int r = read_hdr(fd, 1, &h, raw);
    if (r != 0) {
        printf("primary hdr read failed: %d\n", r);
        close(fd);
        return 1;
    }
    printf("=== PRIMARY GPT (sector 4096) ===\n");
    dump_table(fd, "P", &h, raw);

    /* Backup header at alt_lba (read from primary header) */
    struct gpt_header bh;
    uint8_t braw[SEC];
    if (h.alt_lba && read_hdr(fd, h.alt_lba, &bh, braw) == 0) {
        printf("=== BACKUP GPT (lba %llu) ===\n", (unsigned long long)h.alt_lba);
        dump_table(fd, "B", &bh, braw);
    } else {
        printf("backup GPT header not found at lba %llu\n", (unsigned long long)h.alt_lba);
    }
    close(fd);
    return 0;
}
