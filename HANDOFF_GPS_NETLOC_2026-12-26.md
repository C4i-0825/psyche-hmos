# GPS 修复 + 室内网络定位成果交接（2026-12-26）

> 面向接手的 AI：本文自包含，聚焦「GNSS 定位链路修复」与「Wi-Fi 室内网络定位」两条线。
> 更早期/无关的背景（双系统引导、开机动画、USB 复合设备）见 `HANDOFF_2026-12-26.md` 与 `HANDOFF_GPS_2026-12-25.md`。
> 仓库：`C:\Users\heqin\Desktop\12xios\psyche-hmos`；设备：Xiaomi 12X (`psyche`, SM8250-AC + 外挂 SDX55M)，fastboot 序列号 `7467981d`。

---

## 0. 结论速览 / 当前状态快照（2026-12-26 22:2x CST）

| 项目 | 状态 |
|---|---|
| 室外真实 GNSS 定位 | **已打通**，高德地图目视出现蓝点；精度约 5.5 m（HDOP 1.1，最多 12 颗星），坐标 30.7867, 103.9526（成都） |
| 室内网络定位（Wi-Fi 本地 AP 库） | **适配层已验证持续上报**：`NETLOC_FIX #1..#10 src=localdb acc=30.0 aps=8`，每约 19 s 一次；同期 `tracked_cn0=0`（纯室内无卫星） |
| 设备正在运行的适配层 | v9，`/compat/lib64/vendorGnssAdapter.so`，23,656 B，md5 `eb2f4226e05ceb9ef799905d6f65ebf1` |
| XTRA3 星历 | `/compat/firmware/xtra3grc.bin`，26,342 B，md5 `3012420fa3e5fa92c0887e6c600e87b5` |
| 本地 AP 库 | `/data/local/tmp/psyche_wifi_apdb.txt`，8 行（预置，坐标 30.786716/103.952614） |
| 最新提交 | `c6f034e feat(location): Wi-Fi scan + self-learned AP database indoor network positioning fallback`（本地，未 push） |

**唯一还需人工确认的一点**：室内 `NETLOC_FIX` 之后高德是否出现蓝点（用户尚未明确目视回复）。日志层已确认 `if (active && cb) cb(&loc)` 被调用。

---

## 1. 硬件与软件架构

### 1.1 硬件事实
- 小米 12X **没有**博通 BCM4775 之类独立 GNSS 芯片；真实 GNSS 在**外挂高通 SDX55M 5G 基带**里，通过 `QMI_LOC`（service `0x10`，`node=3 port=75`，实际由 QRTR lookup 得到）暴露。
- 应用侧走 OpenHarmony 标准链路：
  `高德/定位应用 → locationhub → location_host (hdf_devhost) → libgnss_interface_service_2.0.z.so → vendorGnssAdapter.so → AF_QIPCRTR (42) → QMI_LOC → SDX55M`。
- 适配层 `vendorGnssAdapter.so` 实现的是 **OHOS GNSS HDI v2.0 vendor 接口**（`getGnssInterface` → `GnssVendorInterfaceT`，函数指针偏移已与 `libgnss_interface_service_2.0.z.so` 逐字节核对）；`GnssLocation` 88 字节、`GnssCallbackStruct` 88 字节、`GnssBasicCallbackIfaces` 64 字节，结构定义见 `tools/psyche_vendor_gnss_qmi.c:32-93`。

### 1.2 数据流（两条路径）
```
[GNSS 主路径]
enableGnss → ensure_qmi_connected() → lookup QMI_LOC (QRTR NEW_SERVER)
  → REG_EVENTS(0x0021, 客户端 TLV) → qmi_cmd_sync 确认
  → inject_xtra_file() (0x00A7 × 26 片)
  → maybe_inject_utc() (0x0038) → inject_coarse_pos_thread() (0x0039)
  → SET_NMEA_TYPES(0x003E) / SET_ENGINE_LOCK(0x003A) / SET_OP_MODE(0x004A)
startGnss → START(0x0022) → rx_thread 收 IND
  → EVENT_NMEA(0x0026) → handle_nmea_gga() 解析 $GxGGA
  → EVENT_POSITION_REPORT(0x0024) status==0 时补充
  → g_last_fix (src=1) → g_cb.locationUpdate(&loc) → 高德蓝点

[网络定位兜底路径]
enableGnss → netloc_start() 后台线程（每 15 s 一轮）
  → net_wifi_scan() 走 wpa_ctrl SCAN / SCAN_RESULTS
  → 若有 20 s 内、精度 ≤60 m 的 GNSS fix(src=1) → net_db_learn() 学习 AP→坐标
  → 否则 net_db_estimate() RSSI 加权质心 → net_report_fix(src=localdb, src=2)
  → g_cb.locationUpdate(&loc) → 高德蓝点
  → 本地库无匹配时每 120 s 试 BeaconDB，拒绝 acc>5km
```

---

## 2. GPS 修复成果（按「问题 → 根因 → 修复 → 证据」组织）

### 2.1 基带上线：Sahara / TFTP / DMS ONLINE
- `tools/psyche_sdx55_boot.c`：实现 RFC 1350/2347 **QRTR TFTP**（service 4096，wire instance `0x0003`）提供 `modem_pr`，映射 `/readonly/firmware/image/` → `/compat/firmware/sdx55m/`、`/readwrite/` → `/compat/firmware/rfs_mdm_mpss/`（从 `sda22` persist 只读拷贝），并带 `SAHARA_MEMORY_DEBUG` 一次自动重试和 `dms_online_thread`（`QMI_DMS 0x002D/0x002E`）。
- `tools/psyche_tqftpserv.c`：tqftpserv 服务。
- 成功日志：`[EFS] Sahara HELLO mode=2` → `[EFS] EFS SYNC ...` → `[EFS] EFS SYNC drained -> sending SAHARA_RESET (0x07)` → `DMS GET_OP_MODE=0x00 ONLINE`。
- **未解决**：开机 Sahara 竞态，约 1/2 概率启动失败（HELLO 后直接 SAHARA_RESET → poll 15 s 超时 → attempt 2 ESOC/MHI I/O error），只能整机重启再试。怀疑 `run_sahara()` 在 pipe_2 收到 `0x09/0x10 (MEMORY_DEBUG)` 直接 reset 的路径与 `efs_sync_thread` 在 pipe_10 的完整 EFS sync 路径之间的竞态。

### 2.2 XTRA3 星历注入（关键突破）
- **真正的注入消息是 `QMI_LOC 0x00A7 (Inject Xtra Data)`**，不是 `0x0035`；`0x0035`(Inject Predicted Orbits Data) 在 Gen9 上返回 `0x005e NOT_SUPPORTED`。
- `0x00A7` 请求 TLV：`0x01` Total Size (u32)、`0x02` Total Parts (u16)、`0x03` Part Number (u16)、`0x04` Part Data (array<u8>, size-prefix guint16, ≤1024 B)。
- **分片号必须 1-based**（`part_number = i+1`）；从 0 开始会被判 `0x0001 MALFORMED_MSG`。每片都有 response(result=0) 和 `0x00A7` indication(status=0, part=n)。
- 数据：`https://xtrapath1.izatcloud.net/xtra3grc.bin`，26,342 B，md5 `3012420fa3e5fa92c0887e6c600e87b5`，26 片 × 1024 B，全部注入成功（`XTRA 26/26 ok`）。**约 7 天过期**，需定期刷新（本次下载于 2026-12-26）。
- 适配层 `inject_xtra_file()` 固定优先 `/compat/firmware/xtra3grc.bin`（fallback `/data/local/tmp/xtra3grc.bin`），**不依赖 mtime**（设备 busybox 的 date/mtime 显示 1971 年，与 musl `time()` 不一致，曾被坑）。

### 2.3 客户端注册 TLV（否则引擎起不来）
- `QMI_LOC_REG_EVENTS (0x0021)` 必须带：`0x10` Client String ID（`"PSYC"`）、`0x11` Client Type = 1 (AFW)、`0x12` notification = 1。
- 缺了会导致 `SET_ENGINE_LOCK` 返回 `0x0043 SESSION_OWNERSHIP` / `0x0003 INTERNAL`，`START` 返回 `0x002e GENERAL_ERROR`。适配层用 `qmi_cmd_sync()` 阻塞收发（仅 rx 线程启动前）同步确认。
- 若客户端异常退出残留会话所有权，重启可清。

### 2.4 时间/粗位置注入
- `QMI_LOC_INJECT_UTC_TIME (0x0038)` 注入真实 UTC（epoch ms）。
- `QMI_LOC_INJECT_POSITION (0x0039)` 的 **UTC 时间戳 TLV 是 `0x1B`**（曾错写 `0x1A`，那是 Altitude Source 序列）。
- 粗位置来自 ip-api 的 IP 城市级坐标（约 30.67, 104.07）：不确定度从 25 km 放宽到 **200 km**、置信度 50→**20**，且**仅当坐标在中国大陆范围（lat 18~54, lon 73~136）才注入**，避免 IP 偏差把多普勒搜索带偏。

### 2.5 会话驻留（防鸿蒙 5 秒单次请求打断星历解码）
- `stopGnss` 不立刻 STOP，而是 `g_linger_until = now + 90s` warm 驻留；`startGnss` 复用 warm QMI_LOC 会话（日志 `startGnss -> reusing warm QMI_LOC session (zero tracking loss)`），避免每次请求重启引擎导致 30 秒星历解码被打断。
- `startGnss` 还会把 10 秒内的 `g_last_fix` 作为缓存定位立即投递（室内网络定位也因此能快速出结果）。

### 2.6 **最关键修复：不能靠 `status`/`hacc` 判定 fix**
- 实机数据（`psyche_loc_assist --reg --start 900 --utc <ms>`，日志 `/data/local/tmp/pla_out3.txt`）：约 88 s 后 NMEA 出真实定位
  `$GPGGA,132342.99,3047.198477,N,10357.162480,E,1,00,2.4,562.6,M,...` → 后续 `...,1,05,1.0,558.5,M` + `$GPRMC,...,A,...`，共 **113 条 quality=1 的 GGA**。
- **但 QMI `POSITION_REPORT (0x0024)` 的 `sess_status` 始终是 `1 (IN_PROGRESS)`，`hacc` 一直很大（9368→2604 m）**。之前适配层只认 `status==0`，把全部真实定位丢了。
- 修复（`handle_nmea_gga()`，`tools/psyche_vendor_gnss_qmi.c:237`）：识别 `$GxGGA`，`quality>0` 且经纬度有效时解析（度分→度、半球、卫星数、HDOP、海拔），`accuracy = max(3, HDOP*5) m`，填 `GnssLocation` → `g_last_fix`(src=1) → `if (g_client_active && g_cb.locationUpdate) g_cb.locationUpdate(&loc)`，日志写 `NMEA_FIX #n q=1 lat=.. lon=.. alt=.. acc=.. sats=.. hdop=..`（前 5 条 + 每 30 条）。`handle_position_report()` 的 `status==0` 路径保留作补充。
- **最终实机验证（21:5x，用户目视高德出蓝点）**：先室内 2 分多 `tracked_cn0=0`，出室外后升到 7~8（max_cn0 24.7），约 1 分钟出 `NMEA_FIX #1 q=1 lat=30.787085 lon=103.952581 acc=10.0 hdop=2.0`；成熟解 `lat=30.78671x lon=103.95261x alt≈562m acc=5.5m sats=4~12 hdop=1.0~1.3`，此时 `status=0` 也开始出现（`FIX #` 共 25 条）。回室内 GGA hdop=500/acc=100 降级，linger 到期 STOP。

### 2.7 排查中走过的弯路（避免重复踩）
- 室内/阳台只有 1~3 颗有效跟踪星（`max_cn0` 26 dBHz 左右），凑不够 4 颗，**软件链路没问题，是信号环境**；`psyche_loc_assist` 的 `[SVd]` 逐星明细（`esz=28`）证实不是 SV_INFO 解析错误。
- `psyche_loc_assist --start N` 的循环 tick 是「收到一次消息即减 1」（poll 有数据立即返回），高流量时 N 秒实际只有 2~3 分钟墙钟时间。
- `location_host`（`/vendor/bin/hdf_devhost` 内）**kill 后 init 不会自动拉起**，磁盘上也没有独立可执行文件，改 `.so` 只能整机重启（约 2.5 分钟）。

---

## 3. 室内网络定位成果（方案 1：Wi-Fi 扫描 + 自学习本地 AP 库）

### 3.1 探测结论（真机）
- Wi-Fi 已连：`wlan0 inet 10.159.208.34/24`，DNS 114.114.114.114 / 8.8.8.8，`ping 223.5.5.5` 通；`/system/bin/openssl` 3.0.9 存在；SELinux permissive；`location_host` 是 root、无 seccomp。
- wpa_supplicant 在 `wpa_host`，控制 socket 为 **`/data/service/el1/public/wifi/sockets/wpa/wlan0`**（unix DGRAM）。`tools/psyche_wifi_scan.c` 实测：`PING`→`PONG`、`SCAN`→`OK`、4 s 后 `SCAN_RESULTS` 得到 8 个 AP，格式 `<bssid>\t<freq>\t<rssi>\t<flags>\t<ssid>\t<IE>`。
- `tools/psyche_wifi_loc.c` 构造 MLS 兼容 JSON，用 `openssl s_client -quiet` 做 HTTPS POST 到 `https://api.beacondb.net/v1/geolocate`，实测返回
  `{"accuracy":25000,"fallback":"ipf","location":{"lat":23.1317,"lng":113.266}}` —— **国内 AP 在 BeaconDB 无覆盖，只有 IP 兜底（广州，25 km）**。用户也没有任何第三方定位 API key，所以纯第三方 API 路线在国内不成立。

### 3.2 最终方案：让 GNSS 当老师，自学习本地 AP 库（v9）
`tools/psyche_vendor_gnss_qmi.c:850-1172` 的 `netloc_*` 模块：

| 函数 | 作用 |
|---|---|
| `net_wpa_cmd()` / `net_wifi_scan()` | 走 wpa_ctrl `SCAN` + `SCAN_RESULTS`，解析 BSSID/RSSI（最多 `MAX_WIFI_APS`） |
| `net_db_load()` / `net_db_save()` | AP 库文件 `/data/local/tmp/psyche_wifi_apdb.txt`，每行 `mac lat lon rssi hits` |
| `net_db_learn()` | 有可信 GNSS fix 时把扫到的 BSSID 绑到该坐标；已存在项按 `w=0.25` 滑动平均（lat/lon/rssi），`hits++` |
| `net_db_estimate()` | RSSI 加权质心：`>-50dBm→8`、`>-60→4`、`>-70→2`、`>-80→1`、否则 `0.5`；≥3 个 AP 报 30 m、2 个 50 m、1 个 100 m |
| `net_https_post()` | fork/exec `openssl s_client` 的 HTTPS POST（适配层无 TLS 库），12 s 超时 |
| `net_beacon_query()` | `considerIp:false`，**只接受 accuracy ≤5 km**，拒绝 IP 兜底，避免定位到错误城市 |
| `net_report_fix()` | 填 88 B `GnssLocation`（`fieldValidity=(1<<0)\|(1<<4)\|(1<<5)`、lat/lon、`horizontalAccuracy`=`acc`、`verticalAccuracy`=`acc*1.5`、`timeForFix`/`timeSinceBoot`），`g_last_fix_src=2`，日志 `NETLOC_FIX #.. src=.. lat=.. lon=.. acc=.. aps=..`，然后 `cb(&loc)` |
| `net_thread_fn()` | 每 15 s：`g_client_active`/`g_running` 检查 → 扫描 → GNSS fix 新鲜（20 s、src=1、acc≤60 m）则 `learn` 并 `continue`；否则 `estimate` → `report`；无匹配时每 120 s 试 BeaconDB |
| `netloc_start()` | `enableGnss` 时启动一次（detached 线程） |

设计要点：
- 用 `g_last_fix_src`（0=none, 1=GNSS, 2=network）**防止网络定位结果反过来污染 AP 库**。
- `startGnss` 的 10 s 缓存投递对网络定位同样有效，应用一点定位很快就有结果。
- 部署前曾用上次室外真实 fix 坐标（30.786716, 103.952614）给室内 8 个 AP 预置了库，便于立刻验证；**这些坐标是室外点，室内报的是"附近 30 m 圈"**，之后在能看到同一批 AP 且有 GNSS fix 的地方停留 1~2 分钟会自动校正。

### 3.3 验证结果（22:2x，室内）
```
1798294714 NETLOC: loaded 8 known APs
1798294733 NETLOC_FIX #1  src=localdb lat=30.786716 lon=103.952614 acc=30.0 aps=7
1798294790 NETLOC_FIX #4  ... aps=8
1798294904 NETLOC_FIX #10 ... acc=30.0 aps=8
```
同一时段 `SV_INFO ... tracked_cn0=0 max_cn0=0.0`、`POSITION_REPORT status=1`、无新增 `NMEA_FIX`（累计 24 条是之前室外成功会话留下的）——**证明这次的位置完全由 Wi-Fi 本地库算出**，不是卫星也不是旧 GNSS 缓存。日志的 `NETLOC_FIX` 只打印前 5 条和每 10 条，实际已出 ≥10 条（每约 19 s = 15 s sleep + ~4 s 扫描）。

---

## 4. 关键文件清单

### 4.1 本地（仓库）
| 路径 | 说明 |
|---|---|
| `tools/psyche_vendor_gnss_qmi.c` | **核心**，1324 行，编译为 `vendorGnssAdapter.so`（v9） |
| `tools/psyche_sdx55_boot.c` | Sahara/EFS/TFTP + DMS ONLINE 守护 |
| `tools/psyche_tqftpserv.c` | QRTR TFTP 服务 |
| `tools/psyche_qmi_loc_test.c` | QMI_LOC 手工测试（已补客户端 TLV，未重新部署） |
| `tools/psyche_loc_assist.c` | 独立注入/诊断 CLI，`--utc --lat --lon --xtra --part-base --reg --start N`，打印 `[POS]`/`[SVd]`/NMEA |
| `tools/psyche_wifi_scan.c` | wpa_ctrl 扫描探针（可带 socket 路径参数） |
| `tools/psyche_wifi_loc.c` | BeaconDB/MLS HTTPS 定位探针 |
| `.workbuddy/tmp/build/` | 编译产物（含 `vendorGnssAdapter.so` 23,656 B、`.gz` 12,213 B、各静态工具与 `.gz`） |
| `.workbuddy/tmp/com8-steps.ps1` | 串口批量命令执行器 |
| `.workbuddy/tmp/com8-push.ps1` | 串口 base64 分块推文件 |
| `.workbuddy/tmp/steps*.txt` | 每次串口操作用的步骤文件（169 个，未提交） |
| `HANDOFF_2026-12-26.md` | 主交接文档（第 5~9 节为定位工作逐时段记录） |

### 4.2 设备端
| 路径 | 值 |
|---|---|
| `/compat/lib64/vendorGnssAdapter.so` | v9，23,656 B，md5 `eb2f4226e05ceb9ef799905d6f65ebf1`（备份 `.v8` 16,880 B / `.v5` / `.orig` / `.bak2`） |
| `/compat/firmware/xtra3grc.bin` | 26,342 B，md5 `3012420fa3e5fa92c0887e6c600e87b5` |
| `/data/local/tmp/psyche_wifi_apdb.txt` | 8 行本地 AP 库（360 B） |
| `/data/local/tmp/gnss_adapter.log` | 主日志（`klog()` 同时写 `/dev/kmsg` 和 stderr）；epoch 秒前缀 |
| `/data/local/tmp/sdx55_boot.log` | 基带启动日志 |
| `/data/local/tmp/gnss_adapter.log` 关键字 | `REG_EVENTS rc=`、`XTRA`、`ENGINE_STATE=1`、`SV_INFO`、`NMEA_FIX`、`FIX #`、`NETLOC`、`NETLOC_FIX` |
| `/data/local/tmp/psyche_loc_assist` | 52,528 B 静态工具 |
| `/data/local/tmp/psyche_wifi_scan` / `psyche_wifi_loc` | 25,624 B / 55,192 B |
| `/data/local/tmp/usb-rebind.log`、`usb-state.log` | USB 热插拔看护日志（另一条线） |

---

## 5. 工具链与操作流程（接手必读）

### 5.1 编译（Windows，WSL 被策略禁用）
```bash
ZIG="C:/Users/heqin/Desktop/12xios/psyche-hmos/.workbuddy/tmp/zig-windows-x86_64-0.13.0/zig.exe"
cd /c/Users/heqin/Desktop/12xios/psyche-hmos
# 适配层 .so
"$ZIG" cc -target aarch64-linux-musl -Os -shared -fPIC \
  -Wl,-soname,vendorGnssAdapter.so \
  -o .workbuddy/tmp/build/vendorGnssAdapter.so tools/psyche_vendor_gnss_qmi.c -lpthread
gzip -9 -c .workbuddy/tmp/build/vendorGnssAdapter.so > .workbuddy/tmp/build/vendorGnssAdapter.so.gz
# 静态小工具
"$ZIG" cc -target aarch64-linux-musl -Os -static -o .workbuddy/tmp/build/psyche_wifi_scan tools/psyche_wifi_scan.c
```

### 5.2 串口 COM8 交互（**坑很多，务必照做**）
- 设备 USB 复合设备：`VID_12D1&PID_5000&MI_02` = `USB 串行设备 (COM8)`，115200 8N1；开机早期是 `VID_0525&PID_A4A7`(COM6)，要等它变成 COM8。
- `ttyGS0` 上是 busybox `sh` 行编辑器，提示符后发 `ESC[6n`，PC 端**必须回 `ESC[1;1R`**，否则会话卡死。脚本已自动处理。
- **禁止**在串口 shell 里运行没有文件参数/重定向的 `grep`/`tail`/`wc`（会阻塞读 tty）；**禁止** Ctrl-C 杀前台阻塞命令（tty 会停在非规范无回显，只能物理重启恢复）。
- 一律用步骤文件：
  ```powershell
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "...\com8-steps.ps1" -Port COM8 -StepsFile "...\steps.txt" -PerMs 3000
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "...\com8-push.ps1" -LocalFile <本地.gz> -RemoteB64 /data/local/tmp/x.b64 -Chunk 400 -Port COM8
  ```
- 推文件后解码顺序：**先 `/system/bin/toybox base64 -d x.b64 > x.gz`，再 `gzip -d -c x.gz > 目标`**（不能用 busybox `gzip -d -c x.b64`），然后 `md5sum` 校验。
- 串口 `date` 显示 1971 年，但 C 程序 `time()` 和日志 epoch 是正确的 2026 年；**不要用 mtime 判断文件新旧**。

### 5.3 部署适配层 + 重启（改 `.so` 必须整机重启）
```powershell
# 1. 串口执行
sync; /compat/bin/reboot_bl
# 2. PC 侧等 fastboot
FB="C:/Users/heqin/.gemini/antigravity/brain/57ff2e99-91c9-47a7-a1d5-5f145a3317b1/scratch/platform-tools/fastboot.exe"
"$FB" devices            # 等出现 7467981d
"$FB" -s 7467981d set_active a
"$FB" -s 7467981d boot release-stage3/hmos-stage3-dualboot.img
# 3. 等约 100~130 s（COM6 阶段 → COM8 阶段），再查日志
```
- 注意 Sahara 竞态约 50% 失败，失败就再重启一次。
- **安全红线**：严禁修改/刷写/擦除 Slot A (`boot_a`/`vendor_boot_a`/`dtbo_a`)、`super`/`vendor_a`、`sda36`(userdata) 及任何 UFS EFS 分区；不要自动 push GitHub。

### 5.4 验证手册
```bash
# GNSS 主路径（需室外/开阔天空）
grep -c 'NMEA_FIX' /data/local/tmp/gnss_adapter.log
grep 'NMEA_FIX' /data/local/tmp/gnss_adapter.log | tail -5
grep -c 'FIX #' /data/local/tmp/gnss_adapter.log     # status==0 补充路径
# 室内网络定位
grep -c 'NETLOC_FIX' /data/local/tmp/gnss_adapter.log
grep 'NETLOC' /data/local/tmp/gnss_adapter.log | tail -20
cat /data/local/tmp/psyche_wifi_apdb.txt
# 基带状态
grep -iE 'ONLINE|EFS SYNC drained' /data/local/tmp/sdx55_boot.log | tail -3
```
- 触发定位会话：手机上打开高德（或任意定位应用）点一下定位 —— `enableGnss` 才会被调用，`netloc_start()` 才会启动。`aa start -b com.amap.hmapp` 报 bundle 不存在，别指望从 shell 拉起。
- 独立诊断：`/data/local/tmp/psyche_loc_assist --reg --start 300 --utc <epoch_ms>`，看 `[ENGINE] state=1`、`$GPGGA ... ,1,`、`[SVd]`。
- 判据：**以 NMEA `GGA quality=1` / `RMC A` 为准**，`POSITION_REPORT status` 和 `hacc` 都不可信。

---

## 6. 已知限制与未解决问题

1. **室内网络定位的 UI 目视确认**：日志层已确认 `NETLOC_FIX` 与 `locationUpdate` 调用，用户尚未明确回复高德是否出蓝点。接手后第一件事就是查 `grep NETLOC_FIX ... | tail` 并问用户目视结果；若日志有 fix 但 UI 无蓝点，往 HDI / locationhub 层查上报是否被消费。
2. **AP 库坐标是预置的室外点**：8 个 AP 全绑在 30.786716/103.952614，所以室内 30 m 圈本质上是"上次室外位置附近"。要真正准，需要带手机在室外有 GNSS fix 且同批 AP 可见处停留 1~2 分钟让 `net_db_learn` 校正，或多位置采样。
3. **室内精度上限约 30~100 m**，受 AP 几何/数量限制；要更好需蓝牙信标或国内有覆盖的 Wi-Fi 定位服务（需 key）。
4. **BeaconDB 国内无覆盖**：`considerIp:false` 时基本不返回结果；`considerIp:true` 会给广州 25 km 的 IP 兜底，已被 `acc>5km` 拒绝。华为云端网络定位（`com.huawei.hmos.location`）仍卡在 OUCS 凭证 + `KVDBCrypto -2`，未做也不建议优先做。
5. **冷启动/首次定位约 1 分钟**（XTRA 已注入，属 Gen9 冷启动正常量级）；室内完全无 GNSS 信号是物理特性。要更快需 A-GNSS/网络辅助（未做）。
6. **XTRA3 约 7 天过期**：本次文件 2026-12-26 下载，需在 Wi-Fi 可用时刷新 `/compat/firmware/xtra3grc.bin`。
7. **Sahara 开机竞态**：约 50% 概率 modem 启动失败，只能重启碰运气；曾出现一次 `QMI_LOC (0x10) not found on QRTR`（LOC 服务消失），重启恢复，原因未明。
8. **QMI_LOC 会话所有权**：客户端异常退出可能残留，`SET_ENGINE_LOCK` 报 `0x0043`、`START` 报 `0x002e`，重启可清。
9. 工作区 `tools/psyche_loc_assist.c` 有一处未提交的修改（`M tools/psyche_loc_assist.c`），提交前注意。

---

## 7. 相关提交历史（本地，均未 push）

```
c6f034e feat(location): Wi-Fi scan + self-learned AP database indoor network positioning fallback
8ed4ee9 docs: record successful real-device GPS fix (NMEA GGA -> map app)
9ff0cf0 fix(gps): derive location fix from NMEA GGA (modem keeps POSITION_REPORT IN_PROGRESS even with real fix)
f40bcac fix(usb): rebind gadget UDC after unplug so replug enumerates without reboot
77232e7 fix(gps): widen coarse assist position uncertainty to 200km; skip IP pos outside China
2412130 fix(gps): inject fresh XTRA3 via QMI_LOC 0x00A7 + client registration TLVs
680579a fix(bootanim): play once at verified desktop+audio-ready point for 7.5s then stop
f55b4eb fix(bootanim): wait display mode-set settle + desktop-ready fallback
4eb71d5 feat: DRM dual-boot menu, HarmonyOS bootanimation, full composite USB (MTP+HDC+ACM)
1b15405 feat(gps): bring SDX55M modem ONLINE via QRTR tqftpserv + modem_pr, GNSS engine ON
a088057 feat(gps): bring up SDX55M modem QMI_LOC and HarmonyOS GNSS HDI bridge
```

## 8. 建议接手顺序

1. 确认串口 COM8 在、`/compat/lib64/vendorGnssAdapter.so` md5 = `eb2f4226…`，查 `grep NETLOC_FIX ... | tail` 是否仍在增长。
2. 问用户「室内高德是否出蓝点」，完成网络定位的最后闭环。
3. 若要提升室内精度：带手机到室外有 GNSS fix 处停留 1~2 分钟，让 `net_db_learn` 校正 AP 库；观察 `NETLOC: learned N new APs` 日志。
4. 若要提升冷启动速度：研究 Gen9 的 A-GNSS / 网络辅助时间+位置注入（现已有 `0x0038`/`0x0039`，可加 SUPL/辅助星历）。
5. 若要修稳定性：攻 Sahara 竞态（`run_sahara()` vs `efs_sync_thread` 的 pipe 归属）。
