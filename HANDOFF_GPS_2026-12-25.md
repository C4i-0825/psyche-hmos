# Xiaomi 12X (`psyche`) HarmonyOS NEXT 交接文档（2026-12-25 更新，GPS 已出卫星）

> **本轮结论**：真硬件 SDX55M 的 **QMI_DMS 已能自动 `ONLINE (0x00)`**，**GNSS 引擎 `ENGINE_STATE = 1 (ON)`**，`$GPGSV/$GAGSV/$GLGSV` 与 QMI SV_INFO 正常流出（可见星 16~56 颗）。
> **唯一未闭环**：当前室内实测所有卫星 **CN0/SNR = 0.0**、`$GPGGA` 为空、无真实经纬度（`status=1 IN_PROGRESS`），需要在**窗边/室外**再跑 30s~2min 确认真实定位（详见 §5/§6）。

---

## 1. 不可触碰的安全红线

- **绝对禁止**刷写/修改/擦除 Slot A（`boot_a`、`vendor_boot_a`、`dtbo_a`）、`super`/`vendor_a`、`sda36`（安卓 HyperOS 3 `userdata`）、以及任何真实基带 EFS 分区（`modemst1/2`、`fsg/fsc`、`mdm1m9kefs1/2/3/c`、`mdmddr`）。
- **`/dev/sde5` 是 `modem_a`（FAT16，含 `image/` 固件，含 `modem_pr/`）**：本轮只做过 `mount -t vfat -o ro /dev/sde5 /mnt/modem_a` 和 `cp -r /mnt/modem_a/image/modem_pr /compat/firmware/sdx55m/`，**严禁写/挂载 rw/格式化 sde5**。
- 每次 `fastboot boot` 前**必须**先执行 `fastboot -s 7467981d set_active a`。
- **绝对禁止**绕过 HAP 签名校验或伪造华为 TEE 认证；**绝对禁止**未经提示自动播放测试音；**绝对禁止**将固件（`/compat/firmware/sdx55m/*` 包括 `modem_pr/`、`/compat/firmware/modem_efs/*`）、`release-*/`、`vendor-ref/`、`local-backup/` 提交到 GitHub。

---

## 2. 环境与常用命令

- **设备**：Xiaomi 12X（`psyche`，SM8250-AC / 骁龙 870 + 外挂 SDX55M 基带，序列号 `7467981d`）。
- **仓库路径**：`c:\Users\heqin\Desktop\12xios\psyche-hmos`
- **Boot 镜像**：`release-stage3\hmos-stage3-boot.img`
- **Fastboot**：`C:\Users\heqin\.gemini\antigravity\brain\57ff2e99-91c9-47a7-a1d5-5f145a3317b1\scratch\platform-tools\fastboot.exe`
- **串口 Shell**：`COM6`，经 `tools/com6-bridge.ps1`（TCP `127.0.0.1:45678`）访问。
  - **严禁并发开两个 COM6**；bridge 端口占用时先确认 45678 仅一个客户端。
  - 本会话自制推送脚本：`.workbuddy/tmp/com6_tcp_push.py <local> <remote_b64>`（经 TCP 桥分段 `echo >>` + `base64 -d`，**需 `MSYS_NO_PATHCONV=1`** 或 PowerShell，避免 Git Bash 改写 `/data/...` 路径）。
  - 快速执行：`python tools/com6-exec.py "<cmd>" END_MARK <timeout>`。
- **无人值守重启到鸿蒙**：
  1. 串口发 `sync; /compat/bin/reboot_bl`
  2. 轮询 `fastboot devices` 出现 `7467981d`
  3. `fastboot -s 7467981d set_active a` → `fastboot -s 7467981d boot release-stage3\hmos-stage3-boot.img`
  4. 等 ~40–55 秒开机完成。
- **本轮编译工具（重要）**：本 Windows 会话中 `wsl.exe` 被安全策略黑名单拦截（Bash 与 PowerShell 均不可用）。改用了仓库内已有的 **zig 0.13**：
  - `ZIG=.workbuddy/tmp/zig-windows-x86_64-0.13.0/zig.exe`
  - 静态可执行：`$ZIG cc -target aarch64-linux-musl -Os -static -o out src.c [-lpthread]`（手机上可直接跑；**但静态 musl 不支持 `dlopen`**）
  - 共享库：`$ZIG cc -target aarch64-linux-musl -Os -shared -fPIC -Wl,-soname,xxx.so -o xxx.so src.c [-lpthread]`（NEEDED `libc.so`，未定义符号已核对与旧 OHOS clang 版本兼容）
  - 若 WSL2 恢复，仍应优先用 OHOS SDK clang 重新构建共享库/正式二进制（`/root/ohos-sdk/linux/native/llvm/bin/clang`，参数见旧版记录 `--target=aarch64-linux-ohos --sysroot=.../sysroot`）。

---

## 3. 根因与修复（本轮核心收获）

旧交接中的「唯一卡点：`QMI_DMS = 0x03 OFFLINE`」已被定位并解决，实际是一连串问题：

### 3.1 modem 开机要向 AP 请求 `modem_pr` 固件（TFTP over QRTR）——此前完全缺失
- SDX55M 进入 Mission Mode 后（node 3）会主动发 QRTR 服务查找与 TFTP 请求：
  - `WRQ /readwrite/server_check.txt`
  - `RRQ /readonly/firmware/image/modem_pr/so/590_0_0.mbn`（413620 字节，多次 `rsize/seek` 分段读）
  - `RRQ /readwrite/mcfg.tmp`（先 WRQ 写 1 字节再 RRQ 读，含 `unlink=0` 选项）
  - `RRQ /readonly/firmware/image/modem_pr/mcfg/configs/mcfg_hw/mbn_hw.dig`
  - `RRQ /readonly/firmware/image/modem_pr/mcfg/configs/mcfg_sw/mbn_sw.dig`
- 之前 `tqftpserv` 探测失败是因为 **QRTR 服务注册端口为 0**；更关键的是 **wire instance 值**：
  - `r8q` 项目（同款外挂 SDX55M/QRTR）踩坑记录：libqrtr 打包 `(instance<<8)|version`，但 MPSS TFTP 客户端按 **raw wire instance `0x0003`** 查服务 4096；发 `0x0001` 时 modem 根本匹配不到 TFTP 服务，不会发任何请求。
  - 本实现同时发布 `0x0003` 与 `0x0001` 两条 NEW_SERVER，并先发 `NEW_LOOKUP` 强制内核 autobind 非零端口。
- **修复文件**：
  - 新增 `tools/psyche_tqftpserv.c` → 静态可执行 `/compat/bin/psyche_tqftpserv`（日志 `/data/local/tmp/tqftpserv.log`）。
    - 支持 RRQ/WRQ、OACK 选项（blksize/timeoutms/tsize/wsize/rsize/seek）、窗口发送、超时。
    - RRQ 路径映射：`/readonly/firmware/image/<rest>` → `/compat/firmware/sdx55m/<rest>`（备选 basename 等）；`/readwrite/<rest>` → `/tmp/tqftpserv/<rest>`；WRQ 只写 `/tmp/tqftpserv/`（≤8MB，**绝不写 UFS/EFS**）。
  - `compat/bin/psyche-start-desktop.sh`：在 `psyche_pd_mapper` 之前启动 `psyche_tqftpserv`。

### 3.2 `modem_pr` 固件位于 `modem_a`（`/dev/sde5`）FAT16 分区内，之前提取漏了子目录
- `/dev/sde5` 是 FAT16 的 `modem_a`，根下 `image/` 含全部固件，其中 `image/modem_pr/` 共 **339 个文件、~48.5MB**；旧提取只平铺拷贝了 `image/` 顶层文件到 `/compat/firmware/sdx55m/`。
- 本轮：`mknod /dev/sde5 b 8 69` → `mount -t vfat -o ro /dev/sde5 /mnt/modem_a` → `cp -r /mnt/modem_a/image/modem_pr /compat/firmware/sdx55m/modem_pr`（`du` 显示 39.8M）。
- 之后 modem 的 TFTP 请求全部成功服务，modem 完成了 MCFG 引导流程，QMI 服务从 49 个涨到 86 个。

### 3.3 QMI_DMS 从未主动切 ONLINE
- modem 看完 `modem_pr` 后 DMS 先处于 `0x05 SHUTTING_DOWN`（之前是 `0x03 OFFLINE`），此时由 AP 发 `QMI_DMS_SET_OPERATING_MODE (0x002E, TLV 0x01=0x00 ONLINE)` 即可成功切到 `0x00 ONLINE`（用 `GET_OPERATING_MODE 0x002D` 读回 `0x00`）。
- **修复**：`tools/psyche_sdx55_boot.c` 增加 `dms_online_thread`（在 `--daemon` 且 Mission Mode 建立后启动）：每 1 秒 lookup QMI_DMS(0x02) 并重试 SET ONLINE，最多 120 次；成功打印：
  `[DMS] SET_OPERATING_MODE(ONLINE) OK, mode=0x0 (node=3 port=..., attempt 1)`
  并额外在 `dump_mhi_0306/probe_qrtr_services` 之后启动。
- 另有 `tools/psyche_dms_probe.c`（静态诊断工具，可读写 DMS 操作模式；`/data/local/tmp/psyche_dms_probe [mode]`）。

### 3.4 测试工具自身的坑：`check_dms_mode()` 每次都把 modem 设成 LPM
- 旧 `psyche_qmi_loc_test.c` 的 `check_dms_mode()` 固定发送 `0x002E mode=1 (LPM)`；在 modem 还是 OFFLINE 时这请求被 `INVALID_TRANSITION` 拒绝所以无害；**一旦 modem 能进 ONLINE，这行会把它打回 LPM（关 RF）**，表现为 GNSS 引擎 ON 但 `SV count=0`、`$GPGGA` 空、无任何 SNR。
- **修复**：`check_dms_mode()` 改为对 `0x002E` 发 `mode=0 (ONLINE)`；支持 `argv[2]` 显式 UTC epoch 秒；`QMI_LOC SV` 打印原始 TLV hex（`[QMI_LOC SV] count=XX (raw_len=...)`）。
- 手机系统时间开机初期可能是 1971（会触发 GPS 周数下溢，**不要注入 1971 时间**）；连上 Wi-Fi 后系统时钟已同步为 2026-12-25（`date` 正常），可传 `$(date -u +%s)`。

### 3.5 `vendorGnssAdapter.so` 补强（HARMONY HDI 适配层）
- `tools/psyche_vendor_gnss_qmi.c` 更新并用 zig 重建为 `/compat/lib64/vendorGnssAdapter.so`（旧版备份 `.orig`）：
  - `ensure_qmi_connected()` 中先 `ensure_dms_online()`（best-effort）；
  - REG_EVENTS mask 增加 `FIX_SESSION (0x100)` → POS|SV|NMEA|ENGINE|FIX_SESSION；
  - 新增 `QMI_LOC_SET_NMEA_TYPES_REQ (0x003E)` = `0xFFFF`。

---

## 4. 当前设备侧部署状态（`/compat` 在 `/dev/sda37` EXT4，持久化）

| 路径 | 说明 |
|---|---|
| `/compat/bin/psyche_tqftpserv` | 新增（zig 静态）；开机由 `psyche-start-desktop.sh` 启动 |
| `/compat/bin/psyche_sdx55_boot` | 新版（zig 静态，含 DMS ONLINE 线程）；旧版备份 `psyche_sdx55_boot.orig` |
| `/compat/lib64/vendorGnssAdapter.so` | 新版（zig musl 共享库）；旧版备份 `vendorGnssAdapter.so.orig` |
| `/compat/bin/psyche-start-desktop.sh` | 已加 tqftpserv 启动块 |
| `/compat/firmware/sdx55m/modem_pr/` | 从 `/dev/sde5` 只读复制（339 文件，39.8M，**不进 git**） |
| `/compat/firmware/pd-maps/modemr.jsn` | 上轮已放置（含 gps/gps_service）；`pd-mapper` 开机加载 2 个 jsn |
| `/data/local/tmp/qloc_t` | 新编 `psyche_qmi_loc_test`（静态），用法：`qloc_t <秒> <utc_epoch>` |
| `/data/local/tmp/psyche_dms_probe` | DMS 模式探测/设置 |
| `/data/local/tmp/qmi_raw` | 通用单条 QMI 十六进制探测（`qmi_raw <svc> <msg> [payload_hex]`） |
| `/data/local/tmp/gnss_selftest` | 自测程序（静态版 dlopen 不可用，可忽略） |

---

## 5. 当前实测结果（2026-12-25 15:0x UTC）

- 开机后自动完成：`tqftpserv` → `pd-mapper`（2 个 jsn）→ `sdx55_boot` Sahara（11 镜像 + EFS）→ Mission Mode → TFTP 服务 `modem_pr` → `[DMS] SET_OPERATING_MODE(ONLINE) OK, mode=0x0 (attempt 1)`。
- `psyche_dms_probe`：`mode=0x00`（ONLINE）；`limit=0x002E` 成功。
- `qloc_t 8 <utc>`：`Found QMI_LOC at node=3 port=75`；`REG_EVENTS 0x21/0x3E/0x3A/0x4A/0x38 SUCCESS`；`START_REQ (0x22) SUCCESS`；`FIX_SESSION=STARTED`；`ENGINE_STATE=1 (ON)`。
- NMEA 出现 `$GPGSV/$GAGSV/$GLGSV`（16 颗可见，含 elevation/azimuth），QMI `SV_INFO` 列表 22~56 条，`POSITION_REPORT status=1 IN_PROGRESS`。
- **但**：所有卫星 SNR 为空（NMEA GSV 第四列为空，QMI SV 记录 SNR float=0.0），`$GPGGA` 全空、`lat/lon=0`，`has_fix` 无真实经纬度；跑 25s/60s/5min 均无 fix。
  - 可能原因：当前放手机的位置室内无窗户遮挡/无信号（参考 SM8475 定位文档：室内可见星数 0 属正常，室外冷启动 30s~2min）。
  - 也未能排除：GNSS RF 前端天线/校准问题（unlikely，但需窗边对照）。

---

## 6. 下一位 AI 的待办（按优先级）

1. **先做真实 fix 验证（需用户配合/物理位置变化）**：
   - 把手机放到**窗边或室外空旷处**，跑：
     `/data/local/tmp/qloc_t 90 $(date -u +%s)`
     观察 `$GPGSV` 是否出现有效 SNR（如 `06,24,075,25`）以及 `$GPGGA,<time>,<lat>,...` / `$GPRMC,...,A`。
   - 若出现有效 SNR 但无 fix：等 1~2 分钟（冷启动需解调星历）；可先确认 `$GPGSV` SNR > 20 且 ≥4 颗参与解算。
   - 若窗边/室外仍 **SNR 全 0**：转查 GNSS RF 路径（天线连接、RF 配置/`mcfg_sw` 选型、`modem_pr` 中 `590_0_0.mbn` 是否为本机 SKU 需要的 MCFG；可尝试其它 `so/*.mbn`/`mcfg_sw` 配置），并检查 `dmesg` 中 modem RF 报错。
2. **地图实测**：在 Petal Maps 点定位按钮，确认 `dmesg | grep psyche_gnss` 出现 `enableGnss -> Connected -> startGnss`，且在获得信号后有 `FIX #n lat=... lon=...` 回调（`vendorGnssAdapter.so` 的新版本需确认能正常 dlopen；若异常，可恢复 `vendorGnssAdapter.so.orig`，或优先用 WSL2 OHOS clang 重建）。
3. **可选加固**：
   - 给 `QMI_LOC_REG_EVENTS (0x0021)` 增加 **AFW 客户端身份 TLV**（0x10 Client String ID 如 `"MHAL"`, 0x11 Client Type=1(AFW), 0x12=1）——新基带（SM8450/SM8475 等）会校验，未声明的客户端 `START` 会被拒 `0x2E GeneralError`；本机 SDX55M 当前固件不强制，可留作兼容。
   - `rmtfs`（r8q 完整栈含 rmtfs + qrtr + pd-mapper + tqftpserv）；当前 modem 不依赖它即可 ONLINE/GNSS，但部分 EFS/NV 路径可能用到，非必须。
   - `psyche_tqftpserv` 当前对 WRQ 的 `unlink=0` 选项仅忽略（与上游一致）；若看到 modem 重试 WRQ mcfg.tmp，可再对照上游 `tqftpserv` 补全。
4. **提交/推送**：本轮源码改动（`tools/psyche_tqftpserv.c`、`tools/psyche_dms_probe.c`、`tools/psyche_sdx55_boot.c`、`tools/psyche_qmi_loc_test.c`、`tools/psyche_vendor_gnss_qmi.c`、`compat/bin/psyche-start-desktop.sh` 等）已本地 commit；确认后 `git push origin main`（仅本地提交未推送；推送不要包含任何固件）。

---

## 7. 已知日志/诊断文件

- `/data/local/tmp/tqftpserv.log`：每次开机 TFTP 请求/服务记录（成功时能看到 `modem_pr/so/590_0_0.mbn`、`mcfg.tmp`、`mbn_hw.dig`、`mbn_sw.dig` 全部 `DONE`）。
- `/data/local/tmp/sdx55_boot.log`：Sahara 镜像传输、EFS sync、`[DMS] ...`。
- `/data/local/tmp/pd-mapper.log`：`PD_DESCRIPTOR_FILES=2`（含 `gps/gps_service`）。
- `/data/local/tmp/psyche-qrtr-ns.log`：QRTR 节点/服务注册（含 `svc=0x1000 inst=0x3 node=1`）。
- `/data/local/tmp/qloc_t.txt` / `loc_bg*.txt`：定位测试原始输出（含 `[QMI_LOC SV] count=...`、`[QMI_LOC POS]`、NMEA）。

---

## 8. 其它注意

- 手机开机后 `/tmp` 可能被 `tqftpserv` 写入 `/tmp/tqftpserv/*`（RAM/根文件系统覆盖层），无持久性影响。
- `gzip` 可用手机 busybox 解压；推送用 `.b64` 文的 `${remote}.bin` 命名，部署时注意把 `xxx.b64.bin` 重命名到位。
- 旧的 `HANDOFF_GPS_2026-12-25.md` 中的「卡点/排查步骤」已被本文档取代（§3/§6）。
