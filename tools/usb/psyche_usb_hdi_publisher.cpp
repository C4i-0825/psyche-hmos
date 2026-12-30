#include "object_collector.h"
#include "iservmgr_hdi.h"
#include "hdf_remote_service.h"
#include "hdf_device_class.h"
#include "message_parcel.h"
#include "hdi_base.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <semaphore.h>
#include <signal.h>
#include <string>
#include <unistd.h>

extern "C" int SetParameter(const char *key, const char *value);

using namespace OHOS;

namespace {

constexpr char DEV_SERVICE_NAME[] = "usb_device_interface_service";
constexpr char DEV_DESCRIPTOR[]   = "ohos.hdi.usb.v2_1.IUsbDeviceInterface";
constexpr char16_t DEV_DESCRIPTOR_U16[] = u"ohos.hdi.usb.v2_1.IUsbDeviceInterface";

constexpr char PORT_SERVICE_NAME[] = "usb_port_interface_service";
constexpr char PORT_DESCRIPTOR[]   = "ohos.hdi.usb.v2_0.IUsbPortInterface";
constexpr char16_t PORT_DESCRIPTOR_U16[] = u"ohos.hdi.usb.v2_0.IUsbPortInterface";

volatile sig_atomic_t g_stopping = 0;
sem_t g_stopWake;

void StopSignal(int) {
    int saved = errno;
    g_stopping = 1;
    sem_post(&g_stopWake);
    errno = saved;
}

struct RegistryApi {
    HdfRemoteService *(*getRemote)(int32_t) = nullptr;
    bool (*setDesc)(HdfRemoteService *, const char *) = nullptr;
    bool (*writeToken)(HdfRemoteService *, HdfSBuf *) = nullptr;
    HdfSBuf *(*obtain)(HdfSbufType) = nullptr;
    void (*recycle)(HdfSBuf *) = nullptr;
    bool (*writeString)(HdfSBuf *, const char *) = nullptr;
    bool (*writeU16)(HdfSBuf *, uint16_t) = nullptr;
    bool (*writeU32)(HdfSBuf *, uint32_t) = nullptr;
    int32_t (*toParcel)(HdfSBuf *, MessageParcel **) = nullptr;

    bool Load() {
#define LOAD_SYM(m, s) *reinterpret_cast<void **>(&(m)) = dlsym(RTLD_DEFAULT, s); if ((m) == nullptr) return false
        LOAD_SYM(getRemote, "HdfRemoteServiceGet");
        LOAD_SYM(setDesc, "HdfRemoteServiceSetInterfaceDesc");
        LOAD_SYM(writeToken, "HdfRemoteServiceWriteInterfaceToken");
        LOAD_SYM(obtain, "HdfSbufTypedObtain");
        LOAD_SYM(recycle, "HdfSbufRecycle");
        LOAD_SYM(writeString, "HdfSbufWriteString");
        LOAD_SYM(writeU16, "HdfSbufWriteUint16");
        LOAD_SYM(writeU32, "HdfSbufWriteUint32");
        LOAD_SYM(toParcel, "SbufToParcel");
#undef LOAD_SYM
        return true;
    }

    int32_t Publish(HdfRemoteService *registry, const char *svcName, const char *desc,
                    const sptr<IRemoteObject> &stub) {
        HdfSBuf *data = obtain(SBUF_IPC);
        HdfSBuf *reply = obtain(SBUF_IPC);
        MessageParcel *parcel = nullptr;
        bool valid = data != nullptr && reply != nullptr && writeToken(registry, data) &&
            writeString(data, svcName) && writeU16(data, DEVICE_CLASS_USB) &&
            writeU32(data, 0) && toParcel(data, &parcel) == 0 && parcel != nullptr &&
            parcel->WriteRemoteObject(stub) && writeString(data, "") &&
            writeString(data, desc);
        int32_t rc = valid ? registry->dispatcher->Dispatch(registry, 1, data, reply) : HDF_FAILURE;
        if (data != nullptr) recycle(data);
        if (reply != nullptr) recycle(reply);
        return rc;
    }

    int32_t Unpublish(HdfRemoteService *registry, const char *svcName) {
        HdfSBuf *data = obtain(SBUF_IPC);
        HdfSBuf *reply = obtain(SBUF_IPC);
        bool valid = data != nullptr && reply != nullptr && writeToken(registry, data) &&
            writeString(data, svcName);
        int32_t rc = valid ? registry->dispatcher->Dispatch(registry, 8, data, reply) : HDF_FAILURE;
        if (data != nullptr) recycle(data);
        if (reply != nullptr) recycle(reply);
        return rc;
    }
};

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (sem_init(&g_stopWake, 0, 0) != 0) return 12;
    struct sigaction act{};
    act.sa_handler = StopSignal;
    sigemptyset(&act.sa_mask);
    sigaction(SIGTERM, &act, nullptr);
    sigaction(SIGINT, &act, nullptr);

    void *hdfIpc = dlopen("/system/lib64/chipset-pub-sdk/libhdf_ipc_adapter.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *hdfUtils = dlopen("/system/lib64/chipset-pub-sdk/libhdf_utils.z.so", RTLD_NOW | RTLD_GLOBAL);
    (void)hdfIpc; (void)hdfUtils;

    RegistryApi api;
    if (!api.Load()) {
        std::puts("[usb-hdi] HDF symbols missing");
        return 4;
    }

    auto registry = api.getRemote(5100);
    if (registry == nullptr || !api.setDesc(registry, "HDI.IServiceManager.V1_0")) {
        std::puts("[usb-hdi] Failed to connect HDI.IServiceManager.V1_0");
        return 7;
    }

    /* 0. Initialize USB PNP manager (DdkListenerMgr + netlink uevent + accessory uevent) */
    void *pnpMgr = dlopen("/vendor/lib64/libusb_pnp_manager.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!pnpMgr) {
        std::printf("[usb-hdi] dlopen libusb_pnp_manager.z.so failed: %s\n", dlerror());
    } else {
        using InitStrFn = int32_t (*)(const char *);
        using InitVoidFn = int32_t (*)();
        auto fnDevMgrInit = reinterpret_cast<InitStrFn>(dlsym(RTLD_DEFAULT, "DdkDevMgrInit"));
        auto fnListenerInit = reinterpret_cast<InitVoidFn>(dlsym(RTLD_DEFAULT, "DdkListenerMgrInit"));
        auto fnUeventInit = reinterpret_cast<InitStrFn>(dlsym(RTLD_DEFAULT, "DdkUeventInit"));
        auto fnAccUeventInit = reinterpret_cast<InitStrFn>(dlsym(RTLD_DEFAULT, "UsbAccessoryUeventInit"));
        auto fnStartUevent = reinterpret_cast<InitVoidFn>(dlsym(RTLD_DEFAULT, "UsbPnpManagerStartUeventThread"));
        auto fnPnpHandle = reinterpret_cast<InitVoidFn>(dlsym(RTLD_DEFAULT, "UsbDdkPnpLoaderEventHandle"));

        if (fnDevMgrInit) {
            std::printf("[usb-hdi] DdkDevMgrInit rc=%d\n",
                fnDevMgrInit("/sys/devices/virtual/android_usb/android0/state"));
        }
        if (fnListenerInit) {
            std::printf("[usb-hdi] DdkListenerMgrInit rc=%d\n", fnListenerInit());
        } else {
            std::puts("[usb-hdi] WARN: DdkListenerMgrInit not found");
        }
        if (fnUeventInit) {
            std::printf("[usb-hdi] DdkUeventInit rc=%d\n",
                fnUeventInit("/devices/virtual/android_usb/android0"));
        }
        if (fnAccUeventInit) {
            std::printf("[usb-hdi] UsbAccessoryUeventInit rc=%d\n",
                fnAccUeventInit("/devices/virtual/misc/usb_accessory"));
        }
        if (fnStartUevent) {
            std::printf("[usb-hdi] UsbPnpManagerStartUeventThread rc=%d\n", fnStartUevent());
        }
        if (fnPnpHandle) {
            std::printf("[usb-hdi] UsbDdkPnpLoaderEventHandle rc=%d\n", fnPnpHandle());
        }
    }

    /* 1. Load & publish usb_device_interface_service (V2.1) */
    void *devDriver = dlopen("/vendor/lib64/libusb_device_driver.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!devDriver) {
        std::printf("[usb-hdi] dlopen libusb_device_driver.z.so failed: %s\n", dlerror());
        return 3;
    }
    using HdiFactory = HDI::HdiBase *(*)();
    auto devCreate = reinterpret_cast<HdiFactory>(dlsym(RTLD_DEFAULT, "UsbDeviceInterfaceImplGetInstance"));
    if (!devCreate) {
        std::puts("[usb-hdi] UsbDeviceInterfaceImplGetInstance not found");
        return 5;
    }
    sptr<HDI::HdiBase> devImpl = devCreate();
    if (devImpl == nullptr) {
        std::puts("[usb-hdi] devImpl is null");
        return 5;
    }
    using StaticVoidFn = int32_t (*)();
    auto devInit = reinterpret_cast<StaticVoidFn>(
        dlsym(RTLD_DEFAULT, "_ZN4OHOS3HDI3Usb4V2_113UsbDeviceImpl15UsbdEventHandleEv"));
    if (devInit) {
        int32_t irc = devInit();
        std::printf("[usb-hdi] UsbDeviceImpl::UsbdEventHandle() rc=%d\n", irc);
    }
    auto devStub = HDI::ObjectCollector::GetInstance().GetOrNewObject(devImpl, DEV_DESCRIPTOR_U16);
    if (devStub == nullptr) {
        std::puts("[usb-hdi] GetOrNewObject(usb_device V2_1) failed");
        return 6;
    }
    int32_t rcDev = api.Publish(registry, DEV_SERVICE_NAME, DEV_DESCRIPTOR, devStub);
    std::printf("[usb-hdi] PUBLISH %s rc=%d\n", DEV_SERVICE_NAME, rcDev);

    /* 2. Optionally load & publish usb_port_interface_service (V2.0) */
    bool portPublished = false;
    void *portDriver = dlopen("/vendor/lib64/libusb_port_driver.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (portDriver) {
        auto portCreate = reinterpret_cast<HdiFactory>(dlsym(RTLD_DEFAULT, "UsbPortInterfaceImplGetInstance"));
        if (portCreate) {
            sptr<HDI::HdiBase> portImpl = portCreate();
            if (portImpl != nullptr) {
                auto portStub = HDI::ObjectCollector::GetInstance().GetOrNewObject(portImpl, PORT_DESCRIPTOR_U16);
                if (portStub != nullptr) {
                    int32_t rcPort = api.Publish(registry, PORT_SERVICE_NAME, PORT_DESCRIPTOR, portStub);
                    std::printf("[usb-hdi] PUBLISH %s rc=%d\n", PORT_SERVICE_NAME, rcPort);
                    portPublished = (rcPort == HDF_SUCCESS);
                }
            }
        }
    }

    if (rcDev != HDF_SUCCESS) return 8;

    while (!g_stopping) {
        if (sem_wait(&g_stopWake) != 0 && errno != EINTR) break;
    }
    api.Unpublish(registry, DEV_SERVICE_NAME);
    if (portPublished) api.Unpublish(registry, PORT_SERVICE_NAME);
    _exit(0);
}
