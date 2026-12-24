#!/usr/bin/env python3
"""Offline patcher for Xiaomi 12X (psyche) using mounted CMM-AL00 system.img in WSL2.
Generates into <out_dir>:
  - lib64/librender_service_base.z.so  (4 verified ARM64 Vulkan/Rosen patches)
  - etc/ld-musl-aarch64.path
  - etc/ld-musl-namespace-aarch64{,-New,-flex,-test}.ini
  - etc/sandbox/appdata-sandbox{,-isolated}.json  (adds /compat bind-mount into app sandboxes)
  - etc/param/distributed_file.para  (const.distributed_file_property.enabled=false for 4.19)
"""
import hashlib
import json
import struct
import sys
from pathlib import Path


def vaddr_to_foff(elf_bytes: bytes, vaddr: int) -> int:
    e_phoff = struct.unpack_from("<Q", elf_bytes, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", elf_bytes, 54)
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz, _memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", elf_bytes, off
        )
        if p_type == 1 and p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    raise RuntimeError(f"vaddr {hex(vaddr)} not in any PT_LOAD")


def patch_render_service_base(sys_root: Path, out_dir: Path) -> None:
    src = sys_root / "system/lib64/librender_service_base.z.so"
    b = bytearray(src.read_bytes())
    in_sha = hashlib.sha256(b).hexdigest()
    print(f"[rs_base] input sha256={in_sha} size={len(b)}")

    patches = [
        ("CreateVkImage handleType 0x8000->0x2000", 0x3e0148, "09009052", "09008452"),
        ("MakeBackendTexture RGB renderable 0x7->0x17", 0x3dfbbc, "e9008052", "e9028052"),
        ("CommitTransaction TF_ASYNC->TF_SYNC", 0x439e44, "21008052", "01008052"),
        ("SetScreenChangeCallback TF_ASYNC->TF_SYNC", 0x905154, "21008052", "01008052"),
    ]
    for desc, va, before_hex, after_hex in patches:
        fo = vaddr_to_foff(b, va)
        before = bytes.fromhex(before_hex)
        after = bytes.fromhex(after_hex)
        got = bytes(b[fo:fo + 4])
        if got != before:
            raise RuntimeError(f"{desc}: at va={hex(va)} fo={hex(fo)} expected {before_hex}, got {got.hex()}")
        b[fo:fo + 4] = after
        print(f"  [ok] {desc}: va={hex(va)} fo={hex(fo)} {before_hex} -> {after_hex}")

    dst = out_dir / "lib64/librender_service_base.z.so"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(b)
    print(f"[rs_base] wrote {dst} sha256={hashlib.sha256(b).hexdigest()}")


def patch_musl_namespaces(sys_root: Path, out_dir: Path) -> None:
    etc_out = out_dir / "etc/musl"
    etc_out.mkdir(parents=True, exist_ok=True)

    # 1) ld-musl-aarch64.path
    p_src = sys_root / "system/etc/ld-musl-aarch64.path"
    if p_src.exists():
        cur = p_src.read_text(encoding="utf-8").strip()
        if "/compat/lib:" not in cur:
            cur = f"/compat/lib:/compat/lib64:{cur}"
        (etc_out / "ld-musl-aarch64.path").write_bytes((cur + "\n").encode("utf-8"))
        print(f"[musl] patched ld-musl-aarch64.path")

    # 2) All 4 ld-musl-namespace-aarch64*.ini files
    for name in [
        "ld-musl-namespace-aarch64.ini",
        "ld-musl-namespace-aarch64-New.ini",
        "ld-musl-namespace-aarch64-flex.ini",
        "ld-musl-namespace-aarch64-test.ini",
    ]:
        src = sys_root / "system/etc" / name
        if not src.exists():
            continue
        lines = src.read_text(encoding="utf-8").splitlines()
        out_lines = []
        edits = 0
        for line in lines:
            stripped = line.strip()
            if stripped.startswith("systemscence =") and "/compat/bin" not in stripped:
                line = line.replace("systemscence =", "systemscence = /compat/bin:", 1)
                edits += 1
            elif ".lib.paths =" in stripped and "/compat/lib" not in stripped:
                key, val = line.split("=", 1)
                line = f"{key}= /compat/lib:/compat/lib64:{val.strip()}"
                edits += 1
            out_lines.append(line)
        (etc_out / name).write_bytes(("\n".join(out_lines) + "\n").encode("utf-8"))
        print(f"[musl] patched {name} ({edits} directives updated)")


def patch_sandboxes(sys_root: Path, out_dir: Path) -> None:
    sb_out = out_dir / "etc/sandbox"
    sb_out.mkdir(parents=True, exist_ok=True)
    compat_mount = {
        "src-path": "/compat",
        "sandbox-path": "/compat",
        "sandbox-flags": ["bind", "rec", "private"],
        "check-action-status": "false",
    }
    kgsl_mount = {
        "src-path": "/dev/kgsl-3d0",
        "sandbox-path": "/dev/kgsl-3d0",
        "sandbox-flags": ["bind", "private"],
        "check-action-status": "false",
    }

    for name in ["appdata-sandbox.json", "appdata-sandbox-isolated.json"]:
        src = sys_root / "system/etc/sandbox" / name
        data = json.loads(src.read_text(encoding="utf-8"))
        added = 0
        for entry in data.get("common", []):
            for section in ("app-base", "app-resources"):
                if section in entry and isinstance(entry[section], list):
                    for block in entry[section]:
                        mp = block.get("mount-paths")
                        if isinstance(mp, list):
                            existing = {m.get("sandbox-path") for m in mp if isinstance(m, dict)}
                            if "/compat" not in existing:
                                mp.insert(0, compat_mount)
                                added += 1
                            if "/dev/kgsl-3d0" not in existing:
                                mp.insert(1, kgsl_mount)
                                added += 1
                            break
        # Fallback if structure uses top-level common[0]["app-base"]
        assert added > 0, f"No mount-paths found in {name}!"
        dst = sb_out / name
        dst.write_bytes((json.dumps(data, indent=2) + "\n").encode("utf-8"))
        print(f"[sandbox] patched {name} (inserted {added} compat/kgsl mount entries)")


def patch_distributed_file_para(sys_root: Path, out_dir: Path) -> None:
    src = sys_root / "system/etc/param/distributed_file.para"
    text = src.read_text(encoding="utf-8")
    assert "const.distributed_file_property.enabled=true" in text, "expected distributed_file=true"
    text = text.replace(
        "const.distributed_file_property.enabled=true",
        "const.distributed_file_property.enabled=false",
    )
    dst = out_dir / "etc/param/distributed_file.para"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(text.replace("\r\n", "\n").encode("utf-8"))
    print(f"[param] patched distributed_file.para (disabled hmdfs)")


def patch_libvulkan(sys_root: Path, out_dir: Path) -> None:
    """Redirect OHOS libvulkan.so ICD/layer search path from /system/etc:/vendor/etc to /compat/etc
    so both render_service and sandboxed apps always load Mesa Turnip from /compat/etc/vulkan/icd.d/
    without Huawei Kirin implicit Vulkan layers interfering."""
    src = sys_root / "system/lib64/libvulkan.so"
    b = bytearray(src.read_bytes())
    needle = b"/system/etc:/vendor/etc\x00"
    off = b.find(needle)
    assert off >= 0, "libvulkan.so '/system/etc:/vendor/etc' string not found!"
    repl = b"/compat/etc" + b"\x00" * (len(needle) - len(b"/compat/etc"))
    assert len(repl) == len(needle)
    b[off:off + len(needle)] = repl
    dst = out_dir / "lib64/libvulkan.so"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(b)
    print(f"[vulkan] patched libvulkan.so @0x{off:x}: /system/etc:/vendor/etc -> /compat/etc")

    icd_dir = out_dir / "etc/vulkan/icd.d"
    icd_dir.mkdir(parents=True, exist_ok=True)
    icd_json = {
        "file_format_version": "1.0.0",
        "ICD": {
            "library_path": "/compat/lib/libvulkan_freedreno.so",
            "api_version": "1.4.305",
        },
    }
    (icd_dir / "freedreno_icd.aarch64.json").write_text(json.dumps(icd_json, indent=4) + "\n", encoding="utf-8")
    print(f"[vulkan] wrote {icd_dir / 'freedreno_icd.aarch64.json'}")


def patch_render_service(sys_root: Path, out_dir: Path) -> None:
    """Fix RSScreen::PhysicalScreenInit() in CMM-AL00 librender_service.z.so where
    capability_.type is compared to 10 BEFORE ScreenCapabilityInit() populates it,
    causing screen[0] to be misclassified as EXTERNAL_TYPE instead of BUILT_IN_TYPE."""
    src = sys_root / "system/lib64/librender_service.z.so"
    b = bytearray(src.read_bytes())
    va = 0x652b2c
    fo = vaddr_to_foff(b, va)
    before = bytes.fromhex("21010054")  # b.ne 0x652b50 (EXTERNAL_TYPE)
    after = bytes.fromhex("1f2003d5")   # nop -> fall through to SetScreenType(0 = BUILT_IN_TYPE)
    got = bytes(b[fo:fo + 4])
    if got != before:
        raise RuntimeError(f"librender_service.z.so @va={hex(va)} fo={hex(fo)} expected {before.hex()}, got {got.hex()}")
    b[fo:fo + 4] = after
    dst = out_dir / "lib64/librender_service.z.so"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(b)
    print(f"[rs] patched librender_service.z.so @va={hex(va)} fo={hex(fo)}: screen[0] -> BUILT_IN_TYPE")


def patch_antifreeze_sa_libs(sys_root: Path, out_dir: Path) -> None:
    """Eliminate synchronous multi-second UI main-thread stalls on missing optional SAs
    (which caused com.ohos.sceneboard & hwstartupguide 30s AppFreeze kill loops before first frame):
      1) libsamgr_proxy.z.so:
         - LoadSystemAbility(saId, timeout) @va=0x19810: 1s unit (0x3b9aca00 ns) -> ~50ms unit (0x02fbca00 ns)
           so active SAs still return in ~3ms while missing SAs fail in <=200ms instead of 4000ms.
         - GetSystemAbilityWrapper @va=0x219f0: retry count -6 (6x200ms=1200ms sleep) -> 0 (instant fail if missing).
      2) liblbsbase_module.z.so:
         - WaitLoadStateChange @va=0xe070,0xe07c: 5000ms steady_clock wait -> ~200ms wait.
      3) libaudio_policy_client.z.so:
         - GetAudioPolicyManagerProxy @va=0x3648c: GetSystemAbility(3009) -> CheckSystemAbility(3009).
    """
    specs = [
        (
            "system/lib64/chipset-sdk-sp/libsamgr_proxy.z.so",
            "lib64/libsamgr_proxy.z.so",
            [
                ("LoadSystemAbility 1s->50ms unit", 0x19810, "4873a772", "685fa072"),
                ("GetSystemAbilityWrapper -6->0 retries", 0x219f0, "bc008012", "1c008052"),
            ],
        ),
        (
            "system/lib64/liblbsbase_module.z.so",
            "lib64/liblbsbase_module.z.so",
            [
                ("WaitLoadStateChange 5s->200ms mid16", 0xe070, "a840a5f2", "687da1f2"),
                ("WaitLoadStateChange 5s->200ms hi16->nop", 0xe07c, "2800c0f2", "1f2003d5"),
            ],
        ),
        (
            "system/lib64/platformsdk/libaudio_policy_client.z.so",
            "lib64/libaudio_policy_client.z.so",
            [
                ("AudioPolicy GetSA->CheckSA", 0x3648c, "091140f9", "091540f9"),
            ],
        ),
        (
            "system/lib64/libaudio_policy_service.z.so",
            "lib64/libaudio_policy_service.z.so",
            [
                ("AudioPolicyService HDI wait 25->2", 0x2ecb7c, "36038052", "56008052"),
            ],
        ),
    ]
    for rel_src, rel_dst, patches in specs:
        src = sys_root / rel_src
        b = bytearray(src.read_bytes())
        for desc, va, before_hex, after_hex in patches:
            fo = vaddr_to_foff(b, va)
            before = bytes.fromhex(before_hex)
            after = bytes.fromhex(after_hex)
            got = bytes(b[fo:fo + 4])
            if got != before:
                raise RuntimeError(f"{rel_src} {desc}: @va={hex(va)} fo={hex(fo)} expected {before_hex}, got {got.hex()}")
            b[fo:fo + 4] = after
            print(f"  [ok] {src.name} {desc}: va={hex(va)} fo={hex(fo)} {before_hex} -> {after_hex}")
        dst = out_dir / rel_dst
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(b)
        print(f"[antifreeze] wrote {dst} ({len(b)} B)")


def patch_composer_service(vend_root: Path, out_dir: Path) -> None:
    """Fix per-frame anon_inode:sync_file FD leak in CMM-AL00 vendor
    libdisplay_composer_service_1.5.z.so (equivalent to AnyHarmonyOSNext
    patches/display/present-fence-export.json):
      NOP out the two redundant HdifdParcelable::Move() calls in OnCommit
      and ReplyCommitAndGetReleaseFence so ~HdifdParcelable() closes the
      original fence FD after FileDescriptorPack(..., true) dups it.
    """
    src = vend_root / "lib64/libdisplay_composer_service_1.5.z.so"
    b = bytearray(src.read_bytes())
    patches = [
        ("OnCommit HdifdParcelable::Move -> nop", 0x2317c, "2d3a0094", "1f2003d5"),
        ("ReplyCommitAndGetReleaseFence HdifdParcelable::Move -> nop", 0x2b600, "0c190094", "1f2003d5"),
    ]
    for desc, va, before_hex, after_hex in patches:
        fo = vaddr_to_foff(b, va)
        before = bytes.fromhex(before_hex)
        after = bytes.fromhex(after_hex)
        got = bytes(b[fo:fo + 4])
        if got != before:
            raise RuntimeError(f"composer_service {desc}: @va={hex(va)} fo={hex(fo)} expected {before_hex}, got {got.hex()}")
        b[fo:fo + 4] = after
        print(f"  [ok] libdisplay_composer_service_1.5.z.so {desc}: va={hex(va)} fo={hex(fo)} {before_hex} -> {after_hex}")
    dst = out_dir / "lib64/libdisplay_composer_service_1.5.z.so"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(b)
    print(f"[composer_svc] wrote {dst} ({len(b)} B)")


def patch_turnip_wait_timeout(out_dir: Path) -> None:
    """Fix SM8250 4.19 KGSL infinite wait in Mesa Turnip wait_timestamp_safe @va=0x67296c:
    csel w8, w10, wzr, hi (48819f1a) -> csinc w8, w10, wzr, hi (48859f1a)
    so expired/zero timeouts pass 1ms instead of 0 (which 4.19 adreno_drawctxt_wait
    converts to UINT_MAX). Idempotent if already patched.
    """
    vk = out_dir / "lib/libvulkan_freedreno.so"
    if not vk.exists():
        print("[turnip] skipped (lib/libvulkan_freedreno.so not found yet)")
        return
    b = bytearray(vk.read_bytes())
    va = 0x67296c
    fo = vaddr_to_foff(b, va)
    before = bytes.fromhex("48819f1a")
    after = bytes.fromhex("48859f1a")
    got = bytes(b[fo:fo + 4])
    if got == after:
        print(f"[turnip] libvulkan_freedreno.so @va={hex(va)} fo={hex(fo)}: already patched (csinc 1ms)")
        return
    if got != before:
        raise RuntimeError(f"libvulkan_freedreno.so @va={hex(va)} fo={hex(fo)} expected {before.hex()}, got {got.hex()}")
    b[fo:fo + 4] = after
    vk.write_bytes(b)
    print(f"[turnip] patched libvulkan_freedreno.so @va={hex(va)} fo={hex(fo)}: csel(0) -> csinc(1ms)")


def patch_power_mode_config(sys_root: Path, out_dir: Path) -> None:
    """Increase default DisplayOffTime (id=101 in proxy 600) from 30000ms to 3600000ms (1h)."""
    src = sys_root / "system/etc/power_config/power_mode_config.xml"
    text = src.read_text(encoding="utf-8")
    needle = '<switch id="101" value="30000" recover_flag="0"/>'
    repl = '<switch id="101" value="3600000" recover_flag="0"/>'
    assert needle in text, "power_mode_config.xml DisplayOffTime 30000 not found!"
    text = text.replace(needle, repl, 1)
    dst = out_dir / "etc/power_mode_config.xml"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(text.replace("\r\n", "\n").encode("utf-8"))
    print(f"[power] patched power_mode_config.xml (DisplayOffTime 30000 -> 3600000)")


def patch_ohos_para(sys_root: Path, out_dir: Path) -> None:
    """Set real Xiaomi 12X (psyche / 2112123AC / Qualcomm Snapdragon 870) identity
    in /system/etc/param/ohos.para for Settings -> About Phone."""
    src = sys_root / "system/etc/param/ohos.para"
    text = src.read_text(encoding="utf-8")
    replacements = [
        ("const.product.model=ohos", "const.product.model=2112123AC"),
        ('const.product.name="OpenHarmony 3.2"', 'const.product.name="Xiaomi 12X"'),
        ("const.product.devicetype=default", "const.product.devicetype=phone"),
        ("const.product.manufacturer=default", "const.product.manufacturer=Xiaomi"),
        ("const.product.brand=default", "const.product.brand=Xiaomi"),
        ("const.build.product=default", "const.build.product=psyche"),
        ("const.product.hardwareversion=default", "const.product.hardwareversion=SM8250-AC"),
    ]
    for old, new in replacements:
        assert old in text, f"ohos.para missing expected line: {old}"
        text = text.replace(old, new, 1)
    if "const.settings.processor_info_show=" not in text:
        text = text.rstrip("\n") + "\nconst.settings.processor_info_show=true\n"
    if "const.settings.processor_info_display=" not in text:
        text = text.rstrip("\n") + '\nconst.settings.processor_info_display="Qualcomm Snapdragon 870"\n'
    if "ohos.boot.vendor.ddrsize=" not in text:
        text = text.rstrip("\n") + "\nohos.boot.vendor.ddrsize=8\n"
    dst = out_dir / "etc/param/ohos.para"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(text.replace("\r\n", "\n").encode("utf-8"))
    print("[param] patched ohos.para (Xiaomi 12X / 2112123AC / Qualcomm Snapdragon 870 / 8 GB RAM)")


def patch_storage_manager(sys_root: Path, out_dir: Path) -> None:
    """Fix StorageTotalStatusService::GetTotalSize() rounding 64 GiB (/dev/sda37) up to 128 GB:
    On Xiaomi 12X, /data is 62.4 GiB (67.0 GB decimal) + / overlay 2.1 GB = 69.1 GB > 64e9,
    so stock GetTotalSize rounds up to 128 GB and shows 76.8 GB used instead of ~12.8 GB / 64 GB.
    Patch VA 0xbe900 (fo 0xbd900): `adds x21, x22, x23` (d50217ab) -> `subs x21, x22, x22, lsr #3`
    (d50e56eb), scaling any N GiB partition by 7/8 (~0.94*N GB decimal) so GetTotalSize rounds
    to exact N GB (64 GB for 64 GiB, 128 GB for 128 GiB, etc.) with V=0."""
    src = sys_root / "system/lib64/libstorage_manager.z.so"
    data = bytearray(src.read_bytes())
    va = 0xbe900
    fo = vaddr_to_foff(data, va)
    before = bytes.fromhex("d50217ab")
    after = bytes.fromhex("d50e56eb")
    assert data[fo:fo + 4] == before, (
        f"libstorage_manager.z.so @va={hex(va)} fo={hex(fo)} mismatch: got {data[fo:fo+4].hex()}"
    )
    data[fo:fo + 4] = after
    dst = out_dir / "lib64/libstorage_manager.z.so"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)
    print(f"[storage] patched libstorage_manager.z.so @va={hex(va)} fo={hex(fo)}: 64 GiB -> exact 64 GB")


if __name__ == "__main__":
    sys_root = Path(sys.argv[1])
    out_dir = Path(sys.argv[2])
    vend_root = Path(sys.argv[3]) if len(sys.argv) > 3 else Path("/tmp/cmm_vend")
    patch_render_service_base(sys_root, out_dir)
    patch_render_service(sys_root, out_dir)
    patch_antifreeze_sa_libs(sys_root, out_dir)
    patch_composer_service(vend_root, out_dir)
    patch_turnip_wait_timeout(out_dir)
    patch_libvulkan(sys_root, out_dir)
    patch_musl_namespaces(sys_root, out_dir)
    patch_sandboxes(sys_root, out_dir)
    patch_distributed_file_para(sys_root, out_dir)
    patch_power_mode_config(sys_root, out_dir)
    patch_ohos_para(sys_root, out_dir)
    patch_storage_manager(sys_root, out_dir)
    print("OFFLINE_CMM_PATCHES_DONE")
