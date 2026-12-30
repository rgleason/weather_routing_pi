"""Inspect the Windows DLL in a finished package without loading it."""
import re
import struct


def imports(data, x64=True):
    """Read the DLL dependencies directly from the PE import table."""
    def unpack(fmt, offset):
        if offset < 0 or offset + struct.calcsize(fmt) > len(data):
            raise ValueError("Truncated Windows PE image")
        return struct.unpack_from(fmt, data, offset)

    if data[:2] != b"MZ":
        raise ValueError("Expected a Windows PE DLL")
    pe, = unpack("<I", 0x3c)
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("Invalid Windows PE signature")
    machine, count = unpack("<HH", pe + 4)
    optional_size, = unpack("<H", pe + 20)
    optional = pe + 24
    magic, = unpack("<H", optional)
    if not x64 and (machine != 0x14c or magic != 0x10b):
        raise ValueError("Windows x86 packages require an i386 PE32 DLL")
    if x64 and (machine != 0x8664 or magic != 0x20b):
        raise ValueError("Windows x64 catalogue packages require an AMD64 PE32+ DLL")
    if not 0 < count <= 96 or optional_size < 128:
        raise ValueError("Invalid Windows PE headers")
    directory_offset = optional + (108 if x64 else 92)
    directory_count, = unpack("<I", directory_offset)
    import_rva, import_size = unpack("<II", directory_offset + 12)
    if directory_count < 2 or not import_rva or import_size < 20:
        raise ValueError("Windows PE import table is absent")
    sections = []
    for index in range(count):
        at = optional + optional_size + index * 40
        virtual_size, rva, raw_size, raw = unpack("<IIII", at + 8)
        sections.append((rva, raw_size, raw))

    def offset(rva):
        for start, size, raw in sections:
            if start <= rva < start + size:
                result = raw + rva - start
                if result < len(data):
                    return result
        raise ValueError("Windows PE import points outside its raw sections")

    table = offset(import_rva)
    result = []
    for index in range(import_size // 20):
        entry = unpack("<IIIII", table + index * 20)
        if not any(entry):
            return result
        start = offset(entry[3])
        end = data.find(b"\0", start, min(start + 256, len(data)))
        if end < 0:
            raise ValueError("Invalid Windows PE import name")
        try:
            result.append(data[start:end].decode("ascii").lower())
        except UnicodeDecodeError as error:
            raise ValueError("Invalid Windows PE import name") from error
    raise ValueError("Unterminated Windows PE import table")


def validate(data, target):
    if target not in {"windows-x64", "windows-x86"}:
        raise ValueError(f"Unsupported Windows target: {target}")
    x64 = target == "windows-x64"
    dependencies = imports(data, x64)
    family, suffix = ("34", "_x64") if x64 else ("32", "")
    core = f"wxmsw{family}u_core_vc14x{suffix}.dll"
    wx = [name for name in dependencies if name.startswith("wx")]
    pattern = rf"wx(?:base|msw){family}u(?:_[a-z]+)?_vc14x{suffix}\.dll"
    if core not in dependencies or any(not re.fullmatch(pattern, name) for name in wx):
        raise ValueError(f"Wrong wxWidgets ABI for {target}; expected {core}")
    return dependencies
