"""Execute the start page of firmware/ip_start_page.h in the unicorn emulator, from the
state that INIT and STARTUP leave to the code at its entry address.

Input: build/ip_start_page.bin, written by ip_start_page_test.c (base 9F000h, CR3 FEDCB000h,
entry 0000123456789ABCh, argument 00000FEDCBA98760h). Run from the worktree root.

An emulator is not a processor: this shows that the hand-made bytes switch the modes in an
order that is accepted, keep what they promise and write nothing to the page. It says
nothing about messages, about a real processor or about the hypervisor's own tables.

Behind the start page come IpJoin, the way in of another processor, and the loop around VMRUN,
IpArrive, both of firmware/ip_entry.asm, which ml64 assembles here. VMRUN, VMLOAD, VMSAVE, CLGI
and STGI are replaced by what the manual says of them, as far as this code can get it wrong:
which registers each of them leaves alone.
"""
import pathlib
import struct
import subprocess
import sys
import tempfile

from stock_smp_entry_test import link
from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_16, UC_MODE_64, Uc, UcError, x86_const
from unicorn.x86_const import (UC_X86_REG_CR0, UC_X86_REG_CR3, UC_X86_REG_CR4, UC_X86_REG_CS, UC_X86_REG_DS,
                               UC_X86_REG_EDX, UC_X86_REG_ES, UC_X86_REG_ESP, UC_X86_REG_FS, UC_X86_REG_GS,
                               UC_X86_REG_RAX, UC_X86_REG_RBX, UC_X86_REG_RCX, UC_X86_REG_SS, UC_X86_REG_TR)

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


# ---- the loop around VMRUN ----
TEXT, DATA_AT, START, BANK, VMCB, HOST, GDT, TSS, OTHERS, STACK, STUBS = (
    0x400000, 0x500000, 0x600000, 0x601000, 0x602000, 0x603000, 0x604000, 0x605000, 0x608000, 0x610000, 0x620000)
STRIDE, APIC_ID = 0x200, 7  # START is the second record of IpOthers, and its processor has this ID
EXTERNALS = ("IpPrepare", "IpHostStart", "IpExit", "IpHostNmi", "IpHostInit", "IpFault")
# AMD APM vol. 3, 24594 Rev. 3.39, physical pp. 1832, 1829, 1837, 1809, 1708; STGI is where the loop ends.
SVM = {b"\x0f\x01\xd8": "vmrun", b"\x0f\x01\xda": "vmload", b"\x0f\x01\xdb": "vmsave", b"\x0f\x01\xdc": "stgi",
       b"\x0f\x01\xdd": "clgi"}
LTR_AX, SHR_EBX_24 = b"\x0f\x00\xd8", b"\xc1\xeb\x18"
# IpBank of ip_entry.h: 14 registers of 8 bytes, then XMM0 to XMM5.
GENERAL = [getattr(x86_const, f"UC_X86_REG_{name}") for name in
           "RBX RCX RDX RBP RSI RDI R8 R9 R10 R11 R12 R13 R14 R15".split()]
VECTORS = [getattr(x86_const, f"UC_X86_REG_XMM{n}") for n in range(6)]
VOLATILE = [getattr(x86_const, f"UC_X86_REG_{name}") for name in "RCX RDX R8 R9 R10 R11".split()] + VECTORS


def values(seed):
    """One value for each register of the bank, no two alike."""
    return ([0x1000100010001 * (seed << 8 | n) & (1 << 64) - 1 for n in range(14)]
            + [(seed << 8 | n) << 64 | 0xABCD0000 + n for n in range(14, 20)])


def packed(bank):
    return struct.pack("<14Q", *bank[:14]) + b"".join(value.to_bytes(16, "little") for value in bank[14:])


def assembled():
    """The object file of firmware/ip_entry.asm, or as text what ml64 has against it."""
    with tempfile.TemporaryDirectory() as directory:
        made = pathlib.Path(directory) / "ip_entry.obj"
        done = subprocess.run(["ml64", "/nologo", "/c", f"/Fo{made}", "firmware\\ip_entry.asm"], capture_output=True, text=True)
        return "ml64: " + done.stdout + done.stderr if done.returncode else made.read_bytes()


def run_loop(blob, begun=None, exits=3):
    """Run IpArrive for so many exits, the last of which leaves. Returns what was wrong.

    With `begun` another processor comes in by IpJoin. INIT changes neither XMM0 to XMM5 nor the MSRs that VMSAVE
    stores (vol. 2, 24593 Rev. 3.46, physical p. 966). So at its first start, 0, the registers hold what is the guest's.
    At a later one, 1, they hold what the hypervisor left there, and the bank and the VMCB have the guest's.

    VMRUN and #VMEXIT switch RAX and RSP, and the lists of what they save and load name none of the registers of
    the bank (AMD APM vol. 3, 24594 Rev. 3.39, physical pp. 1833 to 1835). FS, GS, TR, LDTR and the SYSCALL MSRs
    are moved by VMLOAD and VMSAVE (vol. 2, 24593 Rev. 3.46, physical p. 990): `extra` stands for all of them."""
    text, _, at = link(blob, {name: STUBS + 16 * n for n, name in enumerate(EXTERNALS)}, TEXT, DATA_AT)
    shown = text
    for code in SVM:
        shown = shown.replace(code, b"\x0f\x1f\x00")  # a NOP as long
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(TEXT, 0x300000)
    uc.mem_write(TEXT, shown)
    uc.mem_write(STUBS, b"\xc3" * 0x100)
    uc.mem_write(GDT, struct.pack("<6Q", 0, 0x00CF9A000000FFFF, 0x00CF92000000FFFF, 0x00AF9A000000FFFF,
                                  0x67 | (TSS & 0xFFFFFF) << 16 | 0x89 << 40, 0))
    for offset, value in ((0, VMCB), (8, HOST), (16, BANK), (56, STACK)):
        uc.mem_write(START + offset, struct.pack("<Q", value))
    uc.mem_write(START + 72, struct.pack("<HQ", 47, GDT))
    uc.mem_write(START + 88, struct.pack("<HQ", 4095, TSS + 0x1000))
    uc.reg_write(UC_X86_REG_RCX, START)
    now = {"extra": "host", "bank": values(1), "seed": 1, "exits": 0, "ended": False}
    saved, wrong = {VMCB: "guest 1"}, []
    uc.mem_write(BANK, packed(now["bank"]))
    if begun is not None:
        uc.reg_write(UC_X86_REG_RCX, OTHERS)
        uc.mem_write(OTHERS, struct.pack("<3Q", START - STRIDE, STRIDE, 2))
        uc.mem_write(START - STRIDE + 224, struct.pack("<I", APIC_ID + 1))
        uc.mem_write(START + 40, struct.pack("<Q", 0x660))  # CR4 of IpPrepare()
        uc.mem_write(START + 224, struct.pack("<IIB", APIC_ID, 0, begun))
        live = values(1 if not begun else 0x70)
        for register, value in zip(VECTORS, live[14:]):
            uc.reg_write(register, value)
        if begun:
            uc.mem_write(GDT + 0x25, b"\x8b")  # the TSS is busy since the start before (vol. 3, physical p. 1748)
        else:
            saved.clear()
            now["extra"] = "guest 1"
            uc.mem_write(BANK, packed(values(0x60)))  # nothing of the guest's is here yet

    def step(uc, address, size, user):
        rax = uc.reg_read(UC_X86_REG_RAX)
        code = text[address - TEXT:address - TEXT + 3] if address < TEXT + len(text) else None
        what = SVM.get(code)
        if code == SHR_EBX_24:  # behind CPUID Fn0000_0001: the APIC ID is EBX[31:24] (vol. 3, physical p. 1956)
            uc.reg_write(UC_X86_REG_RBX, APIC_ID << 24 | 0x123456)
        elif code == LTR_AX:
            now["extra"] = "host"  # what VMSAVE stores is the hypervisor's from here on
        elif what == "vmsave":
            if rax == HOST and uc.reg_read(UC_X86_REG_TR)[0] != 0x20:
                wrong.append("the host's side is saved before LTR")
            saved[rax] = now["extra"]
        elif what == "vmload":
            now["extra"] = saved.get(rax, "nothing")
        elif what == "vmrun":
            if rax != VMCB or now["extra"] != f"guest {now['seed']}":
                wrong.append(f"entry {now['seed']}: VMRUN of {rax:#x} with FS to SYSENTER of {now['extra']}")
            got = [uc.reg_read(register) for register in GENERAL + VECTORS]
            wrong.extend(f"entry {now['seed']}: register {n} of the bank is not loaded"
                         for n in range(20) if got[n] != now["bank"][n])
            now["seed"] += 1  # the guest has changed all of them
            now["bank"], now["extra"] = values(now["seed"]), f"guest {now['seed']}"
            for register, value in zip(GENERAL + VECTORS, now["bank"]):
                uc.reg_write(register, value)
        elif what == "stgi":
            now["ended"] = True
            uc.emu_stop()
        elif address == at["IpHostStart"]:
            if begun is not None:
                kept, want = bytes(uc.mem_read(BANK, 208)), packed(now["bank"])
                wrong.extend(f"XMM{n - 14} of the guest is not in the bank" for n in range(14, 20)
                             if kept[slot(n)] != want[slot(n)])
                uc.mem_write(BANK, want[:112])  # the general registers are set by the C code
            uc.reg_write(UC_X86_REG_RAX, 0)
        elif address == at["IpExit"]:
            now["exits"] += 1
            kept, want = bytes(uc.mem_read(BANK, 208)), packed(now["bank"])
            wrong.extend(f"exit {now['exits']}: register {n} of the guest is not saved" for n in range(20)
                         if kept[slot(n)] != want[slot(n)])
            if saved[VMCB] != f"guest {now['seed']}":
                wrong.append(f"exit {now['exits']}: the VMCB has FS to SYSENTER of {saved[VMCB]}")
            if now["extra"] != "host":
                wrong.append(f"exit {now['exits']}: the hypervisor runs with FS to SYSENTER of {now['extra']}")
            if uc.reg_read(UC_X86_REG_RCX) != START:
                wrong.append("IpExit gets another IpStart")
            # C code uses the registers that a call may change, and may give the guest other values.
            for register in VOLATILE:
                uc.reg_write(register, 0xDEAD)
            now["bank"] = values(0x80 + now["seed"])
            uc.mem_write(BANK, packed(now["bank"]))
            uc.reg_write(UC_X86_REG_RAX, int(now["exits"] == exits))

    def slot(n):
        return slice(8 * n, 8 * n + 8) if n < 14 else slice(112 + 16 * (n - 14), 128 + 16 * (n - 14))

    uc.hook_add(UC_HOOK_CODE, step)
    try:
        uc.emu_start(at["IpArrive" if begun is None else "IpJoin"], 0, count=2000)
    except UcError as error:
        wrong.append(str(error))
    if not now["ended"] or now["exits"] != exits:
        wrong.append(f"the loop made {now['exits']} exits of {exits}, ended: {now['ended']}")
    return wrong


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
    blob = assembled()
    if isinstance(blob, str):
        print("failed:", blob)
        return 1
    for begun, way in ((None, "the first processor"), (0, "the first start of another"), (1, "a later start of another")):
        for reason in run_loop(blob, begun):
            bad += 1
            print(f"failed: the loop around VMRUN, {way}:", reason)
    if bad:
        return 1
    print("start page in the emulator: 3 starts arrive, 2 broken ones do not; the loop around VMRUN keeps the guest's "
          "registers: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
