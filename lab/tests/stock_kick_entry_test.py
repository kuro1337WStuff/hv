"""Run the two GIF windows and the NMI gate of firmware/stock_kick.asm, as
ml64 assembled them, with an NMI arriving at every instruction boundary.

Properties (AMD APM vol. 2 sections 8.1.4 and 15.17, vol. 3 HLT and STGI):
every NMI a window takes is counted once and the window returns; an NMI that
is held when the sleep window opens, or arrives at any point of it, never
leaves the processor halted; outside the two closed ranges [A0, A1] and
[S0, S2] the gate counts nothing and goes to StockNmiStop with the interrupt
frame as delivered, or returns when StockNmiBoardStop is set; every register
and RFLAGS come back as they were.

Input: build/stock_kick_entry_test.obj. The test assembles it itself when
ml64 is on PATH (run from the worktree root inside a vcvars64 prompt);
otherwise it accepts an object that is not older than the source, made by
  ml64 /nologo /c /Fobuild\\stock_kick_entry_test.obj firmware\\stock_kick.asm

Two observations: the instructions at the labels (capstone), and execution
(unicorn) of the windows and the gate, linked here. Controls: patched copies
of the same bytes must each be reported.

Limits. Unicorn is not a processor and has neither GIF nor NMI delivery.
This test models them: STGI, CLGI and HLT are not executed by the emulator;
it keeps GIF, one pending-NMI latch and NMI masking until IRETQ itself,
pushes the interrupt frame and jumps to the gate. So it cannot show that GIF
holds an NMI, at which boundary after STGI a processor recognises a held one
(both "at once" and "one instruction later" are run; no third answer is), or
that a real HLT is ended. The IDT, its IST and the host's segments are not
the firmware's.
"""
import pathlib
import shutil
import struct
import subprocess
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from unicorn import UC_ARCH_X86, UC_MODE_64, Uc, UcError
from unicorn import x86_const as x86

SRC = pathlib.Path("firmware/stock_kick.asm")
OBJ = pathlib.Path("build/stock_kick_entry_test.obj")
LABELS = ("StockAbsorbWindow", "StockAbsorbA0", "StockAbsorbA1", "StockSleepWindow", "StockSleepS0",
          "StockSleepS2", "StockNmiGate")

# Emulation layout (one flat identity mapping).
CODE, FLAG, STOP, TAKEN, STACK, IST, GDT, RETURN = (
    0x100000, 0x200000, 0x201000, 0x202000, 0x310000, 0x320000, 0x400000, 0x500000)
# Addresses far from the windows at which the gate is also tried; mapped so that an IRETQ can return there.
# HIGH is the code page 4 GiB up: its low 32 bits are those of the windows.
HIGH = CODE + (1 << 32)
FAR = (0x1000, HIGH)
FLAT = (0, 0x00CF9A000000FFFF, 0x00CF92000000FFFF, 0x00AF9A000000FFFF)  # null, code32, data 10h, code64 18h
CS, SS, ENTRY_FLAGS = 0x18, 0x10, 0x46

GPRS = {name: getattr(x86, f"UC_X86_REG_{name.upper()}") for name in
        ("rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15")}


def assemble():
    if shutil.which("ml64"):
        OBJ.parent.mkdir(exist_ok=True)
        done = subprocess.run(["ml64", "/nologo", "/c", "/W3", "/WX", f"/Fo{OBJ}", str(SRC)],
                              capture_output=True, text=True)
        if done.returncode:
            return "ml64 failed: " + done.stdout + done.stderr
    elif not OBJ.is_file() or OBJ.stat().st_mtime < SRC.stat().st_mtime:
        return f"{OBJ} missing or older than {SRC} and ml64 is not on PATH (see the file comment)"
    return None


def load_object(blob):
    """(code bytes, {name: offset in the code}, [(offset, type, symbol name)]) of an x64 COFF object."""
    machine, nsec, _, symtab, nsym, opt, _ = struct.unpack_from("<HHIIIHH", blob, 0)
    if machine != 0x8664 or opt:
        raise ValueError("not an x64 COFF object")
    strings = symtab + 18 * nsym

    def name_of(raw):
        if raw[:4] == b"\0\0\0\0":
            start = strings + struct.unpack_from("<I", raw, 4)[0]
            return blob[start:blob.index(b"\0", start)].decode()
        return raw.rstrip(b"\0").decode()

    names, symbols, i = {}, [], 0
    while i < nsym:
        raw, value, section, _, _, aux = struct.unpack_from("<8sIhHBB", blob, symtab + 18 * i)
        names[i] = name_of(raw)
        symbols.append((name_of(raw), value, section))
        i += 1 + aux
    code_sections = []
    for index in range(nsec):
        _, _, _, size, data, relocs, _, nreloc, _, flags = struct.unpack_from("<8sIIIIIIHHI", blob, 20 + 40 * index)
        if flags & 0x20 and size:  # IMAGE_SCN_CNT_CODE
            code_sections.append((index, size, data, relocs, nreloc))
    if len(code_sections) != 1:
        raise ValueError(f"expected one code section, found {len(code_sections)}")
    index, size, data, relocs, nreloc = code_sections[0]
    defined = {name: value for name, value, section in symbols if section == index + 1}
    fixups = []
    for r in range(nreloc):
        offset, symbol, kind = struct.unpack_from("<IIH", blob, relocs + 10 * r)
        fixups.append((offset, kind, names[symbol]))
    return blob[data:data + size], defined, fixups


def link(code, defined, fixups):
    """Apply the REL32 relocations for a load at CODE with the two externals placed here."""
    address = {name: CODE + value for name, value in defined.items()}
    address.update(StockNmiBoardStop=FLAG, StockNmiStop=STOP)
    image = bytearray(code)
    for offset, kind, name in fixups:
        if not 4 <= kind <= 9:  # IMAGE_REL_AMD64_REL32 .. REL32_5
            raise ValueError(f"relocation type {kind} against {name}")
        addend = struct.unpack_from("<i", image, offset)[0]
        struct.pack_into("<i", image, offset, address[name] + addend - (CODE + offset + 4 + (kind - 4)))
    return bytes(image), address


def decode(image, start, end):
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    return list(md.disasm(image[start - CODE:end - CODE], start))


class Processor:
    """The emulator plus what it lacks: GIF, the NMI latch and masking, HLT."""

    def __init__(self, image, address):
        self.gate = address["StockNmiGate"]
        self.md = Cs(CS_ARCH_X86, CS_MODE_64)
        self.image = image
        self.cache = {}
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_64)
        for base in (CODE, FLAG, STOP, TAKEN, STACK - 0x10000, IST - 0x10000, GDT, RETURN):
            uc.mem_map(base, 0x1000 if base < STACK - 0x10000 or base >= GDT else 0x10000)
        for base in FAR + (CODE - 0x1000,):
            uc.mem_map(base, 0x1000)
        uc.mem_write(CODE, image)
        uc.mem_write(GDT, struct.pack("<4Q", *FLAT))
        uc.reg_write(x86.UC_X86_REG_GDTR, (0, GDT, 0x1F, 0))
        uc.reg_write(x86.UC_X86_REG_CS, CS)
        uc.reg_write(x86.UC_X86_REG_SS, SS)

    def reset(self, rax):
        uc = self.uc
        uc.mem_write(FLAG, bytes(4))
        uc.mem_write(TAKEN, bytes(8))
        self.regs = {name: 0x1111111111111111 * (n + 1) for n, name in enumerate(GPRS)}
        self.regs["rax"] = rax
        for name, reg in GPRS.items():
            uc.reg_write(reg, self.regs[name])
        uc.reg_write(x86.UC_X86_REG_EFLAGS, ENTRY_FLAGS)

    def read(self, address, size=8):
        return int.from_bytes(self.uc.mem_read(address, size), "little")

    def instruction(self, rip):
        if rip not in self.cache:
            off = rip - CODE
            found = next(self.md.disasm(self.image[off:off + 15], rip), None) if 0 <= off < len(self.image) else None
            self.cache[rip] = found and (found.mnemonic, found.size)
        return self.cache[rip]

    def deliver(self, rip, interrupted_rsp, ist):
        """Push the 64-bit interrupt frame and return the new RSP (the processor aligns RSP first)."""
        top = IST - 0x100 if ist else interrupted_rsp & ~0xF
        rsp = top - 40
        self.uc.mem_write(rsp, struct.pack("<5Q", rip, CS, self.uc.reg_read(x86.UC_X86_REG_EFLAGS),
                                           interrupted_rsp, SS))
        self.uc.reg_write(x86.UC_X86_REG_RSP, rsp)
        return rsp

    def run(self, entry, arrivals, delay, ist, limit=200):
        """Call the window at `entry` with RCX = TAKEN; an NMI arrives before boundary number b for each b
        in `arrivals`; after STGI a held NMI is recognised `delay` instructions later.
        Returns (how it ended, saved RIPs of the deliveries)."""
        uc = self.uc
        self.reset(0xDEAD000000000000)
        uc.reg_write(x86.UC_X86_REG_RCX, TAKEN)
        rsp = STACK - 0x100 - 8
        uc.mem_write(rsp, struct.pack("<Q", RETURN))
        uc.reg_write(x86.UC_X86_REG_RSP, rsp)
        rip, gif, masked, pending, halted, shadow = entry, False, False, False, False, 0
        saved, boundary, last = [], 0, max(arrivals, default=-1)
        while rip != RETURN:
            if boundary > limit:
                return "no end", saved
            pending = pending or boundary in arrivals
            boundary += 1
            if pending and gif and not masked and not shadow:
                pending, masked, halted = False, True, False
                saved.append(rip)
                self.deliver(rip, uc.reg_read(x86.UC_X86_REG_RSP), ist)
                rip = self.gate
                continue
            if halted:
                if boundary > last:
                    return "asleep", saved
                continue
            found = self.instruction(rip)
            if not found:
                return f"left the code at {rip:#x}", saved
            mnemonic, size = found
            shadow = max(shadow - 1, 0)
            if mnemonic == "stgi":
                gif, shadow, rip = True, delay, rip + size
            elif mnemonic == "clgi":
                gif, rip = False, rip + size
            elif mnemonic == "hlt":
                halted, rip, shadow = True, rip + size, 0
            else:
                uc.reg_write(x86.UC_X86_REG_RIP, rip)
                try:
                    uc.emu_start(rip, 0, count=1)
                except UcError as exc:
                    return f"fault at {rip:#x}: {exc}", saved
                rip = uc.reg_read(x86.UC_X86_REG_RIP)
                if mnemonic.startswith("iret"):
                    masked = False
            if rip == STOP:
                return "stop", saved
        if uc.reg_read(x86.UC_X86_REG_RSP) != STACK - 0x100:
            return "returned with a wrong RSP", saved
        return "returned", saved

    def gate_once(self, interrupted, flag, ist):
        """Deliver one NMI as if `interrupted` had been the next instruction; run the gate until it leaves."""
        uc = self.uc
        self.reset(TAKEN)
        uc.mem_write(FLAG, struct.pack("<I", flag))
        rsp0 = STACK - 0x200 - 8
        frame = self.deliver(interrupted, rsp0, ist)
        rip = self.gate
        for _ in range(40):
            uc.reg_write(x86.UC_X86_REG_RIP, rip)
            found = self.instruction(rip)
            if not found:
                return {"error": f"left the code at {rip:#x}"}
            try:
                uc.emu_start(rip, 0, count=1)
            except UcError as exc:
                return {"error": f"fault at {rip:#x}: {exc}"}
            rip = uc.reg_read(x86.UC_X86_REG_RIP)
            left = found[0].startswith(("iret", "ret")) or rip == STOP
            if left:
                break
        else:
            return {"error": "the gate did not end"}
        out = {"error": None, "rip": rip, "rsp": uc.reg_read(x86.UC_X86_REG_RSP), "count": self.read(TAKEN),
               "flags": uc.reg_read(x86.UC_X86_REG_EFLAGS), "iret": found[0].startswith("iret"),
               "regs": sorted(n for n, reg in GPRS.items() if uc.reg_read(reg) != self.regs[n]),
               "frame": struct.unpack("<5Q", uc.mem_read(frame, 40)), "frame_at": frame, "interrupted_rsp": rsp0}
        return out


def labels_hold(image, address):
    """Reasons why the labels do not name the instructions the ranges are about."""
    a = address
    bad = []
    absorb = [(i.mnemonic, i.op_str) for i in decode(image, a["StockAbsorbWindow"], a["StockSleepWindow"])]
    sleep = [(i.mnemonic, i.op_str) for i in decode(image, a["StockSleepWindow"], a["StockNmiGate"])]
    if absorb != [("mov", "rax, rcx"), ("stgi", ""), ("nop", ""), ("clgi", ""), ("ret", "")]:
        bad.append(f"StockAbsorbWindow is {absorb}")
    if sleep != [("mov", "rax, rcx"), ("stgi", ""), ("hlt", ""), ("clgi", ""), ("ret", "")]:
        bad.append(f"StockSleepWindow is {sleep}")
    want = {"StockAbsorbA0": "stgi", "StockAbsorbA1": "clgi", "StockSleepS0": "stgi", "StockSleepS2": "clgi"}
    for label, mnemonic in want.items():
        found = decode(image, a[label], a[label] + 3)
        if not found or found[0].mnemonic != mnemonic:
            bad.append(f"{label} is not at {mnemonic}")
    gate = decode(image, a["StockNmiGate"], CODE + len(image))
    forbidden = sorted({i.mnemonic for i in gate} & {"stgi", "clgi", "sti", "cli", "hlt", "call", "ret"})
    if forbidden:
        bad.append(f"the gate contains {forbidden}")
    return bad


def gate_table(image, address):
    """Reasons why the gate does the wrong thing for some interrupted address."""
    a, cpu, bad = address, Processor(image, address), []
    windows = sorted({i.address for i in decode(image, a["StockAbsorbWindow"], a["StockNmiGate"])})
    inside = {x: x for x in windows if a["StockAbsorbA0"] <= x <= a["StockAbsorbA1"]}
    inside.update({x: a["StockSleepS2"] for x in windows if a["StockSleepS0"] <= x <= a["StockSleepS2"]})
    outside = [x for x in windows if x not in inside]
    outside += [a["StockNmiGate"], CODE - 1, a["StockAbsorbA0"] - 1, a["StockAbsorbA1"] + 1,
                a["StockSleepS0"] - 1, a["StockSleepS2"] + 1, RETURN, FAR[0], *(x + HIGH - CODE for x in inside)]
    if len(inside) != 6:
        bad.append(f"expected three boundaries in each range, found {len(inside)} in all")
    for ist in (False, True):
        for flag in (0, 1):
            for where in sorted(set(inside) | set(outside)):
                got = cpu.gate_once(where, flag, ist)
                name = f"gate at {where - CODE:#x} flag={flag}"
                if got["error"]:
                    bad.append(f"{name}: {got['error']}")
                    continue
                if got["regs"]:
                    bad.append(f"{name}: changed {got['regs']}")
                if where in inside:
                    want = {"rip": inside[where], "count": 1, "iret": True, "rsp": got["interrupted_rsp"],
                            "flags": ENTRY_FLAGS}
                elif flag:
                    want = {"rip": where, "count": 0, "iret": True, "rsp": got["interrupted_rsp"],
                            "flags": ENTRY_FLAGS}
                else:  # the fail-stop finds the frame as delivered and RSP at it
                    want = {"rip": STOP, "count": 0, "iret": False, "rsp": got["frame_at"],
                            "frame": (where, CS, ENTRY_FLAGS, got["interrupted_rsp"], SS)}
                for key, value in want.items():
                    if got[key] != value:
                        bad.append(f"{name}: {key} is {got[key]}, want {value}")
    return bad


def windows_run(image, address):
    """Reasons why some arrival of one or two NMIs goes wrong; also the saved RIPs seen, those of the second
    delivery where one window took two, and the run count."""
    a, cpu, bad, runs = address, Processor(image, address), [], 0
    seen = {"StockAbsorbWindow": set(), "StockSleepWindow": set()}
    twice = {window: set() for window in seen}
    last = 24  # past the end of a window with two handler runs
    for window in seen:
        sleeps = window == "StockSleepWindow"
        for delay in (0, 1):
            for first in [None] + list(range(last)):
                seconds = [None] if first is None else [None] + list(range(first + 1, last))
                for second in seconds:
                    arrivals = {x for x in (first, second) if x is not None}
                    ist = bool((first or 0) & 1)
                    end, saved = cpu.run(a[window], arrivals, delay, ist)
                    runs += 1
                    seen[window].update(saved)
                    twice[window].update(saved[1:])
                    name = f"{window} delay={delay} NMI at {sorted(arrivals)}"
                    count = cpu.read(TAKEN)
                    if sleeps and not arrivals:
                        if end != "asleep" or saved:
                            bad.append(f"{name}: {end}, expected to stay asleep")
                        continue
                    if end != "returned":
                        bad.append(f"{name}: {end}")
                        continue
                    if count != len(saved):
                        bad.append(f"{name}: {len(saved)} deliveries, {count} counted")
                    # Held from before the window: it must be taken inside this one.
                    if first == 0 and not saved:
                        bad.append(f"{name}: not taken")
                    changed = sorted(n for n, reg in GPRS.items()
                                     if n not in ("rax", "rcx") and cpu.uc.reg_read(reg) != cpu.regs[n])
                    if changed or cpu.uc.reg_read(GPRS["rcx"]) != TAKEN:
                        bad.append(f"{name}: registers changed {changed}")
    return bad, seen, twice, runs


def behaviour(image, address):
    """The reasons found by execution alone, and what windows_run() observed."""
    run_bad, seen, twice, runs = windows_run(image, address)
    return gate_table(image, address) + run_bad, seen, twice, runs


def patched(image, at, old, new):
    off = at - CODE
    if image[off:off + len(old)] != old:
        raise ValueError(f"control: bytes at {off:#x} are {image[off:off + len(old)].hex()}, not {old.hex()}")
    return image[:off] + new + image[off + len(old):]


def controls(image, address):
    """Patched copies of the gate and windows: name -> image. Execution alone must report each."""
    a = address
    gate = decode(image, a["StockNmiGate"], CODE + len(image))
    above = [i for i in gate if i.mnemonic == "ja"]
    irets = [i for i in gate if i.mnemonic == "iretq"]
    rewrite = [i for i in gate if i.mnemonic == "mov" and i.op_str.startswith("qword ptr [rsp + 8]")]
    count = [i for i in gate if i.mnemonic == "lock inc"]
    if len(above) != 1 or len(irets) != 2 or len(rewrite) != 1 or len(count) != 1:
        raise ValueError("control: the gate has an unexpected shape")
    ja, stgi = above[0], b"\x0f\x01\xdc"
    to_count = count[0].address - (ja.address + 2)
    return {
        "hlt before stgi": patched(image, a["StockSleepS0"], stgi + b"\xf4", b"\xf4" + stgi),
        "half-open range [S0, S2)": patched(image, ja.address, b"\x77", b"\x73"),
        "increment for an address outside the windows":
            patched(image, ja.address, ja.bytes[:2], bytes((0x77, to_count & 0xFF))),
        "no IRETQ after counting": patched(image, irets[0].address, b"\x48\xcf", b"\x90\xc3"),
        "no IRETQ for a late kick": patched(image, irets[1].address, b"\x48\xcf", b"\x90\xc3"),
        "saved RIP not moved to S2":
            patched(image, rewrite[0].address, bytes(rewrite[0].bytes), b"\x90" * rewrite[0].size),
    }


def main():
    problem = assemble()
    if problem:
        print(problem)
        return 1
    code, defined, fixups = load_object(OBJ.read_bytes())
    missing = [name for name in LABELS if name not in defined]
    if missing:
        print("missing labels:", missing)
        return 1
    image, address = link(code, defined, fixups)
    run_bad, seen, twice, runs = behaviour(image, address)
    bad = labels_hold(image, address) + run_bad
    for reason in bad[:20]:
        print(reason)
    # The saved RIPs that occur: the instruction after STGI or one later, never A0 or S0. A second NMI in
    # one window interrupts at those too, A1 and S2 among them.
    a = address
    want = {"StockAbsorbWindow": {a["StockAbsorbA0"] + 3, a["StockAbsorbA1"]},
            "StockSleepWindow": {a["StockSleepS0"] + 3, a["StockSleepS2"]}}
    if seen != want:
        print("saved RIPs:", {k: sorted(x - CODE for x in v) for k, v in seen.items()})
        bad.append("saved RIPs")
    if a["StockAbsorbA1"] not in twice["StockAbsorbWindow"] or a["StockSleepS2"] not in twice["StockSleepWindow"]:
        print("no window took a second NMI at A1 and S2:", twice)
        bad.append("second NMI")
    if bad:  # the controls patch this shape; without it they have nothing to say
        return 1
    mutants = controls(image, address)
    for name, mutant in mutants.items():
        if not behaviour(mutant, address)[0]:
            print(f"control not reported: {name}")
            bad.append(name)
    if bad:
        return 1
    print(f"stock kick entry: {runs} window runs with up to two NMIs at every boundary and the gate at every "
          f"window address hold; {len(mutants)} patched controls reported: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
