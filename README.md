# psyche-hmos — Xiaomi 12X (`psyche`) HarmonyOS NEXT Porting Workspace

Porting **HarmonyOS NEXT (ARM64 Phone Donor)** to **Xiaomi 12X (`psyche`, SM8250-AC / Snapdragon 870)** using a non-destructive Slot-B + `sda37` dual-boot architecture built on GitHub Actions.

## Safety Red Line (Dual-Boot)

- **Slot A (`boot_a`, `vendor_boot_a`, `dtbo_a`) + `sda36` (`userdata`, 210.4 GiB Android)**: **NEVER touch or format.** Always keep `fastboot set_active a` as default.
- **Slot B (`boot_b`, `vendor_boot_b`) + `sda37` (`darwin`, 14.0 GiB `ext4`, label `hmos`)**: Dedicated HarmonyOS NEXT boot & storage partition.

## Hardware Baseline (Verified on `7467981d`)

- **SoC**: Qualcomm SM8250-AC (Snapdragon 870, `kona`), Adreno 650 GPU
- **Panel**: 1080×2400 20:9 120Hz AMOLED (`qcom,mdss_dsi_l3a_mp_42_02_0a_dsc_cmd`)
- **Touch**: STMicroelectronics ST FTS (`st,spi`, `st_fts_l3a.ftb`)
- **USB Controller**: `a600000.dwc3`
- **Boot Image Format**: Android Boot Image **Header v3** (`boot_a`/`boot_b` 192 MiB + `vendor_boot_a`/`vendor_boot_b`)
- **Kernel Base**: Linux 4.19 CAF (`LineageOS/android_kernel_xiaomi_sm8250`, `lineage-24.0`)

## Roadmap

- **Stage 0 (Current)**: Build 4.19 kernel with EROFS + ConfigFS USB ACM + loop + binderfs via GitHub Actions; boot via `fastboot boot hmos-stage0-boot.img`, mount `sda37`, persist `dmesg` + device probe logs to `/hmos/logs/stage0-boot.log`, and expose USB CDC-ACM shell.
- **Stage 1**: Backport `AnyHarmonyOSNext` 5-file `compat/ipc` (`ace5_tokens`, `access_tokenid`, `binder`, `binder_alloc`, `private_api`) to 4.19; mount Phone Donor `system.img`/`sys_prod.img`/`vendor.img` from `sda37` via loop and `switch_root`.
- **Stage 2**: Graphical bring-up (1080×2400 Display VDI + Mesa Turnip A650 KGSL + Zink + ST FTS `evdev` touch bridge).
- **Stage 3**: Wi-Fi (QCA6390), Audio (SM8250 TinyALSA / Bionic Sidecar), battery/charging, and native HarmonyOS NEXT `.hap` app execution.
