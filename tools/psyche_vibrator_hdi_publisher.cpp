/* Register OHOS vibrator_interface_service (v2.0) with hdf_devmgr (SA 5100).
 * Loads stock /vendor/lib64/libvibrator_driver.z.so + libvibrator_interface_service_2.0.z.so,
 * which in turn loads /compat/lib64/libhdi_product_vibrator_impl.z.so to drive aw8697_haptic.
 */
#include "v2_0/ivibrator_interface.h"
#include "object_collector.h"
#include "iservmgr_hdi.h"
#include "hdf_remote_service.h"
#include "hdf_device_class.h"
#include "message_parcel.h"
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

namespace V = OHOS::HDI::Vibrator::V2_0;

static volatile sig_atomic_t g_stop = 0;
static void OnSignal(int) { g_stop = 1; }

#define LOAD_SYM(handle, var, name) do { \
    *reinterpret_cast<void **>(&(var)) = dlsym((handle), (name)); \
    if (!(var)) { printf("VIBRATOR_HDI_SYMBOL_MISSING=%s\n", (name)); return 3; } \
} while (0)

int main(int argc, char **argv)
{
    setbuf(stdout, nullptr);
    bool serve = (argc == 2 && strcmp(argv[1], "--serve") == 0);
    if (argc > 1 && !serve) {
        return 1;
    }
    signal(SIGTERM, OnSignal);
    signal(SIGINT, OnSignal);

    auto registryCheck = OHOS::HDI::ServiceManager::V1_0::IServiceManager::Get();
    if (!registryCheck) {
        puts("VIBRATOR_HDI_ISERVMGR_NULL");
        return 2;
    }
    if (registryCheck->GetService("vibrator_interface_service")) {
        puts("VIBRATOR_HDI_ALREADY_REGISTERED=1");
        return 0;
    }

    void *driver = dlopen("/vendor/lib64/libvibrator_driver.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *factory = dlopen("/vendor/lib64/libvibrator_interface_service_2.0.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!driver || !factory) {
        printf("VIBRATOR_HDI_LOAD_ERROR=%s\n", dlerror());
        return 3;
    }

    auto create = reinterpret_cast<V::IVibratorInterface *(*)()>(
        dlsym(factory, "VibratorInterfaceImplGetInstance"));
    if (!create) {
        puts("VIBRATOR_HDI_FACTORY_MISSING");
        return 3;
    }

    OHOS::sptr<V::IVibratorInterface> impl(create());
    if (!impl) {
        puts("VIBRATOR_HDI_IMPL_NULL");
        return 4;
    }

    auto stub = OHOS::HDI::ObjectCollector::GetInstance().GetOrNewObject(
        impl, V::IVibratorInterface::GetDescriptor());
    if (!stub) {
        puts("VIBRATOR_HDI_STUB_NULL");
        return 5;
    }

    HdfRemoteService *(*getRemote)(int32_t);
    bool (*setDesc)(HdfRemoteService *, const char *);
    bool (*writeToken)(HdfRemoteService *, HdfSBuf *);
    HdfSBuf *(*obtain)(HdfSbufType);
    void (*recycle)(HdfSBuf *);
    bool (*writeStr)(HdfSBuf *, const char *);
    bool (*writeU16)(HdfSBuf *, uint16_t);
    bool (*writeU32)(HdfSBuf *, uint32_t);
    int32_t (*toParcel)(HdfSBuf *, OHOS::MessageParcel **);

    LOAD_SYM(driver, getRemote, "HdfRemoteServiceGet");
    LOAD_SYM(driver, setDesc, "HdfRemoteServiceSetInterfaceDesc");
    LOAD_SYM(driver, writeToken, "HdfRemoteServiceWriteInterfaceToken");
    LOAD_SYM(driver, obtain, "HdfSbufTypedObtain");
    LOAD_SYM(driver, recycle, "HdfSbufRecycle");
    LOAD_SYM(driver, writeStr, "HdfSbufWriteString");
    LOAD_SYM(driver, writeU16, "HdfSbufWriteUint16");
    LOAD_SYM(driver, writeU32, "HdfSbufWriteUint32");
    LOAD_SYM(driver, toParcel, "SbufToParcel");

    auto registry = getRemote(5100);
    if (!registry || !setDesc(registry, "HDI.IServiceManager.V1_0")) {
        return 6;
    }
    auto data = obtain(SBUF_IPC);
    auto reply = obtain(SBUF_IPC);
    if (!data || !reply) {
        return 6;
    }

    OHOS::MessageParcel *parcel = nullptr;
    bool valid = writeToken(registry, data) &&
        writeStr(data, "vibrator_interface_service") &&
        writeU16(data, DEVICE_CLASS_DEFAULT) &&
        writeU32(data, 0) &&
        toParcel(data, &parcel) == 0 &&
        parcel->WriteRemoteObject(stub) &&
        writeStr(data, "") &&
        writeStr(data, "ohos.hdi.vibrator.v2_0.IVibratorInterface");

    int rc = valid ? registry->dispatcher->Dispatch(registry, 1, data, reply) : -1;
    recycle(data);
    recycle(reply);
    printf("VIBRATOR_HDI_PUBLISH_RC=%d uid=%d pid=%d\n", rc, getuid(), getpid());
    if (rc != 0) {
        return 7;
    }

    while (!g_stop) {
        sleep(1);
    }

    data = obtain(SBUF_IPC);
    reply = obtain(SBUF_IPC);
    if (data && reply && writeToken(registry, data) && writeStr(data, "vibrator_interface_service")) {
        registry->dispatcher->Dispatch(registry, 8, data, reply);
    }
    _exit(0);
}
