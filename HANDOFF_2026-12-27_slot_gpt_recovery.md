# 2026-12-27 事故记录：槽 B 实验导致 GPT 槽元数据损坏与恢复

## 1. 现象（用户报告）
- 刷入 `boot_b = hmos-stage3-dualboot.img` 并把活动槽切到 B 后：开机不能自动进鸿蒙，进不了 recovery 切回槽 A；
- 即使能进双系统菜单，选「2. Android (Slot A)」也进不了安卓，重启直接落 fastboot；
- 进一步实测：`fastboot boot <任何镜像>`（包括原厂 `boot_a`）都报
  `Failed to load/authenticate boot image: Device Error`；两槽均 3 秒内跌回 fastboot。

## 2. 根因：旧 `psyche_bootmenu` 的切槽只改 boot_a/boot_b 属性位，没赛道 A/B 的 GPT type GUID
高通 ABL 把活动槽记录在 **两处**，两处必须一致，否则一律 `Device Error`（拒绝启动任何槽/任何 `fastboot boot`）：
1. **GPT 分区属性 byte6（bits 48..55）**：
   - bits 0..1 priority，bit2 = active (bit50, `0x04`)，bits 3..5 tries，bit6 successful (`0x40`)，bit7 unbootable (`0x80`)；
   - `boot_<active>` byte6 = `0x3F`（priority 3 + active + tries 7 + successful/unbootable 0）；`boot_<old>` 清 bit50/bit48、置 bit49（`(b & ~0x05) | 0x02`）；
   - 其余所有带槽后缀分区：目标槽置 active 位 `0x04`，旧槽清 `0x04`。
2. **GPT 分区 type GUID**：活动槽的每个分区带自己的真实 type GUID；非活动槽的**所有**分区都是通用非活动 GUID
   `77036CD4-03D5-42BB-8ED1-37E5A88BAA34`（磁盘字节序 `d4 6c 03 77 d5 03 bb 42 8e d1 37 e5 a8 8b aa 34`）。
   切槽 = **把所有 `_a/_b` 分区对的 type GUID 互换**（原厂 `boot_a` 真实 GUID = `20117F86-E985-4357-B9EE-374BC1D8487D`）。
   UFS 设备还会切 UFS boot LUN（`bBootLunEn`，qbootctl 的 UFS 路径）。

旧菜单只把 `boot_a` byte6 写成 `0x3F`、`boot_b` 写 `0x32`，既没互换成对 type GUID，也没改其它分区的属性位：
→ 属性位说「A 活动」而 boot_a 的 type GUID 仍是「非活动 GUID」→ 之后 ABL 自己的 `fastboot set_active a/b`
也会被错误状态带偏（它的算法从 attr 反推 active，再搬运 GUID，无法自愈），两槽全挂。

## 3. 恢复过程（已实机验证成功）
- 官方线刷包（OS1.0.15.0.TLDCNXM，cdnorg.d.miui.com）**流式下载前 ~30MB**（tar 里 `images/gpt_both4.bin` 排在最前），
  无需下完整 6GB 包；提取 `gpt_both4.bin`（45056B，md5 `2b12ed0941a4fb91714d82962304bb2e`）、`gpt_backup4.bin`、`flash_all*.bat/sh`。
  已另存 `local-backup/sde_gpt_both4_stock.bin` / `local-backup/sde_gpt_backup4_stock.bin`。
- 核对：原厂 LUN4 GPT 65 个分区名/尺寸与设备 `fastboot getvar all` 完全一致（boot_a idx 11 / boot_b idx 36，UFS 4096B 扇区，96 entries）。
- **写入命令**：`fastboot -s 7467981d flash partition:4 local-backup/sde_gpt_both4_stock.bin`
  （小米 fastboot 的 `partition:N` = 物理 LUN N 的整块 GPT：primary + 备份一起写；返回 Sending/Writing OKAY，0.25s）。
- `fastboot reboot` 后：设备枚举 `VID_2717&PID_FF40`（MTP，Windows 显示「Xiaomi 12X」/ WPD OK）→ **原版安卓槽 A 恢复启动**。
- ⚠️ **绝不要**用官方 `gpt_both0.bin` 刷 LUN0：本机 LUN0 已被改造（原 `darwin` → `hmos`，且 userdata 布局是较新 HyperOS 的 172GB），刷原厂 LUN0 GPT 会丢 `hmos` 分区。
- 注意：官方原厂 `gpt_both4.bin` 里槽属性位全是 0（出厂态），开机后由 bootloader/Android 自己写入活动槽状态；`fastboot flash partition:4` 后 `getvar current-slot` 可能短暂仍报旧缓存值，以重启后实际启动为准。

## 4. 已改代码
- `tools/psyche_bootmenu.c`：重写切槽 `gpt_switch_on_dev()`：
  - 读主/备 GPT 并校验 header CRC、entries CRC、主备 entries 逐字节一致（不一致直接拒绝写）；
  - 按名字配对全部 `_a/_b`（本机 LUN4 共 25 对），校验 type GUID 与 attr 一致性（不一致拒绝写）；
  - 支持出厂全 0 属性态（视为 slot A）；
  - 真正切槽时：互换每对 type GUID → 目标槽所有分区置 active 位、旧槽清除 → boot 新槽 `0x3F`、旧槽 `(b & ~0x05) | 0x02` → 重算 CRC → 先写备份 GPT 再写主 GPT；`--show-slots` 打印全部配对状态；
  - 重新编译 `ramdisk/bin/psyche_bootmenu`（静态 aarch64-musl，51,928B，md5 `de32864468cbf46b91684aaffe118627`），
    并用 `tools/repack_dualboot.py` 重打 `release-stage3/hmos-stage3-dualboot.img`（56,512,512B，md5 `e1239d6c52415f23aebcd3686ca1ff63`）。
- `tools/psyche_gptdump.c`：只读打印 UFS LUN4 GPT 全部条目（attr/byte6/active/successful/unbootable/type GUID），
  可用于后续在 HarmonyOS 侧核对（zig 静态 aarch64-musl）。

## 5. 待做（下次接手）
1. 手机进 fastboot 后验证：`fastboot boot release-stage3/hmos-stage3-dualboot.img` 是否恢复可用（GPT 已修复应恢复），并实测 `--show-slots` 输出。
2. 重新刷 `boot_b = 新版 hmos-stage3-dualboot.img`；验证槽 B 激活方式：
   - `fastboot set_active b`（ABL 自己做正确 GUID 交换 + 属性更新）→ `fastboot reboot`
   - 若槽 B 因 AVB（vbmeta_b 校验自定义 boot_b）被拒：考虑 `fastboot --disable-verity --disable-verification flash vbmeta_b <vbmeta.img>`（只动槽 B，红线允许；绝不动 vbmeta_a）。
   - 注意槽 B 常规启动时 ABL 可能同时加载 `vendor_boot_b`/`dtbo_b`（原厂安卓的），若与自制内核/ramdisk 冲突，评估在槽 B 擦除/替换这两个非保护分区的影响。
3. 在槽 B 菜单选 Android 验证新 `gpt_switch_on_dev('a')` 能正确切回槽 A 并启动原版安卓（A→B→A 往返多次）。
4. 回写 `psyche_gptdump` 到 `/compat/bin` 便于在鸿蒙侧随时检查 GPT 状态。
