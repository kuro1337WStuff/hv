"""Run the forced exit's window and gates (firmware/stock_forced_exit.asm) with an NMI arriving at every
instruction boundary, linked with the two NMI windows of a board with several processors
(firmware/stock_kick.asm), as ml64 assembled them.

Properties (AMD APM vol. 2 sections 8.1.4, 8.5, 8.9 and 15.17):
 - the timer's window returns with GIF = 0 and IF = 0, its stack and every register but RAX as they were, and
   has counted each interrupt and each NMI it took once, also an NMI that arrived inside a gate;
 - that holds with the NMI gate on the current stack (IST 0, the first processor) and on a stack of its own
   (IST 1, every other one);
 - with StockDlNmiGate as the one gate of vector 2 the windows of stock_kick.asm count as before, and an NMI
   outside every window reaches StockNmiStop with its frame as delivered, or returns once the board has stopped.

It assembles both sources itself and needs ml64 on PATH: run it from the worktree root in a vcvars64 prompt.

Limits. Unicorn has neither GIF nor interrupt delivery. This test models them: it keeps GIF, the pending NMI and
timer interrupt, NMI masking until IRETQ and the shadow of STI itself, pushes the frame and jumps to the gate. So
it cannot show when a processor recognises a held event. Both answers are run: behind STGI at once or one
instruction later, and an NMI blocked or not blocked for the instruction behind STI (vol. 2 p. 1006: "may be").
"""
import itertools
import pathlib
import shutil
import struct
import subprocess
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from unicorn import UC_ARCH_X86, UC_MODE_64, Uc, UcError
from unicorn import x86_const as x86

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from stock_kick_entry_test import CS, ENTRY_FLAGS, FLAT, GPRS, SS, load_object  # noqa: E402

SOURCES = {"kick": pathlib.Path("firmware/stock_kick.asm"), "fexit": pathlib.Path("firmware/stock_forced_exit.asm")}
# One flat identity mapping.
BASE = {"kick": 0x100000, "fexit": 0x110000}
DATA, COUNTS, TAKEN, STACK, IST, GDT, RETURN = 0x200000, 0x202000, 0x203000, 0x310000, 0x330000, 0x400000, 0x500000
ENDS = {"StockNmiStop": 0x501000, "StockApFault": 0x502000, "StockFexitGateReport": 0x503000}
VARIABLES = {"StockDlReported": DATA, "StockDlNmiNext": DATA + 8, "StockDlFaultNext": DATA + 16, "StockNmiBoardStop": DATA + 24}
CNT_TAKEN, CNT_NMI, CNT_SELF, CNT_BYTES = 0, 32, 48, 56  # StockFexitCounts
IF = 0x200
LAST = 44  # past the end of the longest run with two NMIs


def build():
    """({part: code bytes}, {symbol: address}), or raise with what went wrong."""
    if not shutil.which("ml64"):
        raise RuntimeError("ml64 is not on PATH (see the file comment)")
    parts, address = {}, {**ENDS, **VARIABLES}
    for part, source in SOURCES.items():
        obj = pathlib.Path(f"build/stock_forced_exit_entry_{part}.obj")
        obj.parent.mkdir(exist_ok=True)
        done = subprocess.run(["ml64", "/nologo", "/c", "/W3", "/WX", f"/Fo{obj}", str(source)], capture_output=True, text=True)
        if done.returncode:
            raise RuntimeError("ml64 failed: " + done.stdout + done.stderr)
        parts[part] = load_object(obj.read_bytes())
        address.update({name: BASE[part] + value for name, value in parts[part][1].items()})
    code = {}
    for part, (raw, _, fixups) in parts.items():
        image = bytearray(raw)
        for offset, kind, name in fixups:
            if not 4 <= kind <= 9:  # IMAGE_REL_AMD64_REL32 .. REL32_5
                raise RuntimeError(f"relocation type {kind} against {name}")
            addend = struct.unpack_from("<i", image, offset)[0]
            struct.pack_into("<i", image, offset, address[name] + addend - (BASE[part] + offset + 4 + (kind - 4)))
        code[part] = bytes(image)
    return code, address


class Processor:
    """The emulator plus what it lacks: GIF, the STI shadow, delivery, the NMI latch and masking, HLT."""

    def __init__(self, code, address, nmi_next="StockNmiGate"):
        self.code, self.address, self.cache = code, address, {}
        self.nmi_next = address[nmi_next]
        self.md = Cs(CS_ARCH_X86, CS_MODE_64)
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_64)
        for base, size in ((BASE["kick"], 0x1000), (BASE["fexit"], 0x1000), (DATA, 0x4000), (STACK - 0x10000, 0x10000),
                           (IST - 0x10000, 0x10000), (GDT, 0x1000), (RETURN, 0x4000)):
            uc.mem_map(base, size)
        for part, image in code.items():
            uc.mem_write(BASE[part], image)
        uc.mem_write(GDT, struct.pack("<4Q", *FLAT))
        uc.reg_write(x86.UC_X86_REG_GDTR, (0, GDT, 0x1F, 0))
        uc.reg_write(x86.UC_X86_REG_CS, CS)
        uc.reg_write(x86.UC_X86_REG_SS, SS)

    def read(self, address):
        return int.from_bytes(self.uc.mem_read(address, 8), "little")

    def reset(self, rcx, stopped=0):
        uc = self.uc
        uc.mem_write(DATA, struct.pack("<4Q", 0, self.nmi_next, ENDS["StockApFault"], stopped))
        uc.mem_write(COUNTS, bytes(CNT_BYTES))
        uc.mem_write(COUNTS + CNT_SELF, struct.pack("<Q", COUNTS))
        uc.mem_write(TAKEN, bytes(8))
        self.regs = {name: 0x0101010101010101 * (n + 1) for n, name in enumerate(GPRS)}
        self.regs["rcx"] = rcx
        for name, reg in GPRS.items():
            uc.reg_write(reg, self.regs[name])
        uc.reg_write(x86.UC_X86_REG_EFLAGS, ENTRY_FLAGS)

    def instruction(self, rip):
        if rip not in self.cache:
            found = None
            for part, image in self.code.items():
                if BASE[part] <= rip < BASE[part] + len(image):
                    found = next(self.md.disasm(image[rip - BASE[part]:rip - BASE[part] + 15], rip), None)
            self.cache[rip] = found and (found.mnemonic, found.size)
        return self.cache[rip]

    def deliver(self, rip, ist):
        """Push the 64-bit interrupt frame on the current stack or on the IST's; the gate clears IF."""
        uc = self.uc
        old, flags = uc.reg_read(x86.UC_X86_REG_RSP), uc.reg_read(x86.UC_X86_REG_EFLAGS)
        rsp = (IST - 0x100 if ist else old & ~0xF) - 40
        uc.mem_write(rsp, struct.pack("<5Q", rip, CS, flags, old, SS))
        uc.reg_write(x86.UC_X86_REG_RSP, rsp)
        uc.reg_write(x86.UC_X86_REG_EFLAGS, flags & ~IF)

    def run(self, entry, rcx, nmis=(), timer=None, delay=0, sti_blocks=0, nmi_ist=0, timer_ist=0, gif=False, stopped=0):
        """Call `entry` with RCX = `rcx`. An NMI arrives before each boundary number in `nmis`, the timer's
        interrupt before boundary `timer`. @return (how it ended, saved RIPs of the NMIs, number of timer
        interrupts, addresses executed in the gates)."""
        uc = self.uc
        self.reset(rcx, stopped)
        uc.mem_write(STACK - 0x108, struct.pack("<Q", RETURN))
        uc.reg_write(x86.UC_X86_REG_RSP, STACK - 0x108)
        rip, saved, taken, inside = entry, [], 0, set()
        masked = nmi = interrupt = halted = False
        held = shadow = 0
        for boundary in range(400):
            if rip == RETURN:
                return "returned", saved, taken, inside
            for name, address in ENDS.items():
                if rip == address:
                    return name, saved, taken, inside
            nmi, interrupt = nmi or boundary in nmis, interrupt or boundary == timer
            if nmi and gif and not masked and not held and not (shadow and sti_blocks):
                nmi, masked, halted = False, True, False
                saved.append(rip)
                self.deliver(rip, nmi_ist)
                rip = self.address["StockDlNmiGate"]
                continue
            if interrupt and gif and not held and not shadow and uc.reg_read(x86.UC_X86_REG_EFLAGS) & IF:
                interrupt, taken = False, taken + 1
                self.deliver(rip, timer_ist)
                rip = self.address["StockDlTimerGate"]
                continue
            if halted:
                continue
            found = self.instruction(rip)
            if not found:
                return f"left the code at {rip:#x}", saved, taken, inside
            mnemonic, size = found
            if self.address["StockDlC0"] <= rip <= self.address["StockDlC1"]:
                inside.add(rip)
            held, shadow = max(held - 1, 0), max(shadow - 1, 0)
            flags = uc.reg_read(x86.UC_X86_REG_EFLAGS)
            if mnemonic == "stgi":
                gif, held, rip = True, delay, rip + size
            elif mnemonic == "clgi":
                gif, rip = False, rip + size
            elif mnemonic == "sti":
                shadow, rip = 0 if flags & IF else 1, rip + size
                uc.reg_write(x86.UC_X86_REG_EFLAGS, flags | IF)
            elif mnemonic == "cli":
                rip += size
                uc.reg_write(x86.UC_X86_REG_EFLAGS, flags & ~IF)
            elif mnemonic == "hlt":
                halted, held, rip = True, 0, rip + size
            else:
                try:
                    uc.emu_start(rip, 0, count=1)
                except UcError as exc:
                    return f"fault at {rip:#x}: {exc}", saved, taken, inside
                rip = uc.reg_read(x86.UC_X86_REG_RIP)
                if mnemonic.startswith("iret"):
                    masked = False
        return "asleep" if halted else "no end", saved, taken, inside

    def wrong(self, counter):
        """What a call that returned has not left as it was."""
        uc, out = self.uc, []
        if uc.reg_read(x86.UC_X86_REG_RSP) != STACK - 0x100:
            out.append("RSP")
        if uc.reg_read(x86.UC_X86_REG_EFLAGS) & IF:
            out.append("IF is 1")
        out += [n for n, reg in GPRS.items() if n != "rax" and uc.reg_read(reg) != self.regs[n]]
        if uc.reg_read(GPRS["rax"]) != counter:
            out.append("rax")
        return out


def timer_window(cpu, timer_ist=0):
    """Reasons why some arrival in the timer's window goes wrong, and the number of runs."""
    entry, bad, runs = cpu.address["StockDlWindow"], [], 0
    for nmi_ist in (0, 1):
        met, executed = set(), set()
        single = [((n,) if n is not None else (), timer, delay, blocks)
                  for n in (None, *range(LAST)) for timer in (None, 0, 3) for delay in (0, 1) for blocks in (0, 1)]
        pairs = [(two, 0, 0, 0) for two in itertools.combinations(range(LAST), 2)]
        for nmis, timer, delay, blocks in single + pairs:
            end, saved, taken, inside = cpu.run(entry, COUNTS, nmis, timer, delay, blocks, nmi_ist, timer_ist and nmi_ist)
            runs += 1
            met.update(saved)
            executed |= inside
            name = f"window ist={nmi_ist} NMI at {nmis} timer at {timer} delay={delay} blocks={blocks}"
            if end != "returned":
                bad.append(f"{name}: {end}")
                continue
            got = (cpu.read(COUNTS + CNT_TAKEN), cpu.read(COUNTS + CNT_NMI), cpu.read(TAKEN))
            if got != (taken, len(saved), 0):
                bad.append(f"{name}: counted {got}, delivered {(taken, len(saved), 0)}")
            if timer == 0 and taken != 1:
                bad.append(f"{name}: the timer's interrupt was not taken")
            if 0 in nmis and not saved:
                bad.append(f"{name}: an NMI held from before was not taken")
            if cpu.wrong(COUNTS):
                bad.append(f"{name}: changed {cpu.wrong(COUNTS)}")
        if not executed or not executed <= met:
            bad.append(f"ist={nmi_ist}: no NMI arrived at {sorted(hex(x) for x in executed - met)} of the gates")
    return bad, runs


def kick_windows(cpu):
    """The same for the two windows of stock_kick.asm behind the one NMI gate, and for an NMI outside all."""
    bad, runs = [], 0
    for window, nmi_ist, delay, n in itertools.product(("StockAbsorbWindow", "StockSleepWindow"), (0, 1), (0, 1), range(12)):
        end, saved, _, _ = cpu.run(cpu.address[window], TAKEN, (n,), None, delay, 0, nmi_ist)
        runs += 1
        name = f"{window} ist={nmi_ist} NMI at {n} delay={delay}"
        if end != "returned":
            bad.append(f"{name}: {end}")
        elif (cpu.read(TAKEN), cpu.read(COUNTS + CNT_NMI)) != (len(saved), 0) or n == 0 and not saved:
            bad.append(f"{name}: {len(saved)} delivered, {cpu.read(TAKEN)} counted")
        elif cpu.wrong(TAKEN):
            bad.append(f"{name}: changed {cpu.wrong(TAKEN)}")
    # The RET behind the timer window's CLGI: an address of the code that is in no window. GIF = 1 there only here.
    outside = cpu.address["StockDlW1"] + 3
    for nmi_ist, stopped in itertools.product((0, 1), (0, 1)):
        end, saved, _, _ = cpu.run(outside, TAKEN, (0,), None, 0, 0, nmi_ist, gif=True, stopped=stopped)
        runs += 1
        name = f"NMI outside ist={nmi_ist} stopped={stopped}"
        if end != ("returned" if stopped else "StockNmiStop") or saved != [outside]:
            bad.append(f"{name}: {end}, saved {[hex(x) for x in saved]}")
        if not stopped and cpu.read(cpu.uc.reg_read(x86.UC_X86_REG_RSP)) != outside:
            bad.append(f"{name}: the frame is not at RSP")
        if cpu.read(TAKEN) or cpu.read(COUNTS + CNT_NMI):
            bad.append(f"{name}: counted")
    return bad, runs


def patched(code, address, mnemonic, new):
    """A copy with the one instruction `mnemonic` of the NMI gate replaced at its first bytes."""
    image, start = code["fexit"], address["StockDlNmiGate"] - BASE["fexit"]
    end = address["StockDlNmiReport"] - BASE["fexit"]
    found = [i for i in Cs(CS_ARCH_X86, CS_MODE_64).disasm(image[start:end], start) if i.mnemonic == mnemonic]
    if len(found) != 1 or found[0].size != len(new(found[0].bytes)):
        raise RuntimeError(f"control: {len(found)} {mnemonic} in the NMI gate, or one of another form")
    at = found[0].address
    return {**code, "fexit": image[:at] + new(found[0].bytes) + image[at + found[0].size:]}


def main():
    try:
        code, address = build()
        controls = {
            "an NMI inside a gate is not the window's":
                lambda: timer_window(Processor(patched(code, address, "jne", lambda b: b"\xeb" + bytes(b[1:])), address)),
            "no IRETQ behind a counted NMI":
                lambda: timer_window(Processor(patched(code, address, "iretq", lambda b: b"\x90\xc3"), address)),
            "the timer's gate shares the NMI's stack": lambda: timer_window(Processor(code, address), timer_ist=1),
            "the other windows are not known": lambda: kick_windows(Processor(code, address, "StockDlNmiReport")),
        }
        cpu = Processor(code, address)
        first, one = timer_window(cpu)
        second, two = kick_windows(cpu)
        bad = first + second
        for reason in bad[:20]:
            print(reason)
        for name, control in controls.items() if not bad else ():
            if not control()[0]:
                bad.append(name)
                print(f"control not reported: {name}")
    except RuntimeError as problem:
        print(problem)
        return 1
    if bad:
        return 1
    print(f"stock forced exit entry: {one + two} runs with NMIs at every boundary of the three windows and of the timer's gate "
          f"hold on both stack layouts; {len(controls)} controls reported: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
