#!/usr/bin/env python3
"""
Patch CMM-AL00 /system/etc/storage_daemon/storage_mount_info.json for Linux 4.19:
1) Add 'check_mounted' + change 'shared' -> 'private' on appdata-mount-startup
   nosharefs/docs & sharefs/docs so retry loops CANNOT trigger an exponential
   MS_SHARED mount propagation bomb (which hit mount_max=100,000 and hung PrepareAddUser(100)!).
2) Convert 'file-system-type: sharefs' entries to plain bind mounts (4.19 has no sharefs).
"""
import json
import pathlib

SRC = pathlib.Path("/tmp/cmm_sys/system/etc/storage_daemon/storage_mount_info.json")
DST = pathlib.Path("/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos/release-stage3/compat/etc/storage_mount_info.json")

obj = json.loads(SRC.read_text(encoding="utf-8"))
patched_startup = 0
patched_sharefs = 0

for section, entries in obj.items():
    print(f"=== {section} ({len(entries)} entries) ===")
    for idx, item in enumerate(entries):
        src_p = item.get("src-path", "")
        dst_p = item.get("dest-path", "")
        fs_t = item.get("file-system-type", "")
        flags = item.get("mount-flags", [])
        opts = item.get("options", "")
        print(f"  [{idx:02d}] src={src_p!r} dst={dst_p!r} fs={fs_t!r} flags={flags} opts={opts!r}")

        if section in ("appdata-mount-startup", "appdata-mount"):
            if "bind" in flags and "check_mounted" not in opts:
                item["options"] = "check_mounted" if not opts else f"{opts},check_mounted"
                patched_startup += 1
            if flags == ["shared"]:
                item["mount-flags"] = ["slave"]
                patched_startup += 1

        if fs_t == "sharefs":
            item.pop("file-system-type", None)
            item.pop("data", None)
            item["mount-flags"] = ["bind", "rec"]
            if "check_mounted" not in item.get("options", ""):
                cur = item.get("options", "")
                item["options"] = "check_mounted" if not cur else f"{cur},check_mounted"
            patched_sharefs += 1

DST.parent.mkdir(parents=True, exist_ok=True)
DST.write_text(json.dumps(obj, indent=4) + "\n", encoding="utf-8")
print(f"\nPatched {DST}: startup_fixes={patched_startup}, sharefs_to_bind={patched_sharefs}")
