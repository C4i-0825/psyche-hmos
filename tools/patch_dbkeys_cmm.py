#!/usr/bin/env python3
"""Patch CMM-AL00 database crypt libs to route HUKS calls to /compat/lib64/libdbkeys.so (no Kirin TEE)."""
from pathlib import Path

D = Path(r"c:\Users\heqin\Desktop\12xios\psyche-hmos\release-vdi-patched")

def patch_lib(in_name: str, out_name: str, replacements: list[tuple[bytes, bytes]]):
    b = bytearray((D / in_name).read_bytes())
    for old, new in replacements:
        assert len(old) == len(new), f"Length mismatch: {old} vs {new}"
        cnt = b.count(old)
        assert cnt >= 1, f"Pattern {old} not found in {in_name}"
        # Only replace exact null-terminated ELF dynstr entries
        b = bytearray(bytes(b).replace(old, new))
        print(f"  {in_name}: replaced {old!r} -> {new!r} ({cnt}x)")
    (D / out_name).write_bytes(b)
    print(f"Wrote {out_name} ({len(b)} bytes)")

patch_lib("cmm_librelational_store_crypt.z.so", "librelational_store_crypt.z.so", [
    (b"libhukssdk.z.so\x00", b"libdbkeys.so\x00\x00\x00\x00"),
    (b"\x00HksGenerateRandom\x00", b"\x00SksGenerateRandom\x00"),
    (b"\x00HksGenerateKey\x00",    b"\x00SksGenerateKey\x00"),
    (b"\x00HksKeyExist\x00",       b"\x00SksKeyExist\x00"),
    (b"\x00HksInit\x00",           b"\x00SksInit\x00"),
    (b"\x00HksUpdate\x00",         b"\x00SksUpdate\x00"),
    (b"\x00HksFinish\x00",         b"\x00SksFinish\x00"),
    (b"\x00HksAbort\x00",          b"\x00SksAbort\x00"),
])

patch_lib("cmm_libkv_store_crypt.z.so", "libkv_store_crypt.z.so", [
    (b"libhukssdk.z.so\x00", b"libdbkeys.so\x00\x00\x00\x00"),
    (b"\x00HksGenerateRandom\x00", b"\x00SksGenerateRandom\x00"),
    (b"\x00HksGenerateKey\x00",    b"\x00SksGenerateKey\x00"),
    (b"\x00HksKeyExist\x00",       b"\x00SksKeyExist\x00"),
    (b"\x00HksEncrypt\x00",        b"\x00SksEncrypt\x00"),
    (b"\x00HksDecrypt\x00",        b"\x00SksDecrypt\x00"),
])

patch_lib("cmm_libdistributeddatasvcfwk.z.so", "libdistributeddatasvcfwk.z.so", [
    (b"libhukssdk.z.so\x00", b"libdbkeys.so\x00\x00\x00\x00"),
    (b"\x00HksGenerateRandom\x00", b"\x00DksGenerateRandom\x00"),
    (b"\x00HksGenerateKey\x00",    b"\x00DksGenerateKey\x00"),
    (b"\x00HksKeyExist\x00",       b"\x00DksKeyExist\x00"),
    (b"\x00HksEncrypt\x00",        b"\x00DksEncrypt\x00"),
    (b"\x00HksDecrypt\x00",        b"\x00DksDecrypt\x00"),
])
print("ALL_DB_CRYPT_PATCHED_OK")
