#!/usr/bin/env python3
"""Validate PE32+ UEFI binary structure and W^X relocation invariants."""

import struct
import subprocess
import sys
from pathlib import Path


def check_pe(pe_path: Path):
    data = pe_path.read_bytes()
    if len(data) < 0x200 or data[:2] != b"MZ":
        sys.exit(f"{pe_path}: missing MZ signature")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\0\0":
        sys.exit(f"{pe_path}: missing PE signature at 0x{pe_off:x}")

    machine, nsec, _, _, _, opt_size, chars = struct.unpack_from("<HHIIIHH", data, pe_off + 4)
    if machine != 0x8664:
        sys.exit(f"{pe_path}: unexpected machine 0x{machine:x}")
    if opt_size != 240:
        sys.exit(f"{pe_path}: unexpected optional header size {opt_size}")
    if chars & 0x0001:
        sys.exit(f"{pe_path}: RELOCS_STRIPPED must not be set")

    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x020B:
        sys.exit(f"{pe_path}: not PE32+ (magic=0x{magic:x})")

    entry_rva = struct.unpack_from("<I", data, opt_off + 16)[0]
    sec_align, file_align = struct.unpack_from("<II", data, opt_off + 32)
    size_of_image, size_of_headers = struct.unpack_from("<II", data, opt_off + 56)
    subsystem, dll_chars = struct.unpack_from("<HH", data, opt_off + 68)
    reloc_rva, reloc_size = struct.unpack_from("<II", data, opt_off + 112 + 5 * 8)

    if sec_align != 0x1000 or file_align != 0x1000:
        sys.exit(f"{pe_path}: expected 4096 alignments, got {sec_align}/{file_align}")
    if subsystem != 10:
        sys.exit(f"{pe_path}: subsystem {subsystem} != 10 (EFI_APPLICATION)")
    if not (dll_chars & 0x0140):
        sys.exit(f"{pe_path}: expected DYNAMIC_BASE | NX_COMPAT")
    if entry_rva != 0x1000 or size_of_headers != 0x1000:
        sys.exit(f"{pe_path}: unexpected entry/headers 0x{entry_rva:x}/0x{size_of_headers:x}")
    if reloc_rva == 0 or reloc_size < 12:
        sys.exit(f"{pe_path}: invalid base relocation directory")

    sec_off = opt_off + opt_size
    prev_va = 0
    data_rva = 0
    data_vsize = 0
    max_raw_end = 0
    max_va_end = 0
    for i in range(nsec):
        name_b, vsize, va, rsize, rptr, _, _, _, _, schars = struct.unpack_from(
            "<8sIIIIIIHHI", data, sec_off + i * 40
        )
        name = name_b.rstrip(b"\0").decode("ascii", errors="replace")
        if va <= prev_va or (va % 0x1000) != 0:
            sys.exit(f"{pe_path}: section {name} misaligned/unsorted VA 0x{va:x}")
        if (rptr % 0x1000) != 0 or (rsize % 0x1000) != 0:
            sys.exit(f"{pe_path}: section {name} raw offset/size not 4K aligned")
        if rptr + rsize > len(data):
            sys.exit(f"{pe_path}: section {name} extends past EOF ({rptr+rsize} > {len(data)})")
        if (schars & 0xA0000000) == 0xA0000000:
            sys.exit(f"{pe_path}: section {name} is both W and X (violates W^X)")
        if name == ".data":
            data_rva, data_vsize = va, vsize
        prev_va = va
        max_raw_end = max(max_raw_end, rptr + rsize)
        max_va_end = max(max_va_end, ((va + max(vsize, rsize) + 0xFFF) & ~0xFFF))

    if size_of_image != max_va_end:
        sys.exit(f"{pe_path}: SizeOfImage 0x{size_of_image:x} != 0x{max_va_end:x}")
    if len(data) != max_raw_end:
        sys.exit(f"{pe_path}: file size 0x{len(data):x} != section raw end 0x{max_raw_end:x}")

    return data_rva, data_vsize


def check_elf_relocs(elf_path: Path, data_rva: int, data_vsize: int):
    out = subprocess.check_output(["readelf", "-rW", str(elf_path)], text=True)
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2].startswith("R_X86_64_"):
            off = int(parts[0], 16)
            rtype = parts[2]
            if rtype != "R_X86_64_RELATIVE":
                sys.exit(f"{elf_path}: unsupported runtime relocation {rtype} at 0x{off:x}")
            if not (data_rva <= off < data_rva + data_vsize):
                sys.exit(f"{elf_path}: relocation at 0x{off:x} outside RW .data")


def main():
    if len(sys.argv) < 2:
        sys.exit("Usage: check_pe.py <BOOTX64.EFI> [uefi_mem.elf]")
    pe_path = Path(sys.argv[1])
    data_rva, data_vsize = check_pe(pe_path)
    if len(sys.argv) >= 3:
        check_elf_relocs(Path(sys.argv[2]), data_rva, data_vsize)
    print(f"PE32+ verified: {pe_path} ({pe_path.stat().st_size} bytes, W^X clean)")


if __name__ == "__main__":
    main()
