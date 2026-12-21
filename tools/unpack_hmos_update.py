#!/usr/bin/env python3
"""
Inspect and selectively stream-extract partitions from a Huawei HarmonyOS NEXT
OpenHarmony-format update.bin inside update_full_*.zip without extracting the
entire 15+ GB zip archive. Verifies SHA-256 of each extracted image against
the update.bin component table.
"""

import argparse
import hashlib
import os
import struct
import sys
import zipfile


def parse_update_bin_header(data: bytes):
    """Parse OpenHarmony update.bin TLV headers and return (data_start_offset, components)."""
    off = 0
    comp_off = None
    comp_len = None

    while off + 4 <= len(data):
        t = struct.unpack_from("<H", data, off)[0]
        if t in (1, 2, 3, 4):
            l = struct.unpack_from("<H", data, off + 2)[0]
            off += 4 + l
        elif t == 5:
            l4 = struct.unpack_from("<I", data, off + 2)[0]
            l2 = struct.unpack_from("<H", data, off + 2)[0]
            if l4 % 87 == 0 and l4 > 0 and off + 6 + l4 <= len(data):
                comp_off = off + 6
                comp_len = l4
                off = comp_off + comp_len
                break
            elif l2 % 87 == 0 and l2 > 0 and off + 4 + l2 <= len(data):
                comp_off = off + 4
                comp_len = l2
                off = comp_off + comp_len
                break
            else:
                raise ValueError(f"Unexpected TLV-5 length: l2={l2}, l4={l4} at off={off}")
        else:
            raise ValueError(f"Unknown TLV type={t:#x} at off={off}")

    if comp_off is None:
        raise ValueError("TLV-5 component table not found")

    # Optional "update/info.bin\x00" marker before signature TLV
    if data[off : off + 16] == b"update/info.bin\x00":
        off += 16

    # Optional signature TLV (type 0x0008, 4-byte length)
    while off + 6 <= len(data):
        nt = struct.unpack_from("<H", data, off)[0]
        if nt in (6, 7, 8, 9, 10, 0x10, 0x11):
            nl = struct.unpack_from("<I", data, off + 2)[0]
            if 0 < nl < 65536:
                off += 6 + nl
                continue
        break

    components = []
    pos = comp_off
    rel_off = 0
    while pos + 87 <= comp_off + comp_len:
        name = data[pos : pos + 32].split(b"\x00")[0].decode("utf-8", "ignore")
        comp_id, res_type, flags, ctype = struct.unpack_from("<HBBB", data, pos + 32)
        ver = data[pos + 37 : pos + 47].split(b"\x00")[0].decode("utf-8", "ignore")
        size, orig_size = struct.unpack_from("<II", data, pos + 47)
        digest = data[pos + 55 : pos + 87].hex()
        components.append({
            "name": name,
            "id": comp_id,
            "flags": flags,
            "type": ctype,
            "version": ver,
            "size": size,
            "orig_size": orig_size,
            "rel_off": rel_off,
            "sha256": digest,
        })
        rel_off += size
        pos += 87

    return off, components


def detect_fs_magic(path: str) -> str:
    with open(path, "rb") as f:
        head = f.read(2048)
    if len(head) >= 4 and head[:4] == b"\x3a\xff\x26\xed":
        return "Android Sparse"
    if len(head) >= 1028 and head[1024:1028] == b"\xe2\xe1\xf5\xe0":
        return "EROFS"
    if len(head) >= 1082 and head[1080:1082] == b"\x53\xef":
        return "ext2/3/4"
    if len(head) >= 1028 and head[1024:1028] == b"\x10\x20\xf5\xf2":
        return "F2FS"
    return f"unknown (head={head[:8].hex()})"


def skip_bytes(f, n: int):
    buf_sz = 16 * 1024 * 1024
    rem = n
    while rem > 0:
        chunk = f.read(min(buf_sz, rem))
        if not chunk:
            raise EOFError(f"Unexpected EOF while skipping ({rem} bytes left)")
        rem -= len(chunk)


def extract_components(zip_path: str, targets: list, outdir: str, size_overrides: dict = None):
    os.makedirs(outdir, exist_ok=True)
    target_set = set(targets)
    size_overrides = size_overrides or {}

    with zipfile.ZipFile(zip_path, "r") as z:
        with z.open("update.bin") as f:
            hdr = f.read(65536)
        data_off, comps = parse_update_bin_header(hdr)

        # Apply >4GiB wrap overrides (uint32 size field wraps mod 2^32 in Huawei update.bin)
        rel = 0
        for c in comps:
            if c["name"] in size_overrides:
                c["size"] += size_overrides[c["name"]] * (1 << 32)
            c["rel_off"] = rel
            rel += c["size"]

        wanted = [c for c in comps if c["name"] in target_set]
        missing = target_set - {c["name"] for c in wanted}
        if missing:
            print(f"WARNING: components not found in {zip_path}: {sorted(missing)}")
        if not wanted:
            return

        wanted.sort(key=lambda c: c["rel_off"])
        print(f"Extracting {len(wanted)} components from {os.path.basename(zip_path)} (data_off={data_off})...")

        with z.open("update.bin") as f:
            cur = 0
            skip_bytes(f, data_off)
            cur = data_off

            for c in wanted:
                abs_start = data_off + c["rel_off"]
                if abs_start > cur:
                    skip_bytes(f, abs_start - cur)
                    cur = abs_start

                out_name = c["name"].lstrip("/") + ".img"
                out_path = os.path.join(outdir, out_name)
                h = hashlib.sha256()
                rem = c["size"]
                buf_sz = 16 * 1024 * 1024
                with open(out_path, "wb") as out_f:
                    while rem > 0:
                        chunk = f.read(min(buf_sz, rem))
                        if not chunk:
                            raise EOFError(f"EOF extracting {c['name']}")
                        out_f.write(chunk)
                        h.update(chunk)
                        rem -= len(chunk)
                        cur += len(chunk)

                actual = h.hexdigest()
                ok = "SHA256_OK" if actual == c["sha256"] else f"SHA256_MISMATCH(expected={c['sha256'][:12]},got={actual[:12]})"
                fs = detect_fs_magic(out_path)
                print(f"  -> {out_name:18s} {c['size']/1048576:8.2f} MB  [{ok}]  fs={fs}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("zip_path", help="Path to update_full_*.zip")
    ap.add_argument("--list", action="store_true", help="List all components")
    ap.add_argument("--verify-first", type=int, default=0, help="Verify SHA-256 of first N components")
    ap.add_argument("--extract", nargs="+", help="Component names to extract (e.g. /system /vendor /sys_prod)")
    ap.add_argument("--wrap4g", nargs="*", default=[], help="Components whose uint32 size wrapped by +4GiB")
    ap.add_argument("--outdir", default=".", help="Output directory for extracted images")
    args = ap.parse_args()

    overrides = {}
    for w in args.wrap4g:
        overrides[w] = overrides.get(w, 0) + 1

    if args.verify_first > 0:
        with zipfile.ZipFile(args.zip_path, "r") as z:
            with z.open("update.bin") as f:
                hdr = f.read(65536)
            data_off, comps = parse_update_bin_header(hdr)
            print(f"data_off={data_off}, verifying first {args.verify_first} components...")
            with z.open("update.bin") as f:
                skip_bytes(f, data_off)
                for i, c in enumerate(comps[: args.verify_first]):
                    h = hashlib.sha256()
                    rem = c["size"]
                    first16 = b""
                    while rem > 0:
                        ch = f.read(min(16 * 1024 * 1024, rem))
                        if not first16:
                            first16 = ch[:16]
                        h.update(ch)
                        rem -= len(ch)
                    ok = "OK" if h.hexdigest() == c["sha256"] else "FAIL"
                    print(f"  {i:2d} {c['name']:24s} sz={c['size']:10d} {ok} head={first16[:8].hex()}")
        return

    if args.extract:
        extract_components(args.zip_path, args.extract, args.outdir, overrides)
        return

    with zipfile.ZipFile(args.zip_path, "r") as z:
        with z.open("update.bin") as f:
            hdr = f.read(65536)

    data_off, comps = parse_update_bin_header(hdr)
    total_sz = sum(c["size"] for c in comps)
    print(f"Found {len(comps)} components (data_off={data_off}, total_payload={total_sz/1048576:.2f} MB)")
    for c in comps:
        print(f"  {c['name']:28s} size={c['size']/1048576:9.2f} MB  type={c['type']}")


if __name__ == "__main__":
    main()
