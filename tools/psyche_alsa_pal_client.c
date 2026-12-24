/* SPDX-License-Identifier: MIT
 * Xiaomi 12X (psyche / SM8250 4.19) direct Linux ALSA PCM + dual CS35L41 mixer
 * backend for HarmonyOS libsheng_audio_vdi.so.
 * Replaces the Xiaomi Pad 6S Pro Android PAL socket IPC with direct kernel
 * <sound/asound.h> ioctls against /dev/snd/controlC0 and /dev/snd/pcmC0D0p.
 */
#include "pal_client.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>

static pthread_mutex_t g_alsa_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_pcm_fd = -1;
static int g_prepared = 0;
static float g_vol_scale = 0.5f;
static uint64_t g_total_frames = 0;
static time_t g_last_open_fail = 0;

static int alsa_set_ctl(int fd, const char *name, const char *enum_val, long int_val) {
    struct snd_ctl_elem_info info;
    memset(&info, 0, sizeof(info));
    info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy((char *)info.id.name, name, sizeof(info.id.name) - 1);
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) {
        return -1;
    }
    struct snd_ctl_elem_value val;
    memset(&val, 0, sizeof(val));
    val.id = info.id;
    (void)ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &val);

    if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN || info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
        for (unsigned int i = 0; i < info.count && i < 128; i++)
            val.value.integer.value[i] = int_val;
    } else if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED && enum_val) {
        int found = -1;
        for (unsigned int e = 0; e < info.value.enumerated.items; e++) {
            info.value.enumerated.item = e;
            if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0 &&
                strcmp(info.value.enumerated.name, enum_val) == 0) {
                found = (int)e;
                break;
            }
        }
        if (found < 0) return -1;
        for (unsigned int i = 0; i < info.count && i < 128; i++)
            val.value.enumerated.item[i] = (unsigned int)found;
    } else {
        return -1;
    }
    return ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0 ? -1 : 0;
}

static void psyche_configure_speaker_mixer(void) {
    int cfd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
    if (cfd < 0) {
        fprintf(stderr, "PSYCHE_ALSA: open /dev/snd/controlC0 failed errno=%d\n", errno);
        return;
    }
    (void)alsa_set_ctl(cfd, "TERT_TDM_RX_0 SampleRate", "KHZ_48", 0);
    /* SM8250 kona.c drives TERT_TDM_RX_0 at 4 slots x 32 bits = 6.144 MHz BCLK.
     * cs35l41.c computes PLL input from params_physical_width(format) * 4 * rate,
     * so TERT_TDM_RX_0 Format MUST be S32_LE (32-bit physical width) for 6.144 MHz lock! */
    (void)alsa_set_ctl(cfd, "TERT_TDM_RX_0 Format", "S32_LE", 0);
    (void)alsa_set_ctl(cfd, "TERT_TDM_RX_0 Channels", "Two", 0);
    (void)alsa_set_ctl(cfd, "TERT_TDM_RX_0 Audio Mixer MultiMedia1", NULL, 1);

    /* Dual CS35L41 stereo speakers: 1-0040 (bottom/right) & 1-0042 RCV (top/left) */
    (void)alsa_set_ctl(cfd, "DSP1 Firmware", "Protection", 0);
    (void)alsa_set_ctl(cfd, "RCV DSP1 Firmware", "Protection", 0);
    (void)alsa_set_ctl(cfd, "Boost Target Voltage", NULL, 120);
    (void)alsa_set_ctl(cfd, "RCV Boost Target Voltage", NULL, 120);
    (void)alsa_set_ctl(cfd, "DSP1 Preload Switch", NULL, 1);
    (void)alsa_set_ctl(cfd, "RCV DSP1 Preload Switch", NULL, 1);
    (void)alsa_set_ctl(cfd, "PCM Source", "ASP", 0);
    (void)alsa_set_ctl(cfd, "RCV PCM Source", "ASP", 0);
    (void)alsa_set_ctl(cfd, "AMP PCM Gain", NULL, 14);
    (void)alsa_set_ctl(cfd, "RCV AMP PCM Gain", NULL, 14);
    (void)alsa_set_ctl(cfd, "Digital PCM Volume", NULL, 817);
    (void)alsa_set_ctl(cfd, "RCV Digital PCM Volume", NULL, 817);
    (void)alsa_set_ctl(cfd, "ASPRX1 Slot Position", NULL, 1);
    (void)alsa_set_ctl(cfd, "ASPRX2 Slot Position", NULL, 0);
    (void)alsa_set_ctl(cfd, "RCV ASPRX1 Slot Position", NULL, 0);
    (void)alsa_set_ctl(cfd, "RCV ASPRX2 Slot Position", NULL, 1);
    close(cfd);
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

static int psyche_alsa_open_locked(void) {
    if (g_pcm_fd >= 0) return 0;
    time_t now = time(NULL);
    if (g_last_open_fail && (now - g_last_open_fail) < 2) return -ENODEV;

    psyche_configure_speaker_mixer();
    int fd = open("/dev/snd/pcmC0D0p", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        g_last_open_fail = now;
        fprintf(stderr, "PSYCHE_ALSA: open /dev/snd/pcmC0D0p failed errno=%d\n", errno);
        return -errno;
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
        int err = errno;
        fprintf(stderr, "PSYCHE_ALSA: HW_PARAMS failed errno=%d\n", err);
        close(fd);
        g_last_open_fail = now;
        return -err;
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
        int err = errno;
        fprintf(stderr, "PSYCHE_ALSA: SW_PARAMS failed errno=%d\n", err);
        close(fd);
        g_last_open_fail = now;
        return -err;
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        int err = errno;
        fprintf(stderr, "PSYCHE_ALSA: PREPARE failed errno=%d\n", err);
        close(fd);
        g_last_open_fail = now;
        return -err;
    }

    g_pcm_fd = fd;
    g_prepared = 1;
    g_last_open_fail = 0;
    {
        FILE *lf = fopen("/data/local/tmp/psyche-alsa.log", "a");
        if (lf) {
            fprintf(lf, "OPEN ok fd=%d uid=%u vol=%.4f\n", fd, (unsigned)getuid(), g_vol_scale);
            fclose(lf);
        }
    }
    fprintf(stderr, "PSYCHE_ALSA: opened /dev/snd/pcmC0D0p (48kHz S16_LE 2ch S32_LE TDM dual CS35L41) fd=%d\n", fd);
    return 0;
}

static void psyche_alsa_close_locked(void) {
    if (g_pcm_fd >= 0) {
        (void)ioctl(g_pcm_fd, SNDRV_PCM_IOCTL_DROP);
        close(g_pcm_fd);
        g_pcm_fd = -1;
        g_prepared = 0;
    }
}

int sheng_pal_connect(void) {
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    return fd >= 0 ? fd : -errno;
}

int sheng_pal_request(int fd, uint32_t op, uint32_t arg0, uint32_t arg1,
    const void *pcm, uint32_t bytes, struct sheng_pal_reply *reply) {
    (void)fd;
    (void)arg1;
    static uint32_t sequence = 0;
    if (!reply || bytes > SHENG_PAL_MAX_DATA || (bytes && !pcm)) return -EINVAL;
    uint32_t seq = __atomic_add_fetch(&sequence, 1, __ATOMIC_RELAXED);
    memset(reply, 0, sizeof(*reply));
    reply->magic = SHENG_PAL_MAGIC;
    reply->sequence = seq;

    if (op == SHENG_PAL_CAPTURE_STATUS ||
        op == SHENG_PAL_CAPTURE_OPEN ||
        op == SHENG_PAL_CAPTURE_START ||
        op == SHENG_PAL_CAPTURE_STOP ||
        op == SHENG_PAL_CAPTURE_CLOSE ||
        op == SHENG_PAL_CAPTURE_MUTE ||
        op == SHENG_PAL_CAPTURE_GET_MUTE ||
        op == SHENG_PAL_MIC_MUTE ||
        op == SHENG_PAL_MIC_GET_MUTE) {
        reply->rc = -ENOTSUP;
        return -ENOTSUP;
    }

    pthread_mutex_lock(&g_alsa_lock);
    switch (op) {
    case SHENG_PAL_STATUS:
        reply->rc = 0;
        break;
    case SHENG_PAL_OPEN:
        (void)psyche_alsa_open_locked();
        reply->rc = 0;
        break;
    case SHENG_PAL_START:
    case SHENG_PAL_RESUME:
        if (g_pcm_fd < 0) (void)psyche_alsa_open_locked();
        if (g_pcm_fd >= 0 && !g_prepared) {
            if (ioctl(g_pcm_fd, SNDRV_PCM_IOCTL_PREPARE) == 0) g_prepared = 1;
        }
        reply->rc = 0;
        break;
    case SHENG_PAL_VOLUME: {
        float v = (float)arg0 / 1000000.0f;
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        if (v != g_vol_scale) {
            fprintf(stderr, "PSYCHE_ALSA: volume %.4f -> %.4f (arg0=%u)\n", g_vol_scale, v, arg0);
            g_vol_scale = v;
        }
        reply->rc = 0;
        break;
    }
    case SHENG_PAL_STOP:
    case SHENG_PAL_PAUSE:
        if (g_pcm_fd >= 0) {
            (void)ioctl(g_pcm_fd, SNDRV_PCM_IOCTL_DROP);
            g_prepared = 0;
        }
        reply->rc = 0;
        break;
    case SHENG_PAL_CLOSE:
        psyche_alsa_close_locked();
        reply->rc = 0;
        break;
    case SHENG_PAL_WRITE: {
        if (bytes == 0 || (bytes & 3u) != 0) {
            reply->bytes = bytes;
            reply->rc = 0;
            break;
        }
        if (g_pcm_fd < 0) (void)psyche_alsa_open_locked();
        if (g_pcm_fd < 0) {
            /* Graceful paced silent fallback if ADSP/soundcard not ready yet */
            uint32_t frames = bytes / 4u;
            pthread_mutex_unlock(&g_alsa_lock);
            usleep((useconds_t)((uint64_t)frames * 1000000ULL / 48000ULL));
            reply->bytes = bytes;
            reply->written_frames = g_total_frames;
            reply->rc = 0;
            return 0;
        }
        if (!g_prepared) {
            if (ioctl(g_pcm_fd, SNDRV_PCM_IOCTL_PREPARE) == 0) g_prepared = 1;
        }

        int16_t scaled[2048]; /* 1024 stereo frames per chunk */
        const int16_t *src = (const int16_t *)pcm;
        uint32_t total_frames = bytes / 4u;
        uint32_t done_frames = 0;
        int32_t gain_q15 = (int32_t)(g_vol_scale * 32768.0f + 0.5f);
        if (gain_q15 < 0) gain_q15 = 0;
        if (gain_q15 > 32768) gain_q15 = 32768;

        while (done_frames < total_frames) {
            uint32_t chunk = total_frames - done_frames;
            if (chunk > 1024u) chunk = 1024u;
            const int16_t *in_p = src + done_frames * 2u;
            if (gain_q15 == 0) {
                memset(scaled, 0, chunk * 4u);
            } else if (gain_q15 >= 32768) {
                memcpy(scaled, in_p, chunk * 4u);
            } else {
                for (uint32_t i = 0; i < chunk * 2u; i++) {
                    int32_t s = ((int32_t)in_p[i] * gain_q15) >> 15;
                    if (s > 32767) s = 32767;
                    else if (s < -32768) s = -32768;
                    scaled[i] = (int16_t)s;
                }
            }
            uint32_t off = 0;
            int retries = 0;
            while (off < chunk) {
                struct snd_xferi x;
                memset(&x, 0, sizeof(x));
                x.buf = scaled + off * 2u;
                x.frames = chunk - off;
                if (ioctl(g_pcm_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) {
                    if (errno == EPIPE || errno == ESTRPIPE) {
                        (void)ioctl(g_pcm_fd, SNDRV_PCM_IOCTL_PREPARE);
                        g_prepared = 1;
                        if (++retries <= 3) continue;
                    }
                    fprintf(stderr, "PSYCHE_ALSA: WRITEI_FRAMES failed errno=%d; reopening\n", errno);
                    psyche_alsa_close_locked();
                    break;
                }
                if (x.result == 0) break;
                off += (uint32_t)x.result;
                g_total_frames += (uint64_t)x.result;
            }
            if (g_pcm_fd < 0) break;
            done_frames += chunk;
        }
        reply->bytes = bytes;
        reply->written_frames = g_total_frames;
        reply->rc = 0;
        break;
    }
    default:
        reply->rc = 0;
        break;
    }
    pthread_mutex_unlock(&g_alsa_lock);
    return reply->rc;
}

int sheng_pal_capture_read(int fd, void *pcm, uint32_t capacity,
    struct sheng_pal_reply *reply) {
    (void)fd;
    (void)pcm;
    (void)capacity;
    if (reply) {
        memset(reply, 0, sizeof(*reply));
        reply->magic = SHENG_PAL_MAGIC;
        reply->rc = -ENOTSUP;
    }
    return -ENOTSUP;
}
