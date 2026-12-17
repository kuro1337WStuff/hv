"""Check the order in which an application processor's 64-bit entry code
(firmware/stock_ap_entry.asm) installs its stack, interrupt tables and
task register, on the bytes ml64 produced.

Property (AMD APM vol. 2 section 8.9.4): a gate with a non-zero IST index
takes its stack from the TSS that TR selects, so an IDT whose gates use an
IST may only be loaded after LTR; and an IDT whose gates use the current
stack (IST 0) may only be loaded once there is a stack.

Input: build/stock_ap_entry_test.obj. The test assembles it itself when
ml64 is on PATH (run from the worktree root inside a vcvars64 prompt);
otherwise it accepts an object that is not older than the source, made by
  ml64 /nologo /c /Fobuild\\stock_ap_entry_test.obj firmware\\stock_ap_entry.asm

Two observations, each with controls that must fail:
 1. Disassembly (capstone): instruction order in StockApEntry and
    StockApLoadTables.
 2. Emulation (unicorn, QEMU TCG) of StockApLoadTables over a GDT, TSS and
    IDTs built here to the routine's documented contract: at every
    instruction boundary the IST-using IDT is in IDTR only while TR holds
    the TSS selector.

Limits. Neither is a processor. The tables are this test's, not the ones
stock_smp.h builds (stock_smp_prepare_ap is not compiled on the host), so
descriptor encodings of the firmware are not covered. No exception or NMI
is delivered: unicorn does not vector through an IDT, so what a fault in
either window does is argued from the manual, not observed. StockApEntry
is disassembled only; its CPUID lookup and claim are not executed.
"""
import pathlib
import shutil
import struct
import subprocess
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_64, Uc, UcError
from unicorn.x86_const import (UC_X86_REG_CS, UC_X86_REG_DS, UC_X86_REG_ES, UC_X86_REG_FS, UC_X86_REG_GDTR,
                               UC_X86_REG_GS, UC_X86_REG_IDTR, UC_X86_REG_R8, UC_X86_REG_RCX,
                               UC_X86_REG_RDX, UC_X86_REG_RIP, UC_X86_REG_RSP, UC_X86_REG_SS, UC_X86_REG_TR)

SRC = pathlib.Path("firmware/stock_ap_entry.asm")
OBJ = pathlib.Path("build/stock_ap_entry_test.obj")
FUNCS = ("StockApEntry", "StockApLoadTables", "StockApFault", "StockApPark")


def assemble():
    if shutil.which("ml64"):
        OBJ.parent.mkdir(exist_ok=True)
        done = subprocess.run(["ml64", "/nologo", "/c", f"/Fo{OBJ}", str(SRC)], capture_output=True, text=True)
        if done.returncode:
            return "ml64 failed: " + done.stdout + done.stderr
    elif not OBJ.is_file() or OBJ.stat().st_mtime < SRC.stat().st_mtime:
        return f"{OBJ} missing or older than {SRC} and ml64 is not on PATH (see the file comment)"
    return None


def load_coff(blob):
    """Return (.text bytes, {public name: offset}, {reloc offset: symbol name}) of an x64 COFF object."""
    machine, nsec, _, symtab, nsym, opt, _ = struct.unpack_from("<HHIIIHH", blob, 0)
    if machine != 0x8664 or opt:
        raise ValueError("not an x64 COFF object")
    strings = symtab + 18 * nsym

    def name_of(raw):
        if raw[:4] == b"\0\0\0\0":
            start = strings + struct.unpack_from("<I", raw, 4)[0]
            return blob[start:blob.index(b"\0", start)].decode()
        return raw.rstrip(b"\0").decode()

    names, i = {}, 0
    symbols = []
    while i < nsym:
        raw, value, section, _, _, aux = struct.unpack_from("<8sIhHBB", blob, symtab + 18 * i)
        symbols.append((i, name_of(raw), value, section))
        names[i] = name_of(raw)
        i += 1 + aux
    for index in range(nsec):
        raw, _, _, size, data, relocs, _, nreloc, _, flags = struct.unpack_from("<8sIIIIIIHHI", blob, 20 + 40 * index)
        if not flags & 0x20:  # IMAGE_SCN_CNT_CODE
            continue
        text = blob[data:data + size]
        public = {name: value for _, name, value, section in symbols if section == index + 1 and name in FUNCS}
        fixups = {}
        for r in range(nreloc):
            offset, symbol, _ = struct.unpack_from("<IIH", blob, relocs + 10 * r)
            fixups[offset] = names[symbol]
        return text, public, fixups
    raise ValueError("no code section")


def extent(public, name, size):
    start = public[name]
    return start, min([v for v in public.values() if v > start] + [size])


def listing(code, base=0):
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    out = [(i.address, i.size, i.mnemonic, i.op_str) for i in md.disasm(code, base)]
    return out, sum(size for _, size, _, _ in out) == len(code)


def uses_stack(mnemonic, ops):
    return mnemonic in ("push", "pop", "call", "ret", "retf", "retfq", "iretq", "enter", "leave") or "[rsp" in ops


def entry_order(code):
    """Reasons why StockApEntry would run a handler, or itself, without a stack; [] if none."""
    ins, whole = listing(code)
    bad = [] if whole else ["undecoded bytes"]
    text = [(m, o) for _, _, m, o in ins]
    stack = [n for n, (m, o) in enumerate(text) if m == "mov" and o.startswith("rsp,")]
    lidt = [n for n, (m, _) in enumerate(text) if m == "lidt"]
    call = [n for n, (m, _) in enumerate(text) if m == "call"]
    if len(stack) != 1 or len(lidt) != 1 or len(call) != 1:
        return bad + [f"expected one stack load, one lidt, one call: {len(stack)}, {len(lidt)}, {len(call)}"]
    if not stack[0] < lidt[0] < call[0]:
        bad.append("order is not: stack, lidt, call")
    if any(uses_stack(m, o) for m, o in text[:stack[0]]):
        bad.append("stack used before RSP is loaded")
    if not any(m == "lock bts" for m, _ in text[:stack[0]]):
        bad.append("stack loaded before the row is claimed")
    return bad


def tables_order(code):
    """Reasons why StockApLoadTables would expose IST gates without a TSS in TR; [] if none."""
    ins, whole = listing(code)
    bad = [] if whole else ["undecoded bytes"]
    text = [(m, o) for _, _, m, o in ins]
    where = {}
    for key in ("lgdt", "ltr", "lidt"):
        hits = [n for n, (m, _) in enumerate(text) if m == key]
        if len(hits) != 1:
            return bad + [f"expected exactly one {key}, found {len(hits)}"]
        where[key] = hits[0]
    far = [n for n, (m, _) in enumerate(text) if m in ("retfq", "retf", "lret")]
    if len(far) != 1 or far[0] != len(text) - 1:
        return bad + ["does not end in one far return"]
    if not where["lgdt"] < where["ltr"] < where["lidt"] < far[0]:
        bad.append("order is not: lgdt, ltr, lidt, far return")
    if text[where["lgdt"]][1].split("[")[-1] != "rcx]" or text[where["lidt"]][1].split("[")[-1] != "rdx]" or \
            text[where["ltr"]][1] != "r8w":
        bad.append("operands are not gdtr = [rcx], idtr = [rdx], tss = r8w")
    return bad


# Emulation layout (all identity, one flat mapping).
CODE, STACK, START_GDT, OWN_GDT, TSS, EARLY_IDT, OWN_IDT, PSEUDO, RETURN = (
    0x100000, 0x200000, 0x300000, 0x301000, 0x301100, 0x302000, 0x303000, 0x304000, 0x305000)
FLAT = (0, 0x00CF9A000000FFFF, 0x00CF92000000FFFF, 0x00AF9A000000FFFF)  # null, code32, data 10h, code64 18h


def emulate(text, start):
    """Run StockApLoadTables; return (violations of the IST/TR invariant, final state, error)."""
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(0x100000, 0x300000)
    uc.mem_write(CODE, text)
    uc.mem_write(START_GDT, struct.pack("<4Q", *FLAT))
    tss_low = 0x67 | ((TSS & 0xFFFFFF) << 16) | (0x89 << 40) | (((TSS >> 24) & 0xFF) << 56)
    uc.mem_write(OWN_GDT, struct.pack("<6Q", *FLAT, tss_low, TSS >> 32))
    uc.mem_write(TSS + 0x24, struct.pack("<Q", STACK - 0x8000))   # IST1
    uc.mem_write(TSS + 0x66, struct.pack("<H", 0x68))
    for base, ist in ((EARLY_IDT, 0), (OWN_IDT, 1)):
        gate = struct.pack("<HHBBHII", RETURN & 0xFFFF, 0x18, ist, 0x8E, (RETURN >> 16) & 0xFFFF, RETURN >> 32, 0)
        uc.mem_write(base, gate * 256)
    uc.mem_write(PSEUDO, struct.pack("<HQ", 6 * 8 - 1, OWN_GDT))
    uc.mem_write(PSEUDO + 0x10, struct.pack("<HQ", 4095, OWN_IDT))
    uc.mem_write(RETURN, b"\xf4")
    uc.reg_write(UC_X86_REG_GDTR, (0, START_GDT, 0x1F, 0))
    uc.reg_write(UC_X86_REG_IDTR, (0, EARLY_IDT, 4095, 0))
    rsp = STACK - 0x100 - 8
    uc.mem_write(rsp, struct.pack("<Q", RETURN))
    uc.reg_write(UC_X86_REG_RSP, rsp)
    uc.reg_write(UC_X86_REG_RCX, PSEUDO)
    uc.reg_write(UC_X86_REG_RDX, PSEUDO + 0x10)
    uc.reg_write(UC_X86_REG_R8, 0xFFFFFFFFFFFF0020)   # only R8W is the argument
    violations, steps = [], []

    def check(u, address, size, user):
        idt = u.reg_read(UC_X86_REG_IDTR)[1]
        tr = u.reg_read(UC_X86_REG_TR)
        if user:
            steps.append(address)
        if idt not in (EARLY_IDT, OWN_IDT):
            violations.append((address - CODE, "IDTR is neither table"))
        if idt == OWN_IDT and (tr[0] != 0x20 or tr[1] != TSS):
            violations.append((address - CODE, "IST gates installed, TR not loaded"))

    uc.hook_add(UC_HOOK_CODE, check, True)
    error = None
    try:
        uc.emu_start(CODE + start, RETURN, count=64)
    except UcError as exc:
        error = str(exc)
    check(uc, uc.reg_read(UC_X86_REG_RIP), 0, None)
    state = {name: uc.reg_read(reg) for name, reg in (
        ("rip", UC_X86_REG_RIP), ("rsp", UC_X86_REG_RSP), ("cs", UC_X86_REG_CS), ("ds", UC_X86_REG_DS),
        ("es", UC_X86_REG_ES), ("ss", UC_X86_REG_SS), ("fs", UC_X86_REG_FS), ("gs", UC_X86_REG_GS))}
    state["gdtr"] = uc.reg_read(UC_X86_REG_GDTR)[1:3]
    state["idtr"] = uc.reg_read(UC_X86_REG_IDTR)[1:3]
    state["tr"] = uc.reg_read(UC_X86_REG_TR)[0:2]
    state["busy"] = (struct.unpack("<Q", uc.mem_read(OWN_GDT + 0x20, 8))[0] >> 40) & 0xF
    state["entry_rsp"] = rsp
    state["steps"] = len(steps)
    return violations, state, error


def main():
    problem = assemble()
    if problem:
        print(problem)
        return 1
    text, public, fixups = load_coff(OBJ.read_bytes())
    if set(public) != set(FUNCS):
        print("public code symbols:", sorted(public))
        return 1
    bad = 0
    e0, e1 = extent(public, "StockApEntry", len(text))
    t0, t1 = extent(public, "StockApLoadTables", len(text))
    entry, tables = text[e0:e1], text[t0:t1]

    # 1. Disassembly.
    for name, reasons in (("StockApEntry", entry_order(entry)), ("StockApLoadTables", tables_order(tables))):
        for reason in reasons:
            print(f"{name}: {reason}"); bad += 1
    # The early IDT is the one StockApEntry loads: its LIDT operand is the relocation to StockApEarlyIdtr.
    ins, _ = listing(entry, e0)
    lidt = [(a, s) for a, s, m, _ in ins if m == "lidt"]
    if len(lidt) != 1 or fixups.get(lidt[0][0] + lidt[0][1] - 4) != "StockApEarlyIdtr":
        print("StockApEntry: lidt does not load StockApEarlyIdtr"); bad += 1
    if any(t0 <= offset < t1 for offset in fixups):
        print("StockApLoadTables: unexpected relocation (the emulation runs it unlinked)"); bad += 1

    # Controls for the disassembly check: the same bytes in a wrong order must be reported.
    def moved(code, piece, before):
        """`code` with the instruction bytes `piece` cut out and re-inserted in front of `before`."""
        if code.count(piece) != 1 or code.count(before) != 1:
            return None
        rest = code.replace(piece, b"")
        at = rest.index(before)
        return rest[:at] + piece + rest[at:]

    tins, _ = listing(tables)
    span = {m: tables[a:a + s] for a, s, m, _ in tins if m in ("lgdt", "ltr", "lidt")}
    first_after_lgdt = tables[tins[1][0]:tins[1][0] + tins[1][1] + tins[2][1]]   # mov eax, 10h; mov ds, ax
    old_order = moved(tables, span["lidt"], first_after_lgdt)                    # lidt right after lgdt: the defect
    no_lidt = tables.replace(span["lidt"], b"\x90" * len(span["lidt"]))
    if old_order is None or not tables_order(old_order):
        print("control: IDT loaded before LTR was not reported"); bad += 1
    if not tables_order(no_lidt):
        print("control: missing lidt was not reported"); bad += 1
    eins, _ = listing(entry)
    espan = {m: entry[a:a + s] for a, s, m, o in eins if m == "lidt" or (m == "mov" and o.startswith("rsp,"))}
    early_first = moved(entry, espan["lidt"], espan["mov"])                      # IDT before there is a stack
    if early_first is None or not entry_order(early_first):
        print("control: early IDT loaded before the stack was not reported"); bad += 1

    # 2. Emulation.
    violations, state, error = emulate(text, t0)
    want = {"rip": RETURN, "rsp": state["entry_rsp"] + 8, "cs": 0x18, "ds": 0x10, "es": 0x10, "ss": 0x10,
            "fs": 0, "gs": 0, "gdtr": (OWN_GDT, 47), "idtr": (OWN_IDT, 4095), "tr": (0x20, TSS), "busy": 0xB,
            "steps": len(tins)}
    if error:
        print("emulation error:", error); bad += 1
    for offset, what in violations:
        print(f"emulation: at +{offset:#x}: {what}"); bad += 1
    for name, value in want.items():
        if state[name] != value:
            print(f"emulation: {name}: got {state[name]} want {value}"); bad += 1
    # Control: the old order runs to the same final state but must violate the invariant on the way.
    if old_order is not None:
        v2, s2, e2 = emulate(text[:t0] + old_order + text[t1:], t0)
        if e2 or s2["tr"] != (0x20, TSS) or s2["idtr"] != (OWN_IDT, 4095):
            print("control: old order did not run to completion:", e2, s2); bad += 1
        if not any(what == "IST gates installed, TR not loaded" for _, what in v2):
            print("control: emulation did not see IST gates before LTR in the old order"); bad += 1
    if bad:
        return 1
    print(f"stock SMP AP entry order: StockApEntry claims, loads its stack, then the IST-0 IDT, then calls; "
          f"StockApLoadTables loads GDT, TR, then the IST IDT ({len(tins)} instructions emulated, invariant held "
          f"at each); 4 wrong-order controls reported: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
