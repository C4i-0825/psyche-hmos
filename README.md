# psyche-hmos — 小米 12X (`psyche`) 鸿蒙 NEXT 移植项目

将 **HarmonyOS NEXT（`CMM-AL00`, `7.0.0.111(SP12)`）** 移植至 **小米 12X（`psyche`，高通 SM8250-AC / 骁龙 870）**，采用无损双系统架构（独立 `boot_b` 引导 + 专用 `sda37` 分区），完整保留原版安卓 HyperOS。

## 双系统安全红线

- **槽 A（`boot_a` / `vendor_boot_a` / `dtbo_a`）与 `sda36`（原版安卓 `userdata`）**：**绝不修改、绝不刷写、绝不格式化**，保证原版安卓始终可无损回退。
- **鸿蒙存储与引导**：使用独立 `sda37`（`ext4`）分区承载系统与数据；通过刷入 `boot_b` 的图形化双系统引导菜单（`hmos-stage3-dualboot.img`）在开机时选择进入 **HarmonyOS NEXT** 或切换回原版 **Android**。
- **仓库策略**：Git 仅跟踪开源内核配置、兼容脚本、C/C++ 桥接与 HDI 服务源码及文档；华为/小米专有固件与大镜像均通过 `.gitignore` 排除。

## 硬件基线（实机 `7467981d` 验证）

- **SoC**：高通 SM8250-AC（骁龙 870，`kona`），Adreno 650 GPU（Mesa Turnip + Zink）
- **屏幕**：1080×2400 20:9 OLED（`440dpi`，居中挖孔适配）
- **触控**：意法半导体 ST FTS（`evdev` 桥接）
- **Wi-Fi / 蓝牙**：高通 QCA6390（`qcacld-3.0` PCIe Wi-Fi + GENI UART `/dev/ttyHS0` 蓝牙 5.2）
- **基带 / 定位**：外挂 SDX55M 5G 基带（Sahara/TFTP 引导 + QMI_LOC 真硬件 GNSS + 室内 Wi-Fi 定位）
- **传感器**：SM8250 SLPI（`subsys7`）+ `sscrpcd sensorspd` 8 路硬件导航传感器
- **相机**：后置索尼 IMX766 50MP（含 BU24618 OIS + CAMERA_ICP + CVP）+ 前置 OV32B40
- **音频 / 振动**：SM8250 ADSP（`kona-mtp-snd-card`）+ CS35L41 双扬声器 + 艾为 `aw8697` X 轴线性马达
- **内核基础**：Linux 4.19 CAF（`LineageOS/android_kernel_xiaomi_sm8250`）移植鸿蒙 `access_token_id` + `binderfs` + `erofs`

## 已验证可用功能一览（实机验证）

| 子系统 | 状态 | 核心实现说明 |
| --- | --- | --- |
| **双系统引导与开机动画** | ✅ 可用 | 零依赖 DRM/KMS 1080×2400 图形化双系统选择菜单（`tools/psyche_bootmenu.c`，音量键/电源键选择，安全切换 UFS `sde` GPT 槽位）；开机最早期自动播放官方鸿蒙开机动画，播完后通过 `SIGSTOP` 定格在最终 Logo 帧直至完全进桌面 |
| **桌面与图形渲染** | ✅ 可用 | 1080×2400 `com.ohos.sceneboard`，Mesa Turnip A650 + Zink（Vulkan/GLESv2），440dpi 挖孔适配，关于本机硬件信息正确显示 |
| **完整 USB 与动态模式切换** | ✅ 可用 | 默认标准华为 `0x12d1:0x107e`（MTP + CDC-ACM 串口，无调试标志干扰），支持拔插自动恢复与动态 ConfigFS 切换（`none` / `mtp` / `hdc` / `aoa` / `ncm` / `ncm_hdc`，`compat/bin/psyche-usb-setup.sh` + `compat/bin/psyche-usb-rebind.sh`） |
| **Wi-Fi 与网络** | ✅ 可用 | QCA6390 `wlan0`、`psyche_qrtr_ns`、`wifi_host` + `wpa_host` + `wifi_manager_service`，DHCP/DNS 与完整 `netmanager` 网络栈 |
| **蓝牙与华为 HiCar（无线 + 有线）** | ✅ 可用 | QCA6390 蓝牙 5.2（`SA:1130`）+ 华为 HiCar **无线与有线 USB 投屏全通**：内核 `f_accessory.c` 补丁支持华为私有 `wIndex=160 (0xA0)` 扩展数据、`AOA_GET_EXTRA_DATA (0xC0)` ioctl 与 `ACCESSORY=SEND` uevent（`kernel/patches/apply_hicar_aoa_extra_419.py`）；`tools/usb/psyche_usb_hdi_publisher.cpp` 接入 `libusb_pnp_manager.z.so` 并发布原生 USB Device/Port HDI；自动切换 `ncm` 模式、重命名 `ncm0` 并配置 `192.168.43.1/24` + `udhcpd`，实测 OpenHC 有线直连投屏成功 |
| **后置相机与二维码扫码** | ✅ 可用 | 零拷贝只读 bionic chroot 挂载原厂 `vendor_a`/`system_a`，直调高通 `camera.qcom.so` CamX HAL3 + `gralloc1`（IMX766 + BU24618 OIS + CAMERA_ICP + CVP）输出实拍帧至共享内存（`tools/camera/psyche_camx_daemon.c`），桥接自研 HarmonyOS Camera HDI V1.0（`tools/camera/psyche_camera_hdi_publisher.cpp`）与原生权限 `SA:3008`；双流并行推送（`stream 1` 转码 1080p `RGBA_8888` 供 `render_service` 预览，`stream 2` 保持原生 NV21 供扫码解码），**扫一扫 / HiCar 扫码 1080p 实时预览与二维码识别全通** |
| **室外真 GPS + 室内 Wi-Fi 定位** | ✅ 可用 | 外挂 SDX55M 5G 基带（`tools/psyche_sdx55_boot.c` 修复 Sahara 竞态）+ `QMI_LOC 0x00A7` XTRA3 星历自动更新（`compat/bin/psyche-xtra-refresh.sh`），室外真实 NMEA `$GxGGA` 定位（精度 ~5.5m，最高 12 颗星）；室内自动无缝切换 Wi-Fi 扫描 + 自学习 AP 库定位（`tools/psyche_vendor_gnss_qmi.c`），高德地图室外/室内蓝点均实测可用 |
| **8 路硬件导航传感器** | ✅ 可用 | SM8250 SLPI + 隔离 `sscrpcd sensorspd` + QRTR Service 400（`sns_client`）→ HarmonyOS Sensor HDI v3.1（`tools/sensors/`，`SA:3601` + `SA:3602`）：`lsm6dso` 加速度计/陀螺仪、`ak0991x` 磁力计、方向、重力、9 轴旋转矢量、游戏旋转矢量、地磁旋转矢量，高德导航实时朝向箭头精准跟随 |
| **时间、24 小时制与离线 RTC** | ✅ 可用 | 启动 `SA:1602 (i18n_service)`（`compat/etc/i18n_service_run.json`）修复系统设置 24 小时制切换；新增 `compat/bin/psyche-rtc-sync.sh` 读取高通 PM8150 硬件 `/dev/rtc0` + `persist/time/ats_2` 偏移，断网冷启动也可秒级精准还原当前时间 |
| **音频、马达与音量条** | ✅ 可用 | `psyche_pd_mapper` + SM8250 ADSP 双扬声器 + `SCBVolumePanel`；`aw8697` X 轴线性马达原厂 SRAM 波形 + 调优 CONT 回退 |
| **锁屏、应用安装与浏览器** | ✅ 可用 | 正常 `SCBScreenLock` 锁屏 + 纯软 OpenSSL `UserAuth 4.1` / `PinAuth 3.0` + `HUKS (SA:3510)`；离线/无线 `hdcd` 安装应用；`nwebspawn` 网页渲染与在线视频播放 |

## 目录结构说明

- `compat/bin/`：开机自启与子系统拉起脚本（桌面、USB、传感器、相机、XTRA3 星历、离线 RTC 校时）
- `compat/etc/`：`psyche-init.cfg`、`i18n_service_run.json`、`rtc_offset_ms` 等系统服务配置
- `tools/camera/`：CamX HAL3 守护进程、属性/日志 shim 与 HarmonyOS Camera HDI V1.0 服务源码及构建脚本
- `tools/sensors/`：SM8250 SLPI 8 路硬件传感器后端与 Sensor HDI v3.1 源码及构建脚本
- `tools/usb/`：HarmonyOS USB Device/Port HDI 发布器（`psyche_usb_hdi_publisher.cpp`）及有线 HiCar 内核构建脚本
- `kernel/patches/`：Linux 4.19 鸿蒙 IPC 补丁与华为有线 HiCar `f_accessory` 扩展数据补丁（`apply_hicar_aoa_extra_419.py`）
- `tools/`：双系统引导菜单、SDX55M 基带引导、GNSS/室内定位、马达 VDI、UserIAM HDI 等工具源码

## 后续可继续完善

1. **系统自带相机（`com.huawei.hmos.camera`）适配**：补齐华为系统相机 `ACTION_INIT` 所需的私有扩展元数据字段，并完善拍照 JPEG 编码通路。
2. **更多传感器**：在 `tools/sensors/` 中补充环境光（`TMD3719ALSPRX`）与计步器支持。
