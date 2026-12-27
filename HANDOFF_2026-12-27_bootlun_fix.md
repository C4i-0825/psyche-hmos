# 2026-12-27 双系统切槽真正根因：UFS boot LUN（bBootLunEn）+ LUN1/LUN2 XBL GPT 标记

## 症状回顾
- 槽 B 状态开机进不了鸿蒙 / 掉 fastboot；菜单位 `Android` 切槽后重启进 fastboot；
  甚至 `fastboot boot` 任何镜像都报 `Failed to load/authenticate boot image: Device Error`。
- ABL 自己的 `fastboot set_active a|b` + 重启时，只有切到 **boot LUN 一致** 的槽才能启动。

## 决定性证据（LUN0 `logfs` 里的 UEFI/ABL 日志）
`logfs` 是 FAT12（`UEFILOG*.TXT` / `EFILOG*.TXT`），在鸿蒙里可读：
`/dev/sda` LBA 4096 起 8MB（skip=4096 count=2048 bs=4096），`strings` 后 grep。
关键行：
```
UFS Boot LUN: 1 | 2                (XBL 早期打印：当前生效的 UFS boot LUN)
Active Slot _b is bootable, retry count 6
Boot lun: 1 and BootableSlot: _b do not match
Err: line:1666 FindBootableSlot() status: Device Error
Err: line:1768 LoadImageAndAuth() status: Device Error
LoadImageAndAuth failed: Device Error
Launching fastboot
...
Handling Cmd: set_active:b / Alternate slot _a, New slot _b
Handling Cmd: set_active:a / Alternate slot _b, New slot _a
Switching the boot lun from 2 to 1        (或 "Boot lun mismatch switch from 2 to 1")
```
→ 槽位不只记录在 LUN4/LUN0 GPT，还记录在 “boot LUN” 选择器里；ABL 切槽时会把
boot LUN 一起切到与目标槽一致（A↔1, B↔2），否则 FindBootableSlot() 直接拒绝。

## 槽位元数据实际分布在 4 个地方（切槽必须全部同步）
1. **LUN4 `/dev/sde` GPT**：25 对 `_a/_b` 的 type GUID 互换（非活跃槽统一为
   `77036CD4-03D5-42BB-8ED1-37E5A88BAA34`）+ 每个分区 attr byte6 active 位 0x04；
   boot 分区特殊：新槽 0x3F，旧槽 `(b & ~0x05) | 0x02`；vendor_boot_b 只在切到 B 时
   置 0x04，切回 A 时才清 0x00（A 态 vendor_boot_a 恒 0x04）。
2. **LUN0 `/dev/sda` GPT**：`vbmeta_system_a/b` 同样 GUID 互换 + active 位翻转。
3. **LUN1 `/dev/sdb` GPT**：`xbl_a`、`xbl_config_a` 两个 entry 的 attr byte6
   active 位：A 态 0xC4（置位），B 态 0xC0（清零）。
   **LUN2 `/dev/sdc` GPT**：`xbl_b`、`xbl_config_b` 相反：A 态 0xC0，B 态 0xC4。
   （只改 byte6 bit2 + 主/备 GPT 的 header CRC / entries CRC，已按字节与 ABL 输出比对一致）
4. **UFS 设备属性 `bBootLunEn`（QUERY ATTR idn=0x00）**：1 = Boot LU A（LUN1），
   2 = Boot LU B（LUN2）。XBL 的 “UFS Boot LUN: N” 就是它。

## 在 Linux(鸿蒙) 里读写 bBootLunEn
- sysfs 只读可看当前值：
  `/sys/devices/platform/soc/1d84000.ufshc/attributes/boot_lun_enabled`（0x1/0x2）。
- 写：Qualcomm `UFS_IOCTL_QUERY`（0x5388）发到 sdb 的 SCSI generic 节点
  （`/sys/block/sdb/device/scsi_generic/sgN` → `mknod c 21 N`）。
  结构（本内核实测，msm-4.19 风格）：
  ```c
  struct ufs_ioctl_query_data { u32 opcode; u8 idn; u8 index; u16 buf_size; u8 buffer[]; };
  // opcode: 0x03 READ_ATTR / 0x04 WRITE_ATTR；idn=0x00；buf_size=4；value=u32 本机序（1/2）
  ```
- 该内核下 `/sys/class/bsg/*` 的 SG_IO 一律 `EINVAL`（不可用），必须走上面的 SG ioctl。
- 注意：写 bBootLunEn 只能写 1 或 2（写 0/其他值可能无法开机），写后读回校验。

## 工具修改（`tools/psyche_bootmenu.c`）
- 新增 `open_lun_sd()` / `gpt_bootlun_switch()`：校验并翻转 LUN1/LUN2 上 xbl 标记，
  主/备 GPT + CRC 全写 + 回读校验 + O_DIRECT 校验。
- 新增 `ufs_open_sg()` / `ufs_query_attr()` / `ufs_get_boot_lun()` / `ufs_set_boot_lun()`。
- `gpt_slot_op()`：先只读预检 4 个 GPT + 当前 bBootLunEn；对 4 个 GPT 拍快照；
  依次写 LUN4 → LUN0 → LUN1 → LUN2 → 最后写 bBootLunEn（失败则 4 个 GPT 全回滚）。
- `--show-slots` 现在输出 4 个 GPT 校验 + `UFS bBootLunEn = N (boot LUN A/LUN1 = slot a)`
  一致性检查。
- 配套测试工具：`tools/psyche_ufsbl.c`（读取/写入 bBootLunEn 的独立小工具）。

## 实测结果（2026-12-27 下午）
- 从 fastboot `set_active b` + `reboot` → 槽 B 鸿蒙正常开机（约 78s，含菜单 5s + orange）。
- 槽 A 鸿蒙内执行 `psyche_bootmenu --set-slot b` → 重启 → 槽 B 鸿蒙正常开机。
- 槽 B 鸿蒙内执行 `--set-slot a`（菜单选 Android 的等价路径）→ 写 GPT×4 + bBootLunEn 2→1
  → `reboot` → **槽 A 原版安卓正常开机**（约 21s，USB VID_2717&PID_FF40 MTP）。
- `--show-slots` 在 A/B 两态均报告 4 GPT + UFS bBootLunEn 一致。

## 产物
- `ramdisk/bin/psyche_bootmenu` md5 `d2412585a1472c6ce48d2b3cb65253b9`
- `release-stage3/hmos-stage3-dualboot.img` md5 `5b303f8dc436e95573d9f2ba8a82f49a`
  (header v3, kernel 55506960, ramdisk 1005872, 共 56520704 字节)

## 最终刷机与闭环验证（2026-12-27 14:25）
- 用户进 fastboot 后：`fastboot flash boot_b hmos-stage3-dualboot.img` OK
  （Sending 55196 KB），`fastboot set_active b` OK → `getvar current-slot: b` → `reboot`。
- 槽 B 启动进入板载双系统菜单（用户可见"1 鸿蒙 / 2 安卓 / 3 Fastboot"）；
  用户手动选择 **2. Android (Slot A)** → 菜单内 `gpt_slot_op('a')` 成功
  （写 4 个 GPT + UFS bBootLunEn 2→1）→ 自动重启 → **槽 A 原版安卓正常开机**
  （28.5s 出现 VID_2717&PID_FF40 MTP）。至此"槽 B 最终镜像板载菜单 → Android → 槽 A 安卓"
  端到端闭环已验证通过。
- 当前手机状态：槽 A 安卓运行中；`boot_b` 已是最终版镜像（md5 5b303f8d…），
  切到槽 B（fastboot set_active b 或鸿蒙内 --set-slot b）即可再次进入槽 B 菜单/鸿蒙。

## 待做
- （可选）再确认一次槽 B 最终镜像选中"1. HarmonyOS NEXT"或 5 秒倒计时自动进鸿蒙；
  内核/ramdisk 与前次已验证版本一致，仅 bootmenu 变更，风险低。

## 排查技巧备忘
- fastboot 设备在 `VID_18D1&PID_D00D`；安卓 `VID_2717&PID_FF40`(MTP)；鸿蒙 `VID_12D1&PID_5000`(COM8)。
- 串口 shell 一行不要超过 ~200 字符，且建议一条命令一行（长行换行会被 busybox lineedit 搞乱）。
- 不要在设备上一次拉太长的 base64 输出（>~40KB 会被截断），分块取。
