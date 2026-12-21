#!/usr/bin/env python3
"""Offline pre-flight ELF DT_NEEDED, SONAME, RPATH, and ICD JSON audit for psyche-compat-graphics.tar.gz."""

import struct
import sys
import tarfile


def parse_elf(data: bytes):
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2:
        return None
    e_machine = struct.unpack_from("<H", data, 18)[0]
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, _ = struct.unpack_from("<HHH", data, 58)
    sections = []
    for i in range(e_shnum):
        sections.append(struct.unpack_from("<IIQQQQIIQQ", data, e_shoff + i * e_shentsize))
    needed, soname, rpath, interp = [], "", "", ""
    # Program headers for PT_INTERP
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    for i in range(e_phnum):
        p_type, p_flags, p_off, p_vaddr, p_paddr, p_filesz = struct.unpack_from(
            "<IIQQQQ", data, e_phoff + i * e_phentsize
        )
        if p_type == 3:  # PT_INTERP
            interp = data[p_off : p_off + p_filesz].split(b"\x00", 1)[0].decode("utf-8", "ignore")
    for sh in sections:
        sh_type, sh_off, sh_size, sh_link = sh[1], sh[4], sh[5], sh[6]
        if sh_type == 6:  # SHT_DYNAMIC
            str_off, str_sz = sections[sh_link][4], sections[sh_link][5]
            strtab = data[str_off : str_off + str_sz]
            for pos in range(sh_off, sh_off + sh_size, 16):
                d_tag, d_val = struct.unpack_from("<qQ", data, pos)
                if d_tag == 0:
                    break
                if d_tag in (1, 14, 15, 29):
                    s = strtab[d_val:].split(b"\x00", 1)[0].decode("utf-8", "ignore")
                    if d_tag == 1:
                        needed.append(s)
                    elif d_tag == 14:
                        soname = s
                    else:
                        rpath = s
    return e_machine, soname, rpath, interp, needed


def main():
    path = sys.argv[1]
    with tarfile.open(path, "r:gz") as tf:
        members = tf.getmembers()
        print(f"Archive: {path} ({len(members)} entries)")
        for m in members:
            if not m.isfile():
                continue
            if any(x in m.name for x in ("bsd", "xmllint", "libarchive", "libxml2")):
                continue
            if m.name.endswith(".so") or ".so." in m.name or "bin/" in m.name or "icd.d/" in m.name:
                data = tf.extractfile(m).read()
                if m.name.endswith(".json"):
                    print(f"\n[JSON] {m.name}:\n{data.decode('utf-8', 'ignore').strip()}")
                else:
                    info = parse_elf(data)
                    if info:
                        mach, soname, rpath, interp, needed = info
                        arch = "AArch64" if mach == 183 else f"OTHER({mach})"
                        print(f"[ELF] {m.name}")
                        print(f"      arch={arch} soname={soname or '-'} interp={interp or '-'} rpath={rpath or '-'}")
                        print(f"      needed={needed}")


if __name__ == "__main__":
    main()
