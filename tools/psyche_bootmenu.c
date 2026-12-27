/*
 * psyche_bootmenu.c - Lightweight static DRM/KMS Dual-Boot Selector for Xiaomi 12X (psyche)
 *
 * Features:
 *   - Zero external library dependencies (raw Linux DRM/KMS dumb-buffer ioctls, double-buffered for CMD-mode DSI)
 *   - Hardware key navigation via /dev/input/event* (Vol+ / Vol- / Power)
 *   - 5-second auto-boot countdown to HarmonyOS NEXT (cancelled on any key press)
 *   - Safe Qualcomm ABL GPT active-slot switcher on UFS LUN4 (/dev/sde, 4096-byte sectors)
 *     with full CRC32 verification before any write, updating both Primary and Backup GPT
 *   - CLI diagnostic modes:
 *       --show-slots    Read-only GPT verification & slot attribute display
 *       --set-slot a|b  Switch active UFS slot without rebooting
 *       --test-ui       Run UI loop without rebooting on selection (prints choice)
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* ---- Linux reboot syscall constants ---- */
#ifndef LINUX_REBOOT_MAGIC1
#define LINUX_REBOOT_MAGIC1 0xfee1dead
#define LINUX_REBOOT_MAGIC2 0x28121969
#define LINUX_REBOOT_CMD_RESTART2 0xA1B2C3D4
#endif

/* ---- Linux Input UAPI ---- */
struct input_event_uapi {
    struct timeval time;
    uint16_t type;
    uint16_t code;
    int32_t value;
};
#define EV_KEY         0x01
#define KEY_VOLUMEDOWN 114
#define KEY_VOLUMEUP   115
#define KEY_POWER      116

/* ---- Linux DRM/KMS UAPI (4.19 ARM64 ABI) ---- */
#define DRM_IOCTL_BASE 'd'
#define DRM_IO(nr)           _IO(DRM_IOCTL_BASE, nr)
#define DRM_IOWR(nr, type)   _IOWR(DRM_IOCTL_BASE, nr, type)

struct drm_mode_card_res {
    uint64_t fb_id_ptr;
    uint64_t crtc_id_ptr;
    uint64_t connector_id_ptr;
    uint64_t encoder_id_ptr;
    uint32_t count_fbs;
    uint32_t count_crtcs;
    uint32_t count_connectors;
    uint32_t count_encoders;
    uint32_t min_width, max_width;
    uint32_t min_height, max_height;
};

struct drm_mode_modeinfo {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh;
    uint32_t flags;
    uint32_t type;
    char name[32];
};

struct drm_mode_crtc {
    uint64_t set_connectors_ptr;
    uint32_t count_connectors;
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t x, y;
    uint32_t gamma_size;
    uint32_t mode_valid;
    struct drm_mode_modeinfo mode;
};

struct drm_mode_get_encoder {
    uint32_t encoder_id;
    uint32_t encoder_type;
    uint32_t crtc_id;
    uint32_t possible_crtcs;
    uint32_t possible_clones;
};

struct drm_mode_get_connector {
    uint64_t encoders_ptr;
    uint64_t modes_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint32_t count_modes;
    uint32_t count_props;
    uint32_t count_encoders;
    uint32_t encoder_id;
    uint32_t connector_id;
    uint32_t connector_type;
    uint32_t connector_type_id;
    uint32_t connection;
    uint32_t mm_width, mm_height;
    uint32_t subpixel;
    uint32_t pad;
};

struct drm_mode_fb_cmd {
    uint32_t fb_id;
    uint32_t width, height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t depth;
    uint32_t handle;
};

struct drm_clip_rect {
    uint16_t x1, y1, x2, y2;
};

struct drm_mode_fb_dirty_cmd {
    uint32_t fb_id;
    uint32_t flags;
    uint32_t color;
    uint32_t num_clips;
    uint64_t clips_ptr;
};

struct drm_mode_create_dumb {
    uint32_t height;
    uint32_t width;
    uint32_t bpp;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};

struct drm_mode_map_dumb {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

struct drm_mode_destroy_dumb {
    uint32_t handle;
};

#define DRM_MODE_CONNECTED 1
#define DRM_IOCTL_DROP_MASTER        DRM_IO(0x1f)
#define DRM_IOCTL_MODE_GETRESOURCES  DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_SETCRTC       DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETENCODER    DRM_IOWR(0xA6, struct drm_mode_get_encoder)
#define DRM_IOCTL_MODE_GETCONNECTOR  DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_ADDFB         DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_RMFB          DRM_IOWR(0xAF, unsigned int)
#define DRM_IOCTL_MODE_DIRTYFB       DRM_IOWR(0xB1, struct drm_mode_fb_dirty_cmd)
#define DRM_IOCTL_MODE_CREATE_DUMB   DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB      DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB  DRM_IOWR(0xB4, struct drm_mode_destroy_dumb)

/* ---- Compact 8x8 ASCII Bitmap Font (0x20..0x7E) ---- */
static const uint8_t font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x18,0x18,0x18,0x18,0x18,0x00,0x18,0x00}, /* '!' */
    {0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x36,0x7F,0x36,0x36,0x7F,0x36,0x00,0x00}, /* '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* '$' */
    {0x62,0x64,0x08,0x10,0x26,0x46,0x00,0x00}, /* '%' */
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* '&' */
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* ''' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
    {0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x00}, /* '/' */
    {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, /* '0' */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* '1' */
    {0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}, /* '2' */
    {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, /* '3' */
    {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}, /* '4' */
    {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, /* '5' */
    {0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}, /* '6' */
    {0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}, /* '7' */
    {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, /* '8' */
    {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, /* '9' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00}, /* ':' */
    {0x00,0x18,0x18,0x00,0x18,0x18,0x30,0x00}, /* ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* '<' */
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* '=' */
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, /* '>' */
    {0x3C,0x66,0x06,0x1C,0x18,0x00,0x18,0x00}, /* '?' */
    {0x3C,0x66,0x6E,0x6E,0x60,0x62,0x3C,0x00}, /* '@' */
    {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}, /* 'A' */
    {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, /* 'B' */
    {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, /* 'C' */
    {0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, /* 'D' */
    {0x7E,0x60,0x60,0x7C,0x60,0x60,0x7E,0x00}, /* 'E' */
    {0x7E,0x60,0x60,0x7C,0x60,0x60,0x60,0x00}, /* 'F' */
    {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, /* 'G' */
    {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'I' */
    {0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, /* 'J' */
    {0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, /* 'K' */
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, /* 'L' */
    {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}, /* 'M' */
    {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, /* 'N' */
    {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'O' */
    {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, /* 'P' */
    {0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}, /* 'Q' */
    {0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, /* 'R' */
    {0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, /* 'S' */
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 'T' */
    {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'U' */
    {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'V' */
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}, /* 'W' */
    {0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, /* 'X' */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, /* 'Y' */
    {0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, /* 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* '[' */
    {0x80,0x40,0x20,0x10,0x08,0x04,0x02,0x00}, /* '\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ']' */
    {0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}, /* '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}, /* 'a' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}, /* 'b' */
    {0x00,0x00,0x3C,0x60,0x60,0x60,0x3C,0x00}, /* 'c' */
    {0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}, /* 'd' */
    {0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}, /* 'e' */
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, /* 'f' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}, /* 'g' */
    {0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 'i' */
    {0x0C,0x00,0x1C,0x0C,0x0C,0x0C,0x6C,0x38}, /* 'j' */
    {0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}, /* 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'l' */
    {0x00,0x00,0x76,0x7F,0x6B,0x6B,0x63,0x00}, /* 'm' */
    {0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}, /* 'n' */
    {0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}, /* 'o' */
    {0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}, /* 'p' */
    {0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}, /* 'q' */
    {0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}, /* 'r' */
    {0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}, /* 's' */
    {0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}, /* 't' */
    {0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}, /* 'u' */
    {0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'v' */
    {0x00,0x00,0x63,0x6B,0x6B,0x7F,0x36,0x00}, /* 'w' */
    {0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}, /* 'x' */
    {0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}, /* 'y' */
    {0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}, /* 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* '{' */
    {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* '}' */
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}  /* '~' */
};

/* ---- IEEE 802.3 CRC32 for GPT ---- */
static uint32_t crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (-(crc & 1u)));
        }
    }
    return ~crc;
}

/* ---- GPT Structures (UFS LUN4 /dev/sde, 4096-byte sectors) ---- */
#define GPT_SECTOR_SIZE 4096

struct __attribute__((packed)) gpt_header {
    char     signature[8];
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_crc32;
    uint32_t reserved1;
    uint64_t my_lba;
    uint64_t alternate_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t  disk_guid[16];
    uint64_t partition_entry_lba;
    uint32_t num_partition_entries;
    uint32_t sizeof_partition_entry;
    uint32_t partition_entry_array_crc32;
};

struct __attribute__((packed)) gpt_entry {
    uint8_t  type_guid[16];
    uint8_t  unique_guid[16];
    uint64_t starting_lba;
    uint64_t ending_lba;
    uint64_t attributes;
    uint16_t name[36];
};

static int utf16_eq_ascii(const uint16_t *u16, const char *ascii) {
    for (int i = 0; i < 36; i++) {
        uint16_t c = u16[i];
        uint8_t a = (uint8_t)ascii[i];
        if (c != a) return 0;
        if (a == 0) return 1;
    }
    return 0;
}

static int open_sde(int flags, int *created_tmp) {
    *created_tmp = 0;
    const char *cands[] = { "/dev/sde", "/dev/block/sde", NULL };
    for (int i = 0; cands[i]; i++) {
        int fd = open(cands[i], flags);
        if (fd >= 0) return fd;
    }
    const char *tmp = "/tmp/.psyche_sde_gpt";
    unlink(tmp);
    if (mknod(tmp, S_IFBLK | 0600, makedev(8, 64)) == 0) {
        int fd = open(tmp, flags);
        if (fd >= 0) {
            *created_tmp = 1;
            return fd;
        }
        unlink(tmp);
    }
    return -1;
}

/* ---- Qualcomm A/B slot metadata (GPT) handling ----
 *
 * Facts verified on Xiaomi 12X (psyche), UFS LUN4 = /dev/sde (4096-byte sectors):
 *  - The active slot is recorded TWICE and both copies must agree, otherwise
 *    ABL refuses to boot with "Failed to load/authenticate boot image: Device Error":
 *      1) GPT partition attribute bits 48..55 of every slotted partition:
 *           bits 0..1 : priority
 *           bit  2    : active (bit 50)     -> 0x04 in byte6
 *           bits 3..5 : boot tries
 *           bit  6    : boot successful     -> 0x40
 *           bit  7    : unbootable          -> 0x80
 *      2) GPT partition TYPE GUIDs: every partition of the active slot carries its
 *         real GUID, every partition of the inactive slot carries the generic
 *         "inactive slot" GUID 77036CD4-03D5-42BB-8ED1-37E5A88BAA34.
 *  - Switching slots therefore requires swapping the type GUIDs of EVERY _a/_b
 *    pair and updating the attribute byte of EVERY slotted partition, exactly like
 *    ABL's own fastboot set_active. Only touching boot_a/boot_b attributes (the
 *    old bug) desynchronises attrs from type GUIDs and bricks boot for BOTH slots.
 */

/* 77036CD4-03D5-42BB-8ED1-37E5A88BAA34 in on-disk mixed-endian byte order */
static const uint8_t SLOT_INACTIVE_GUID[16] = {
    0xd4, 0x6c, 0x03, 0x77, 0xd5, 0x03, 0xbb, 0x42,
    0x8e, 0xd1, 0x37, 0xe5, 0xa8, 0x8b, 0xaa, 0x34
};

#define ATTR_BYTE_SHIFT 48
#define ATTR_ACTIVE_BIT 0x04ULL      /* bit 50 inside byte6 */

static void entry_name_ascii(const struct gpt_entry *e, char *out, size_t cap) {
    size_t n = 0;
    for (int k = 0; k < 36 && n + 1 < cap; k++) {
        uint16_t c = e->name[k];
        if (c == 0) break;
        out[n++] = (char)(c & 0xFF);
    }
    out[n] = 0;
}

static int open_dev_gpt(const char *path, int *created_tmp) {
    *created_tmp = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) return fd;
    return -1;
}

static uint8_t attr_byte6(const struct gpt_entry *e) {
    return (uint8_t)((e->attributes >> ATTR_BYTE_SHIFT) & 0xFF);
}
static void set_attr_byte6(struct gpt_entry *e, uint8_t b) {
    e->attributes = (e->attributes & ~(0xFFULL << ATTR_BYTE_SHIFT)) | ((uint64_t)b << ATTR_BYTE_SHIFT);
}

static int read_gpt_pair(int fd, const char *devlabel, uint8_t **out_pri, uint8_t **out_bak,
                         struct gpt_header *ph, struct gpt_header *bh, size_t *out_alloc,
                         char *errbuf, size_t errlen) {
    uint8_t sec[GPT_SECTOR_SIZE];
    if (pread(fd, sec, GPT_SECTOR_SIZE, GPT_SECTOR_SIZE) != GPT_SECTOR_SIZE) {
        snprintf(errbuf, errlen, "%s: read primary GPT failed", devlabel);
        return -1;
    }
    memcpy(ph, sec, sizeof(*ph));
    if (memcmp(ph->signature, "EFI PART", 8) != 0 || ph->header_size < 92 || ph->header_size > GPT_SECTOR_SIZE) {
        snprintf(errbuf, errlen, "%s: invalid GPT header", devlabel);
        return -1;
    }
    uint32_t saved = ph->header_crc32;
    ph->header_crc32 = 0;
    uint32_t calc = crc32_ieee(sec, ph->header_size);
    ph->header_crc32 = saved;
    if (calc != saved) {
        snprintf(errbuf, errlen, "%s: primary GPT header CRC mismatch (%08x != %08x)", devlabel, calc, saved);
        return -1;
    }

    size_t entries_bytes = (size_t)ph->num_partition_entries * (size_t)ph->sizeof_partition_entry;
    if (entries_bytes == 0 || entries_bytes > 256 * 1024 || ph->sizeof_partition_entry != 128) {
        snprintf(errbuf, errlen, "%s: unexpected GPT entries size=%zu", devlabel, entries_bytes);
        return -1;
    }
    size_t alloc = (entries_bytes + GPT_SECTOR_SIZE - 1) & ~(size_t)(GPT_SECTOR_SIZE - 1);
    uint8_t *pri = calloc(1, alloc);
    uint8_t *bak = calloc(1, alloc);
    if (!pri || !bak) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "oom");
        return -1;
    }
    off_t pri_off = (off_t)(ph->partition_entry_lba * GPT_SECTOR_SIZE);
    if (pread(fd, pri, alloc, pri_off) != (ssize_t)alloc) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: read primary GPT entries failed", devlabel);
        return -1;
    }
    if (crc32_ieee(pri, entries_bytes) != ph->partition_entry_array_crc32) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: primary GPT entries CRC mismatch", devlabel);
        return -1;
    }

    /* Backup GPT must exist and be valid; refuse to write if not */
    uint8_t bsec[GPT_SECTOR_SIZE];
    if (pread(fd, bsec, GPT_SECTOR_SIZE, (off_t)(ph->alternate_lba * GPT_SECTOR_SIZE)) != GPT_SECTOR_SIZE) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: read backup GPT header failed", devlabel);
        return -1;
    }
    memcpy(bh, bsec, sizeof(*bh));
    if (memcmp(bh->signature, "EFI PART", 8) != 0 || bh->header_size < 92 || bh->header_size > GPT_SECTOR_SIZE) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: invalid backup GPT header", devlabel);
        return -1;
    }
    saved = bh->header_crc32;
    bh->header_crc32 = 0;
    calc = crc32_ieee(bsec, bh->header_size);
    bh->header_crc32 = saved;
    if (calc != saved) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: backup GPT header CRC mismatch", devlabel);
        return -1;
    }
    if (pread(fd, bak, alloc, (off_t)(bh->partition_entry_lba * GPT_SECTOR_SIZE)) != (ssize_t)alloc) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: read backup GPT entries failed", devlabel);
        return -1;
    }
    if (crc32_ieee(bak, entries_bytes) != bh->partition_entry_array_crc32) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: backup GPT entries CRC mismatch", devlabel);
        return -1;
    }
    if (memcmp(pri, bak, entries_bytes) != 0) {
        free(pri); free(bak);
        snprintf(errbuf, errlen, "%s: primary/backup GPT entries differ - run fsck before switching slots", devlabel);
        return -1;
    }
    *out_pri = pri;
    *out_bak = bak;
    *out_alloc = alloc;
    return 0;
}

/* Core slot switch on one GPT device. Returns 0 on success. */
static int gpt_switch_on_dev(int fd, const char *devlabel, char target_slot, int dry_run,
                             int verbose, char *errbuf, size_t errlen) {
    struct gpt_header ph, bh;
    uint8_t *pri = NULL, *bak = NULL;
    size_t alloc = 0;
    if (read_gpt_pair(fd, devlabel, &pri, &bak, &ph, &bh, &alloc, errbuf, errlen) != 0) return -1;

    struct gpt_entry *ents = (struct gpt_entry *)pri;
    struct gpt_entry *ents_bak = (struct gpt_entry *)bak;
    uint32_t n = ph.num_partition_entries;
    size_t entries_bytes = (size_t)n * ph.sizeof_partition_entry;

    /* Build _a/_b pairs */
    int pair_a[64], pair_b[64], npairs = 0;
    int boot_a_idx = -1, boot_b_idx = -1;
    char names[64][40];
    for (uint32_t i = 0; i < n; i++) {
        entry_name_ascii(&ents[i], names[i], sizeof(names[i]));
        if (strcmp(names[i], "boot_a") == 0) boot_a_idx = (int)i;
        if (strcmp(names[i], "boot_b") == 0) boot_b_idx = (int)i;
    }
    if (boot_a_idx < 0 || boot_b_idx < 0) {
        snprintf(errbuf, errlen, "%s: boot_a/boot_b not found in GPT", devlabel);
        goto fail;
    }
    for (uint32_t i = 0; i < n; i++) {
        size_t len = strlen(names[i]);
        if (len < 3 || names[i][len - 2] != '_' || names[i][len - 1] != 'a') continue;
        char want[44];
        if (len - 2 + 3 >= sizeof(want)) continue;
        memcpy(want, names[i], len - 2);
        want[len - 2] = '_'; want[len - 1] = 'b'; want[len] = 0;
        for (uint32_t j = 0; j < n; j++) {
            if (strcmp(names[j], want) == 0) {
                if (npairs < 64) { pair_a[npairs] = (int)i; pair_b[npairs] = (int)j; npairs++; }
                break;
            }
        }
    }
    if (npairs == 0) {
        snprintf(errbuf, errlen, "%s: no _a/_b partition pairs found", devlabel);
        goto fail;
    }

    /* Current active slot from boot_a/boot_b active bit */
    uint8_t ba = attr_byte6(&ents[boot_a_idx]);
    uint8_t bb = attr_byte6(&ents[boot_b_idx]);
    int act_a = (ba & ATTR_ACTIVE_BIT) ? 1 : 0;
    int act_b = (bb & ATTR_ACTIVE_BIT) ? 1 : 0;
    char cur_slot = 0;
    if (act_a && !act_b) cur_slot = 'a';
    else if (act_b && !act_a) cur_slot = 'b';
    else if (!act_a && !act_b) cur_slot = 'a'; /* fresh factory GPT: bootloader defaults to slot A */
    if (!cur_slot) {
        snprintf(errbuf, errlen,
                 "%s: slot metadata inconsistent (both boot_a and boot_b marked active: 0x%02x/0x%02x); refusing to write",
                 devlabel, ba, bb);
        goto fail;
    }

    /* Validate GUID <-> attribute consistency on every pair before touching anything */
    int bad = 0;
    for (int k = 0; k < npairs; k++) {
        int ia = pair_a[k], ib = pair_b[k];
        int cur_i = (cur_slot == 'a') ? ia : ib;
        int oth_i = (cur_slot == 'a') ? ib : ia;
        int oth_is_inactive = memcmp(ents[oth_i].type_guid, SLOT_INACTIVE_GUID, 16) == 0;
        int cur_is_inactive = memcmp(ents[cur_i].type_guid, SLOT_INACTIVE_GUID, 16) == 0;
        if (!oth_is_inactive || cur_is_inactive) {
            bad++;
            if (errbuf[0] == 0) {
                snprintf(errbuf, errlen,
                         "%s: TYPE GUID/attr mismatch on %s pair (active slot=%c but GUIDs disagree)",
                         devlabel, names[ia], cur_slot);
            }
        }
    }
    if (bad) goto fail;

    if (dry_run) {
        printf("%s GPT OK: %s, %d A/B pairs, current active slot = %c, inactive GUID invariant OK\n",
               devlabel, devlabel, npairs, cur_slot);
        for (int k = 0; k < npairs; k++) {
            int ia = pair_a[k], ib = pair_b[k];
            char base[40];
            size_t l = strlen(names[ia]);
            memcpy(base, names[ia], l - 2); base[l - 2] = 0;
            if (verbose || strcmp(base, "boot") == 0) {
                printf("  %-18s a[%2d] attr6=0x%02x %s | b[%2d] attr6=0x%02x %s\n",
                       base, ia, attr_byte6(&ents[ia]),
                       memcmp(ents[ia].type_guid, SLOT_INACTIVE_GUID, 16) == 0 ? "GUID=inactive" : "GUID=real   ",
                       ib, attr_byte6(&ents[ib]),
                       memcmp(ents[ib].type_guid, SLOT_INACTIVE_GUID, 16) == 0 ? "GUID=inactive" : "GUID=real   ");
            }
        }
        free(pri); free(bak);
        return 0;
    }

    int switching = (target_slot != cur_slot);
    for (int k = 0; k < npairs; k++) {
        int ia = pair_a[k], ib = pair_b[k];
        int tgt_i = (target_slot == 'a') ? ia : ib;
        int oth_i = (target_slot == 'a') ? ib : ia;
        if (switching) {
            uint8_t tmp[16];
            memcpy(tmp, ents[ia].type_guid, 16);
            memcpy(ents[ia].type_guid, ents[ib].type_guid, 16);
            memcpy(ents[ib].type_guid, tmp, 16);
            memcpy(ents_bak[ia].type_guid, ents[ia].type_guid, 16);
            memcpy(ents_bak[ib].type_guid, ents[ib].type_guid, 16);
        }
        /* Mark active bit on target slot partition, clear on other */
        set_attr_byte6(&ents[tgt_i], attr_byte6(&ents[tgt_i]) | ATTR_ACTIVE_BIT);
        set_attr_byte6(&ents[oth_i], attr_byte6(&ents[oth_i]) & (uint8_t)~ATTR_ACTIVE_BIT);
        set_attr_byte6(&ents_bak[tgt_i], attr_byte6(&ents_bak[tgt_i]) | ATTR_ACTIVE_BIT);
        set_attr_byte6(&ents_bak[oth_i], attr_byte6(&ents_bak[oth_i]) & (uint8_t)~ATTR_ACTIVE_BIT);
    }
    {
        int tgt_boot = (target_slot == 'a') ? boot_a_idx : boot_b_idx;
        int oth_boot = (target_slot == 'a') ? boot_b_idx : boot_a_idx;
        /* new boot slot: priority=3, active, tries=7, not successful, bootable */
        set_attr_byte6(&ents[tgt_boot], 0x3F);
        set_attr_byte6(&ents_bak[tgt_boot], 0x3F);
        /* old boot slot: priority=2, not active (clear bits 50 & 48, set bit 49) */
        uint8_t ob = attr_byte6(&ents[oth_boot]);
        ob = (uint8_t)((ob & (uint8_t)~0x05u) | 0x02u);
        set_attr_byte6(&ents[oth_boot], ob);
        set_attr_byte6(&ents_bak[oth_boot], ob);
    }

    /* Recompute CRCs and write backup first, then primary */
    uint32_t new_arr_crc = crc32_ieee(pri, entries_bytes);
    ph.partition_entry_array_crc32 = new_arr_crc;
    bh.partition_entry_array_crc32 = new_arr_crc;
    uint8_t psec[GPT_SECTOR_SIZE], bsec[GPT_SECTOR_SIZE];
    memset(psec, 0, sizeof(psec));
    memset(bsec, 0, sizeof(bsec));
    memcpy(psec, &ph, sizeof(ph));
    memcpy(bsec, &bh, sizeof(bh));
    ((struct gpt_header *)psec)->header_crc32 = 0;
    ((struct gpt_header *)psec)->header_crc32 = crc32_ieee(psec, ph.header_size);
    ((struct gpt_header *)bsec)->header_crc32 = 0;
    ((struct gpt_header *)bsec)->header_crc32 = crc32_ieee(bsec, bh.header_size);

    off_t bak_off = (off_t)(bh.partition_entry_lba * GPT_SECTOR_SIZE);
    off_t bak_hdr_off = (off_t)(ph.alternate_lba * GPT_SECTOR_SIZE);
    off_t pri_off = (off_t)(ph.partition_entry_lba * GPT_SECTOR_SIZE);
    if (pwrite(fd, bak, alloc, bak_off) != (ssize_t)alloc ||
        pwrite(fd, bsec, GPT_SECTOR_SIZE, bak_hdr_off) != GPT_SECTOR_SIZE) {
        snprintf(errbuf, errlen, "%s: write backup GPT failed", devlabel);
        goto fail;
    }
    if (pwrite(fd, pri, alloc, pri_off) != (ssize_t)alloc ||
        pwrite(fd, psec, GPT_SECTOR_SIZE, GPT_SECTOR_SIZE) != GPT_SECTOR_SIZE) {
        snprintf(errbuf, errlen, "%s: write primary GPT failed", devlabel);
        goto fail;
    }
    fsync(fd);
    free(pri); free(bak);
    return 0;
fail:
    free(pri); free(bak);
    return -1;
}

static int gpt_slot_op(char target_slot, int dry_run, char *errbuf, size_t errlen) {
    int created_tmp = 0;
    int fd = open_sde(dry_run ? O_RDONLY : O_RDWR, &created_tmp);
    if (fd < 0) {
        snprintf(errbuf, errlen, "open sde failed: %s", strerror(errno));
        return -1;
    }
    errbuf[0] = 0;
    int rc = gpt_switch_on_dev(fd, "LUN4(sde)", target_slot, dry_run, 1, errbuf, errlen);
    close(fd);
    if (created_tmp) unlink("/tmp/.psyche_sde_gpt");
    if (rc == 0 && !dry_run) sync();
    return rc;
}

/* ---- DRM Double-Buffered Display ---- */
struct fb_buf {
    uint32_t handle;
    uint32_t fb_id;
    uint32_t pitch;
    uint64_t size;
    uint32_t *pixels;
};

struct drm_ctx {
    int fd;
    uint32_t conn_id;
    uint32_t crtc_id;
    struct drm_mode_modeinfo mode;
    uint32_t w, h;
    struct fb_buf bufs[2];
    int cur;
};

static int create_buf(int fd, uint32_t w, uint32_t h, struct fb_buf *b) {
    struct drm_mode_create_dumb creq;
    memset(&creq, 0, sizeof(creq));
    creq.width = w;
    creq.height = h;
    creq.bpp = 32;
    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) return -1;

    struct drm_mode_fb_cmd fb;
    memset(&fb, 0, sizeof(fb));
    fb.width = w;
    fb.height = h;
    fb.pitch = creq.pitch;
    fb.bpp = 32;
    fb.depth = 24;
    fb.handle = creq.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &fb) < 0) return -1;

    struct drm_mode_map_dumb mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = creq.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) return -1;

    void *map = mmap(NULL, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mreq.offset);
    if (map == MAP_FAILED) return -1;

    b->handle = creq.handle;
    b->fb_id = fb.fb_id;
    b->pitch = creq.pitch;
    b->size = creq.size;
    b->pixels = (uint32_t *)map;
    return 0;
}

static void destroy_buf(int fd, struct fb_buf *b) {
    if (b->pixels) munmap(b->pixels, b->size);
    if (b->fb_id) ioctl(fd, DRM_IOCTL_MODE_RMFB, &b->fb_id);
    if (b->handle) {
        struct drm_mode_destroy_dumb dreq = { .handle = b->handle };
        ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
    }
    memset(b, 0, sizeof(*b));
}

static int drm_init(struct drm_ctx *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (ctx->fd < 0) return -1;

    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    if (ioctl(ctx->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) goto fail;

    uint32_t conns[16] = {0}, crtcs[16] = {0}, encs[16] = {0}, fbs[16] = {0};
    if (res.count_connectors > 16) res.count_connectors = 16;
    if (res.count_crtcs > 16) res.count_crtcs = 16;
    if (res.count_encoders > 16) res.count_encoders = 16;
    if (res.count_fbs > 16) res.count_fbs = 16;
    res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
    res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
    res.encoder_id_ptr = (uint64_t)(uintptr_t)encs;
    res.fb_id_ptr = (uint64_t)(uintptr_t)fbs;
    if (ioctl(ctx->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) goto fail;

    int found = 0;
    for (uint32_t i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector conn;
        memset(&conn, 0, sizeof(conn));
        conn.connector_id = conns[i];
        if (ioctl(ctx->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) continue;
        if (conn.connection != DRM_MODE_CONNECTED || conn.count_modes == 0) continue;

        struct drm_mode_modeinfo modes[32];
        uint32_t c_encs[16];
        uint32_t props[64];
        uint64_t prop_vals[64];
        if (conn.count_modes > 32) conn.count_modes = 32;
        if (conn.count_encoders > 16) conn.count_encoders = 16;
        if (conn.count_props > 64) conn.count_props = 64;
        conn.modes_ptr = (uint64_t)(uintptr_t)modes;
        conn.encoders_ptr = (uint64_t)(uintptr_t)c_encs;
        conn.props_ptr = (uint64_t)(uintptr_t)props;
        conn.prop_values_ptr = (uint64_t)(uintptr_t)prop_vals;
        if (ioctl(ctx->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) continue;

        ctx->conn_id = conn.connector_id;
        ctx->mode = modes[0];
        ctx->w = modes[0].hdisplay;
        ctx->h = modes[0].vdisplay;

        /* Find CRTC */
        if (conn.encoder_id) {
            struct drm_mode_get_encoder enc;
            memset(&enc, 0, sizeof(enc));
            enc.encoder_id = conn.encoder_id;
            if (ioctl(ctx->fd, DRM_IOCTL_MODE_GETENCODER, &enc) == 0 && enc.crtc_id) {
                ctx->crtc_id = enc.crtc_id;
            }
        }
        if (!ctx->crtc_id && res.count_crtcs > 0) {
            ctx->crtc_id = crtcs[0];
        }
        found = 1;
        break;
    }
    if (!found || ctx->w == 0 || ctx->h == 0) goto fail;

    if (create_buf(ctx->fd, ctx->w, ctx->h, &ctx->bufs[0]) < 0) goto fail;
    if (create_buf(ctx->fd, ctx->w, ctx->h, &ctx->bufs[1]) < 0) goto fail;
    return 0;

fail:
    if (ctx->fd >= 0) {
        destroy_buf(ctx->fd, &ctx->bufs[0]);
        destroy_buf(ctx->fd, &ctx->bufs[1]);
        close(ctx->fd);
        ctx->fd = -1;
    }
    return -1;
}

static void drm_present(struct drm_ctx *ctx) {
    struct fb_buf *b = &ctx->bufs[ctx->cur];
    struct drm_mode_crtc crtc;
    memset(&crtc, 0, sizeof(crtc));
    crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&ctx->conn_id;
    crtc.count_connectors = 1;
    crtc.crtc_id = ctx->crtc_id;
    crtc.fb_id = b->fb_id;
    crtc.mode_valid = 1;
    crtc.mode = ctx->mode;
    ioctl(ctx->fd, DRM_IOCTL_MODE_SETCRTC, &crtc);

    struct drm_clip_rect clip = { 0, 0, (uint16_t)ctx->w, (uint16_t)ctx->h };
    struct drm_mode_fb_dirty_cmd dirty;
    memset(&dirty, 0, sizeof(dirty));
    dirty.fb_id = b->fb_id;
    dirty.num_clips = 1;
    dirty.clips_ptr = (uint64_t)(uintptr_t)&clip;
    ioctl(ctx->fd, DRM_IOCTL_MODE_DIRTYFB, &dirty);

    ctx->cur ^= 1;
}

static void drm_cleanup(struct drm_ctx *ctx) {
    if (ctx->fd < 0) return;
    destroy_buf(ctx->fd, &ctx->bufs[0]);
    destroy_buf(ctx->fd, &ctx->bufs[1]);
    ioctl(ctx->fd, DRM_IOCTL_DROP_MASTER, 0);
    close(ctx->fd);
    ctx->fd = -1;
}

static void set_backlight(const char *val) {
    int fd = open("/sys/class/backlight/panel0-backlight/brightness", O_WRONLY);
    if (fd >= 0) {
        (void)write(fd, val, strlen(val));
        close(fd);
    }
}

/* ---- Drawing Primitives ---- */
static void fill_rect(struct fb_buf *b, int w, int h, int x, int y, int rw, int rh, uint32_t col) {
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + rw > w ? w : x + rw;
    int y1 = y + rh > h ? h : y + rh;
    uint32_t stride = b->pitch / 4;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = b->pixels + py * stride;
        for (int px = x0; px < x1; px++) row[px] = col;
    }
}

static void draw_rect_border(struct fb_buf *b, int w, int h, int x, int y, int rw, int rh, int t, uint32_t col) {
    fill_rect(b, w, h, x, y, rw, t, col);
    fill_rect(b, w, h, x, y + rh - t, rw, t, col);
    fill_rect(b, w, h, x, y, t, rh, col);
    fill_rect(b, w, h, x + rw - t, y, t, rh, col);
}

static void draw_char(struct fb_buf *b, int w, int h, int x, int y, char c, int scale, uint32_t col) {
    if (c < 0x20 || c > 0x7E) c = '?';
    const uint8_t *glyph = font8x8[c - 0x20];
    uint32_t stride = b->pitch / 4;
    for (int gy = 0; gy < 8; gy++) {
        uint8_t bits = glyph[gy];
        for (int gx = 0; gx < 8; gx++) {
            if (bits & (0x80 >> gx)) {
                int bx = x + gx * scale;
                int by = y + gy * scale;
                for (int sy = 0; sy < scale; sy++) {
                    int py = by + sy;
                    if (py < 0 || py >= h) continue;
                    uint32_t *row = b->pixels + py * stride;
                    for (int sx = 0; sx < scale; sx++) {
                        int px = bx + sx;
                        if (px >= 0 && px < w) row[px] = col;
                    }
                }
            }
        }
    }
}

static void draw_text(struct fb_buf *b, int w, int h, int x, int y, const char *s, int scale, uint32_t col) {
    while (*s) {
        draw_char(b, w, h, x, y, *s++, scale, col);
        x += 8 * scale;
    }
}

static void draw_text_center(struct fb_buf *b, int w, int h, int y, const char *s, int scale, uint32_t col) {
    int tw = (int)strlen(s) * 8 * scale;
    draw_text(b, w, h, (w - tw) / 2, y, s, scale, col);
}

static void render_menu(struct drm_ctx *ctx, int sel, int countdown_ms, int auto_active, const char *status_msg) {
    struct fb_buf *b = &ctx->bufs[ctx->cur];
    int w = (int)ctx->w;
    int h = (int)ctx->h;

    /* Background: Deep Obsidian Slate */
    fill_rect(b, w, h, 0, 0, w, h, 0x000D1117);

    /* Top accent bar */
    fill_rect(b, w, h, 0, 0, w, 10, 0x002F81F7);

    /* Header */
    draw_text_center(b, w, h, 240, "XIAOMI 12X DUAL-BOOT", 5, 0x00F0F6FC);
    draw_text_center(b, w, h, 310, "Snapdragon 870  |  Multi-OS Bootloader", 3, 0x008B949E);
    fill_rect(b, w, h, 100, 380, w - 200, 3, 0x0021262D);

    /* Menu Cards */
    const char *titles[3] = {
        "1. HarmonyOS NEXT",
        "2. Android (Slot A)",
        "3. Fastboot Mode"
    };
    const char *subs[3] = {
        "Boot sda37 OverlayFS + Boot Animation",
        "Switch active UFS slot to A & reboot",
        "Reboot directly to Fastboot bootloader"
    };
    const uint32_t accents[3] = { 0x002F81F7, 0x003FB950, 0x00D29922 };

    int card_x = 90;
    int card_w = w - 180;
    int card_h = 220;
    int start_y = 520;
    int gap = 55;

    for (int i = 0; i < 3; i++) {
        int cy = start_y + i * (card_h + gap);
        int is_sel = (i == sel);
        uint32_t bg = is_sel ? 0x00162233 : 0x00161B22;
        uint32_t bd = is_sel ? accents[i] : 0x0030363D;
        fill_rect(b, w, h, card_x, cy, card_w, card_h, bg);
        draw_rect_border(b, w, h, card_x, cy, card_w, card_h, is_sel ? 6 : 2, bd);
        if (is_sel) {
            fill_rect(b, w, h, card_x, cy, 18, card_h, accents[i]);
        }
        draw_text(b, w, h, card_x + 56, cy + 54, titles[i], 4, is_sel ? 0x00FFFFFF : 0x00C9D1D9);
        draw_text(b, w, h, card_x + 56, cy + 128, subs[i], 2, is_sel ? 0x00A5D6FF : 0x008B949E);
    }

    /* Countdown or Status */
    int bar_y = 1480;
    if (status_msg && status_msg[0]) {
        draw_text_center(b, w, h, bar_y, status_msg, 3, 0x0058A6FF);
    } else if (auto_active) {
        char buf[64];
        int secs = (countdown_ms + 999) / 1000;
        snprintf(buf, sizeof(buf), "Auto-boot HarmonyOS NEXT in %ds...", secs);
        draw_text_center(b, w, h, bar_y, buf, 3, 0x008B949E);

        int bw = w - 240;
        int bx = 120;
        fill_rect(b, w, h, bx, bar_y + 56, bw, 14, 0x0021262D);
        int fill_w = (bw * countdown_ms) / 5000;
        if (fill_w < 0) fill_w = 0;
        if (fill_w > bw) fill_w = bw;
        fill_rect(b, w, h, bx, bar_y + 56, fill_w, 14, 0x002F81F7);
    } else {
        draw_text_center(b, w, h, bar_y, "Auto-boot paused (press Power to confirm)", 3, 0x008B949E);
    }

    /* Footer Controls */
    fill_rect(b, w, h, 100, h - 260, w - 200, 2, 0x0021262D);
    draw_text_center(b, w, h, h - 200, "Vol+ / Vol- : Move   |   Power : Confirm", 3, 0x00C9D1D9);

    drm_present(ctx);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

int main(int argc, char **argv) {
    char errbuf[128] = {0};
    int test_ui = 0;

    if (argc >= 2) {
        if (strcmp(argv[1], "--show-slots") == 0) {
            if (gpt_slot_op('a', 1, errbuf, sizeof(errbuf)) != 0) {
                fprintf(stderr, "ERROR: %s\n", errbuf);
                return 1;
            }
            return 0;
        }
        if (strcmp(argv[1], "--set-slot") == 0 && argc >= 3) {
            char s = argv[2][0];
            if (s != 'a' && s != 'b') {
                fprintf(stderr, "Usage: %s --set-slot a|b\n", argv[0]);
                return 1;
            }
            if (gpt_slot_op(s, 0, errbuf, sizeof(errbuf)) != 0) {
                fprintf(stderr, "ERROR: %s\n", errbuf);
                return 1;
            }
            printf("Active slot switched to %c OK\n", s);
            return 0;
        }
        if (strcmp(argv[1], "--test-ui") == 0) {
            test_ui = 1;
        }
    }

    struct drm_ctx drm;
    if (drm_init(&drm) != 0) {
        /* Fail-safe: if DRM is unavailable, immediately continue into HarmonyOS */
        return 0;
    }

    /* Open all available /dev/input/event* nodes */
    struct pollfd pfds[16];
    int nfds = 0;
    for (int i = 0; i < 16; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            pfds[nfds].fd = fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
    }

    int sel = 0;
    int auto_active = 1;
    long long start = now_ms();
    int chosen = -1;

    render_menu(&drm, sel, 5000, auto_active, NULL);
    set_backlight("1800");

    while (chosen < 0) {
        int rem = 5000 - (int)(now_ms() - start);
        if (auto_active && rem <= 0) {
            chosen = 0;
            break;
        }

        int rc = poll(pfds, (nfds_t)nfds, 100);
        int dirty = auto_active;
        if (rc > 0) {
            for (int i = 0; i < nfds; i++) {
                if (!(pfds[i].revents & POLLIN)) continue;
                struct input_event_uapi ev;
                while (read(pfds[i].fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                    if (ev.type == EV_KEY && ev.value == 1) {
                        if (ev.code == KEY_VOLUMEUP) {
                            auto_active = 0;
                            sel = (sel + 2) % 3;
                            dirty = 1;
                        } else if (ev.code == KEY_VOLUMEDOWN) {
                            auto_active = 0;
                            sel = (sel + 1) % 3;
                            dirty = 1;
                        } else if (ev.code == KEY_POWER) {
                            auto_active = 0;
                            chosen = sel;
                            break;
                        }
                    }
                }
                if (chosen >= 0) break;
            }
        }
        if (chosen < 0 && dirty) {
            rem = 5000 - (int)(now_ms() - start);
            if (rem < 0) rem = 0;
            render_menu(&drm, sel, rem, auto_active, NULL);
        }
    }

    if (test_ui) {
        for (int i = 0; i < nfds; i++) close(pfds[i].fd);
        drm_cleanup(&drm);
        printf("TEST_UI_CHOSEN=%d\n", chosen);
        return 0;
    }

    if (chosen == 0) {
        render_menu(&drm, 0, 0, 0, "Booting HarmonyOS NEXT...");
        usleep(250000);
        for (int i = 0; i < nfds; i++) close(pfds[i].fd);
        drm_cleanup(&drm);
        return 0;
    }

    if (chosen == 1) {
        render_menu(&drm, 1, 0, 0, "Switching active slot to A (Android)...");
        if (gpt_slot_op('a', 0, errbuf, sizeof(errbuf)) == 0) {
            render_menu(&drm, 1, 0, 0, "Slot A active! Rebooting to Android...");
            usleep(400000);
            sync();
            reboot(RB_AUTOBOOT);
            while (1) sleep(1);
        } else {
            char msg[160];
            snprintf(msg, sizeof(msg), "GPT Error: %s", errbuf);
            render_menu(&drm, 1, 0, 0, msg);
            sleep(3);
            for (int i = 0; i < nfds; i++) close(pfds[i].fd);
            drm_cleanup(&drm);
            return 0;
        }
    }

    if (chosen == 2) {
        render_menu(&drm, 2, 0, 0, "Rebooting to Fastboot...");
        usleep(300000);
        sync();
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "bootloader");
        while (1) sleep(1);
    }

    for (int i = 0; i < nfds; i++) close(pfds[i].fd);
    drm_cleanup(&drm);
    return 0;
}
