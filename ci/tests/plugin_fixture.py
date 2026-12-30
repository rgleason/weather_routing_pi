"""Minimal native dependency tables for package validation tests."""
import struct

from windows_pe_fixture import pe_image


def plugin_image(target, family=None):
    if target == "windows-x64":
        return pe_image(family or "34")
    if target == "windows-x86":
        return pe_image(family or "32", machine=0x14c)
    version = "3.4" if family == "34" else "3.2"
    if target == "macos-arm64":
        commands = bytearray()
        for part in ("baseu", "osx_cocoau_core"):
            name = f"@rpath/libwx_{part}-{version}.dylib".encode() + b"\0"
            name += bytes(-len(name) % 8)
            commands += struct.pack("<6I", 12, 24 + len(name), 24, 0, 0, 0) + name
        return struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0, 6, 2, len(commands), 0, 0) + commands
    arm = target.endswith(("arm64", "aarch64"))
    data = bytearray(256)
    data[:6] = b"\x7fELF\x02\x01"
    struct.pack_into("<HH", data, 16, 3, 183 if arm else 62)
    struct.pack_into("<Q", data, 40, 64)
    struct.pack_into("<HH", data, 58, 64, 3)
    names = (["libgorp.so", "libQt5Core.so"] if target == "android-arm64" else
             [f"libwx_baseu-{version}.so.0", f"libwx_gtk3u_core-{version}.so.0"])
    if target == "android-arm64" and family:
        names.append(f"libwx_baseu-{version}.so.0")
    strings, entries = bytearray(1), bytearray()
    for name in names:
        entries += struct.pack("<qQ", 1, len(strings))
        strings += name.encode() + b"\0"
    entries += bytes(16)
    struct.pack_into("<I16xQQI", data, 132, 6, 256, len(entries), 2)
    struct.pack_into("<I16xQQI", data, 196, 3, 256 + len(entries), len(strings), 0)
    return data + entries + strings
