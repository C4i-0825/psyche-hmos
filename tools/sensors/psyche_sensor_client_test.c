#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char sensorName[128];
    char vendorName[128];
    char firmwareVersion[128];
    char hardwareVersion[128];
    int32_t sensorTypeId;
    int32_t sensorId;
    float maxRange;
    float precision;
    float power;
    int64_t minSamplePeriod;
    int64_t maxSamplePeriod;
} SensorInfo;

typedef struct {
    int32_t sensorTypeId;
    int32_t version;
    int64_t timestamp;
    uint32_t option;
    int32_t mode;
    uint8_t *data;
    uint32_t dataLen;
} SensorEvent;

typedef void (*RecordSensorCallback)(SensorEvent *event);

typedef struct {
    char name[128];
    RecordSensorCallback callback;
    void *userData;
} SensorUser;

static int g_events = 0;
static void on_event(SensorEvent *ev) {
    if (!ev || !ev->data) return;
    if (g_events < 12) {
        float *f = (float *)ev->data;
        uint32_t n = ev->dataLen / 4;
        printf("EVENT type=%d len=%u vals=(", ev->sensorTypeId, ev->dataLen);
        for (uint32_t i = 0; i < n && i < 4; i++) printf("%s%.4f", i ? ", " : "", f[i]);
        printf(") ts=%lld\n", (long long)ev->timestamp);
        fflush(stdout);
    }
    g_events++;
}

int main(void) {
    void *h = dlopen("/system/lib64/platformsdk/libsensor_agent.z.so", RTLD_NOW);
    if (!h) { printf("dlopen failed: %s\n", dlerror()); return 1; }
    int32_t (*GetAllSensors)(SensorInfo **, int32_t *) = dlsym(h, "GetAllSensors");
    int32_t (*SubscribeSensor)(int32_t, const SensorUser *) = dlsym(h, "SubscribeSensor");
    int32_t (*SetBatch)(int32_t, const SensorUser *, int64_t, int64_t) = dlsym(h, "SetBatch");
    int32_t (*ActivateSensor)(int32_t, const SensorUser *) = dlsym(h, "ActivateSensor");
    int32_t (*DeactivateSensor)(int32_t, const SensorUser *) = dlsym(h, "DeactivateSensor");
    int32_t (*UnsubscribeSensor)(int32_t, const SensorUser *) = dlsym(h, "UnsubscribeSensor");

    SensorInfo *infos = NULL;
    int32_t count = 0;
    int32_t rc = GetAllSensors(&infos, &count);
    printf("GetAllSensors rc=%d count=%d\n", rc, count);
    for (int32_t i = 0; i < count && infos; i++) {
        printf("  [%d] type=%d id=%d name='%s' vendor='%s' maxRange=%.2f\n",
               i, infos[i].sensorTypeId, infos[i].sensorId,
               infos[i].sensorName, infos[i].vendorName, infos[i].maxRange);
    }

    if (count > 0 && SubscribeSensor && SetBatch && ActivateSensor) {
        SensorUser user;
        memset(&user, 0, sizeof(user));
        strcpy(user.name, "psyche_nav_test");
        user.callback = on_event;
        int types[] = { 1, 6, 256, 259 };
        for (int i = 0; i < 4; i++) {
            int t = types[i];
            int r1 = SubscribeSensor(t, &user);
            int r2 = SetBatch(t, &user, 50000000, 0);
            int r3 = ActivateSensor(t, &user);
            printf("Activate type=%d sub=%d batch=%d act=%d\n", t, r1, r2, r3);
        }
        usleep(600000);
        for (int i = 0; i < 4; i++) {
            DeactivateSensor(types[i], &user);
            UnsubscribeSensor(types[i], &user);
        }
        printf("Total live events received through SA:3601 = %d\n", g_events);
    }
    return 0;
}
