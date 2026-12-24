"""Execute the start page of firmware/ip_start_page.h in the unicorn emulator, from the
state that INIT and STARTUP leave to the code at its entry address.

Input: build/ip_start_page.bin, written by ip_start_page_test.c (base 9F000h, CR3 FEDCB000h,
entry 0000123456789ABCh, argument 00000FEDCBA98760h). Run from the worktree root.

An emulator is not a processor: this shows that the hand-made bytes switch the modes in an
order that is accepted, keep what they promise and write nothing to the page. It says
nothing about messages, about a real processor or about the hypervisor's own tables.
"""
import pathlib
import struct
import sys

from unicorn import UC_ARCH_X86, UC_MODE_16, Uc, UcError
from unicorn.x86_const import (UC_X86_REG_CR0, UC_X86_REG_CR3, UC_X86_REG_CR4, UC_X86_REG_CS, UC_X86_REG_DS,
                               UC_X86_REG_EDX, UC_X86_REG_ES, UC_X86_REG_ESP, UC_X86_REG_FS, UC_X86_REG_GS,
                               UC_X86_REG_SS)

BASE, CR3, ENTRY, ARGUMENT = 0x9F000, 0xFEDCB000, 0x123456789ABC, 0xFEDCBA98760
CODE, DATA = 0x200000, 0x201000  # where the page of ENTRY and the one behind it lie
NX = 1 << 63
# mov [data], rcx; mov [data + 8], esi; mov [data + 12], edi; hlt
AT = ENTRY & 0xFFF
KEEP = (b"\x48\x89\x0d" + struct.pack("<i", 0x1000 - (AT + 7)) + b"\x89\x35" + struct.pack("<i", 0x1008 - (AT + 13))
        + b"\x89\x3d" + struct.pack("<i", 0x100C - (AT + 19)))


def run(page, cr0, edx, mapped=True):
    """Start one processor. Returns what arrived, or the reason why nothing did."""
    uc = Uc(UC_ARCH_X86, UC_MODE_16)
    uc.mem_map(0, 0x100000)
    uc.mem_map(CODE, 0x2000)
    uc.mem_map(0xFEDC0000, 0x20000)
    uc.mem_write(BASE, page)
    uc.mem_write(CODE + AT, KEEP + b"\xf4")
    tables = [CR3]

    def leaf(address, entry):
        table = CR3
        for shift in (39, 30, 21):
            slot = table + 8 * (address >> shift & 511)
            value = struct.unpack("<Q", uc.mem_read(slot, 8))[0]
            if not value:
                tables.append(tables[-1] + 0x1000)
                value = tables[-1] | 0x23
                uc.mem_write(slot, struct.pack("<Q", value))
            table = value & ~0xFFF
        uc.mem_write(table + 8 * (address >> 12 & 511), struct.pack("<Q", entry))

    if mapped:
        leaf(BASE, BASE | 0x21)  # as ip_host_map() maps code: read-only
    leaf(ENTRY, CODE | 0x21)
    leaf(ENTRY + 0x1000, DATA | 0x63 | NX)

    uc.reg_write(UC_X86_REG_CS, BASE >> 4)
    uc.reg_write(UC_X86_REG_CR0, cr0)
    uc.reg_write(UC_X86_REG_EDX, edx)
    try:
        uc.emu_start(BASE, ENTRY + len(KEEP), count=64)
    except UcError as error:
        return str(error)
    rcx, esi, edi = struct.unpack("<QII", uc.mem_read(DATA, 16))
    return {"argument": rcx, "edx": esi, "cr0 before": edi, "page unchanged": uc.mem_read(BASE, 4096) == page,
            "cr0": uc.reg_read(UC_X86_REG_CR0), "cr3": uc.reg_read(UC_X86_REG_CR3),
            "cr4": uc.reg_read(UC_X86_REG_CR4), "efer": uc.msr_read(0xC0000080),
            "cs": uc.reg_read(UC_X86_REG_CS), "ds": uc.reg_read(UC_X86_REG_DS), "es": uc.reg_read(UC_X86_REG_ES),
            "ss": uc.reg_read(UC_X86_REG_SS), "fs": uc.reg_read(UC_X86_REG_FS), "gs": uc.reg_read(UC_X86_REG_GS),
            "esp": uc.reg_read(UC_X86_REG_ESP)}


def main():
    path = pathlib.Path("build/ip_start_page.bin")
    if not path.is_file():
        print("failed: no build/ip_start_page.bin; ip_start_page_test.c writes it")
        return 1
    page = path.read_bytes()
    bad = 0
    # The three values of CD and NW that a processor can have.
    for cr0, edx in ((0x10, 0x00B40F40), (0x40000010, 0xFFFFFFFF), (0x60000010, 0x00800F12)):
        want = {"argument": ARGUMENT, "edx": edx, "cr0 before": cr0, "page unchanged": True, "cr0": 0x80000011,
                "cr3": CR3, "cr4": 0x20, "efer": 0xD00, "cs": 0x18, "ds": 0x10, "es": 0x10, "ss": 0x10,
                "fs": 0, "gs": 0, "esp": 0}
        got = run(page, cr0, edx)
        if got != want:
            bad += 1
            print(f"failed: start with CR0={cr0:#x} EDX={edx:#x}: {got}")
    # The emulator has to notice what the processor would.
    if not isinstance(run(page, 0x10, 0, mapped=False), str):
        bad += 1
        print("failed: a start page that the tables do not map was not noticed")
    without = bytearray(page)
    without[without.index(b"\xb8\x00\x09\x00\x00") + 2] = 0x01
    if not isinstance(run(bytes(without), 0x10, 0), str):
        bad += 1
        print("failed: NX bits without EFER.NXE were not noticed")
    if bad:
        return 1
    print("start page in the emulator: 3 starts arrive, 2 broken ones do not: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
