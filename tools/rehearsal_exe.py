#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes a rehearsal copy of an x64 Windows PE executable.

The copy keeps .text, .rdata, .data, .pdata, .rsrc, .reloc and TimeDateStamp untouched, and adds one small .reh
section that imports only rehearsal.dll!rehearsal_main and calls it with a RehearsalInfo block holding the original
import and IAT directories. TLS, Load Config, Security and Delay-Import entries are cleared so no game code, TLS
callback or game DLL dependency ever runs when Wine loads the copy.
"""
import argparse
import struct
from pathlib import Path

REH_MAGIC = 0x52454831  # "REH1"
IMAGE_SCN_CNT_CODE = 0x00000020
IMAGE_SCN_MEM_EXECUTE = 0x20000000
IMAGE_SCN_MEM_READ = 0x40000000
IMAGE_SCN_MEM_WRITE = 0x80000000
IMAGE_DLLCHARACTERISTICS_GUARD_CF = 0x4000


def _align_up(value: int, align: int) -> int:
    if align <= 1:
        return value
    return (value + align - 1) & ~(align - 1)


def rewrite(src: Path, dst: Path, dll_name: str = "rehearsal.dll", entry_name: str = "rehearsal_main") -> dict:
    raw = bytearray(Path(src).read_bytes())
    if len(raw) < 0x100 or struct.unpack_from("<H", raw, 0)[0] != 0x5A4D:
        raise ValueError(f"{src}: not a PE image (missing MZ header)")
    e_lfanew = struct.unpack_from("<I", raw, 0x3C)[0]
    if e_lfanew < 0x40 or e_lfanew + 24 > len(raw) or struct.unpack_from("<I", raw, e_lfanew)[0] != 0x00004550:
        raise ValueError(f"{src}: missing PE signature")

    coff = e_lfanew + 4
    machine, nsec, timestamp, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", raw, coff)
    if machine != 0x8664:
        raise ValueError(f"{src}: expected x64 PE (0x8664), got 0x{machine:x}")
    opt = coff + 20
    if opt_size < 112 or opt + opt_size > len(raw):
        raise ValueError(f"{src}: truncated optional header")
    magic = struct.unpack_from("<H", raw, opt)[0]
    if magic != 0x20B:
        raise ValueError(f"{src}: expected PE32+ (0x20b), got 0x{magic:x}")

    orig_entry = struct.unpack_from("<I", raw, opt + 16)[0]
    sec_align, file_align = struct.unpack_from("<II", raw, opt + 32)
    orig_size_of_image, size_of_headers = struct.unpack_from("<II", raw, opt + 56)
    _, dll_char = struct.unpack_from("<HH", raw, opt + 68)
    num_rva_sizes = struct.unpack_from("<I", raw, opt + 108)[0]
    if num_rva_sizes < 14 or opt + 112 + num_rva_sizes * 8 > opt + opt_size:
        raise ValueError(f"{src}: need at least 14 data directories")

    sec_table = opt + opt_size
    sec_table_end = sec_table + nsec * 40
    if sec_table_end + 40 > size_of_headers:
        raise ValueError(f"{src}: no room in PE headers for .reh section ({size_of_headers - sec_table_end} bytes free)")

    max_va_end = size_of_headers
    max_raw_end = size_of_headers
    for i in range(nsec):
        off = sec_table + i * 40
        vsize, va, rsize, ptr_raw = struct.unpack_from("<IIII", raw, off + 8)
        mapped = max(vsize, rsize)
        if mapped:
            max_va_end = max(max_va_end, va + mapped)
        if rsize:
            max_raw_end = max(max_raw_end, ptr_raw + rsize)

    dd = opt + 112
    orig_imp_va, orig_imp_sz = struct.unpack_from("<II", raw, dd + 1 * 8)
    orig_iat_va, orig_iat_sz = struct.unpack_from("<II", raw, dd + 12 * 8)

    reh_va = _align_up(max(max_va_end, orig_size_of_image), sec_align)
    reh_raw = _align_up(max_raw_end, file_align)
    reh_vsize = 0x1000
    reh_rsize = _align_up(reh_vsize, file_align)

    # Drop any trailing Authenticode certificate data past the last section before appending .reh.
    if len(raw) > reh_raw:
        del raw[reh_raw:]
    elif len(raw) < reh_raw:
        raw.extend(b"\x00" * (reh_raw - len(raw)))

    dll_bytes = dll_name.encode("ascii") + b"\x00"
    fn_bytes = entry_name.encode("ascii") + b"\x00"
    if len(dll_bytes) > 0x20 or len(fn_bytes) > 0x60:
        raise ValueError("import names too long for .reh layout")

    sec = bytearray(reh_rsize)
    # Entry stub at +0x000:
    #   sub rsp, 0x28
    #   lea rcx, [rip + (0x80 - 0x0B)]      ; &RehearsalInfo
    #   call qword ptr [rip + (0x150 - 0x11)] ; rehearsal.dll!rehearsal_main
    #   add rsp, 0x28
    #   ret
    stub = bytearray()
    stub += b"\x48\x83\xEC\x28"
    stub += b"\x48\x8D\x0D" + struct.pack("<i", 0x80 - 0x0B)
    stub += b"\xFF\x15" + struct.pack("<i", 0x150 - 0x11)
    stub += b"\x48\x83\xC4\x28\xC3"
    sec[0:len(stub)] = stub

    # RehearsalInfo at +0x080
    struct.pack_into(
        "<IIIIIIII", sec, 0x80,
        REH_MAGIC, orig_imp_va, orig_imp_sz, orig_iat_va, orig_iat_sz, orig_entry, orig_size_of_image, reh_va
    )

    # Single IMAGE_IMPORT_DESCRIPTOR at +0x100 (terminated by 20 zero bytes at +0x114)
    struct.pack_into("<IIIII", sec, 0x100, reh_va + 0x140, 0, 0, reh_va + 0x160, reh_va + 0x150)
    # ILT at +0x140 and IAT at +0x150
    struct.pack_into("<QQ", sec, 0x140, reh_va + 0x180, 0)
    struct.pack_into("<QQ", sec, 0x150, reh_va + 0x180, 0)
    # DLL name at +0x160, IMAGE_IMPORT_BY_NAME at +0x180
    sec[0x160:0x160 + len(dll_bytes)] = dll_bytes
    struct.pack_into("<H", sec, 0x180, 0)
    sec[0x182:0x182 + len(fn_bytes)] = fn_bytes

    # Append new section header
    chars = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE
    struct.pack_into("<8sIIIIIIHHI", raw, sec_table_end, b".reh\x00\x00\x00\x00", reh_vsize, reh_va, reh_rsize, reh_raw,
                     0, 0, 0, 0, chars)

    # Update COFF & Optional headers
    new_size_of_image = _align_up(reh_va + reh_vsize, sec_align)
    struct.pack_into("<H", raw, coff + 2, nsec + 1)
    struct.pack_into("<I", raw, opt + 16, reh_va)  # AddressOfEntryPoint
    struct.pack_into("<I", raw, opt + 56, new_size_of_image)
    struct.pack_into("<I", raw, opt + 64, 0)  # CheckSum
    struct.pack_into("<HH", raw, opt + 68, 3, dll_char & ~IMAGE_DLLCHARACTERISTICS_GUARD_CF)  # CONSOLE, no GUARD_CF

    # Data directories: point IMPORT & IAT to .reh; clear SECURITY, TLS, LOAD_CONFIG, BOUND_IMPORT, DELAY_IMPORT
    struct.pack_into("<II", raw, dd + 1 * 8, reh_va + 0x100, 40)
    struct.pack_into("<II", raw, dd + 12 * 8, reh_va + 0x150, 16)
    for clear_idx in (4, 9, 10, 11, 13):
        struct.pack_into("<II", raw, dd + clear_idx * 8, 0, 0)

    raw.extend(sec)
    dst_path = Path(dst)
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    dst_path.write_bytes(raw)
    return {
        "reh_va": reh_va,
        "reh_raw": reh_raw,
        "size_of_image": new_size_of_image,
        "timestamp": timestamp,
        "orig_import_va": orig_imp_va,
        "orig_import_size": orig_imp_sz,
        "orig_iat_va": orig_iat_va,
        "orig_iat_size": orig_iat_sz,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Create a rehearsal PE copy whose entry calls rehearsal.dll!rehearsal_main.")
    ap.add_argument("src", type=Path, help="Input game executable")
    ap.add_argument("dst", type=Path, help="Output rehearsal executable copy")
    ap.add_argument("--dll", default="rehearsal.dll", help="DLL to import")
    ap.add_argument("--entry", default="rehearsal_main", help="Exported entry function name")
    args = ap.parse_args()
    info = rewrite(args.src, args.dst, args.dll, args.entry)
    print(f"rehearsal_exe: wrote {args.dst} (.reh at va 0x{info['reh_va']:x}, image 0x{info['size_of_image']:x})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
