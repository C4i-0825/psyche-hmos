/* Register pure-software OHOS user_auth_interface_service (v4.1) and
 * pin_auth_interface_service (v3.0) with hdf_devmgr (SA 5100).
 * Enables native HarmonyOS NEXT lockscreen PIN password without Huawei TEE.
 */
#include "user_auth/v4_1/iuser_auth_interface.h"
#include "v3_0/ipin_auth_interface.h"
#include "object_collector.h"
#include "iservmgr_hdi.h"
#include "hdf_remote_service.h"
#include "hdf_device_class.h"
#include "message_parcel.h"

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

namespace UA = OHOS::HDI::UserAuth::V4_1;
namespace PA = OHOS::HDI::PinAuth::V3_0;

static volatile sig_atomic_t g_stop = 0;
static void OnSignal(int) { g_stop = 1; }

struct HdfApi {
    HdfRemoteService *(*getRemote)(int32_t);
    bool (*setDesc)(HdfRemoteService *, const char *);
    bool (*writeToken)(HdfRemoteService *, HdfSBuf *);
    HdfSBuf *(*obtain)(HdfSbufType);
    void (*recycle)(HdfSBuf *);
    bool (*writeStr)(HdfSBuf *, const char *);
    bool (*writeU16)(HdfSBuf *, uint16_t);
    bool (*writeU32)(HdfSBuf *, uint32_t);
    int32_t (*toParcel)(HdfSBuf *, OHOS::MessageParcel **);
};

#define LOAD_SYM(handle, var, name) do { \
    *reinterpret_cast<void **>(&(var)) = dlsym((handle), (name)); \
    if (!(var)) { printf("USERIAM_HDI_SYMBOL_MISSING=%s\n", (name)); return false; } \
} while (0)

static bool LoadHdfApi(void *ipcAdapter, HdfApi &api)
{
    LOAD_SYM(ipcAdapter, api.getRemote, "HdfRemoteServiceGet");
    LOAD_SYM(ipcAdapter, api.setDesc, "HdfRemoteServiceSetInterfaceDesc");
    LOAD_SYM(ipcAdapter, api.writeToken, "HdfRemoteServiceWriteInterfaceToken");
    LOAD_SYM(ipcAdapter, api.obtain, "HdfSbufTypedObtain");
    LOAD_SYM(ipcAdapter, api.recycle, "HdfSbufRecycle");
    LOAD_SYM(ipcAdapter, api.writeStr, "HdfSbufWriteString");
    LOAD_SYM(ipcAdapter, api.writeU16, "HdfSbufWriteUint16");
    LOAD_SYM(ipcAdapter, api.writeU32, "HdfSbufWriteUint32");
    LOAD_SYM(ipcAdapter, api.toParcel, "SbufToParcel");
    return true;
}

static int RegisterService(const HdfApi &api, HdfRemoteService *registry,
    const char *svcName, const char *ifaceDesc, OHOS::sptr<OHOS::IRemoteObject> stub)
{
    auto data = api.obtain(SBUF_IPC);
    auto reply = api.obtain(SBUF_IPC);
    if (!data || !reply) {
        return -1;
    }
    OHOS::MessageParcel *parcel = nullptr;
    bool valid = api.writeToken(registry, data) &&
        api.writeStr(data, svcName) &&
        api.writeU16(data, DEVICE_CLASS_USERAUTH) &&
        api.writeU32(data, 0) &&
        api.toParcel(data, &parcel) == 0 &&
        parcel->WriteRemoteObject(stub) &&
        api.writeStr(data, "") &&
        api.writeStr(data, ifaceDesc);
    int rc = valid ? registry->dispatcher->Dispatch(registry, 1, data, reply) : -1;
    api.recycle(data);
    api.recycle(reply);
    printf("USERIAM_HDI_PUBLISH svc=%s rc=%d\n", svcName, rc);
    return rc;
}

static void UnregisterService(const HdfApi &api, HdfRemoteService *registry, const char *svcName)
{
    auto data = api.obtain(SBUF_IPC);
    auto reply = api.obtain(SBUF_IPC);
    if (data && reply && api.writeToken(registry, data) && api.writeStr(data, svcName)) {
        registry->dispatcher->Dispatch(registry, 8, data, reply);
    }
    if (data) api.recycle(data);
    if (reply) api.recycle(reply);
}

static void EnsureDir(const char *path)
{
    mkdir(path, 0755);
    chmod(path, 0755);
}

int main(int argc, char **argv)
{
    setbuf(stdout, nullptr);
    bool serve = (argc == 2 && strcmp(argv[1], "--serve") == 0);
    if (argc > 1 && !serve) {
        return 1;
    }
    signal(SIGTERM, OnSignal);
    signal(SIGINT, OnSignal);

    EnsureDir("/data/chipset");
    EnsureDir("/data/chipset/el1");
    EnsureDir("/data/chipset/el1/public");
    EnsureDir("/data/chipset/el1/public/userauth");
    EnsureDir("/data/chipset/el1/public/pinauth");

    auto svcMgr = OHOS::HDI::ServiceManager::V1_0::IServiceManager::Get();
    if (!svcMgr) {
        puts("USERIAM_HDI_ISERVMGR_NULL");
        return 2;
    }

    // Load HDF IPC adapter for SA 5100 dispatch
    void *ipcAdapter = dlopen("/system/lib64/chipset-sdk-sp/libhdf_ipc_adapter.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!ipcAdapter) {
        ipcAdapter = dlopen("libhdf_ipc_adapter.z.so", RTLD_NOW | RTLD_GLOBAL);
    }
    if (!ipcAdapter) {
        printf("USERIAM_HDI_IPC_ADAPTER_ERR=%s\n", dlerror());
        return 3;
    }
    HdfApi api{};
    if (!LoadHdfApi(ipcAdapter, api)) {
        return 3;
    }

    // Load ROM's stock IPC stubs globally so ObjectCollector registers all stub delegators
    void *uaStub40 = dlopen("/vendor/lib64/libuser_auth_stub_4.0.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *uaStub41 = dlopen("/vendor/lib64/libuser_auth_stub_4.1.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *paStub30 = dlopen("/vendor/lib64/libpin_auth_stub_3.0.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!uaStub40 || !uaStub41 || !paStub30) {
        printf("USERIAM_HDI_STUB_LOAD_ERR=%s\n", dlerror());
        return 3;
    }

    // Load our pure-software service implementations
    void *uaSvcLib = dlopen("/compat/lib64/libuser_auth_interface_service_4.1.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *paSvcLib = dlopen("/compat/lib64/libpin_auth_interface_service_3.0.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!uaSvcLib || !paSvcLib) {
        printf("USERIAM_HDI_SVC_LOAD_ERR=%s\n", dlerror());
        return 3;
    }

    auto createUA = reinterpret_cast<UA::IUserAuthInterface *(*)()>(
        dlsym(uaSvcLib, "UserAuthInterfaceImplGetInstance"));
    auto createPA = reinterpret_cast<PA::IPinAuthInterface *(*)()>(
        dlsym(paSvcLib, "PinAuthInterfaceImplGetInstance"));
    if (!createUA || !createPA) {
        puts("USERIAM_HDI_FACTORY_MISSING");
        return 4;
    }

    OHOS::sptr<UA::IUserAuthInterface> uaImpl(createUA());
    OHOS::sptr<PA::IPinAuthInterface> paImpl(createPA());
    if (!uaImpl || !paImpl) {
        puts("USERIAM_HDI_IMPL_NULL");
        return 4;
    }

    auto uaStub = OHOS::HDI::ObjectCollector::GetInstance().GetOrNewObject(
        uaImpl, UA::IUserAuthInterface::GetDescriptor());
    auto paStub = OHOS::HDI::ObjectCollector::GetInstance().GetOrNewObject(
        paImpl, PA::IPinAuthInterface::GetDescriptor());
    if (!uaStub || !paStub) {
        printf("USERIAM_HDI_OBJCOLLECTOR_NULL ua=%p pa=%p\n", uaStub.GetRefPtr(), paStub.GetRefPtr());
        return 5;
    }

    auto registry = api.getRemote(5100);
    if (!registry || !api.setDesc(registry, "HDI.IServiceManager.V1_0")) {
        return 6;
    }

    int rcUa = 0, rcPa = 0;
    if (!svcMgr->GetService("user_auth_interface_service")) {
        rcUa = RegisterService(api, registry, "user_auth_interface_service",
            "ohos.hdi.user_auth.v4_1.IUserAuthInterface", uaStub);
    } else {
        puts("USERIAM_HDI_UA_ALREADY_REGISTERED=1");
    }
    if (!svcMgr->GetService("pin_auth_interface_service")) {
        rcPa = RegisterService(api, registry, "pin_auth_interface_service",
            "ohos.hdi.pin_auth.v3_0.IPinAuthInterface", paStub);
    } else {
        puts("USERIAM_HDI_PA_ALREADY_REGISTERED=1");
    }

    printf("USERIAM_HDI_READY rcUa=%d rcPa=%d uid=%d pid=%d\n", rcUa, rcPa, getuid(), getpid());
    if (rcUa != 0 || rcPa != 0) {
        return 7;
    }

    while (!g_stop) {
        sleep(1);
    }

    UnregisterService(api, registry, "pin_auth_interface_service");
    UnregisterService(api, registry, "user_auth_interface_service");
    _exit(0);
}
