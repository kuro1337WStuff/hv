"""Check W01PrepareHostGdt (firmware/w01_switch.asm) on the bytes ml64 produced.

#VMEXIT reloads CS, SS, DS and ES from the host's GDT, and an exception while
it does shuts the processor down (AMD APM vol. 2, 24593 Rev. 3.46, 15.6,
physical p. 991). So the routine must refuse a selector that is not a CPL 0
GDT selector inside the limit, and a table that does not fit its page, and
must otherwise copy the table unchanged.

Emulated with unicorn, as in stock_smp_entry_test.py, whose linker it uses.
Limits: no processor and no #VMEXIT; the descriptors' contents are not judged
by the routine and not here. Assembles build/w01_host_gdt_test.obj itself; run
from the checkout root inside a vcvars64 prompt.
"""
import pathlib
import struct
import subprocess
import sys

from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_64, Uc, UcError
from unicorn.x86_const import (UC_X86_REG_EAX, UC_X86_REG_GDTR, UC_X86_REG_RCX, UC_X86_REG_RDX,
                               UC_X86_REG_RIP, UC_X86_REG_RSP)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from stock_smp_entry_test import link  # noqa: E402

SRC = pathlib.Path("firmware/w01_switch.asm")
OBJ = pathlib.Path("build/w01_host_gdt_test.obj")
CODE, DATA, GDT, PAGE, GDTRS, STACK, RETURN = 0x100000, 0x110000, 0x120000, 0x130000, 0x140000, 0x150000, 0x158000
SEGMENTS = ("cs", "ss", "ds", "es")
# mov ax, sreg: the routine reads a selector only this way, so the test answers it here.
READS = {b"\x66\x8c\xc8": "cs", b"\x66\x8c\xd0": "ss", b"\x66\x8c\xd8": "ds", b"\x66\x8c\xc0": "es"}


def run(text, start, limit, selectors):
    """Return (EAX, page, both GDTRs, source table unchanged, selectors read)."""
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(CODE, 0x60000)
    uc.mem_write(CODE, text)
    table = bytes((i * 7 + 3) & 0xFF for i in range(0x2000))
    uc.mem_write(GDT, table)
    uc.mem_write(PAGE, b"\xee" * 0x2000)
    uc.mem_write(STACK, struct.pack("<Q", RETURN))
    uc.reg_write(UC_X86_REG_GDTR, (0, GDT, limit, 0))
    uc.reg_write(UC_X86_REG_RSP, STACK)
    uc.reg_write(UC_X86_REG_RCX, PAGE)
    uc.reg_write(UC_X86_REG_RDX, GDTRS)
    read = []

    def step(u, address, size, user):
        name = READS.get(bytes(u.mem_read(address, size)))
        if name:
            read.append(name)
            u.reg_write(UC_X86_REG_EAX, 0xDEAD0000 | selectors[name])
            u.reg_write(UC_X86_REG_RIP, address + size)

    uc.hook_add(UC_HOOK_CODE, step)
    uc.emu_start(CODE + start, RETURN, count=100000)
    if uc.reg_read(UC_X86_REG_RIP) != RETURN:
        raise UcError(0)
    return (uc.reg_read(UC_X86_REG_EAX), bytes(uc.mem_read(PAGE, 0x2000)), bytes(uc.mem_read(GDTRS, 20)),
            bytes(uc.mem_read(GDT, 0x2000)) == table, read)


def main():
    OBJ.parent.mkdir(exist_ok=True)
    done = subprocess.run(["ml64", "/nologo", "/c", f"/Fo{OBJ}", str(SRC)], capture_output=True, text=True)
    if done.returncode:
        print("ml64 failed: " + done.stdout + done.stderr)
        return 1
    text, _, at = link(OBJ.read_bytes(), {"RunGprGuest": CODE}, CODE, DATA)
    start = at["W01PrepareHostGdt"] - CODE
    table = bytes((i * 7 + 3) & 0xFF for i in range(0x2000))
    good = dict(cs=0x38, ss=0x30, ds=0x30, es=0)
    bad = []

    def expect(what, accepted, limit, selectors):
        eax, page, gdtrs, kept, read = run(text, start, limit, selectors)
        if eax != accepted or not kept:
            bad.append(f"{what}: returned {eax}, source table {'kept' if kept else 'changed'}")
        elif accepted:
            if sorted(read) != sorted(SEGMENTS):
                bad.append(f"{what}: selectors read: {read}")
            if page != table[:limit + 1] + b"\xee" * (0x2000 - limit - 1):
                bad.append(f"{what}: the copy differs or leaves its page")
            if gdtrs != struct.pack("<HQHQ", limit, GDT, limit, PAGE):
                bad.append(f"{what}: GDTR images {gdtrs.hex()}")
        elif page != b"\xee" * 0x2000:
            bad.append(f"{what}: a refused table was copied")

    expect("firmware table", 1, 0x47, good)
    expect("largest table that fits", 1, 0xFFF, good)
    expect("table larger than the page", 0, 0x1000, good)
    for name in SEGMENTS:
        expect(f"{name} is the last descriptor", 1, 0x47, {**good, name: 0x40})
        expect(f"{name} ends one byte behind the limit", 0, 0x46, {**good, name: 0x40})
        expect(f"{name} in the LDT", 0, 0x47, {**good, name: 0x3C})
        expect(f"{name} with RPL 1", 0, 0x47, {**good, name: 0x39})
        expect(f"{name} with RPL 2", 0, 0x47, {**good, name: 0x3A})
    for line in bad:
        print("FAIL " + line)
    if not bad:
        print("host GDT: PASS (each of CS, SS, DS and ES refused outside the limit, in the LDT or above CPL 0; "
              "table larger than a page refused; otherwise an exact copy)")
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())
