/* Wi-Fi network location helper: scan via wpa_supplicant ctrl socket, query BeaconDB
 * (Mozilla Location Service compatible API) over HTTPS through /system/bin/openssl.
 * Usage: psyche_wifi_loc [socket_path] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>

#define MAX_APS 40
#define CTRL_PATH "/data/service/el1/public/wifi/sockets/wpa/wlan0"
#define GEO_HOST "api.beacondb.net"

typedef struct { char mac[20]; int rssi; int freq; } ap_t;

static int wpa_cmd(int fd, const struct sockaddr_un *srv, const char *cmd, char *out, size_t outsz) {
    if (sendto(fd, cmd, strlen(cmd), 0, (const struct sockaddr *)srv, sizeof(*srv)) < 0) return -1;
    ssize_t n = recv(fd, out, outsz - 1, 0);
    if (n < 0) return -1;
    out[n] = '\0';
    return (int)n;
}

static int wifi_scan(ap_t *aps, int max) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un local, srv;
    memset(&local, 0, sizeof(local));
    local.sun_family = AF_UNIX;
    snprintf(local.sun_path, sizeof(local.sun_path), "/data/local/tmp/wpa_geo_%d", (int)getpid());
    unlink(local.sun_path);
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) { close(fd); return -1; }
    memset(&srv, 0, sizeof(srv));
    srv.sun_family = AF_UNIX;
    snprintf(srv.sun_path, sizeof(srv.sun_path), "%s", CTRL_PATH);
    struct timeval tv = { 8, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char buf[16384];
    if (wpa_cmd(fd, &srv, "SCAN", buf, sizeof(buf)) < 0) goto fail;
    if (strncmp(buf, "OK", 2) != 0 && strncmp(buf, "FAIL-BUSY", 9) != 0) {
        /* maybe scan already in progress; still try results */
    }
    sleep(4);
    if (wpa_cmd(fd, &srv, "SCAN_RESULTS", buf, sizeof(buf)) < 0) goto fail;

    int n = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "bssid", 5) == 0) continue;
        char mac[20] = {0};
        int freq = 0, sig = 0;
        if (sscanf(line, "%17s\t%d\t%d", mac, &freq, &sig) != 3) continue;
        if (strlen(mac) != 17) continue;
        strncpy(aps[n].mac, mac, sizeof(aps[n].mac) - 1);
        aps[n].mac[17] = 0;
        aps[n].freq = freq;
        aps[n].rssi = sig;
        n++;
    }
    unlink(local.sun_path);
    close(fd);
    return n;
fail:
    unlink(local.sun_path);
    close(fd);
    return -1;
}

static int https_post(const char *host, const char *path, const char *json, char *resp, size_t respsz) {
    int pin[2], pout[2];
    if (pipe(pin) < 0 || pipe(pout) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pin[0], 0);
        dup2(pout[1], 1);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, 2); }
        close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]);
        char conn[128];
        snprintf(conn, sizeof(conn), "%s:443", host);
        const char *cands[] = { "/system/bin/openssl", "/vendor/bin/openssl", "/compat/bin/openssl", "openssl" };
        for (size_t i = 0; i < sizeof(cands)/sizeof(cands[0]); i++) {
            execlp(cands[i], "openssl", "s_client", "-quiet", "-connect", conn, "-servername", host, (char *)NULL);
        }
        _exit(127);
    }
    close(pin[0]); close(pout[1]);
    if (pid < 0) { close(pin[1]); close(pout[0]); return -1; }

    char hdr[512];
    int hl = snprintf(hdr, sizeof(hdr),
        "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: psyche-hmos/1.0\r\n"
        "Accept: application/json\r\nContent-Type: application/json\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n", path, host, (int)strlen(json));
    if (write(pin[1], hdr, (size_t)hl) != hl) { /* ignore */ }
    if (write(pin[1], json, strlen(json)) != (ssize_t)strlen(json)) { /* ignore */ }
    close(pin[1]);

    size_t total = 0;
    time_t start = time(NULL);
    while ((int)total < (int)respsz - 1) {
        struct pollfd pfd = { .fd = pout[0], .events = POLLIN };
        int pr = poll(&pfd, 1, 500);
        if (pr <= 0) {
            if (time(NULL) - start > 12) break;
            int st = 0;
            if (waitpid(pid, &st, WNOHANG) == pid) break;
            continue;
        }
        ssize_t r = read(pout[0], resp + total, respsz - 1 - total);
        if (r <= 0) break;
        total += (size_t)r;
    }
    resp[total] = 0;
    close(pout[0]);
    int st = 0;
    for (int i = 0; i < 20; i++) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) break;
        if (w < 0) break;
        usleep(100000);
    }
    if (total == 0) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
    return (int)total;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    ap_t aps[MAX_APS];
    int n = wifi_scan(aps, MAX_APS);
    printf("SCAN_APS=%d\n", n);
    if (n <= 0) return 1;
    for (int i = 0; i < n && i < 8; i++) printf("  %s freq=%d rssi=%d\n", aps[i].mac, aps[i].freq, aps[i].rssi);

    char json[8192];
    size_t off = 0;
    off += (size_t)snprintf(json + off, sizeof(json) - off, "{\"considerIp\":true,\"wifiAccessPoints\":[");
    for (int i = 0; i < n; i++) {
        off += (size_t)snprintf(json + off, sizeof(json) - off, "%s{\"macAddress\":\"%s\",\"signalStrength\":%d,\"age\":0}",
                                i ? "," : "", aps[i].mac, aps[i].rssi);
    }
    off += (size_t)snprintf(json + off, sizeof(json) - off, "]}");
    printf("REQ=%s\n", json);

    char resp[8192];
    int rn = https_post(GEO_HOST, "/v1/geolocate", json, resp, sizeof(resp));
    printf("RESP_LEN=%d\n", rn);
    if (rn <= 0) return 2;
    char *body = strstr(resp, "\r\n\r\n");
    if (body) body += 4; else body = resp;
    printf("BODY=%s\n", body);
    return 0;
}
