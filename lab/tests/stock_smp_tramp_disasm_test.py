"""Disassemble the patched AP start page with capstone and check every
instruction of its 16-, 32- and 64-bit sections.

Input: build/stock_smp_tramp.bin written by build/stock_smp_tramp_test.exe
(arguments: base 0x9f000, cr3 0x7fe01000, cr4 0x6e0, cr0 0x80010033,
efer 0x901, entry 0x7e123450). Run from the worktree root. Nothing is
executed; this checks the hand-assembled encodings in
firmware/stock_smp_tramp.h, which no assembler has seen.
"""
import pathlib
import struct
import sys

from capstone import CS_ARCH_X86, CS_MODE_16, CS_MODE_32, CS_MODE_64, Cs

BASE = 0x9F000
PM32, LM64, GDT, GDTR, ENTRY, SIZE = 0x1C, 0x53, 0x60, 0x80, 0x88, 0x90

EXPECT = [
    (CS_MODE_16, 0x00, PM32, [
        "cli", "cld", "mov ax, cs", "mov ds, ax", "lgdt ptr [0x80]",
        "mov eax, cr0", "or al, 1", "mov cr0, eax", "ljmp 8:0x9f01c"]),
    (CS_MODE_32, PM32, LM64, [
        "mov ax, 0x10", "mov ds, eax", "mov es, eax", "mov ss, eax",
        "mov eax, 0x6e0", "mov cr4, eax", "mov eax, 0x7fe01000", "mov cr3, eax",
        "mov ecx, 0xc0000080", "rdmsr", "or eax, 0x901", "wrmsr",
        "mov eax, 0x80010033", "mov cr0, eax", "ljmp 0x18:0x9f053"]),
    (CS_MODE_64, LM64, GDT, [
        "mov rax, qword ptr [rip + 0x2e]", "jmp rax", "hlt", "jmp 0x9f05c", "nop"]),
]


def norm(insn):
    text = (insn.mnemonic + " " + insn.op_str).strip()
    return text.replace("dword ptr ", "").replace("word ptr ", "ptr ") if "lgdt" in text else text


def main():
    path = pathlib.Path("build/stock_smp_tramp.bin")
    if not path.is_file():
        print("missing build/stock_smp_tramp.bin: run build\\stock_smp_tramp_test.exe first")
        return 1
    blob = path.read_bytes()
    if len(blob) != SIZE:
        print(f"unexpected size {len(blob):#x}")
        return 1
    bad = 0
    for mode, start, end, want in EXPECT:
        got = [(i.address, i.size, norm(i)) for i in Cs(CS_ARCH_X86, mode).disasm(blob[start:end], BASE + start)]
        if sum(size for _, size, _ in got) != end - start:
            print(f"section {start:#x}: decoded {sum(s for _, s, _ in got)} of {end - start} bytes")
            bad += 1
        texts = [t for _, _, t in got]
        # capstone prints 16-bit lgdt operand sizes inconsistently across
        # versions; compare the mnemonic and displacement only.
        texts = ["lgdt ptr [0x80]" if t.startswith("lgdt") and "0x80" in t else t for t in texts]
        if texts != want:
            bad += 1
            for n in range(max(len(texts), len(want))):
                g = texts[n] if n < len(texts) else "<none>"
                w = want[n] if n < len(want) else "<none>"
                flag = "  " if g == w else "!!"
                print(f"{flag} {start:#04x}[{n}] got {g!r} want {w!r}")
    # The o32 lgdt must carry the 0x66 prefix so the 32-bit base is loaded.
    if blob[6:12] != bytes([0x66, 0x0F, 0x01, 0x16, 0x80, 0x00]):
        print("lgdt encoding"); bad += 1
    # RIP-relative load must land on the entry field.
    if LM64 + 7 + struct.unpack_from("<i", blob, LM64 + 3)[0] != ENTRY:
        print("rip-relative displacement does not reach the entry field"); bad += 1
    limit, gdt_base = struct.unpack_from("<HI", blob, GDTR)
    gdt = struct.unpack_from("<4Q", blob, GDT)
    if (limit, gdt_base) != (0x1F, BASE + GDT):
        print("GDTR"); bad += 1
    # Descriptors: null; 32-bit code; 32-bit data; 64-bit code (L=1, D=0).
    if gdt != (0, 0x00CF9A000000FFFF, 0x00CF92000000FFFF, 0x00AF9A000000FFFF):
        print("GDT descriptors", [hex(x) for x in gdt]); bad += 1
    if struct.unpack_from("<Q", blob, ENTRY)[0] != 0x7E123450:
        print("entry field"); bad += 1
    if bad:
        return 1
    print("stock SMP AP start code disassembly: 9 real-mode, 15 protected-mode, 5 long-mode instructions, GDT and targets: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
