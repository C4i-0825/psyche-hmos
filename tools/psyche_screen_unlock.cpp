// Self-contained HarmonyOS NEXT screenlock unlock helper for Xiaomi 12X (psyche).
// Avoids Clang CFI trap in libscreenlock_client.z.so by calling non-callback APIs
// (SetScreenLockDisabled / SendScreenLockEvent) and sending raw Binder IPC
// UNLOCK_SCREEN (code 4) + UNLOCK (code 3) directly to ScreenLockService (SA:3704).
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <new>
#include <pthread.h>
#include <string>
#include <unistd.h>

struct Sptr {
    void *ptr = nullptr;
    ~Sptr() {}
};
static_assert(sizeof(Sptr) == sizeof(void *));

static std::atomic<int> g_cb_result{-999};

static int on_remote_request(void *, uint32_t, void *, void *, void *) {
    g_cb_result.store(0);
    std::puts("PSYCHE_UNLOCK_CALLBACK_RECEIVED");
    return 0;
}

static void *make_ipc_stub(void *ipc_lib) {
    auto ctor = reinterpret_cast<void (*)(void *, std::u16string, bool)>(dlsym(ipc_lib,
        "_ZN4OHOS13IPCObjectStubC1ENSt3__h12basic_stringIDsNS1_11char_traitsIDsEENS1_9allocatorIDsEEEEb"));
    void *orig_req = dlsym(ipc_lib,
        "_ZN4OHOS13IPCObjectStub15OnRemoteRequestEjRNS_13MessageParcelES2_RNS_13MessageOptionE");
    if (!ctor || !orig_req) return nullptr;

    void *obj = ::operator new(4096);
    std::memset(obj, 0, 4096);
    std::u16string desc = u"OHOS.ScreenLock.ScreenLockCallbackInterface";
    ctor(obj, desc, false);
    auto **vtable = *reinterpret_cast<void ***>(obj);
    int slot = -1;
    for (int i = 0; i < 48; ++i) {
        if (vtable[i] == orig_req) { slot = i; break; }
    }
    if (slot < 0) return nullptr;
    alignas(16) static uintptr_t priv_vt[64];
    std::memcpy(priv_vt, reinterpret_cast<const char *>(vtable) - 32, sizeof(priv_vt));
    priv_vt[4 + slot] = reinterpret_cast<uintptr_t>(&on_remote_request);
    *reinterpret_cast<void ***>(obj) = reinterpret_cast<void **>(priv_vt + 4);
    std::printf("PSYCHE_UNLOCK_STUB_READY slot=%d\n", slot);
    return obj;
}

static int send_unlock_ipc(void *ipc, void *samgr_lib, void *stub, uint32_t code) {
    auto samgr_inst = reinterpret_cast<void *(*)()>(dlsym(samgr_lib,
        "_ZN4OHOS26SystemAbilityManagerClient11GetInstanceEv"));
    auto get_samgr = reinterpret_cast<Sptr (*)(void *)>(dlsym(samgr_lib,
        "_ZN4OHOS26SystemAbilityManagerClient23GetSystemAbilityManagerEv"));
    if (!samgr_inst || !get_samgr) return -10;
    Sptr samgr = get_samgr(samgr_inst());
    if (!samgr.ptr) return -11;

    // vtable[5] (+40) = CheckSystemAbility(int32_t saId) -> sptr<IRemoteObject>
    auto **svt = *reinterpret_cast<void ***>(samgr.ptr);
    auto check_sa = reinterpret_cast<Sptr (*)(void *, int32_t)>(svt[5]);
    Sptr remote = check_sa(samgr.ptr, 3704);
    if (!remote.ptr) return -12;

    auto mp_ctor = reinterpret_cast<void (*)(void *)>(dlsym(ipc, "_ZN4OHOS13MessageParcelC1Ev"));
    auto mp_dtor = reinterpret_cast<void (*)(void *)>(dlsym(ipc, "_ZN4OHOS13MessageParcelD1Ev"));
    auto write_tok = reinterpret_cast<bool (*)(void *, std::u16string)>(dlsym(ipc,
        "_ZN4OHOS13MessageParcel19WriteInterfaceTokenENSt3__h12basic_stringIDsNS1_11char_traitsIDsEENS1_9allocatorIDsEEEE"));
    auto write_obj = reinterpret_cast<bool (*)(void *, const Sptr &)>(dlsym(ipc,
        "_ZN4OHOS13MessageParcel17WriteRemoteObjectERKNS_4sptrINS_13IRemoteObjectEEE"));
    auto mo_ctor = reinterpret_cast<void (*)(void *, int, int)>(dlsym(ipc,
        "_ZN4OHOS13MessageOptionC1Eii"));
    auto read_int = reinterpret_cast<int32_t (*)(void *)>(dlsym(ipc, "_ZN4OHOS6Parcel9ReadInt32Ev"));
    if (!mp_ctor || !mp_dtor || !write_tok || !write_obj || !mo_ctor) return -13;

    alignas(16) uint8_t data[512]{}, reply[512]{}, opt[64]{};
    mp_ctor(data);
    mp_ctor(reply);
    mo_ctor(opt, 0 /* TF_SYNC */, 4);

    bool ok1 = write_tok(data, u"OHOS.ScreenLock.ScreenLockSystemAbilityInterface");
    Sptr stub_sptr{stub};
    bool ok2 = write_obj(data, stub_sptr);

    // IRemoteObject::SendRequest is vtable[1] (+8) in OHOS IPCObjectProxy
    auto **rvt = *reinterpret_cast<void ***>(remote.ptr);
    auto send_req = reinterpret_cast<int (*)(void *, uint32_t, void *, void *, void *)>(rvt[1]);
    int rc = -14;
    if (ok1 && ok2) {
        rc = send_req(remote.ptr, code, data, reply, opt);
        int32_t reply_code = read_int ? read_int(reply) : -1;
        std::printf("PSYCHE_UNLOCK_IPC code=%u send_rc=%d reply_rc=%d\n", code, rc, reply_code);
    } else {
        std::printf("PSYCHE_UNLOCK_IPC_WRITE_FAIL ok1=%d ok2=%d\n", ok1, ok2);
    }
    mp_dtor(reply);
    mp_dtor(data);
    return rc;
}

int main() {
    alarm(25);
    std::setbuf(stdout, nullptr);
    (void)freopen("/data/local/tmp/sheng-capture/unlock-request.txt", "w", stdout);
    std::setbuf(stdout, nullptr);

    void *sl = dlopen("/system/lib64/platformsdk/libscreenlock_client.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *ipc = dlopen("libipc_single.z.so", RTLD_NOW | RTLD_GLOBAL);
    void *samgr = dlopen("libsamgr_proxy.z.so", RTLD_NOW | RTLD_GLOBAL);
    if (!sl || !ipc || !samgr) {
        std::printf("PSYCHE_UNLOCK_DLOPEN_FAIL %s\n", dlerror());
        return 2;
    }

    auto get_inst = reinterpret_cast<Sptr (*)()>(dlsym(sl,
        "_ZN4OHOS10ScreenLock17ScreenLockManager11GetInstanceEv"));
    auto is_dev_locked = reinterpret_cast<int (*)(void *, int, bool &)>(dlsym(sl,
        "_ZN4OHOS10ScreenLock17ScreenLockManager14IsDeviceLockedEiRb"));
    auto is_scr_locked = reinterpret_cast<bool (*)(void *)>(dlsym(sl,
        "_ZN4OHOS10ScreenLock17ScreenLockManager14IsScreenLockedEv"));
    auto get_secure = reinterpret_cast<bool (*)(void *)>(dlsym(sl,
        "_ZN4OHOS10ScreenLock17ScreenLockManager9GetSecureEv"));
    auto set_disabled = reinterpret_cast<int (*)(void *, bool, int)>(dlsym(sl,
        "_ZN4OHOS10ScreenLock17ScreenLockManager21SetScreenLockDisabledEbi"));

    if (!get_inst || !is_scr_locked) {
        std::puts("PSYCHE_UNLOCK_MISSING_SL_SYMS");
        return 3;
    }

    Sptr mgr = get_inst();
    if (!mgr.ptr) {
        std::puts("PSYCHE_UNLOCK_NO_MGR");
        return 4;
    }

    bool dev_locked = false;
    int rc_dev = is_dev_locked ? is_dev_locked(mgr.ptr, 100, dev_locked) : -1;
    bool secure = get_secure ? get_secure(mgr.ptr) : false;
    bool locked = is_scr_locked(mgr.ptr);
    std::printf("PSYCHE_UNLOCK_STATE dev_rc=%d dev_locked=%d secure=%d screen_locked=%d uid=%d\n",
        rc_dev, dev_locked, secure, locked, getuid());

    if (!locked) {
        std::puts("SCREENLOCK_VERIFIED after=0 already_unlocked=1");
        return 0;
    }

    if (set_disabled) {
        int drc = set_disabled(mgr.ptr, true, 100);
        std::printf("PSYCHE_SET_SCREENLOCK_DISABLED rc=%d\n", drc);
    }

    auto set_threads = reinterpret_cast<bool (*)(int)>(dlsym(ipc,
        "_ZN4OHOS11IPCSkeleton19SetMaxWorkThreadNumEi"));
    auto join_thread = reinterpret_cast<void (*)()>(dlsym(ipc,
        "_ZN4OHOS11IPCSkeleton14JoinWorkThreadEv"));
    if (set_threads) set_threads(2);
    if (join_thread) {
        pthread_t th;
        if (pthread_create(&th, nullptr, [](void *fn) -> void * {
            reinterpret_cast<void (*)()>(fn)();
            return nullptr;
        }, reinterpret_cast<void *>(join_thread)) == 0) {
            pthread_detach(th);
        }
    }

    void *stub = make_ipc_stub(ipc);
    if (stub) {
        send_unlock_ipc(ipc, samgr, stub, 4 /* UNLOCK_SCREEN */);
        usleep(300000);
        if (is_scr_locked(mgr.ptr)) {
            send_unlock_ipc(ipc, samgr, stub, 3 /* UNLOCK */);
        }
    }

    for (int i = 0; i < 12; ++i) {
        sleep(1);
        locked = is_scr_locked(mgr.ptr);
        if (!locked) {
            std::printf("SCREENLOCK_VERIFIED after=0 cb=%d elapsed=%d\n", g_cb_result.load(), i + 1);
            return 0;
        }
    }
    std::printf("PSYCHE_UNLOCK_STILL_LOCKED locked=%d cb=%d\n", locked, g_cb_result.load());
    return 0;
}
