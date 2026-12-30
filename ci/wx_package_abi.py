"""Check native dependencies on any CI runner, including Linux staging.

Only the catalogue's little-endian ELF64 and thin Apple Silicon formats are
supported here. Windows uses the PE import checks in windows_package_abi.
"""
import struct
from pathlib import PurePosixPath


def cstring(table, offset):
    if not 0 <= offset < len(table):
        raise ValueError("Missing dependency name")
    return table[offset:table.index(b"\0", offset)].decode("utf-8")


def elf_needed(data, arm):
    if (data[:6] != b"\x7fELF\x02\x01" or
            struct.unpack_from("<HH", data, 16) != (3, 183 if arm else 62)):
        raise ValueError("Expected a matching ELF64 shared library")
    offset, = struct.unpack_from("<Q", data, 40)
    size, count = struct.unpack_from("<HH", data, 58)
    if size != 64 or offset + size * count > len(data):
        raise ValueError("Invalid ELF section table")

    def section(i):
        if i >= count:
            raise ValueError("Missing ELF section")
        kind, start, length, link = struct.unpack_from("<I16xQQI", data, offset + size * i + 4)
        if start + length > len(data):
            raise ValueError("Truncated ELF data")
        return kind, data[start:start + length], link

    # SHT_DYNAMIC.sh_link points at the exact string table used by DT_NEEDED.
    dynamic, = [i for i in range(count)
                if struct.unpack_from("<I", data, offset + size * i + 4)[0] == 6]
    _, entries, link = section(dynamic)
    kind, strings, _ = section(link)
    if kind != 3:
        raise ValueError("Missing ELF dependency strings")
    for tag, value in struct.iter_unpack("<qQ", entries):
        if tag == 0:
            return
        if tag == 1:
            yield cstring(strings, value)
    raise ValueError("Unterminated ELF dynamic section")


def mac_dependencies(data):
    if struct.unpack_from("<II", data) != (0xfeedfacf, 0x0100000c):
        raise ValueError("Expected an arm64 Mach-O library")
    count, length = struct.unpack_from("<II", data, 16)
    pos = 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<II", data, pos)
        if size < 8 or pos + size > min(len(data), 32 + length):
            raise ValueError("Invalid Mach-O load command")
        # LC_LOAD_DYLIB, weak, re-exported, lazy and upward dependencies.
        if cmd & 0x7fffffff in (0xc, 0x18, 0x1f, 0x20, 0x23):
            start, = struct.unpack_from("<I", data, pos + 8)
            yield cstring(data[pos:pos + size], start)
        pos += size


def validate(data, target, arch):
    mac = target == "macos-arm64"
    try:
        deps = mac_dependencies(data) if mac else elf_needed(data, arch in ("arm64", "aarch64"))
        names = {PurePosixPath(name).name for name in deps}
    except struct.error as error:
        raise ValueError(f"Malformed {target} library") from error
    wx = {name for name in names if name.startswith("libwx")}
    if target == "android-arm64":
        # build-android-arm64.sh selects the OpenCPN wxQt support headers.
        # wx symbols come from the Android host, never a desktop wx runtime.
        if wx or not {"libgorp.so", "libQt5Core.so"} <= names:
            raise ValueError("Expected Android OpenCPN host and Qt5, without a separate wx library")
        return
    suffix = "-3.2.dylib" if mac else "-3.2.so.0"
    core = "libwx_osx_cocoau_core" if mac else "libwx_gtk3u_core"
    if not {core + suffix, "libwx_baseu" + suffix} <= wx or any(
            not name.endswith(suffix) for name in wx):
        raise ValueError(f"Expected wxWidgets 3.2 for {target}, found {sorted(wx)}")
