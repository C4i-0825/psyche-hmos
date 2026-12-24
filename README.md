# psyche-hmos — Xiaomi 12X (`psyche`) HarmonyOS NEXT Porting Workspace

Porting **HarmonyOS NEXT (`CMM-AL00`, `7.0.0.111(SP12)`)** to **Xiaomi 12X (`psyche`, SM8250-AC / Snapdragon 870)** using a non-destructive `fastboot boot` + `sda37` dual-boot architecture.

## Safety Red Line (Dual-Boot)

- **Slot A (`boot_a`, `vendor_boot_a`, `dtbo_a`) + `sda36` (`userdata`, Android HyperOS 3)**: **NEVER modify, flash, or format.** Always enforce `fastboot set_active a`.
- **HarmonyOS Storage**: Dedicated `sda37` (`ext4`) partition; booted cleanly via `fastboot boot hmos-stage3-boot.img`.
- **Repository Policy**: Only open-source kernel configs, compat scripts, C/C++ shims/bridges, and documentation are tracked in Git. Proprietary Huawei/Xiaomi firmware blobs, donor images, and `release-*/` staging artifacts are excluded via `.gitignore`.

## Hardware Baseline (Verified on `7467981d`)

- **SoC**: Qualcomm SM8250-AC (Snapdragon 870, `kona`), Adreno 650 GPU (Mesa Turnip + Zink)
- **Panel**: 1080×2400 20:9 OLED (`440dpi`, center punch-hole cutout)
- **Touch**: STMicroelectronics ST FTS (`evdev` bridge)
- **Wi-Fi / BT**: Qualcomm QCA6390 (`qcacld-3.0` PCIe Wi-Fi + GENI UART `/dev/ttyHS0` BT 5.2)
- **Audio**: SM8250 ADSP (`kona-mtp-snd-card`) + Cirrus Logic CS35L41 stereo speakers
- **Haptics**: Awinic `aw8697` X-axis linear motor (SRAM waveform + tuned CONT fallback)
- **Kernel Base**: Linux 4.19 CAF (`LineageOS/android_kernel_xiaomi_sm8250`) with HarmonyOS `access_token_id` + `binderfs` + `erofs`

## Verified Working Status (Live Hardware)

| Subsystem | Status | Implementation Highlights |
| --- | --- | --- |
| **Desktop & Graphics** | Working | 1080×2400 `com.ohos.sceneboard`, Mesa Turnip A650 + Zink, Vulkan/GLESv2, 440dpi cutout, About Phone (Xiaomi 12X / 2112123AC / Snapdragon 870 / 8 GB / 64 GB) |
| **Wi-Fi & Networking** | Working | QCA6390 `wlan0`, `psyche_qrtr_ns`, `wifi_host` + `wpa_host` + `wifi_manager_service`, DHCP/DNS, `netsysnative` + `netmanager` |
| **Browser & Web Video** | Working | `nwebspawn` (sandbox PID-ns fix) + Mesa 25.0.1 EGL/Zink webpage rendering and web video playback |
| **Audio & Volume HUD** | Working | `psyche_pd_mapper` + SM8250 ADSP boot (`kona-mtp-snd-card`), stereo speakers, `SCBVolumePanel` volume keys |
| **Battery & Time** | Working | Real battery reporting (`SA:3302`), NTP time sync (`libpsyche_time_shim.so`), USB wakelock (`psyche_usb`) |
| **Haptics (`aw8697`)** | Working | `tools/psyche_vibrator_vdi.cpp` + factory `aw8697_haptic.bin` SRAM waveforms + tuned CONT fallback |
| **Lockscreen & PIN** | Working | Normal `SCBScreenLock` UI + pure-software OpenSSL `UserAuth 4.1` & `PinAuth 3.0` (`tools/psyche_useriam_hdi_publisher.cpp`, 96-byte HarmonyOS 7.0 Scrypt+SHA256 verification) |
| **App Installation** | Working | `tools/psyche_bundle_cli.c` (`INSTALL_BUNDLE` init service) + `tools/psyche_installs_shim.c` (Linux 4.19 `faccessat(AT_SYMLINK_NOFOLLOW)` compat shim fixing `9568356`) — **27/27** offline `/preload/app/` apps installed cleanly; wireless `hdcd` (TCP 5555) live |
| **HUKS (`SA:3510`)** | Working | Pure-software OpenSSL HUKS engine + passthrough HDI 1.2 (`SA:3510 READY`), enabling AppGallery app browsing |
| **Location (`locationhub`)** | Partial | `SA:2802 / 2804 / 2805` online; hardware satellite GNSS lives in external SDX55 modem (`esoc0`) |
| **Bluetooth (QCA6390)** | In Progress | `tools/psyche_qca6390_bt_bridge.c` powers on QCA6390 via `/dev/btpower` (`0xbfad`), downloads `htbtfw20.tlv` + `htnv20.bin` at 3 Mbps, passes `HCI_Reset`; `hci_interface_service` (`RC=0`) & `SA:1130` online; UI toggle enable path under investigation |

## Next Steps

1. **Bluetooth UI Toggle**: Capture `hilog` on `bluetooth_service` (`SA:1130`) / `psyche_bt_bridge` when toggling BT in Settings to complete end-to-end scanning & pairing.
2. **AppGallery Install Flow**: Diagnose why AppGallery browses apps cleanly after `SA:3510` HUKS bring-up but blocks on install (likely HMS account / cloud attestation or download-install service).
3. **Offline Audit**: Always run `python3 tools/audit_stage3_offline.py` in WSL2 before rebooting.
