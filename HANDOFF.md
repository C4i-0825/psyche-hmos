# Xiaomi 12X (`psyche`) HarmonyOS NEXT Port — AI Handoff Guide

This document provides complete, verified context so another AI agent can immediately continue debugging and feature bring-up on the user's **Xiaomi 12X (`psyche`, SM8250-AC / Snapdragon 870, serial `7467981d`)** running **HarmonyOS NEXT (`CMM-AL00`, `7.0.0.111(SP12)`)** without repeating solved work.

---

## 1. Non-Negotiable Safety & Policy Rules

1. **Dual-Boot Red Line**:
   - **NEVER** flash, modify, or erase Slot A (`boot_a`, `vendor_boot_a`, `dtbo_a`), `super`/`vendor_a`, or `sda36` (`userdata`, Android HyperOS 3).
   - Always enforce `fastboot set_active a` before booting HarmonyOS via `fastboot boot release-stage3/hmos-stage3-boot.img`.
2. **Git / Licensing Red Line**:
   - **NEVER** commit proprietary Huawei/Xiaomi binaries, donor images, firmware blobs, `release-*/`, `vendor-ref/`, or `local-backup/` to GitHub (`https://github.com/C4i-0825/psyche-hmos`).
3. **Security / Integrity Red Line**:
   - **NEVER** patch or bypass HarmonyOS HAP signature verification (`libhapverify.z.so`), permission checks, or forge/spoof Huawei hardware TEE attestation certificates.
4. **UX Red Line**:
   - **NEVER** play unannounced audio test tones on the phone.

---

## 2. Environment, Paths & Daily Workflow

- **Repository**: `c:\Users\heqin\Desktop\12xios\psyche-hmos` (Windows 11 + PowerShell 5.1 + WSL2 Ubuntu)
- **Staging Dir**: `c:\Users\heqin\Desktop\12xios\psyche-hmos\release-stage3`
- **Reference Port**: `c:\Users\heqin\Desktop\12xios\psyche-hmos\vendor-ref\anyhmos_xiaomi_sheng`
- **Boot Image**: `c:\Users\heqin\Desktop\12xios\psyche-hmos\release-stage3\hmos-stage3-boot.img`
- **Fastboot**: `C:\Users\heqin\.gemini\antigravity\brain\57ff2e99-91c9-47a7-a1d5-5f145a3317b1\scratch\platform-tools\fastboot.exe`
- **GitHub CLI (`gh`)**: `C:\Users\heqin\.gemini\antigravity\brain\57ff2e99-91c9-47a7-a1d5-5f145a3317b1\scratch\gh\bin\gh.exe`
  - Push from WSL2 using Windows credential helper:
    ```bash
    git -c credential.helper='!/mnt/c/Users/heqin/.gemini/antigravity/brain/57ff2e99-91c9-47a7-a1d5-5f145a3317b1/scratch/gh/bin/gh.exe auth git-credential' push origin main
    ```
- **Network**: Phone WLAN IP `10.130.156.74`, PC WLAN IP `10.130.29.23`
- **Device UDID** (`bm get --udid`): `D1C8E5F4387431E95D113903AE703B789CB757C6B9970332072D59D4B673A79B`
- **COM6 Serial Shell**:
  - Open via PowerShell 5.1 `[System.IO.Ports.SerialPort] COM6,115200,None,8,one` (`ReadTimeout=1500; WriteTimeout=1500`).
  - Phone holds `echo psyche_usb > /sys/power/wake_lock` in `psyche-start-desktop.sh` so COM6 stays responsive even while screen is off/locked.
  - **Warning**: COM6 `sh` has no job control (`Ctrl-C` does NOT kill foreground processes). Always guard foreground hardware tests with `alarm(15)` / `timeout`!
- **Fast File Deployment (LAN HTTP ~3 MB/s)**:
  - Start temporary `py -3 -m http.server 18099 --bind 0.0.0.0 --directory <dir>` on PC, then on COM6 run `/compat/bin/busybox wget -O /compat/<dst> http://10.130.29.23:18099/<src>`.
- **Unattended Reboot into HarmonyOS**:
  - Run `sync; /compat/bin/reboot_bl` on COM6 -> wait for `fastboot devices` (`7467981d`) -> `fastboot set_active a` -> `fastboot boot hmos-stage3-boot.img`.
- **Persistent Boot Script Path**:
  - `ramdisk/init` executes `/hmos-store/compat/autorun.sh` (mounted at `/compat/autorun.sh` live). Always keep `release-stage3/compat/autorun.sh`, `compat/psyche-autorun.sh`, and live `/compat/autorun.sh` in sync.
- **Mandatory Pre-Reboot Audit**:
  - `wsl -u root -e python3 /mnt/c/Users/heqin/Desktop/12xios/psyche-hmos/tools/audit_stage3_offline.py` (must report `AUDIT PASSED 100%: 0 errors`).

### WSL2 Build Toolchain (`wsl -u root`)
- **OHOS NDK**: `/root/ohos-sdk/linux/native` (`clang`/`clang++` with `--target=aarch64-linux-ohos --sysroot=/root/ohos-sdk/linux/native/sysroot`)
- **Critical C++ ABI Rule**: CMM donor libraries use `std::__h`, whereas NDK defaults to `std::__n1`. For any C++ binary calling CMM `libhdi.z.so` / `libipc_single.z.so` / `libutils.z.so`, ALWAYS pass:
  - `-nostdlib++ -include /root/sheng-local-build/compat/platform/platform_cpp_config.h` and link `/root/useriam-link/libc++.so`.
- **Real CMM Link Libraries**: `/root/useriam-link/` (`libcrypto_openssl.z.so`, `libsec_shared.z.so`, `libhdf_utils.z.so`, `libhdi.z.so`, `libipc_single.z.so`, `libutils.z.so`, `libhilog.so`, `libbegetutil.z.so`, `libc++.so`)
- **OpenHarmony Sources**: `/root/hmos-deps/source/` (`drivers_interface`, `drivers_peripheral`, `security_huks`, `drivers_hdf_core`, `communication_ipc`, `commonlibrary_c_utils`, `hiviewdfx_hilog`)
- **Host `hdi-gen`**: `/root/hdi-gen-build/hdi-gen`
- **Build Workdirs**: `/root/useriam-build/` (UserAuth 4.1 + PinAuth 3.0), `/root/huks-build/` (HUKS HDI 1.2 + OpenSSL engine), `/root/psyche-kernel-419/` (SM8250 4.19 kernel)

---

## 3. Verified Working Baseline (Do Not Regress)

- **Desktop & Display**: 1080×2400 OLED (`com.ohos.sceneboard`), 440dpi cutout, Mesa Turnip A650 + Zink, About Phone (`Xiaomi 12X / 2112123AC / Snapdragon 870 / 8 GB / 64 GB`).
- **Wi-Fi & Browser**: QCA6390 `wlan0` (`10.130.156.74`), `nwebspawn` (PID-ns removed from `appdata-sandbox.json`), webpage rendering + web video playback.
- **Audio & Battery & Time**: SM8250 ADSP (`kona-mtp-snd-card`), stereo speakers, `SCBVolumePanel`, real battery (`SA:3302`), NTP sync (`libpsyche_time_shim.so`).
- **Haptics**: `tools/psyche_vibrator_vdi.cpp` + factory `/compat/firmware/aw8697_haptic.bin` SRAM waveforms + tuned CONT fallback (`cont_drv = 96 120`, `cont_num_brk = 3`).
- **Lockscreen & PIN**: Normal `SCBScreenLock` UI (`/data/service/el1/public/screenlock/screenlock_state.xml` -> `<bool key="100" value="false"/>`) + pure-software OpenSSL `UserAuth 4.1` & `PinAuth 3.0` accepting HarmonyOS 7.0's 96-byte `pinData` (`64B Scrypt || 32B SHA256`).
- **Offline App Installation & Wireless HDC**:
  - `tools/psyche_bundle_cli.c` (init-launched with `INSTALL_BUNDLE` token).
  - `tools/psyche_installs_shim.c` (compiled into `libsheng_el5_unavailable.so`, preloaded into `installs`) fixes Linux 4.19 missing `SYS_faccessat2` (`faccessat(..., AT_SYMLINK_NOFOLLOW)` -> `EINVAL`, which previously caused `code:9568356 installd rename dir failed` on all apps with `resources/resfile/`).
  - **27/27** official pre-signed apps in `/preload/app/` installed with 0 failures (`/data` has ~40 GB free).
  - Official wireless `hdcd` listening on `10.130.156.74:5555` (`TcpTestSucceeded = True`).
- **Bluetooth (QCA6390) — FIXED 2026-12-24**:
  - Settings toggle turns ON, adapter scans, BR discovery results arrive (`BR OnDiscoveryResult`, btsnoop grows).
  - Requires **4 pieces** now in place at cold boot (all in `release-stage3/compat` and live `/compat` on sda37):
    1. `psyche_bt_bridge` (fixed binary, `tools/psyche_qca6390_bt_bridge.c`) — idle non-blocking UART reads (`EAGAIN`) now poll+wait instead of treating as disconnect (this bug made the bridge `shutdown()` the socket right after init → HDI `write failed err` → switch bounced).
    2. `psyche_bluetooth_hdi` (`native_bt_hdi_publisher_v136 --serve`) — uid `blue_host` (3021).
    3. `bluetooth_service` (SA:1130) — starts after HDI is published (via `psyche.debug.start.bluetooth` job).
    4. **`fusion_connectivity_manager_ext` (FCM, SA:1191)** — HarmonyOS 7 Settings toggles Bluetooth through `FcmFwk` → SA 1191, NOT directly through SA 1130. Without it Settings logs `FcmFwk: GetRemoteProxy failed is nullptr` / `FusionBluetoothSwitchController enable or disable failed` and the switch bounces before bluetooth_service is ever called.
  - Boot-time prep required (now in `psyche-start-desktop.sh`): dirs `/data/vendor/bluetooth` (3021:1002 0770, `btmac.txt` = `92:63:50:82:58:12` 0660), `/data/log/bt` (1002), `/data/service/el1/public/fcm` (7035 0700), `/data/service/el2/public/bluetooth` (1002 0770), param `vendor.setup_mpxx_dir_mode=success`.
  - `psyche-init.cfg` job `param:psyche-bluetooth-start` starts bridge → HDI → bluetooth_service → `fusion_connectivity_manager_ext` and creates the fcm dir.
  - BT BD_ADDR is synthetic (NVM tag 2 was zero): `92:63:50:82:58:12` (matches `btmac.txt`). Real persist `.bt_nv.bin` was not read (`/dev/sdf7` here is not ext4 — partition layout differs from sheng).
  - `softbus_server` is NOT started yet (not needed for BT toggle/scan; can be added later for DSoftBus features if needed).
  - Pure-C rebuild fallback when WSL is blocked: Zig at `.workbuddy/tmp/zig-windows-x86_64-0.13.0/zig.exe` → `zig cc -target aarch64-linux-musl -O2 -static -pthread <src.c> -o <out>` (static musl runs on the 4.19 kernel).
- **Pure-Software HUKS (`SA:3510`)**:
  - Built from `/root/hmos-deps/source/security_huks` + `drivers_peripheral/huks/hdi_service` (`/root/huks-build/build_huks2.py` + `hks_psyche_glue.c`), bind-mounted at `/vendor/lib64/passthrough/libhuks_hdi_service_1.2.z.so` -> `libhuks_engine_core_standard.z.so`.
  - Cold-boots cleanly (`NATIVE_SA_READY id=3510`) and unblocked AppGallery app browsing!

---

## 4. Priority Follow-Up Work & Exact Debugging Playbooks

### Task 1 (DONE ✅ 2026-12-24): Bluetooth UI Toggle & Scanning (`蓝牙点不开`) — FIXED
**Verified on hardware cold boot**: Settings switch turns ON, adapter enters discoverable/scanning, HCI discovery results arrive, btsnoop grows; a second cold boot preserved the fix.

**Two root causes fixed**:
1. **Bridge closed the session immediately after init**: `/dev/ttyHS0` is opened `O_NONBLOCK`, so `uart_to_sock_thread` → `read_h4_packet()` got `EAGAIN` on an idle UART, returned `-1`, and `shutdown()` the Unix socket. HDI then failed its first `SendHciPacket` (`write failed err`, `hci_transmit fail`), leaving a `read fd readLen = 0` spin loop in the HDI publisher that flooded hilog (~6 MB/s) and made the switch bounce.
   - Fixed in `tools/psyche_qca6390_bt_bridge.c`: on `EAGAIN/EWOULDBLOCK` poll(fd, POLLIN, 1000) and retry (also checks `g_stop`).
   - Rebuilt as static aarch64-musl (`psyche_bt_bridge`, md5 `6520a8206f5efb70736152dd281da220`), deployed to `/compat/bin/psyche_bt_bridge` and `release-stage3/compat/bin/psyche_bt_bridge` (old binary kept on device as `psyche_bt_bridge.orig`).
2. **Missing FusionConnectivityManager service (SA:1191)**: HarmonyOS 7 Settings toggles BT through `FcmFwk` → `fusion_connectivity_manager_ext` (SA 1191), not directly SA 1130. The service was never defined in `psyche-init.cfg`, so Settings logged `FcmFwk: GetRemoteProxy failed is nullptr` / `FusionBluetoothSwitchController enable or disable failed` and bounced before `bluetooth_service` was called.
   - Added `fusion_connectivity_manager_ext` service definition (from sheng reference) to `psyche-init.cfg` (both `release-stage3/compat/etc/` and `compat/etc/`), plus `mkdir /data/service/el1/public/fcm 0700 fusion_connectivity_manager_ext fusion_connectivity_manager_ext` and `start fusion_connectivity_manager_ext` in the `param:psyche-bluetooth-start` job.
   - Boot-time dirs/MAC/param prep added to `psyche-start-desktop.sh` (both copies).

**Caveat / follow-up if touching BT again**: `psyche-init.cfg` is installed at boot by `autorun.sh` to `$ROOT/system/etc/init.cfg`, so config changes need a `reboot_bl` + `fastboot boot` cycle. The bridge is a static aarch64-musl binary (pure Linux syscalls: pthread/termios/poll), no OHOS libs. `softbus_server` is still not started (not required for BT).

---

### Task 2 (Now Highest Priority): AppGallery App Install / Update (`应用市场能够刷出应用，但是不能够安装`)
**What already works**:
- Pure-software HUKS (`SA:3510`) unblocked AppGallery startup and app list browsing.

**Exact next steps**:
1. Clear logs (`hilog -r`), have user tap **安装 / 更新** on any free app in AppGallery, then capture:
   ```sh
   hilog -x | grep -iE 'AppGallery|download-install|C01120|BMS|HUKS|HUKS_EXT|huaweiid|OUCS|install_bundle|code_sign' | tail -n 80
   ```
2. **Check two known suspects immediately**:
   - **Suspect A (`HUKS_EXT`)**: In `huks_service`, `/vendor/lib64/passthrough/libhuks_ext_hdi_service_1.1.z.so` still loads Huawei TEE `libhuks_ca_hdi.z.so` and loops `libteec_vendor: connect() failed, errno=111`. Check if AppGallery calls `HUKS_EXT` or if `HUKS` key operations fail due to missing `/data/service/el1/public/huks_service` permissions (`huks_server:huks_server`).
   - **Suspect B (AppGallery Download/Install Service or Cloud Attestation)**: Check whether AppGallery fails locally (e.g. missing SA like `download_server` / `request_service` / `accountmgr` / `cert_manager_service` — fixable!) OR fails on Huawei cloud-side device attestation / Huawei ID login (hardware-enforced by Huawei servers; report honestly if cloud-blocked, do NOT spoof attestation).

---

### Task 3: Network Location (`locationhub SA:2803`) & Hardware GPS
- `SA:2802` (locator), `SA:2804` (passive), `SA:2805` (geocode) are already `READY`.
- `SA:2803` (`liblbsservice_network.z.so`) reported `unavailable` — inspect `hilog -x | grep -iE 'locationhub|2803|network_ability'` to see why `SA:2803` didn't register (likely expects a network location provider app or `wifi_manager_service` ready before `locationhub`).
- Hardware satellite GPS (GNSS) lives inside the external **SDX55 5G modem (`esoc0`)** — requires full external modem bring-up + QMI LOC + `gnss_interface_service` HDI (major multi-subsystem task, comparable to cellular/5G).

---

### Task 4: CoolApk (`c001apk`) & Sideloading Unsigned `.hap`s
- Latest community ArkTS CoolApk client is already downloaded at `release-stage3/c001apk-ohos-1.3.6-unsigned.hap`.
- Wireless `hdcd` is already live on `10.130.156.74:5555`.
- User can sign & install on PC (no Huawei account needed on the phone!) using `likuai2010/auto-installer` with their Huawei Developer account and device UDID `D1C8E5F4387431E95D113903AE703B789CB757C6B9970332072D59D4B673A79B`.
- Any already-signed `.hap` can also be installed directly via `/compat/bin/psyche_bundle_cli` (`echo 'install-file <name>.hap' > /data/local/tmp/psyche-bundle-request.txt` + toggle `psyche.debug.start.bundle_cli`).
