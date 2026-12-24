/* Bounded BMS client launched by HarmonyOS init with explicit INSTALL_BUNDLE token.
 * No shell execution, no credential changes, no signature or permission bypass. */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MAX_MODULES 128

static int is_safe_name(const char *s)
{
    if (!s || !s[0]) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.') return 0;
    }
    if (strstr(s, "..")) return 0;
    return 1;
}

int main(void)
{
    alarm(300);
    FILE *f = fopen("/data/local/tmp/psyche-bundle-request.txt", "r");
    if (!f) return 2;

    char mode[24] = {0};
    char name[160] = {0};
    char extra[2] = {0};
    int count = fscanf(f, "%23s %159s %1s", mode, name, extra);
    fclose(f);
    if (count < 1 || count > 2) return 3;

    if (!freopen("/data/local/tmp/psyche-bundle-last.log", "w", stdout)) return 5;
    dup2(fileno(stdout), STDERR_FILENO);
    setbuf(stdout, NULL);
    printf("PSYCHE_BUNDLE_CLI uid=%d gid=%d mode=%s name=%s\n",
           getuid(), getgid(), mode, count == 2 ? name : "-");

    if (!strcmp(mode, "install") && count == 2) {
        if (!is_safe_name(name)) {
            printf("ERROR: invalid preload app name\n");
            return 4;
        }
        char path[256];
        snprintf(path, sizeof(path), "/preload/app/%s", name);
        DIR *dir = opendir(path);
        if (!dir) {
            perror("opendir /preload/app");
            return 7;
        }
        static char files[MAX_MODULES][512];
        char *args[MAX_MODULES + 8];
        args[0] = "bm";
        args[1] = "install";
        args[2] = "-p";
        unsigned n = 0;
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            const char *suffix = strrchr(entry->d_name, '.');
            if (!suffix || (strcmp(suffix, ".hap") && strcmp(suffix, ".hsp"))) continue;
            if (n >= MAX_MODULES ||
                snprintf(files[n], sizeof(files[n]), "%s/%s", path, entry->d_name) >= (int)sizeof(files[n])) {
                closedir(dir);
                printf("ERROR: too many modules or path too long\n");
                return 8;
            }
            printf("BUNDLE_MODULE=%s\n", files[n]);
            args[3 + n] = files[n];
            ++n;
        }
        closedir(dir);
        if (!n) {
            printf("ERROR: no .hap/.hsp modules in %s\n", path);
            return 9;
        }
        args[3 + n] = "-u";
        args[4 + n] = "100";
        args[5 + n] = NULL;
        execv("/system/bin/bm", args);
        perror("execv bm install");
        return 6;
    }

    if (!strcmp(mode, "install-file") && count == 2) {
        if (!is_safe_name(name)) {
            printf("ERROR: invalid filename\n");
            return 4;
        }
        const char *suffix = strrchr(name, '.');
        if (!suffix || (strcmp(suffix, ".hap") && strcmp(suffix, ".hsp"))) {
            printf("ERROR: file must end in .hap or .hsp\n");
            return 4;
        }
        char path[256];
        snprintf(path, sizeof(path), "/data/local/tmp/%s", name);
        printf("BUNDLE_FILE=%s\n", path);
        execl("/system/bin/bm", "bm", "install", "-p", path, "-u", "100", (char *)0);
        perror("execl bm install-file");
        return 6;
    }

    if (!strcmp(mode, "dump") && count == 2) {
        if (!is_safe_name(name)) return 4;
        execl("/system/bin/bm", "bm", "dump", "-n", name, "-u", "100", (char *)0);
        perror("execl bm dump");
        return 6;
    }

    if (!strcmp(mode, "list") && count == 1) {
        execl("/system/bin/bm", "bm", "dump", "-a", "-u", "100", (char *)0);
        perror("execl bm list");
        return 6;
    }

    printf("ERROR: unsupported mode\n");
    return 4;
}
