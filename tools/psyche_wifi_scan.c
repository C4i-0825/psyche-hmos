/* Probe wpa_supplicant control socket: trigger SCAN and dump SCAN_RESULTS.
 * Usage: psyche_wifi_scan [socket_path] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>

static int send_cmd(int fd, const struct sockaddr_un *srv, const char *cmd,
                    char *out, size_t outsz) {
    if (sendto(fd, cmd, strlen(cmd), 0, (const struct sockaddr *)srv, sizeof(*srv)) < 0) {
        perror("sendto");
        return -1;
    }
    ssize_t n = recv(fd, out, outsz - 1, 0);
    if (n < 0) {
        perror("recv");
        return -1;
    }
    out[n] = '\0';
    return (int)n;
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "/data/service/el1/public/wifi/sockets/wpa/wlan0";
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_un local, srv;
    memset(&local, 0, sizeof(local));
    local.sun_family = AF_UNIX;
    snprintf(local.sun_path, sizeof(local.sun_path), "/data/local/tmp/wpa_cli_%d", (int)getpid());
    unlink(local.sun_path);
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) { perror("bind"); return 1; }

    memset(&srv, 0, sizeof(srv));
    srv.sun_family = AF_UNIX;
    snprintf(srv.sun_path, sizeof(srv.sun_path), "%s", path);

    struct timeval tv = { 8, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char buf[16384];
    printf("== PING ==\n");
    send_cmd(fd, &srv, "PING", buf, sizeof(buf));
    printf("%s", buf);

    printf("== SCAN ==\n");
    send_cmd(fd, &srv, "SCAN", buf, sizeof(buf));
    printf("%s", buf);

    sleep(4);

    printf("== SCAN_RESULTS ==\n");
    int n = send_cmd(fd, &srv, "SCAN_RESULTS", buf, sizeof(buf));
    if (n > 0) printf("%s", buf);

    unlink(local.sun_path);
    return 0;
}
