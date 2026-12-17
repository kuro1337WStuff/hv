"""Execute the patched AP start page in the unicorn CPU emulator, from the
state a STARTUP IPI leaves (16-bit real mode, CS = base >> 4, IP = 0) to
the jump into the 64-bit entry address.

Input: build/stock_smp_tramp.bin written by build/stock_smp_tramp_test.exe
(base 0x9f000, cr3 0x7fe01000, cr4 0x6e0, cr0 0x80010033, efer 0x901,
entry 0x7e123450). Run from the worktree root.

This is an emulator (QEMU TCG inside unicorn 2.x), not a processor and not
the bench: it shows that the hand-assembled bytes perform the mode
switches in a legal order and arrive at the entry with the patched state.
It says nothing about the real APs, the IPIs, or the firmware page tables.
"""
import pathlib
import struct
import sys

from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_16, Uc, UcError
from unicorn.x86_const import (UC_X86_REG_CR0, UC_X86_REG_CR3, UC_X86_REG_CR4, UC_X86_REG_CS,
                               UC_X86_REG_DS, UC_X86_REG_EAX, UC_X86_REG_EIP, UC_X86_REG_ES,
                               UC_X86_REG_SS)

BASE, CR3, ENTRY = 0x9F000, 0x7FE01000, 0x7E123450
# Offsets of the 26 instructions on the only path: 9 real, 15 protected, 2 long.
PATH = [0x00, 0x01, 0x02, 0x04, 0x06, 0x0C, 0x0F, 0x11, 0x14,
        0x1C, 0x20, 0x22, 0x24, 0x26, 0x2B, 0x2E, 0x33, 0x36, 0x3B, 0x3D, 0x42, 0x44, 0x49, 0x4C,
        0x53, 0x5A]


def run(blob, map_low=True):
    uc = Uc(UC_ARCH_X86, UC_MODE_16)
    for start in (0, 0x7E000000, 0x7FE00000):
        uc.mem_map(start, 0x200000)
    uc.mem_write(BASE, blob)

    def put(addr, value):
        uc.mem_write(addr, struct.pack("<Q", value))

    # Identity tables with 2 MiB leaves: low 2 MiB, the entry and the tables.
    put(CR3, (CR3 + 0x1000) | 3)
    put(CR3 + 0x1000, (CR3 + 0x2000) | 3)
    put(CR3 + 0x1000 + 8, (CR3 + 0x3000) | 3)
    if map_low:
        put(CR3 + 0x2000, 0x83)
    put(CR3 + 0x3000 + 8 * ((0x7E000000 >> 21) & 511), 0x7E000000 | 0x83)
    put(CR3 + 0x3000 + 8 * ((0x7FE00000 >> 21) & 511), 0x7FE00000 | 0x83)
    uc.mem_write(ENTRY, b"\xf4")
    trace = []
    uc.hook_add(UC_HOOK_CODE, lambda u, addr, size, user: trace.append(addr))
    uc.reg_write(UC_X86_REG_CS, BASE >> 4)
    error = None
    try:
        uc.emu_start(BASE, ENTRY, count=64)
    except UcError as exc:
        error = str(exc)
    state = {name: uc.reg_read(reg) for name, reg in (
        ("eip", UC_X86_REG_EIP), ("cs", UC_X86_REG_CS), ("ds", UC_X86_REG_DS), ("es", UC_X86_REG_ES),
        ("ss", UC_X86_REG_SS), ("cr0", UC_X86_REG_CR0), ("cr3", UC_X86_REG_CR3), ("cr4", UC_X86_REG_CR4),
        ("eax", UC_X86_REG_EAX))}
    state["efer"] = uc.msr_read(0xC0000080)
    return trace, state, error


def main():
    path = pathlib.Path("build/stock_smp_tramp.bin")
    if not path.is_file():
        print("missing build/stock_smp_tramp.bin: run build\\stock_smp_tramp_test.exe first")
        return 1
    blob = path.read_bytes()
    trace, state, error = run(blob)
    want = {"eip": ENTRY, "cs": 0x18, "ds": 0x10, "es": 0x10, "ss": 0x10, "cr0": 0x80010033,
            "cr3": CR3, "cr4": 0x6E0, "eax": ENTRY,
            "efer": 0xD01}  # LME|NXE|SCE as patched, plus LMA set by the CPU when paging turned on
    bad = 0
    if error:
        print("emulation error:", error); bad += 1
    if trace != [BASE + off for off in PATH]:
        print("path:", [hex(a - BASE) for a in trace]); bad += 1
    for name, value in want.items():
        if state[name] != value:
            print(f"{name}: got {state[name]:#x} want {value:#x}"); bad += 1
    # Control: without an identity mapping of the start page the same bytes
    # must not reach the entry (the precondition stock_smp_start checks).
    trace2, state2, error2 = run(blob, map_low=False)
    if not error2 or state2["eip"] == ENTRY or len(trace2) >= len(PATH):
        print("unmapped start page was not detected:", error2, hex(state2["eip"]), len(trace2)); bad += 1
    # Control: a wrong far-jump selector (64-bit code -> 32-bit code) must not arrive in long mode.
    broken = bytearray(blob); broken[0x51] = 0x08
    trace3, state3, error3 = run(bytes(broken))
    if state3["cs"] == 0x18 and state3["eip"] == ENTRY and not error3:
        print("wrong code selector still reached the entry"); bad += 1
    if bad:
        return 1
    print("stock SMP AP start code emulation: 26 instructions real->protected->long, entry reached with patched CR0/CR3/CR4/EFER; 2 broken variants do not arrive: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
