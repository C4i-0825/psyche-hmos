/* Xiaomi 12X (psyche, SM8250 + QCA6390) native QCA6390 UART BT firmware loader
 * and H4/IBS Unix socket bridge for HarmonyOS NEXT libbt_vendor.z.so.
 *
 * Implements standard Linux/BlueZ QCA Hastings (QCA6390) UART protocol:
 *  - Power cycle via /sys/class/rfkill/rfkill0/state
 *  - Open /dev/ttyHS0 (115200 8N1 CRTSCTS)
 *  - Query SoC/ROM version (EDL_PATCH_VER_REQ_CMD 0xFC00 / 0x19)
 *  - Switch UART to 3000000 bps (QCA_SET_BAUDRATE 0xFC48 / 0x11)
 *  - Stream htbtfw20.tlv & htnv20.bin (EDL_PATCH_TLV_REQ_CMD 0xFC00 / 0x1E)
 *  - Handle QCA IBS sleep/wake bytes (0xFE/0xFD/0xFC) transparently
 *  - Bridge standard HCI H4 frames over /dev/unix/socket/sheng.bt.h4 ("SBT1")
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#define HCI_COMMAND_PKT 0x01
#define HCI_ACLDATA_PKT 0x02
#define HCI_SCODATA_PKT 0x03
#define HCI_EVENT_PKT   0x04
#define HCI_ISODATA_PKT 0x05

#define HCI_IBS_SLEEP_IND 0xFE
#define HCI_IBS_WAKE_IND  0xFD
#define HCI_IBS_WAKE_ACK  0xFC

#define MAX_SIZE_PER_TLV_SEGMENT 243
#define TIOCPMGET 0x544D
#define TIOCPMPUT 0x544E
#define BT_CMD_PWR_CTRL 0xbfad

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }

static int write_file_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return (n > 0) ? 0 : -1;
}

static int ensure_ttyhs0(void)
{
    if (access("/dev/ttyHS0", F_OK) == 0) return 0;
    FILE *f = fopen("/sys/devices/platform/soc/998000.qcom,qup_uart/tty/ttyHS0/dev", "r");
    int maj = 509, min = 0;
    if (f) {
        if (fscanf(f, "%d:%d", &maj, &min) != 2) { maj = 509; min = 0; }
        fclose(f);
    }
    if (mknod("/dev/ttyHS0", S_IFCHR | 0666, makedev(maj, min)) != 0 && errno != EEXIST) {
        perror("mknod /dev/ttyHS0");
        return -1;
    }
    chmod("/dev/ttyHS0", 0666);
    return 0;
}

static int set_uart_baud(int fd, speed_t baud, int flow)
{
    struct termios ti;
    if (tcgetattr(fd, &ti) != 0) return -1;
    cfmakeraw(&ti);
    ti.c_cflag |= (CLOCAL | CREAD);
    if (flow) ti.c_cflag |= CRTSCTS;
    else ti.c_cflag &= ~CRTSCTS;
    ti.c_cflag &= ~(PARENB | CSTOPB);
    ti.c_cflag = (ti.c_cflag & ~CSIZE) | CS8;
    ti.c_cc[VMIN] = 1;
    ti.c_cc[VTIME] = 0;
    cfsetispeed(&ti, baud);
    cfsetospeed(&ti, baud);
    if (tcsetattr(fd, TCSANOW, &ti) != 0) return -1;
    return 0;
}

static int write_exact(int fd, const uint8_t *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n > 0) { buf += n; len -= (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = { fd, POLLOUT, 0 };
            if (poll(&p, 1, 2000) > 0) continue;
        }
        return -1;
    }
    return 0;
}

static int read_exact_timeout(int fd, uint8_t *buf, size_t len, int timeout_ms)
{
    while (len > 0) {
        struct pollfd p = { fd, POLLIN, 0 };
        int rc = poll(&p, 1, timeout_ms);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return -1;
        ssize_t n = read(fd, buf, len);
        if (n > 0) { buf += n; len -= (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

/* Read one HCI event packet from UART, automatically answering IBS wake bytes. */
static int read_hci_event(int fd, uint8_t *out, size_t max_len, int timeout_ms)
{
    for (;;) {
        uint8_t b = 0;
        if (read_exact_timeout(fd, &b, 1, timeout_ms) != 0) return -1;
        if (b == HCI_IBS_WAKE_IND) {
            uint8_t ack = HCI_IBS_WAKE_ACK;
            write_exact(fd, &ack, 1);
            continue;
        }
        if (b == HCI_IBS_SLEEP_IND || b == HCI_IBS_WAKE_ACK) continue;
        if (b != HCI_EVENT_PKT) {
            fprintf(stderr, "[psyche-bt] skip non-event byte 0x%02x\n", b);
            continue;
        }
        uint8_t hdr[2];
        if (read_exact_timeout(fd, hdr, 2, timeout_ms) != 0) return -1;
        size_t plen = hdr[1];
        if (3 + plen > max_len) return -1;
        out[0] = b; out[1] = hdr[0]; out[2] = hdr[1];
        if (plen > 0 && read_exact_timeout(fd, out + 3, plen, timeout_ms) != 0) return -1;
        return (int)(3 + plen);
    }
}

static int send_tlv_segment(int fd, const uint8_t *seg, uint8_t seg_len, int skip_vse, int skip_cc)
{
    uint8_t cmd[260];
    cmd[0] = HCI_COMMAND_PKT;
    cmd[1] = 0x00;
    cmd[2] = 0xFC;
    cmd[3] = (uint8_t)(seg_len + 2);
    cmd[4] = 0x1E; /* EDL_PATCH_TLV_REQ_CMD */
    cmd[5] = seg_len;
    memcpy(cmd + 6, seg, seg_len);
    if (write_exact(fd, cmd, 6 + seg_len) != 0) return -1;

    uint8_t ev[260];
    if (!skip_vse) {
        int n = read_hci_event(fd, ev, sizeof(ev), 3000);
        if (n < 4) return -1;
    }
    if (!skip_cc) {
        int n = read_hci_event(fd, ev, sizeof(ev), 3000);
        if (n < 6) return -1;
    }
    return 0;
}

static int download_tlv_file(int fd, const char *path, int is_nvm)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return -1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 8) { fclose(fp); return -1; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return -1; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return -1; }
    fclose(fp);

    if (is_nvm) {
        /* Patch NVM tags in-place (starting at offset 4 after 4-byte TLV header) */
        uint32_t tlv_len = (uint32_t)buf[1] | ((uint32_t)buf[2] << 8) | ((uint32_t)buf[3] << 16);
        if ((long)(4 + tlv_len) > sz) tlv_len = (uint32_t)(sz - 4);
        size_t off = 4;
        while (off + 12 <= 4 + tlv_len) {
            uint16_t tag_id = (uint16_t)(buf[off] | (buf[off + 1] << 8));
            uint16_t tag_len = (uint16_t)(buf[off + 2] | (buf[off + 3] << 8));
            size_t entry_len = 12 + tag_len;
            if (off + entry_len > 4 + tlv_len) break;
            if (tag_id == 2 && tag_len == 6) {
                uint8_t *mac = buf + off + 12;
                if (mac[2] == 0 && mac[3] == 0 && mac[4] == 0 && mac[5] == 0) {
                    mac[0] = 0x12; mac[1] = 0x58; mac[2] = 0x82;
                    mac[3] = 0x50; mac[4] = 0x63; mac[5] = 0x92;
                }
            }
            if (tag_id == 17 && tag_len >= 2) {
                /* Disable IBS low-power sleep (bit 7 = 0) and match host B3000000 (0x0E) */
                buf[off + 12] &= (uint8_t)~0x80;
                buf[off + 12 + 1] = 0x0E;
            }
            off += entry_len;
        }
    }

    /* Per Linux btqca.c: send ENTIRE TLV file starting from offset 0 in 243-byte segments */
    uint8_t dl_mode = (!is_nvm && sz >= 16) ? buf[14] : 0x03;
    int skip_vse = (dl_mode & 0x01) != 0;
    int skip_cc  = (dl_mode & 0x02) != 0;
    printf("[psyche-bt] Downloading %s (%ld B, dl_mode=0x%02x)...\n", path, sz, dl_mode);

    size_t off = 0;
    while (off < (size_t)sz) {
        size_t rem = (size_t)sz - off;
        uint8_t chunk = (rem > MAX_SIZE_PER_TLV_SEGMENT) ? MAX_SIZE_PER_TLV_SEGMENT : (uint8_t)rem;
        if (send_tlv_segment(fd, buf + off, chunk, skip_vse, skip_cc) != 0) {
            fprintf(stderr, "[psyche-bt] TLV segment fail at off=%zu/%ld\n", off, sz);
            free(buf);
            return -1;
        }
        off += chunk;
    }
    tcdrain(fd);
    usleep(is_nvm ? 150000 : 80000);
    tcflush(fd, TCIFLUSH);
    printf("[psyche-bt] Downloaded %s OK (%ld B)\n", path, sz);
    free(buf);
    return 0;
}

static int ensure_btpower(void)
{
    if (access("/dev/btpower", F_OK) == 0) return 0;
    FILE *f = fopen("/sys/class/bt-dev/btpower/dev", "r");
    int maj = 489, min = 0;
    if (f) {
        if (fscanf(f, "%d:%d", &maj, &min) != 2) { maj = 489; min = 0; }
        fclose(f);
    }
    if (mknod("/dev/btpower", S_IFCHR | 0666, makedev(maj, min)) != 0 && errno != EEXIST) {
        perror("mknod /dev/btpower");
        return -1;
    }
    chmod("/dev/btpower", 0666);
    return 0;
}

static int btpower_set(int on)
{
    if (ensure_btpower() != 0) return -1;
    int fd = open("/dev/btpower", O_RDWR);
    if (fd < 0) { perror("open /dev/btpower"); return -1; }
    int rc = ioctl(fd, BT_CMD_PWR_CTRL, (unsigned long)(on ? 1 : 0));
    close(fd);
    if (rc != 0) perror("ioctl BT_CMD_PWR_CTRL");
    return rc;
}

static int qca6390_power_and_init(void)
{
    if (ensure_ttyhs0() != 0) return -1;

    /* Ensure rfkill0 is off (0) so it does not double-claim BT_EN GPIO,
     * then power-cycle cleanly via /dev/btpower BT_CMD_PWR_CTRL ONLY. */
    write_file_str("/sys/class/rfkill/rfkill0/state", "0");
    btpower_set(0);
    usleep(150000);
    if (btpower_set(1) != 0) {
        fprintf(stderr, "[psyche-bt] btpower_set(1) failed\n");
        return -1;
    }
    usleep(350000);

    int fd = open("/dev/ttyHS0", O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) { perror("open /dev/ttyHS0"); return -1; }
    if (ioctl(fd, TIOCPMGET) != 0) {
        perror("ioctl TIOCPMGET");
    }
    usleep(50000);

    int mstat = 0;
    if (ioctl(fd, TIOCMGET, &mstat) == 0) {
        printf("[psyche-bt] ttyHS0 TIOCM=0x%x (CTS=%d RTS=%d DSR=%d)\n",
               mstat, !!(mstat & TIOCM_CTS), !!(mstat & TIOCM_RTS), !!(mstat & TIOCM_DSR));
    }

    if (set_uart_baud(fd, B115200, 1) != 0) {
        perror("set_uart_baud 115200");
        close(fd);
        return -1;
    }
    int rts = TIOCM_RTS;
    ioctl(fd, TIOCMBIS, &rts);
    tcflush(fd, TCIOFLUSH);
    usleep(50000);

    /* 1. Query SoC & ROM version */
    uint8_t ver_cmd[] = { HCI_COMMAND_PKT, 0x00, 0xFC, 0x01, 0x19 };
    uint8_t ev[260];
    int got_ver = 0;
    uint16_t rom_ver = 0x0200;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt == 2) {
            printf("[psyche-bt] Retrying EDL_PATCH_VER_REQ_CMD with CRTSCTS=0...\n");
            set_uart_baud(fd, B115200, 0);
        }
        tcflush(fd, TCIOFLUSH);
        if (write_exact(fd, ver_cmd, sizeof(ver_cmd)) != 0) continue;
        int n = read_hci_event(fd, ev, sizeof(ev), 1200);
        if (n > 0) {
            printf("[psyche-bt] attempt %d ev len=%d:", attempt, n);
            for (int k = 0; k < n && k < 24; k++) printf(" %02x", ev[k]);
            printf("\n");
        }
        if (n >= 12 && (ev[1] == 0xFF || ev[1] == 0x0E)) {
            /* QCA6390 responds with 0xFF (vendor event, 18 payload bytes) or 0x0E */
            int base = (ev[1] == 0xFF) ? 4 : 7;
            uint32_t prod = (uint32_t)ev[base + 3] | ((uint32_t)ev[base + 4] << 8) |
                            ((uint32_t)ev[base + 5] << 16) | ((uint32_t)ev[base + 6] << 24);
            rom_ver = (uint16_t)(ev[base + 7] | (ev[base + 8] << 8));
            printf("[psyche-bt] QCA6390 SoC detected! prod=0x%08x rom=0x%04x\n", prod, rom_ver);
            /* Drain trailing command complete if vendor event arrived first */
            if (ev[1] == 0xFF) read_hci_event(fd, ev, sizeof(ev), 200);
            got_ver = 1;
            break;
        }
        printf("[psyche-bt] attempt %d read_hci_event=%d\n", attempt, n);
        usleep(100000);
    }
    if (!got_ver) {
        fprintf(stderr, "[psyche-bt] QCA6390 did not respond to EDL_PATCH_VER_REQ_CMD\n");
        close(fd);
        return -1;
    }

    /* 2. Switch baudrate to 3 Mbps (QCA baud code 0x0E = 3000000) */
    uint8_t baud_cmd[] = { HCI_COMMAND_PKT, 0x48, 0xFC, 0x01, 0x0E };
    if (write_exact(fd, baud_cmd, sizeof(baud_cmd)) == 0) {
        tcdrain(fd);
        usleep(30000);
        set_uart_baud(fd, B3000000, 1);
        int n = read_hci_event(fd, ev, sizeof(ev), 1000);
        printf("[psyche-bt] Switched to 3000000 bps (ack len=%d)\n", n);
    }

    /* 3. Download RAM patch & NVM */
    const char *fw_path  = (rom_ver == 0x0100) ? "/compat/firmware/qca/htbtfw10.tlv" : "/compat/firmware/qca/htbtfw20.tlv";
    const char *nvm_path = (rom_ver == 0x0100) ? "/compat/firmware/qca/htnv10.bin"   : "/compat/firmware/qca/htnv20.bin";
    if (download_tlv_file(fd, fw_path, 0) != 0 || download_tlv_file(fd, nvm_path, 1) != 0) {
        close(fd);
        return -1;
    }

    /* 4. Send HCI_Reset and confirm operational firmware */
    usleep(100000);
    tcflush(fd, TCIOFLUSH);
    uint8_t reset_cmd[] = { HCI_COMMAND_PKT, 0x03, 0x0C, 0x00 };
    if (write_exact(fd, reset_cmd, sizeof(reset_cmd)) != 0) { close(fd); return -1; }
    int n = read_hci_event(fd, ev, sizeof(ev), 3000);
    if (n < 7 || ev[1] != 0x0E || ev[6] != 0x00) {
        fprintf(stderr, "[psyche-bt] HCI_Reset failed (n=%d ev1=0x%02x st=0x%02x)\n",
                n, n > 1 ? ev[1] : 0, n > 6 ? ev[6] : 0xFF);
        close(fd);
        return -1;
    }
    printf("[psyche-bt] HCI_Reset OK! QCA6390 operational firmware is LIVE.\n");

    /* Read BD_ADDR for verification */
    uint8_t bd_cmd[] = { HCI_COMMAND_PKT, 0x09, 0x10, 0x00 };
    if (write_exact(fd, bd_cmd, sizeof(bd_cmd)) == 0) {
        int m = read_hci_event(fd, ev, sizeof(ev), 1500);
        if (m >= 13 && ev[1] == 0x0E && ev[6] == 0x00) {
            printf("[psyche-bt] BD_ADDR=%02X:%02X:%02X:%02X:%02X:%02X\n",
                   ev[12], ev[11], ev[10], ev[9], ev[8], ev[7]);
        }
    }
    return fd;
}

static void qca6390_power_off(int uart_fd)
{
    if (uart_fd >= 0) {
        ioctl(uart_fd, TIOCPMPUT);
        close(uart_fd);
    }
    btpower_set(0);
}

struct bridge_ctx {
    int uart_fd;
    int sock_fd;
    volatile int dead;
};

static int read_h4_packet(int fd, uint8_t *pkt, size_t max_len, int is_uart)
{
    uint8_t type = 0;
    for (;;) {
        if (g_stop) return -1;
        ssize_t r = read(fd, &type, 1);
        if (r == 0) return -1;
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                /* /dev/ttyHS0 is opened O_NONBLOCK: idle UART reads return EAGAIN.
                 * Wait for the next byte instead of treating it as a disconnect. */
                struct pollfd pfd = { fd, POLLIN, 0 };
                int pr = poll(&pfd, 1, 1000);
                if (pr < 0 && errno != EINTR) return -1;
                continue;
            }
            return -1;
        }
        if (is_uart) {
            if (type == HCI_IBS_WAKE_IND) {
                uint8_t ack = HCI_IBS_WAKE_ACK;
                write_exact(fd, &ack, 1);
                continue;
            }
            if (type == HCI_IBS_SLEEP_IND || type == HCI_IBS_WAKE_ACK) continue;
        }
        break;
    }
    size_t hlen = 0;
    if (type == HCI_COMMAND_PKT) hlen = 3;
    else if (type == HCI_ACLDATA_PKT) hlen = 4;
    else if (type == HCI_SCODATA_PKT) hlen = 3;
    else if (type == HCI_EVENT_PKT) hlen = 2;
    else if (type == HCI_ISODATA_PKT) hlen = 4;
    else return -1;

    pkt[0] = type;
    if (read_exact_timeout(fd, pkt + 1, hlen, 5000) != 0) return -1;
    size_t plen = 0;
    if (type == HCI_COMMAND_PKT || type == HCI_SCODATA_PKT) plen = pkt[3];
    else if (type == HCI_EVENT_PKT) plen = pkt[2];
    else if (type == HCI_ACLDATA_PKT) plen = (size_t)pkt[3] | ((size_t)pkt[4] << 8);
    else if (type == HCI_ISODATA_PKT) plen = ((size_t)pkt[3] | ((size_t)pkt[4] << 8)) & 0x3FFF;
    if (1 + hlen + plen > max_len) return -1;
    if (plen > 0 && read_exact_timeout(fd, pkt + 1 + hlen, plen, 5000) != 0) return -1;
    return (int)(1 + hlen + plen);
}

static void *uart_to_sock_thread(void *arg)
{
    struct bridge_ctx *ctx = (struct bridge_ctx *)arg;
    uint8_t *buf = (uint8_t *)malloc(66000);
    if (!buf) { ctx->dead = 1; return NULL; }
    while (!ctx->dead && !g_stop) {
        int n = read_h4_packet(ctx->uart_fd, buf, 66000, 1);
        if (n <= 0) break;
        if (write_exact(ctx->sock_fd, buf, (size_t)n) != 0) break;
    }
    ctx->dead = 1;
    shutdown(ctx->sock_fd, SHUT_RDWR);
    free(buf);
    return NULL;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    if (argc == 2 && strcmp(argv[1], "--probe") == 0) {
        alarm(15);
        int fd = qca6390_power_and_init();
        if (fd < 0) return 1;
        qca6390_power_off(fd);
        puts("QCA6390_PROBE_OK");
        return 0;
    }

    mkdir("/dev/unix", 0755);
    mkdir("/dev/unix/socket", 0755);
    const char *sock_path = "/dev/unix/socket/sheng.bt.h4";
    unlink(sock_path);

    int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (srv < 0) { perror("socket"); return 2; }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) { perror("bind"); return 3; }
    chmod(sock_path, 0666);
    if (listen(srv, 2) != 0) { perror("listen"); return 4; }
    printf("[psyche-bt] Listening on %s (QCA6390 off until client connects)\n", sock_path);

    uint8_t *buf = (uint8_t *)malloc(66000);
    while (!g_stop) {
        int cli = accept4(srv, NULL, NULL, SOCK_CLOEXEC);
        if (cli < 0) { if (errno == EINTR) continue; break; }
        printf("[psyche-bt] Client connected, initializing QCA6390...\n");
        int ufd = qca6390_power_and_init();
        if (ufd < 0) {
            write_exact(cli, (const uint8_t *)"SBE1", 4);
            close(cli);
            continue;
        }
        if (write_exact(cli, (const uint8_t *)"SBT1", 4) != 0) {
            qca6390_power_off(ufd);
            close(cli);
            continue;
        }
        struct bridge_ctx ctx = { ufd, cli, 0 };
        pthread_t th;
        pthread_create(&th, NULL, uart_to_sock_thread, &ctx);
        while (!ctx.dead && !g_stop) {
            int n = read_h4_packet(cli, buf, 66000, 0);
            if (n <= 0) break;
            if (write_exact(ufd, buf, (size_t)n) != 0) break;
        }
        ctx.dead = 1;
        shutdown(cli, SHUT_RDWR);
        close(cli);
        qca6390_power_off(ufd);
        pthread_join(th, NULL);
        printf("[psyche-bt] Session closed, QCA6390 powered off.\n");
    }
    free(buf);
    close(srv);
    unlink(sock_path);
    return 0;
}
