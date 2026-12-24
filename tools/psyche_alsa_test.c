/* SPDX-License-Identifier: MIT
 * Standalone Linux ALSA mixer + PCM tone test utility for Xiaomi 12X (SM8250 4.19).
 * Uses direct kernel <sound/asound.h> ioctls so zero libasound dependency is required.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>

static int open_ctl(int card) {
    char path[64];
    snprintf(path, sizeof(path), "/dev/snd/controlC%d", card);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) perror(path);
    return fd;
}

static int cmd_list(int card, const char *filter) {
    int fd = open_ctl(card);
    if (fd < 0) return 1;
    struct snd_ctl_elem_list list;
    memset(&list, 0, sizeof(list));
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
        perror("ELEM_LIST count");
        close(fd);
        return 1;
    }
    unsigned int count = list.count;
    struct snd_ctl_elem_id *ids = calloc(count ? count : 1, sizeof(*ids));
    list.space = count;
    list.pids = ids;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
        perror("ELEM_LIST fetch");
        free(ids);
        close(fd);
        return 1;
    }
    printf("Total controls on card %d: %u\n", card, list.used);
    for (unsigned int i = 0; i < list.used; i++) {
        const char *name = (const char *)ids[i].name;
        if (filter && !strstr(name, filter)) continue;
        struct snd_ctl_elem_info info;
        memset(&info, 0, sizeof(info));
        info.id = ids[i];
        if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) continue;

        struct snd_ctl_elem_value val;
        memset(&val, 0, sizeof(val));
        val.id = ids[i];
        int has_val = (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &val) == 0);

        const char *tstr = "OTHER";
        if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) tstr = "BOOL";
        else if (info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) tstr = "INT";
        else if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) tstr = "ENUM";
        else if (info.type == SNDRV_CTL_ELEM_TYPE_BYTES) tstr = "BYTES";

        printf("[%4u] %-5s cnt=%u \"%s\"", ids[i].numid, tstr, info.count, name);
        if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN && has_val) {
            printf(" = %ld", val.value.integer.value[0]);
        } else if (info.type == SNDRV_CTL_ELEM_TYPE_INTEGER && has_val) {
            printf(" = %ld [%ld..%ld]", val.value.integer.value[0],
                   info.value.integer.min, info.value.integer.max);
        } else if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED && has_val) {
            unsigned int cur = val.value.enumerated.item[0];
            info.value.enumerated.item = cur;
            if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0) {
                printf(" = %u(\"%s\")", cur, info.value.enumerated.name);
            } else {
                printf(" = %u", cur);
            }
            printf(" items=[");
            unsigned int lim = info.value.enumerated.items;
            if (lim > 12) lim = 12;
            for (unsigned int e = 0; e < lim; e++) {
                info.value.enumerated.item = e;
                if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0) {
                    printf("%s%u:%s", e ? "," : "", e, info.value.enumerated.name);
                }
            }
            if (info.value.enumerated.items > 12) printf(",...");
            printf("]");
        }
        printf("\n");
    }
    free(ids);
    close(fd);
    return 0;
}

static int set_ctl(int fd, const char *name, const char *arg) {
    struct snd_ctl_elem_info info;
    memset(&info, 0, sizeof(info));
    info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy((char *)info.id.name, name, sizeof(info.id.name) - 1);
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) {
        fprintf(stderr, "ELEM_INFO failed for \"%s\": %s\n", name, strerror(errno));
        return -1;
    }
    struct snd_ctl_elem_value val;
    memset(&val, 0, sizeof(val));
    val.id = info.id;
    (void)ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &val);

    if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN || info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
        long v = strtol(arg, NULL, 0);
        for (unsigned int i = 0; i < info.count && i < 128; i++)
            val.value.integer.value[i] = v;
    } else if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        int found = -1;
        char *endp = NULL;
        long idx = strtol(arg, &endp, 0);
        if (endp && *endp == '\0' && idx >= 0 && (unsigned long)idx < info.value.enumerated.items) {
            found = (int)idx;
        } else {
            for (unsigned int e = 0; e < info.value.enumerated.items; e++) {
                info.value.enumerated.item = e;
                if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0 &&
                    strcmp(info.value.enumerated.name, arg) == 0) {
                    found = (int)e;
                    break;
                }
            }
        }
        if (found < 0) {
            fprintf(stderr, "Enum item \"%s\" not found in \"%s\"\n", arg, name);
            return -1;
        }
        for (unsigned int i = 0; i < info.count && i < 128; i++)
            val.value.enumerated.item[i] = (unsigned int)found;
    } else {
        fprintf(stderr, "Unsupported control type %d for \"%s\"\n", info.type, name);
        return -1;
    }
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0) {
        fprintf(stderr, "ELEM_WRITE failed for \"%s\": %s\n", name, strerror(errno));
        return -1;
    }
    printf("SET \"%s\" = %s OK\n", name, arg);
    return 0;
}

static void mask_set(struct snd_mask *m, unsigned int bit) {
    m->bits[bit / 32] |= (1u << (bit % 32));
}

static void param_set_mask(struct snd_pcm_hw_params *p, int var, unsigned int bit) {
    if (var >= SNDRV_PCM_HW_PARAM_FIRST_MASK && var <= SNDRV_PCM_HW_PARAM_LAST_MASK) {
        struct snd_mask *m = &p->masks[var - SNDRV_PCM_HW_PARAM_FIRST_MASK];
        memset(m, 0, sizeof(*m));
        mask_set(m, bit);
    }
}

static void param_set_int(struct snd_pcm_hw_params *p, int var, unsigned int val) {
    if (var >= SNDRV_PCM_HW_PARAM_FIRST_INTERVAL && var <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL) {
        struct snd_interval *i = &p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        i->min = val;
        i->max = val;
        i->openmin = 0;
        i->openmax = 0;
        i->integer = 1;
        i->empty = 0;
    }
}

static void param_init(struct snd_pcm_hw_params *p) {
    memset(p, 0, sizeof(*p));
    for (int k = SNDRV_PCM_HW_PARAM_FIRST_MASK; k <= SNDRV_PCM_HW_PARAM_LAST_MASK; k++) {
        memset(&p->masks[k - SNDRV_PCM_HW_PARAM_FIRST_MASK], 0xff, sizeof(struct snd_mask));
    }
    for (int k = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; k <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; k++) {
        struct snd_interval *i = &p->intervals[k - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        i->min = 0;
        i->max = ~0u;
        i->openmin = 0;
        i->openmax = 0;
        i->integer = 0;
        i->empty = 0;
    }
    p->rmask = ~0u;
    p->cmask = 0;
    p->info = ~0u;
}

static int cmd_tone(int card, int dev, double freq, double secs, double amp) {
    char path[64];
    snprintf(path, sizeof(path), "/dev/snd/pcmC%dD%dp", card, dev);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror(path);
        return 1;
    }
    const unsigned int rate = 48000;
    const unsigned int channels = 2;
    const unsigned int period_frames = 960;
    const unsigned int periods = 4;

    struct snd_pcm_hw_params hw;
    param_init(&hw);
    param_set_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    param_set_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
    param_set_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    param_set_int(&hw, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
    param_set_int(&hw, SNDRV_PCM_HW_PARAM_FRAME_BITS, 16 * channels);
    param_set_int(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, channels);
    param_set_int(&hw, SNDRV_PCM_HW_PARAM_RATE, rate);
    param_set_int(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period_frames);
    param_set_int(&hw, SNDRV_PCM_HW_PARAM_PERIODS, periods);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) {
        perror("SNDRV_PCM_IOCTL_HW_PARAMS");
        close(fd);
        return 1;
    }

    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof(sw));
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = period_frames;
    sw.start_threshold = period_frames;
    sw.stop_threshold = period_frames * periods;
    sw.silence_threshold = 0;
    sw.silence_size = 0;
    sw.boundary = (period_frames * periods) << 16;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) {
        perror("SNDRV_PCM_IOCTL_SW_PARAMS");
        close(fd);
        return 1;
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        perror("SNDRV_PCM_IOCTL_PREPARE");
        close(fd);
        return 1;
    }

    int16_t buf[960 * 2];
    unsigned long total_frames = (unsigned long)(rate * secs);
    unsigned long written = 0;
    double phase = 0.0;
    double step = 2.0 * 3.14159265358979323846 * freq / (double)rate;
    printf("Playing %.1f Hz tone on %s for %.2fs (amp=%.2f)...\n", freq, path, secs, amp);
    while (written < total_frames) {
        unsigned int n = period_frames;
        if (written + n > total_frames) n = (unsigned int)(total_frames - written);
        for (unsigned int i = 0; i < n; i++) {
            int16_t s = (int16_t)(sin(phase) * amp * 30000.0);
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
            phase += step;
            if (phase > 6.283185307179586) phase -= 6.283185307179586;
        }
        struct snd_xferi x;
        memset(&x, 0, sizeof(x));
        x.buf = buf;
        x.frames = n;
        if (ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) {
            if (errno == EPIPE) {
                ioctl(fd, SNDRV_PCM_IOCTL_PREPARE);
                continue;
            }
            perror("WRITEI_FRAMES");
            close(fd);
            return 1;
        }
        written += (unsigned long)x.result;
    }
    ioctl(fd, SNDRV_PCM_IOCTL_DRAIN);
    close(fd);
    printf("TONE_DONE frames=%lu\n", written);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage:\n  %s list [filter]\n  %s set <name> <val>\n  %s tone [dev=0] [freq=440] [secs=1.5] [amp=0.35]\n",
                argv[0], argv[0], argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "list") == 0) {
        return cmd_list(0, argc >= 3 ? argv[2] : NULL);
    }
    if (strcmp(argv[1], "set") == 0 && argc >= 4) {
        int fd = open_ctl(0);
        if (fd < 0) return 1;
        int rc = set_ctl(fd, argv[2], argv[3]);
        close(fd);
        return rc ? 1 : 0;
    }
    if (strcmp(argv[1], "tone") == 0) {
        int dev = argc >= 3 ? atoi(argv[2]) : 0;
        double freq = argc >= 4 ? atof(argv[3]) : 440.0;
        double secs = argc >= 5 ? atof(argv[4]) : 1.5;
        double amp = argc >= 6 ? atof(argv[5]) : 0.35;
        return cmd_tone(0, dev, freq, secs, amp);
    }
    return 1;
}
