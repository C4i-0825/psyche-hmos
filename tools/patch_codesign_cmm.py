#!/usr/bin/env python3
"""Inspect & patch CMM-AL00 libcode_sign_utils.z.so for development bring-up (no kernel fsverity)."""
import struct
import sys
from pathlib import Path

p = Path(r"c:\Users\heqin\Desktop\12xios\psyche-hmos\release-vdi-patched\cmm_libcode_sign_utils.z.so")
b = bytearray(p.read_bytes())

# Parse ELF64 section headers
e_shoff = struct.unpack_from("<Q", b, 40)[0]
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", b, 58)

secs = []
for i in range(e_shnum):
    off = e_shoff + i * e_shentsize
    sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize = struct.unpack_from("<IIQQQQIIQQ", b, off)
    secs.append((sh_name, sh_type, sh_addr, sh_offset, sh_size, sh_link, sh_entsize))

shstr = b[secs[e_shstrndx][3]:secs[e_shstrndx][3] + secs[e_shstrndx][4]]
def get_cstr(buf, idx):
    end = buf.find(b"\x00", idx)
    return buf[idx:end].decode("utf-8", errors="replace")

# Map virtual address -> file offset via PT_LOAD
e_phoff = struct.unpack_from("<Q", b, 32)[0]
e_phentsize, e_phnum = struct.unpack_from("<HH", b, 54)
loads = []
for i in range(e_phnum):
    off = e_phoff + i * e_phentsize
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", b, off)
    if p_type == 1:
        loads.append((p_vaddr, p_offset, p_filesz))

def v2f(vaddr):
    for va, fo, fs in loads:
        if va <= vaddr < va + fs:
            return fo + (vaddr - va)
    return None

# Find .dynsym
for sh_name, sh_type, sh_addr, sh_offset, sh_size, sh_link, sh_entsize in secs:
    if sh_type == 11:  # SHT_DYNSYM
        dynstr = b[secs[sh_link][3]:secs[sh_link][3] + secs[sh_link][4]]
        for i in range(0, sh_size, sh_entsize):
            st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", b, sh_offset + i)
            if st_shndx == 0 or st_value == 0:
                continue
            name = get_cstr(dynstr, st_name)
            if any(k in name for k in ("EnforceCodeSign", "VerifyCodeSign", "IsSupportFsVerity", "IsEnforceCodeSign", "EnableCodeSign", "CodeSignUtils")):
                fo = v2f(st_value)
                print(f"SYM va={hex(st_value)} fo={hex(fo) if fo else None} size={st_size} {name}")

# Also search for 0x12806028 (-770) or 0x12805fe8 (-768) or 0x721c011f (tst w8, #0x100000)
for label, pat in [("tst_fsverity", bytes.fromhex("1f011c72")), ("movn_m770", bytes.fromhex("28608012")), ("movn_m768_w0", bytes.fromhex("e05f8012")), ("movn_m768_w8", bytes.fromhex("e85f8012"))]:
    pos = 0
    hits = []
    while True:
        pos = b.find(pat, pos)
        if pos < 0:
            break
        hits.append(hex(pos))
        pos += 4
    print(f"PAT {label}: {hits}")
