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
| **Location & Navigation (GNSS + Indoor Wi-Fi)** | Working | External SDX55M 5G modem (`psyche_sdx55_boot.c` Sahara/TFTP/DMS ONLINE + race fix), `QMI_LOC 0x00A7` XTRA3 ephemeris injection + `compat/bin/psyche-xtra-refresh.sh` auto-refresh, NMEA `$GxGGA` real outdoor fix (~5.5 m accuracy, up to 12 sats), plus Wi-Fi scan + self-learned AP database indoor positioning fallback (`tools/psyche_vendor_gnss_qmi.c`) — Amap outdoor & indoor blue dot verified |
| **Navigation Sensors (SLPI 8-Sensor HDI)** | Working | SM8250 SLPI (`subsys7`) + isolated `sscrpcd sensorspd` + QRTR Service 400 (`sns_client`) -> HarmonyOS Sensor HDI v3.1 (`tools/sensors/`, `SA:3601` + `SA:3602`): `lsm6dso` Accel & Gyro, `ak0991x` Magnetometer, Orientation, Gravity, 9-axis Rotation Vector, Game RV, Geomagnetic RV — live Amap heading arrow verified |
| **Bluetooth (QCA6390) & Huawei HiCar** | Working | QCA6390 BT 5.2 (`SA:1130`) + end-to-end wireless Huawei HiCar projection (video, audio, touch) |
| **Dual-Boot Menu & Boot Animation** | Working | Static zero-dependency DRM/KMS 1080×2400 graphical boot selector (`tools/psyche_bootmenu.c`, Vol+/Vol-/Power, safe UFS `sde` GPT slot switch to untouched Slot A Android) + official HarmonyOS NEXT boot animation (`libsheng_boot_vulkan.so`) |
| **Full Composite USB** | Working | 3-in-1 composite USB gadget (`VID_12D1&PID_5000`): MTP File Transfer + USB HDC (`ffs.hdc`) + CDC-ACM serial console with replug recovery (`compat/bin/psyche-usb-setup.sh`) |

## Next Steps

1. **Additional Sensors**: Add on-change `ambient_light` (`TMD3719ALSPRX`) and `pedometer` support to `tools/sensors/`.
2. **Offline Audit**: Always run `python3 tools/audit_stage3_offline.py` in WSL2 before rebooting.
