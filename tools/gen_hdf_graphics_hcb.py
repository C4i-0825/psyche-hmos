#!/usr/bin/env python3
"""Generate minimal OpenHarmony/HarmonyOS NEXT hdf_default.hcb for allocator_host + composer_host."""
import struct
import sys
from pathlib import Path

CONFIG_NODE = 0x01
CONFIG_ATTR = 0x02
CONFIG_ARRAY = 0x04

TYPE_UINT8 = 0x10
TYPE_UINT16 = 0x11
TYPE_UINT32 = 0x12
TYPE_STRING = 0x14


def enc_cstr(s: str) -> bytes:
    return s.encode("utf-8") + b"\x00"


def enc_val(v) -> bytes:
    if isinstance(v, str):
        return bytes([TYPE_STRING]) + enc_cstr(v)
    if isinstance(v, int):
        if 0 <= v <= 0xFF:
            return bytes([TYPE_UINT8, v])
        if 0 <= v <= 0xFFFF:
            return bytes([TYPE_UINT16]) + struct.pack("<H", v)
        return bytes([TYPE_UINT32]) + struct.pack("<I", v)
    if isinstance(v, list):
        elems = b"".join(enc_val(x) for x in v)
        return bytes([CONFIG_ARRAY]) + struct.pack("<H", len(v)) + elems
    raise TypeError(f"Unsupported value type: {type(v)}")


def enc_attr(name: str, val) -> bytes:
    return bytes([CONFIG_ATTR]) + enc_cstr(name) + enc_val(val)


def enc_node(name: str, items: list[bytes]) -> bytes:
    body = b"".join(items)
    return bytes([CONFIG_NODE]) + enc_cstr(name) + struct.pack("<I", len(body)) + body


def build_hcb() -> bytes:
    allocator_dev0 = enc_node("device0", [
        enc_attr("policy", 2),
        enc_attr("priority", 160),
        enc_attr("preload", 0),
        enc_attr("permission", 0o664),
        enc_attr("moduleName", "liballocator_driver_1.0.z.so"),
        enc_attr("serviceName", "allocator_service"),
        enc_attr("deviceMatchAttr", ""),
    ])
    allocator_host = enc_node("allocator_host", [
        enc_attr("hostName", "allocator_host"),
        enc_attr("priority", 40),
        enc_attr("uid", "allocator_host"),
        enc_attr("gid", ["allocator_host", "graphics", "dev_dma_heap"]),
        enc_node("device_allocator", [allocator_dev0]),
    ])

    composer_dev0 = enc_node("device0", [
        enc_attr("policy", 2),
        enc_attr("priority", 160),
        enc_attr("preload", 0),
        enc_attr("permission", 0o664),
        enc_attr("moduleName", "libdisplay_composer_driver_1.0.z.so"),
        enc_attr("serviceName", "display_composer_service"),
        enc_attr("deviceMatchAttr", ""),
    ])
    composer_host = enc_node("composer_host", [
        enc_attr("hostName", "composer_host"),
        enc_attr("priority", 40),
        enc_attr("uid", "composer_host"),
        enc_attr("gid", ["composer_host", "graphics", "dev_dma_heap"]),
        enc_node("device_composer", [composer_dev0]),
    ])

    wifi_dev0 = enc_node("device0", [
        enc_attr("policy", 2),
        enc_attr("priority", 100),
        enc_attr("preload", 0),
        enc_attr("permission", 0o664),
        enc_attr("moduleName", "libwifi_hdi_c_device.z.so"),
        enc_attr("serviceName", "wlan_interface_service"),
        enc_attr("deviceMatchAttr", ""),
    ])
    wifi_chip_dev0 = enc_node("device0", [
        enc_attr("policy", 2),
        enc_attr("priority", 100),
        enc_attr("preload", 0),
        enc_attr("permission", 0o664),
        enc_attr("moduleName", "libchip_hdi_driver.z.so"),
        enc_attr("serviceName", "chip_interface_service"),
        enc_attr("deviceMatchAttr", ""),
    ])
    wifi_host = enc_node("wifi_host", [
        enc_attr("hostName", "wifi_host"),
        enc_attr("priority", 50),
        enc_attr("uid", "wifi_host"),
        enc_attr("gid", ["wifi_host", "wifi_group"]),
        enc_node("wifi_c_device", [wifi_dev0]),
        enc_node("wifi_chip_device", [wifi_chip_dev0]),
    ])

    wpa_dev0 = enc_node("device0", [
        enc_attr("policy", 2),
        enc_attr("preload", 2),
        enc_attr("priority", 100),
        enc_attr("permission", 0o664),
        enc_attr("moduleName", "libwpa_hdi_c_device.z.so"),
        enc_attr("serviceName", "wpa_interface_service"),
        enc_attr("deviceMatchAttr", ""),
    ])
    wpa_host = enc_node("wpa", [
        enc_attr("hostName", "wpa_host"),
        enc_attr("priority", 50),
        enc_attr("uid", "wifi"),
        enc_attr("gid", ["wifi", "wifi_group", "wifi_host"]),
        enc_node("wpa_device", [wpa_dev0]),
    ])

    device_info = enc_node("device_info", [
        enc_attr("match_attr", "hdf_manager"),
        allocator_host,
        composer_host,
        wifi_host,
        wpa_host,
    ])

    root = enc_node("root", [
        enc_attr("module", "default"),
        device_info,
    ])

    # OpenHarmony HCB header (20 bytes): magic, versionMinor, versionMajor, checksum, totalSize
    header = struct.pack("<IIIII", 0xA00AA00A, 0, 7, 0, len(root))
    return header + root


if __name__ == "__main__":
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("compat/etc/hdf_default.hcb")
    out.parent.mkdir(parents=True, exist_ok=True)
    blob = build_hcb()
    out.write_bytes(blob)
    print(f"Wrote {out} ({len(blob)} bytes)")
