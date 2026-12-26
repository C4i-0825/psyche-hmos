#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include "ssc_backend.h"

static void on_sample(const struct SscRawSample *s, void *ctx) {
    int *cnt = (int *)ctx;
    if (*cnt < 2) {
        printf("  SAMPLE kind=%u n=%u vals=(", s->kind, s->value_count);
        for (uint32_t i = 0; i < s->value_count; i++) {
            printf("%s%.4f", i ? ", " : "", s->values[i]);
        }
        printf(") status=%llu\n", (unsigned long long)s->status);
    }
    (*cnt)++;
}

static void on_err(const struct SscBackendError *e, void *ctx) {
    (void)ctx;
    printf("  ERR res=%d stage=%u errno=%d qmi=%u/%u sns=%u\n",
           e->result, e->stage, e->system_errno, e->qmi_result, e->qmi_error, e->sns_result);
}

int main(void) {
    const uint32_t kinds[] = {
        SSC_ACCEL, SSC_GYRO, SSC_MAG, SSC_ORIENTATION,
        SSC_GRAVITY, SSC_LINEAR_ACCEL, SSC_ROTATION_VECTOR,
        SSC_GAME_ROTATION_VECTOR, SSC_GEOMAG_ROTATION_VECTOR, SSC_AMBIENT_LIGHT
    };
    const char *names[] = {
        "accel", "gyro", "mag", "ori", "gravity", "linear_accel",
        "rotv", "game_rv", "geomag_rv", "ambient_light"
    };
    for (size_t i = 0; i < sizeof(kinds)/sizeof(kinds[0]); i++) {
        SscBackend *b = NULL;
        struct SscSensorInfo info;
        int rc = SscBackendCreate(kinds[i], &b);
        if (rc != 0 || !b) { printf("[%s] Create rc=%d\n", names[i], rc); continue; }
        rc = SscBackendDiscover(b, &info);
        printf("[%s kind=%u] Discover rc=%d avail=%u match=%u name='%s' vendor='%s'\n",
               names[i], kinds[i], rc, info.available, info.type_matches, info.name, info.vendor);
        if (rc == 0 && info.available) {
            int cnt = 0;
            struct SscBackendConfig cfg = { .requested_rate_hz = 20.0f };
            rc = SscBackendStart(b, &cfg, on_sample, on_err, &cnt);
            if (rc == 0) {
                usleep(250000);
                SscBackendStop(b);
                printf("  -> OK samples=%d\n", cnt);
            } else {
                printf("  -> Start failed rc=%d\n", rc);
            }
        }
        SscBackendDestroy(b);
    }
    return 0;
}
