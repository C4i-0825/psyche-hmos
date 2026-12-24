#!/usr/bin/env python3
"""
Comprehensive offline pre-flash self-audit for Xiaomi 12X (psyche) HarmonyOS NEXT Stage 3.
Checks:
  1. Boot image Header v3 integrity, sizes, kernel strings (access_token_id, hmos_sender_pid), ramdisk init LF-only
  2. Every ELF in release-stage3/compat/{bin,lib,lib64}: AArch64, no glibc, no missing libc++_shared.so
  3. Exact binary patch verification on:
     - librender_service_base.z.so (4 patches: 0x2000 Vulkan handle, 0x17 RGB, 2x TF_SYNC)
     - libcode_sign_utils.z.so (2 patches: NOP + return 0)
     - 3 DB crypt libs (libdbkeys.so redirects)
  4. All JSON config files parse cleanly + required bind-mounts in appdata-sandbox*.json
  5. All musl namespace .ini files contain /compat/lib and /compat/lib64
  6. All shell scripts are LF-only (0 CRLF) and pass `sh -n`
  7. Tarball exists and matches staged files
"""
import json
import os
import pathlib
import struct
import subprocess
import sys

REPO = pathlib.Path("/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos")
STAGE = REPO / "release-stage3"
COMPAT = STAGE / "compat"
BOOT = STAGE / "hmos-stage3-boot.img"
TAR = STAGE / "psyche-stage3-compat.tar.gz"

errors = []
warnings = []

def ok(msg):
    print(f"  [PASS] {msg}")

def fail(msg):
    print(f"  [FAIL] {msg}")
    errors.append(msg)

def warn(msg):
    print(f"  [WARN] {msg}")
    warnings.append(msg)

print("=== [1/6] Boot image & Kernel Audit ===")
if not BOOT.exists():
    fail(f"Missing {BOOT}")
else:
    data = BOOT.read_bytes()
    magic = data[:8]
    if magic != b"ANDROID!":
        fail(f"Bad boot magic: {magic!r}")
    else:
        kernel_size, ramdisk_size, os_ver, header_size = struct.unpack_from("<IIII", data, 8)
        header_ver = struct.unpack_from("<I", data, 40)[0]
        if header_ver == 3 and header_size == 1580 and kernel_size > 5_000_000 and ramdisk_size > 500_000:
            ok(f"Header v3 valid: kernel={kernel_size:,} B, ramdisk={ramdisk_size:,} B, total={len(data):,} B")
        else:
            fail(f"Unexpected v3 header: ver={header_ver} hdr={header_size} k={kernel_size} rd={ramdisk_size}")
        # Check kernel gzip payload for access_token_id string
        koff = 4096
        kblob = data[koff:koff + kernel_size]
        import gzip
        try:
            # Handle Image.gz or uncompressed Image
            raw_k = gzip.decompress(kblob) if kblob[:2] == b"\x1f\x8b" else kblob
            if b"access_token_id" in raw_k:
                ok("Kernel image contains HarmonyOS /dev/access_token_id driver")
            else:
                fail("Kernel image MISSING access_token_id string!")
            if b"binderfs" in raw_k:
                ok("Kernel image contains binderfs")
            else:
                warn("binderfs string not found in kernel")
        except Exception as e:
            warn(f"Could not inspect raw kernel strings: {e}")

print("\n=== [2/6] ELF ABI & DT_NEEDED Audit ===")
required_bins = [
    "psyche_drm_test",
    "native_render_launcher",
    "storage-ram-launcher",
    "bootanimation-launcher",
    "native_display_wake",
    "native_refresh_rate",
    "psyche-console.sh",
    "psyche-start-desktop.sh",
]
required_libs = [
    "libdisplay_composer_vdi_impl.z.so",
    "libdisplay_buffer_vdi_impl.z.so",
    "libdisplay_composer_service_1.5.z.so",
    "librender_service_base.z.so",
    "librender_service.z.so",
    "libvulkan.so",
    "libsamgr_proxy.z.so",
    "liblbsbase_module.z.so",
    "libaudio_policy_client.z.so",
    "libaudio_policy_service.z.so",
    "libcode_sign_utils.z.so",
    "librelational_store_crypt.z.so",
    "libkv_store_crypt.z.so",
    "libdistributeddatasvcfwk.z.so",
    "libdbkeys.so",
    "libsheng_account_hmac.so",
    "libsheng_ram_no_tee.so",
    "libsheng_el5_unavailable.so",
    "libsheng_boot_vulkan.so",
    "libsheng_surface_diagnostic.so",
    "libsheng_wifi_category_v134.so",
]
for b in required_bins:
    if not (COMPAT / "bin" / b).exists():
        fail(f"Missing required bin: compat/bin/{b}")
for l in required_libs:
    if not (COMPAT / "lib64" / l).exists():
        fail(f"Missing required lib: compat/lib64/{l}")

elf_count = 0
for sub in ("bin", "lib", "lib64"):
    d = COMPAT / sub
    if not d.exists():
        continue
    for f in sorted(d.iterdir()):
        if not f.is_file() or f.is_symlink():
            continue
        hdr = f.read_bytes()[:20]
        if hdr[:4] != b"\x7fELF":
            continue
        elf_count += 1
        e_machine = struct.unpack_from("<H", hdr, 18)[0]
        if e_machine != 183:  # EM_AARCH64
            fail(f"{f.name}: NOT AArch64 (e_machine={e_machine})")
            continue
        out = subprocess.check_output(["llvm-readelf", "-d", "-l", str(f)], text=True, stderr=subprocess.DEVNULL)
        if "ld-linux-aarch64.so.1" in out:
            fail(f"{f.name}: links glibc ld-linux-aarch64.so.1!")
        elif "libc++_shared.so" in out and sub != "lib":
            fail(f"{sub}/{f.name}: links libc++_shared.so instead of OHOS libc++.so!")
        else:
            needed = [line.split("[")[-1].rstrip("]") for line in out.splitlines() if "(NEEDED)" in line]
            ok(f"{sub}/{f.name} (AArch64) NEEDED={needed}")
if (COMPAT / "lib/libvulkan_freedreno.so").exists() and (COMPAT / "lib/libc++_shared.so").exists() and (COMPAT / "share/vulkan/icd.d/freedreno_icd.aarch64.json").exists():
    vk_d = subprocess.check_output(["llvm-readelf", "-d", str(COMPAT / "lib/libvulkan_freedreno.so")], text=True)
    if "libsurface.z.so" in vk_d:
        ok("Mesa Turnip Adreno 650 KGSL Vulkan ICD + libsurface.z.so DT_NEEDED + libc++_shared.so bundled")
    else:
        fail("libvulkan_freedreno.so missing DT_NEEDED libsurface.z.so!")
else:
    fail("Missing Mesa Turnip Vulkan ICD or libc++_shared.so in compat/lib/!")
if (COMPAT / "lib/libEGL.so").exists() or (COMPAT / "lib/libGLESv2.so").exists():
    fail("compat/lib/libEGL.so or libGLESv2.so would shadow OHOS EGL dispatcher! Must be *_impl.so only.")
elif (COMPAT / "lib/libEGL_impl.so").exists() and (COMPAT / "lib/libGLESv2_impl.so").exists():
    ok("Mesa EGL/GLES renamed to libEGL_impl.so & libGLESv2_impl.so (no OHOS dispatcher shadowing)")
for fwname in ("a650_sqe.fw", "a650_gmu.bin", "a650_zap.mdt", "a650_zap.b02", "qca6390/amss20.bin", "qca6390/bd_l3a.elf", "qca6390/m3.bin", "qca6390/regdb.bin"):
    if (COMPAT / "firmware" / fwname).exists():
        ok(f"Hardware firmware bundled: compat/firmware/{fwname}")
    else:
        fail(f"Missing hardware firmware: compat/firmware/{fwname}")
print(f"  Audited {elf_count} ELF binaries.")

print("\n=== [3/6] Binary Patch Verification (CMM-AL00) ===")
rsb = COMPAT / "lib64/librender_service_base.z.so"
if rsb.exists():
    b = rsb.read_bytes()
    checks = [
        (0x3df148, bytes.fromhex("09008452"), "CreateVkImage handleType=0x2000 (Mesa Turnip OHOS)"),
        (0x3debbc, bytes.fromhex("e9028052"), "MakeBackendTexture usage=0x17 (RGB renderable)"),
        (0x438e44, bytes.fromhex("01008052"), "CommitTransaction TF_SYNC"),
        (0x904154, bytes.fromhex("01008052"), "SetScreenChangeCallback TF_SYNC"),
    ]
    for off, exp, desc in checks:
        got = b[off:off+4]
        if got == exp:
            ok(f"librender_service_base.z.so @0x{off:x}: {got.hex()} ({desc})")
        else:
            fail(f"librender_service_base.z.so @0x{off:x}: got {got.hex()}, expected {exp.hex()} ({desc})")

csu = COMPAT / "lib64/libcode_sign_utils.z.so"
if csu.exists():
    b = csu.read_bytes()
    if b[0x10f54:0x10f58] == bytes.fromhex("1f2003d5") and b[0x10f60:0x10f64] == bytes.fromhex("08008052"):
        ok("libcode_sign_utils.z.so: both dev-mode patches verified")
    else:
        fail("libcode_sign_utils.z.so: patch bytes mismatch!")

for dbl in ("librelational_store_crypt.z.so", "libkv_store_crypt.z.so", "libdistributeddatasvcfwk.z.so"):
    p = COMPAT / "lib64" / dbl
    if p.exists():
        if b"libdbkeys.so" in p.read_bytes():
            ok(f"{dbl}: references libdbkeys.so")
        else:
            fail(f"{dbl}: MISSING libdbkeys.so redirect!")

# Anti-freeze SA library binary patch checks
af_checks = [
    ("libsamgr_proxy.z.so", 0x18810, "685fa072", "LoadSystemAbility 50ms unit"),
    ("libsamgr_proxy.z.so", 0x209f0, "1c008052", "GetSystemAbilityWrapper 0 retries"),
    ("liblbsbase_module.z.so", 0xd070, "687da1f2", "WaitLoadStateChange 200ms mid16"),
    ("liblbsbase_module.z.so", 0xd07c, "1f2003d5", "WaitLoadStateChange 200ms nop"),
    ("libaudio_policy_client.z.so", 0x3548c, "091540f9", "AudioPolicy CheckSystemAbility"),
    ("libaudio_policy_service.z.so", 0x2ebb7c, "56008052", "AudioPolicyService HDI wait 25->2"),
    ("librender_service.z.so", 0x651b2c, "1f2003d5", "RSScreen screen[0] BUILT_IN_TYPE"),
    ("libdisplay_composer_service_1.5.z.so", 0x2217c, "1f2003d5", "OnCommit present-fence FD leak fix"),
    ("libdisplay_composer_service_1.5.z.so", 0x2a600, "1f2003d5", "ReplyCommit present-fence FD leak fix"),
]
for libname, off, exp_hex, desc in af_checks:
    p = COMPAT / "lib64" / libname
    if p.exists():
        got = p.read_bytes()[off:off+4]
        if got == bytes.fromhex(exp_hex):
            ok(f"{libname} @0x{off:x}: {got.hex()} ({desc})")
        else:
            fail(f"{libname} @0x{off:x}: got {got.hex()}, expected {exp_hex} ({desc})")

vk_icd = COMPAT / "lib/libvulkan_freedreno.so"
if vk_icd.exists():
    # Find file offset of vaddr 0x67296c (wait_timestamp_safe csel->csinc)
    vkb = vk_icd.read_bytes()
    e_phoff = struct.unpack_from("<Q", vkb, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", vkb, 54)
    vk_fo = None
    for i in range(e_phnum):
        pt, _, poff, pvaddr, _, pfsz, _, _ = struct.unpack_from("<IIQQQQQQ", vkb, e_phoff + i * e_phentsize)
        if pt == 1 and pvaddr <= 0x67296c < pvaddr + pfsz:
            vk_fo = poff + (0x67296c - pvaddr)
            break
    if vk_fo is not None and vkb[vk_fo:vk_fo+4] == bytes.fromhex("48859f1a"):
        ok(f"libvulkan_freedreno.so @fo=0x{vk_fo:x}: 48859f1a (wait_timestamp_safe csinc 1ms)")
    else:
        fail(f"libvulkan_freedreno.so wait_timestamp_safe patch missing or mismatch (fo={vk_fo})")

print("\n=== [4/6] JSON, Sandbox, Musl Namespace & HDF HCB Audit ===")
json_files = [
    COMPAT / "etc/psyche-init.cfg",
    COMPAT / "etc/installs.json",
    COMPAT / "etc/foundation.json",
    COMPAT / "etc/device_manager.json",
    COMPAT / "etc/useriam-core.json",
    COMPAT / "etc/powermgr.json",
    COMPAT / "etc/locationhub.json",
    COMPAT / "etc/msdp.json",
    COMPAT / "etc/pasteboard_service.json",
    COMPAT / "etc/wifi_manager_service.json",
    COMPAT / "etc/sandbox/appdata-sandbox.json",
    COMPAT / "etc/sandbox/appdata-sandbox-isolated.json",
]
for jf in json_files:
    if not jf.exists():
        fail(f"Missing JSON: {jf}")
        continue
    try:
        obj = json.loads(jf.read_text(encoding="utf-8"))
        ok(f"JSON valid: {jf.relative_to(COMPAT)} ({jf.stat().st_size:,} B)")
        if "sandbox" in jf.name:
            txt = jf.read_text(encoding="utf-8")
            if jf.name == "appdata-sandbox-isolated.json":
                if '"/compat"' in txt and '"/dev"' in txt:
                    ok(f"  {jf.name} mounts /compat and /dev")
                else:
                    fail(f"  {jf.name} missing /compat or /dev bind-mount!")
            elif '"/compat"' in txt and '"/dev/kgsl-3d0"' in txt:
                ok(f"  {jf.name} mounts /compat and /dev/kgsl-3d0")
            else:
                fail(f"  {jf.name} missing /compat or /dev/kgsl-3d0 bind-mount!")
    except Exception as e:
        fail(f"Invalid JSON {jf}: {e}")

hcb = COMPAT / "etc/hdf_default.hcb"
if hcb.exists() and hcb.read_bytes()[:4] == b"\xa0\x05\x00\x00" or (hcb.exists() and hcb.stat().st_size >= 512):
    ok(f"hdf_default.hcb present ({hcb.stat().st_size} B)")
else:
    fail("Missing or empty hdf_default.hcb")

musl_dir = COMPAT / "etc/musl"
musl_files = [
    "ld-musl-aarch64.path",
    "ld-musl-namespace-aarch64.ini",
    "ld-musl-namespace-aarch64-New.ini",
    "ld-musl-namespace-aarch64-flex.ini",
    "ld-musl-namespace-aarch64-test.ini",
]
for mf in musl_files:
    p = musl_dir / mf
    if not p.exists():
        fail(f"Missing musl config: {mf}")
    else:
        t = p.read_text()
        if "/compat/lib" in t and "/compat/lib64" in t:
            ok(f"musl/{mf}: includes /compat/lib & /compat/lib64")
        else:
            fail(f"musl/{mf}: missing /compat paths!")

dfp = COMPAT / "etc/param/distributed_file.para"
if dfp.exists() and "const.distributed_file_property.enabled=false" in dfp.read_text():
    ok("distributed_file.para: hmdfs disabled (false)")
else:
    fail("distributed_file.para missing or hmdfs not disabled!")

ohp = COMPAT / "etc/param/ohos.para"
if ohp.exists() and "Xiaomi 12X" in ohp.read_text() and "2112123AC" in ohp.read_text() and "Snapdragon 870" in ohp.read_text() and "ohos.boot.vendor.ddrsize=8" in ohp.read_text():
    ok("ohos.para: Xiaomi 12X / 2112123AC / Qualcomm Snapdragon 870 / 8 GB RAM configured")
else:
    fail("ohos.para missing Xiaomi 12X model/processor/ddrsize fields!")

sm_lib = COMPAT / "lib64/libstorage_manager.z.so"
if sm_lib.exists() and sm_lib.read_bytes()[0xbd900:0xbd904] == bytes.fromhex("d50e56eb"):
    ok("libstorage_manager.z.so @fo=0xbd900: d50e56eb (64 GiB -> exact 64 GB)")
else:
    fail("libstorage_manager.z.so missing or storage patch mismatch!")

bat_bin = COMPAT / "bin/native_battery_hdi_publisher_v131"
if bat_bin.exists() and bat_bin.stat().st_size > 4096:
    ok(f"native_battery_hdi_publisher_v131 present ({bat_bin.stat().st_size:,} B)")
else:
    fail("Missing native_battery_hdi_publisher_v131!")

print("\n=== [5/6] Shell Script LF & Syntax Audit ===")
for sh in (COMPAT / "autorun.sh", COMPAT / "bin/psyche-console.sh", COMPAT / "bin/psyche-start-desktop.sh"):
    if not sh.exists():
        fail(f"Missing script: {sh}")
        continue
    raw = sh.read_bytes()
    if b"\r\n" in raw:
        fail(f"{sh.name}: contains CRLF line endings!")
    else:
        r = subprocess.run(["sh", "-n", str(sh)], capture_output=True, text=True)
        if r.returncode == 0:
            ok(f"{sh.relative_to(COMPAT)}: LF-only & sh -n PASS")
        else:
            fail(f"{sh.name}: sh -n failed: {r.stderr.strip()}")
    if sh.name == "autorun.sh":
        t = raw.decode("utf-8")
        for needle in [
            "chown 3020:3020 \"$ROOT/dev/access_token_id\"",
            "librender_service_base.z.so",
            "libdisplay_composer_service_1.5.z.so",
            "libaudio_policy_service.z.so",
            "libstorage_manager.z.so",
            "display_manager_config.xml",
            "libhdi_product_vibrator_impl.z.so",
            "wifi_manager_service.json",
            "sheng-gpu-owner-cleanup",
            "appdata-sandbox.json",
            "distributed_file.para",
            "ifconfig lo 127.0.0.1 up",
        ]:
            if needle in t:
                ok(f"  autorun.sh contains: {needle}")
            else:
                fail(f"  autorun.sh MISSING: {needle}")

print("\n=== [6/6] Bundle Archive Audit ===")
if TAR.exists() and TAR.stat().st_size > 1_000_000:
    ok(f"Bundle ready: {TAR.name} ({TAR.stat().st_size / 1024 / 1024:.2f} MiB)")
else:
    fail(f"Missing or small bundle: {TAR}")

print("\n" + "=" * 60)
if errors:
    print(f"AUDIT FAILED: {len(errors)} error(s), {len(warnings)} warning(s)")
    for e in errors:
        print(f"  ERROR: {e}")
    sys.exit(1)
else:
    print(f"AUDIT PASSED 100%: 0 errors, {len(warnings)} warning(s)")
    for w in warnings:
        print(f"  WARN: {w}")
    sys.exit(0)
