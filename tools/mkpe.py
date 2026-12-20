#!/usr/bin/env python3
"""Stamp a spec-compliant W^X PE32+ header onto a PIE UEFI binary and verify it.

Usage: mkpe.py <uefi_mem.elf> <raw_binary> <output_BOOTX64.EFI>

Reads resolved section layout and R_X86_64_RELATIVE relocations directly from
the PIE ELF64 so GNU ld -pie never encounters R_X86_64_32 relocations in .header.
"""

import struct
import sys
from pathlib import Path

SHT_RELA = 4
SHF_ALLOC = 0x2
R_X86_64_RELATIVE = 8


def parse_elf64(elf_bytes: bytes):
    if elf_bytes[:4] != b"\x7fELF" or elf_bytes[4] != 2 or elf_bytes[5] != 1:
        sys.exit("Not a little-endian ELF64 object")

    e_shoff = struct.unpack_from("<Q", elf_bytes, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", elf_bytes, 58)
    shstr_off, shstr_size = struct.unpack_from(
        "<QQ", elf_bytes, e_shoff + e_shstrndx * e_shentsize + 24
    )
    shstr = elf_bytes[shstr_off : shstr_off + shstr_size]

    sections = {}
    relas = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, _, _, _, sh_entsize = (
            struct.unpack_from("<IIQQQQIIQQ", elf_bytes, off)
        )
        end = shstr.index(b"\0", sh_name)
        name = shstr[sh_name:end].decode("ascii", errors="replace")
        sections[name] = {
            "type": sh_type,
            "flags": sh_flags,
            "addr": sh_addr,
            "offset": sh_offset,
            "size": sh_size,
        }
        if sh_type == SHT_RELA and sh_entsize == 24:
            for r in range(0, sh_size, 24):
                r_off, r_info, r_addend = struct.unpack_from("<QQq", elf_bytes, sh_offset + r)
                relas.append((r_off, r_info & 0xFFFFFFFF, r_addend))
    return sections, relas


def align_up(v: int, a: int) -> int:
    return (v + a - 1) & ~(a - 1)


def build_pe_header(sections: dict) -> tuple[bytes, int, int, int, int]:
    for req in (".header", ".text", ".rodata", ".reloc", ".data"):
        if req not in sections:
            sys.exit(f"Missing required ELF section {req}")

    text_va = sections[".text"]["addr"]
    text_sz = align_up(sections[".text"]["size"], 0x1000)

    rodata_va = sections[".rodata"]["addr"]
    rodata_end = rodata_va + sections[".rodata"]["size"]
    if ".rela.dyn" in sections:
        rela_end = sections[".rela.dyn"]["addr"] + sections[".rela.dyn"]["size"]
        rodata_end = max(rodata_end, rela_end)
    rodata_sz = align_up(rodata_end - rodata_va, 0x1000)

    reloc_va = sections[".reloc"]["addr"]
    reloc_raw_sz = align_up(max(sections[".reloc"]["size"], 12), 0x1000)

    data_va = sections[".data"]["addr"]
    data_raw_sz = align_up(sections[".data"]["size"], 0x1000)
    bss_sz = align_up(sections[".bss"]["size"], 0x1000) if ".bss" in sections else 0
    data_virt_sz = data_raw_sz + bss_sz
    image_size = data_va + data_virt_sz
    init_data_sz = rodata_sz + reloc_raw_sz + data_raw_sz

    if text_va != 0x1000:
        sys.exit(f".text must start at 0x1000, got 0x{text_va:x}")

    hdr = bytearray(0x1000)
    # DOS header
    hdr[0:2] = b"MZ"
    struct.pack_into("<I", hdr, 0x3C, 0x40)
    # PE signature
    hdr[0x40:0x44] = b"PE\0\0"
    # COFF header (20 bytes at 0x44)
    struct.pack_into("<HHIIIHH", hdr, 0x44, 0x8664, 4, 0, 0, 0, 240, 0x0206)
    # PE32+ Optional header (240 bytes at 0x58)
    struct.pack_into(
        "<HBBIIIII",
        hdr,
        0x58,
        0x020B,         # Magic PE32+
        0, 0,           # LinkerVersion
        text_sz,        # SizeOfCode
        init_data_sz,   # SizeOfInitializedData
        bss_sz,         # SizeOfUninitializedData
        0x1000,         # AddressOfEntryPoint (_start)
        0x1000,         # BaseOfCode
    )
    struct.pack_into(
        "<QIIHHHHHHIIIIHHQQQQII",
        hdr,
        0x58 + 24,
        0,              # ImageBase
        0x1000,         # SectionAlignment
        0x1000,         # FileAlignment
        0, 0, 0, 0, 0, 0,
        0,              # Win32VersionValue
        image_size,     # SizeOfImage
        0x1000,         # SizeOfHeaders
        0,              # CheckSum
        10,             # Subsystem = EFI_APPLICATION
        0x0140,         # DllCharacteristics = DYNAMIC_BASE | NX_COMPAT
        0, 0, 0, 0,     # Stack/Heap
        0,              # LoaderFlags
        16,             # NumberOfRvaAndSizes
    )
    # Data Directory [5]: Base Relocation Table
    struct.pack_into("<II", hdr, 0x58 + 112 + 5 * 8, reloc_va, 12)

    # Section Headers (4 * 40 bytes at 0x148)
    sec_defs = [
        (b".text",   text_sz,      text_va,   text_sz,      text_va,   0x60000020),
        (b".rodata", rodata_sz,    rodata_va, rodata_sz,    rodata_va, 0x40000040),
        (b".reloc",  12,           reloc_va,  reloc_raw_sz, reloc_va,  0x42000040),
        (b".data",   data_virt_sz, data_va,   data_raw_sz,  data_va,   0xC0000040),
    ]
    for idx, (name, vsz, va, rsz, rptr, chars) in enumerate(sec_defs):
        struct.pack_into(
            "<8sIIIIIIHHI",
            hdr,
            0x148 + idx * 40,
            name.ljust(8, b"\0"),
            vsz, va, rsz, rptr, 0, 0, 0, 0, chars,
        )

    expected_raw_end = data_va + data_raw_sz
    return bytes(hdr), data_va, data_virt_sz, expected_raw_end, image_size


def verify_output(pe_bytes: bytes, relas: list, data_va: int, data_virt_sz: int,
                  expected_raw_end: int, expected_image_size: int):
    if len(pe_bytes) != expected_raw_end:
        sys.exit(f"Binary size 0x{len(pe_bytes):x} != expected 0x{expected_raw_end:x}")
    if pe_bytes[:2] != b"MZ" or pe_bytes[0x40:0x44] != b"PE\0\0":
        sys.exit("Invalid PE32+ signature")
    size_of_image = struct.unpack_from("<I", pe_bytes, 0x58 + 56)[0]
    if size_of_image != expected_image_size:
        sys.exit(f"SizeOfImage mismatch: 0x{size_of_image:x} != 0x{expected_image_size:x}")

    for r_off, r_type, _ in relas:
        if r_type != R_X86_64_RELATIVE:
            sys.exit(f"Unsupported runtime relocation type {r_type} at 0x{r_off:x}")
        if not (data_va <= r_off < data_va + data_virt_sz):
            sys.exit(f"Relocation at 0x{r_off:x} targets non-RW memory (outside .data)")


def main():
    if len(sys.argv) != 4:
        sys.exit("Usage: mkpe.py <uefi_mem.elf> <raw.bin> <BOOTX64.EFI>")
    elf_path, raw_path, out_path = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    sections, relas = parse_elf64(elf_path.read_bytes())

    allowed_alloc = {".header", ".text", ".rodata", ".rela.dyn", ".reloc", ".data", ".bss"}
    for name, info in sections.items():
        if (info["flags"] & SHF_ALLOC) and info["size"] > 0 and name not in allowed_alloc:
            sys.exit(f"Unexpected ALLOC ELF section '{name}' (0x{info['size']:x} bytes)")

    hdr, data_va, data_virt_sz, expected_raw_end, image_size = build_pe_header(sections)
    raw = bytearray(raw_path.read_bytes())
    if len(raw) < expected_raw_end:
        raw.extend(b"\0" * (expected_raw_end - len(raw)))
    elif len(raw) > expected_raw_end:
        sys.exit(f"Raw binary 0x{len(raw):x} exceeds expected raw end 0x{expected_raw_end:x}")

    raw[0:0x1000] = hdr
    verify_output(bytes(raw), relas, data_va, data_virt_sz, expected_raw_end, image_size)
    out_path.write_bytes(raw)
    print(f"PE32+ stamped & verified: {out_path} ({len(raw)} bytes, {len(relas)} RELATIVE relocs, W^X clean)")


if __name__ == "__main__":
    main()
