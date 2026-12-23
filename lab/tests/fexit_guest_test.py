"""Replay of firmware/fexit_guest.asm, the guest of the images fexit-events[-negative|-lost].

Runs the assembled blob in Unicorn. The instructions run as they are; the
processor's event delivery and the board (firmware/fexit_fixture.h and the run
loop) are the model below: a one-shot timer, exits that sample the clock,
forced exits, held entries, armed stack pages, single steps, interrupt shadows
and the task priority. It proves what the guest reports for a given behavior
of board and processor, not how either of them behaves.

  - honest board: the guest finds nothing wrong in any part;
  - the same when the processor runs on behind an entry although the interrupt
    is requested (LATE). INJECT and STEP count as shown only where a forced exit
    came directly behind an event, cut its delivery or found TF set, and the
    held entries of STEP's DR6 passes end as in journal trial 291;
  - board without the forced exit, or with its own timer dead (fexit-events-lost):
    every part ends with LOST at its first tick;
  - one defect at a time: exactly the part it belongs to fails, by name;
  - the five defects of the negative image together: each part fails by its own name.

Time is the model's own: OUTSIDE ns per instruction, HANDLER ns in a handler.

Needs unicorn, and ml64 on PATH or a current build/fexit_guest_test.obj.
Run from the checkout root: python -B lab/tests/fexit_guest_test.py
"""
import collections
import pathlib
import re
import struct
import sys

from unicorn import Uc, UcError, UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_64
from unicorn.x86_const import (UC_X86_REG_EFLAGS, UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10, UC_X86_REG_R11,
                               UC_X86_REG_RAX, UC_X86_REG_RBX, UC_X86_REG_RCX, UC_X86_REG_RDI, UC_X86_REG_RDX,
                               UC_X86_REG_RIP, UC_X86_REG_RSI, UC_X86_REG_RSP)

from stock_tsc_probe_guest_test import assemble, load_coff

SRC = pathlib.Path('firmware/fexit_guest.asm')
OBJ = pathlib.Path('build/fexit_guest_test.obj')
FIXTURE = pathlib.Path('firmware/event_fixture.h')
HEADER = pathlib.Path('firmware/fexit_fixture.h')
BLOCK, BLOCK_BYTES, PAGE, APIC = 0x1000000, 0x200000, 0x1000, 0xfee00000
P_STACK, P_CODE = 6, 20            # event_fixture.h EF_P_STACK, EF_P_CODE (checked below)
TSS = BLOCK + (P_CODE - 1) * PAGE
CODE = BLOCK + P_CODE * PAGE
STACK_TOP = BLOCK + (P_STACK + 1) * PAGE
BEGIN, NEXT, END, DONE, TRAP = 1, 2, 3, 4, 5
LOOP, INJECT, STEP, CLI, SHADOW, TPR = PARTS = range(1, 7)
PASS, LOST, EXTRA, INSIDE, EARLY, EVENT, RIP, RSP, ERROR, CR2, DR6 = range(11)
IF, TF = 0x200, 0x100
OUTSIDE, HANDLER = 5000, 500
BOUND, SPIN = 3000, 40
DR6_PASS, WAIT, QUIET = range(3)   # kinds of a STEP pass
INJECTED = (2, 3)                  # kinds of an INJECT pass whose event the board injects: #PF, #UD
CUT = 'cut'                        # the interrupt ends the delivery of the event itself


class Guest:
    """One run. `forced`: the board has the forced exit. `defects`: names used below.
    `behind`, `plain`: instructions the processor still runs after an entry with and without an injected event
    before it takes an interrupt that was requested at that entry; `behind` may be CUT."""

    def __init__(self, text, names, forced=True, defects=(), behind=0, plain=0):
        self.at = {name: CODE + value - names['FxStart'] for name, value in names.items()}
        self.gates = gates_of(text, names)
        self.forced, self.defects = forced, defects
        self.now, self.deadline, self.edge = 0, 0, False   # edge: the count is running
        self.irr = self.isr = 0
        self.cr8, self.cr2, self.dr6 = 0, 0, 0xffff0ff0
        self.tf = self.trap = self.shadow = False
        self.completed = self.native = False               # the last instruction ended in the board; #DB is not intercepted
        self.armed, self.used = set(), set()
        self.behind, self.plain = behind, plain
        self.requested = self.held = False                 # the board's own timer; the entry in progress was held back
        self.left = self.handler = self.kind = self.low = self.high = 0
        self.ended = collections.Counter()                 # (part, kind, exit that ended a held entry)
        self.n = collections.Counter()                     # (part, kind, count of fexit_fixture.h)
        self.stale = collections.Counter()
        self.entered, self.to_dr6 = 0, set()               # instructions of the #DB handler before it reads DR6
        self.hold = self.part = self.count = 0
        self.seen = {}                                     # defect counters
        self.ticks_before = {True: 0, False: 0}            # INJECT, moving events: was their tick taken before them?
        self.reports, self.calls = {}, []
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_64)
        uc.mem_map(BLOCK, BLOCK_BYTES)
        uc.mem_map(APIC, PAGE)
        uc.mem_write(CODE, text[names['FxStart']:names['FxEnd']])
        uc.mem_write(TSS + 0x24, struct.pack('<Q', CODE))
        uc.reg_write(UC_X86_REG_RBX, APIC)
        uc.reg_write(UC_X86_REG_RSP, STACK_TOP)
        uc.hook_add(UC_HOOK_CODE, self.instruction)
        uc.hook_add(UC_HOOK_MEM_WRITE, self.apic_store, begin=APIC, end=APIC + PAGE - 1)
        uc.hook_add(UC_HOOK_MEM_READ, self.apic_load, begin=APIC, end=APIC + PAGE - 1)
        uc.hook_add(UC_HOOK_MEM_WRITE, self.code_store, begin=CODE, end=CODE + PAGE - 1)

    # ---- registers and memory ----
    def reg(self, which, value=None):
        if value is None:
            return self.uc.reg_read(which)
        self.uc.reg_write(which, value & 0xffffffffffffffff)

    def quad(self, address):
        return struct.unpack('<Q', self.uc.mem_read(address, 8))[0]

    def nth(self, name, n):
        """True at the n-th question about this defect, when it is planted."""
        if name not in self.defects:
            return False
        self.seen[name] = self.seen.get(name, 0) + 1
        return self.seen[name] == n

    # ---- the board ----
    def due(self):
        """The running count has expired; with the defect, 60 us before that."""
        ahead = 60000 if self.part == LOOP and 'early tick' in self.defects else 0
        return self.edge and self.now + ahead >= self.deadline

    def sample(self):
        """An exit that is not forced, and the entry behind it."""
        self.end_held('other')
        self.left, self.native = self.plain, False
        self.clock()

    def end_held(self, code):
        if self.held:
            self.ended[self.part, self.kind, code] += 1
        self.held = False

    def clock(self):
        """The board reads its clock and raises the timer's edge if it is due."""
        if self.due():
            self.edge = False
            if self.part == LOOP and self.nth('lost tick', 4):
                return
            self.irr = 2 if self.part == LOOP and self.nth('double tick', 4) else 1

    def add(self, name, yes=True):
        self.n[self.part, self.kind, name] += bool(yes)

    def total(self, part, name):
        return sum(n for (p, _, what), n in self.n.items() if (p, what) == (part, name))

    def shown(self, part):
        """stock_fevt_shown() of fexit_fixture.h: False is a NOTSHOWN."""
        if part == INJECT:
            return any(self.n[INJECT, kind, name] for kind in INJECTED for name in ('AT', 'CUT'))
        return any(self.total(part, name) for name in (('AT', 'CUT', 'TF') if part == STEP else ('MET',)))

    def force(self, shadowed=False, cut=False):
        """The board's own timer ends the guest. `cut`: during the delivery of an event."""
        rip = self.reg(UC_X86_REG_RIP)
        there, closed = self.low <= rip <= self.high, not self.reg(UC_X86_REG_EFLAGS) & IF
        self.add('FORCED')
        self.add('MET', {LOOP: there, INJECT: self.held or cut, STEP: self.held or cut or self.tf, CLI: there and closed,
                         SHADOW: shadowed, TPR: there and self.cr8 >= 4}.get(self.part))
        self.add('CUT', cut)
        self.add('SH', shadowed)
        self.add('AT', self.held and not cut and rip == self.handler)
        self.add('TF', self.tf)
        self.stale[self.part] += not self.edge
        self.end_held('60h')
        self.requested = self.native = False
        self.clock()

    def complete(self, injected):
        """An entry that injects an event or repeats its instruction, held back when the guest asked for it."""
        self.left = self.behind if injected else self.plain
        if self.hold:
            self.hold -= 1
            if not self.hold and self.forced and self.edge:
                self.now = max(self.now, self.deadline)
                self.requested = self.held = True
                self.add('HELD')
        if self.requested and self.left == CUT:
            self.force(cut=True)

    def apic_store(self, uc, access, address, size, value, data):
        assert size == 4, 'the board decodes a 32-bit store'
        self.sample()
        register = address - APIC
        if register == 0x380:
            self.edge, self.deadline = bool(value), self.now + value
        elif register == 0xb0:
            self.isr = 0
        else:
            assert (register, value) in ((0xf0, 0x1ff), (0x3e0, 0xb), (0x320, 0x42)), hex(register)

    def apic_load(self, uc, access, address, size, value, data):
        assert size == 4 and address == APIC + 0x390
        self.sample()
        uc.mem_write(address, struct.pack('<I', max(0, self.deadline - self.now)))

    def code_store(self, uc, access, address, size, value, data):
        raise AssertionError('a store to the code page would exit')

    def vmmcall(self):
        self.sample()
        command, rcx = self.reg(UC_X86_REG_RAX), self.reg(UC_X86_REG_RCX)
        self.calls.append((command, rcx))
        if command == BEGIN:
            assert not self.part
            self.part, self.kind = rcx, 0
            self.low, self.high = self.reg(UC_X86_REG_RDX), self.reg(UC_X86_REG_R8)
            self.reg(UC_X86_REG_RDX, BOUND)
            self.reg(UC_X86_REG_R8, SPIN)
        elif command == NEXT:
            assert rcx < {INJECT: 4, STEP: 3, SHADOW: 2}[self.part], 'the board knows this kind'
            self.kind, self.hold, self.handler = rcx, self.reg(UC_X86_REG_RDX), self.reg(UC_X86_REG_R8)
        elif command == END:
            assert rcx == self.part
            self.reports[rcx] = tuple(self.reg(r) for r in (UC_X86_REG_RDI, UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10,
                                                            UC_X86_REG_R11, UC_X86_REG_RSI))
            self.part = self.hold = 0
        else:
            assert command in (DONE, TRAP), command
            self.uc.emu_stop()

    # ---- the processor ----
    def deliver(self, vector, resume, error=None):
        offset, ist = self.gates.get(vector, self.gates[None])
        rsp = self.reg(UC_X86_REG_RSP)
        flags = self.reg(UC_X86_REG_EFLAGS) | (TF if self.tf else 0)
        top = self.quad(TSS + 0x24) if ist else rsp & ~15
        if vector == 0x41 and self.nth('wrong RSP', 3):
            rsp += 8
        frame = [0x10, rsp, flags, 8, resume] + ([] if error is None else [error])
        for value in frame:
            top -= 8
            self.uc.mem_write(top, struct.pack('<Q', value))
        self.reg(UC_X86_REG_RSP, top)
        self.reg(UC_X86_REG_EFLAGS, flags & ~(IF | TF))
        self.tf = False
        self.reg(UC_X86_REG_RIP, CODE + offset)
        if vector == 1:
            self.entered = self.count

    def stack_page(self, vector):
        top = self.quad(TSS + 0x24) if self.gates.get(vector, self.gates[None])[1] else self.reg(UC_X86_REG_RSP) & ~15
        return (top - 8) // PAGE

    def soft(self, vector, address, length):
        """INT 41h or INT3: an interrupted delivery repeats the instruction."""
        page = self.stack_page(vector)
        if page in self.armed:
            self.armed.discard(page)
            self.sample()
            if vector == 0x41 and self.nth('skipped INT', 2):
                self.reg(UC_X86_REG_RIP, address + length)
                return
            self.complete(False)
            self.reg(UC_X86_REG_RIP, address)
        else:
            self.event_order()
            self.deliver(vector, address + length)
            if self.nth('repeated INT', 5):                # once more, at the handler's first instruction
                self.deliver(vector, self.reg(UC_X86_REG_RIP))

    def event_order(self):
        if self.part == INJECT and (self.quad(TSS + 0x98) - 1) & 4:    # FX_DUE - 1 = the pass; 4 = not held
            self.ticks_before[self.quad(TSS + 0x80) == self.quad(TSS + 0x88)] += 1

    def fault(self, vector, address, error=None):
        """An exception the board injects, or repeats behind an interrupted delivery."""
        self.event_order()
        self.armed.discard(self.stack_page(vector))
        self.sample()
        self.complete(True)
        if vector == 14 and self.nth('wrong error code', 3):
            error = 0
        if vector == 14 and self.nth('wrong CR2', 3):
            self.cr2 += 8
        self.deliver(vector, address, error)

    def interruptible(self, shadowed):
        if not self.irr or self.isr:
            return False
        closed = not self.reg(UC_X86_REG_EFLAGS) & IF
        name = {'IF': 'ignored IF', 'shadow': 'ignored shadow', 'TPR': 'ignored TPR'}
        if self.uc.mem_read(self.reg(UC_X86_REG_RIP), 1) and self.in_handler(self.reg(UC_X86_REG_RIP)) and closed:
            return False                                   # the defects are about the parts, not the handlers
        blocked = [name[why] for why, holds in (('IF', closed), ('shadow', shadowed), ('TPR', self.cr8 >= 4)) if holds]
        if shadowed and self.part != SHADOW:               # as the negative image: the STI behind the CLI stretch is intact
            return False
        return all(why in self.defects for why in blocked)

    def in_handler(self, address):
        return address >= self.at['FxTimer']

    def instruction(self, uc, address, size, data):
        self.count += 1
        assert self.count < 2000000, 'the guest does not end'
        self.now += HANDLER if self.in_handler(address) else OUTSIDE
        shadowed, self.shadow = self.shadow, False
        if self.trap:
            self.trap = False
            quiet = self.kind == QUIET and 'no DR6.BS in QUIET' in self.defects
            self.dr6 |= 0 if quiet or self.nth('no DR6.BS', 9) else 0x4000
            completed, self.completed = self.completed, False
            if self.native:                                # stock_exit_inject: not intercepted in this entry
                self.deliver(1, address)
                return
            self.sample()
            self.native = not completed
            self.complete(True)
            if not self.nth('lost step', 20):
                self.deliver(1, address)
                return
        flags = self.reg(UC_X86_REG_EFLAGS)
        if self.requested:
            if self.left:
                self.left -= 1
            else:
                self.force(shadowed)
        elif self.forced and self.due():
            self.force(shadowed)
        if self.interruptible(shadowed):
            if self.requested and not self.plain:          # the entry behind the window: physical first (p. 1019)
                self.force(shadowed)
            self.irr -= 1
            self.isr = 1
            self.deliver(0x42, address)
            return
        self.trap = self.tf
        self.execute(address, bytes(uc.mem_read(address, 4)), flags)

    def execute(self, address, raw, flags):
        """What Unicorn does not do the way a processor under this board does; the rest runs natively."""
        after = None
        if raw[:3] == b'\x0f\x01\xd9':                         # VMMCALL
            self.vmmcall()
            after = 3
        elif raw[:2] == b'\x48\xcf':                           # IRETQ
            rsp = self.reg(UC_X86_REG_RSP)
            resume, _, saved, old, _ = struct.unpack('<5Q', self.uc.mem_read(rsp, 40))
            self.tf = bool(saved & TF)
            self.reg(UC_X86_REG_RSP, old)
            self.reg(UC_X86_REG_EFLAGS, saved & ~TF)
            self.reg(UC_X86_REG_RIP, resume)
        elif raw[:1] == b'\x9d':                               # POPFQ
            rsp = self.reg(UC_X86_REG_RSP)
            saved = self.quad(rsp)
            self.reg(UC_X86_REG_RSP, rsp + 8)
            self.reg(UC_X86_REG_EFLAGS, saved & ~TF)
            self.tf = bool(saved & TF)
            after = 1
        elif raw[:1] == b'\xfb':                               # STI
            self.shadow = not flags & IF
        elif raw[:2] == b'\x8e\xd6' or raw[:3] == b'\x66\x8e\xd6':   # MOV SS, SI; ml64 may add the prefix
            assert self.reg(UC_X86_REG_RSI) == 0x10
            self.shadow = True
            after = 2 + (raw[0] == 0x66)
        elif raw[:2] == b'\xcd\x41':
            self.soft(0x41, address, 2)
        elif raw[:1] == b'\xcc':
            self.soft(3, address, 1)
        elif raw[:2] == b'\x0f\x0b':                           # UD2
            self.fault(6, address)
        elif address == self.at['FxPfSite']:
            self.cr2 = self.reg(UC_X86_REG_RAX)
            assert self.cr2 == BLOCK + BLOCK_BYTES, 'an address nothing maps'
            self.fault(14, address, 2)
        elif raw[:2] in (b'\x0f\xa2', b'\x0f\x31'):            # CPUID, RDTSC
            self.sample()
            self.completed = True
            for which in (UC_X86_REG_RAX, UC_X86_REG_RDX) + ((UC_X86_REG_RBX, UC_X86_REG_RCX) if raw[1] == 0xa2 else ()):
                self.reg(which, 0x5a5a5a5a)
            after = 2
        elif raw[:1] == b'\xec':                               # IN AL, DX
            assert self.reg(UC_X86_REG_RDX) == 0x3fd
            self.sample()
            self.completed = True
            after = 1
        elif raw == b'\x44\x0f\x22\xc0':                       # MOV CR8, RAX
            self.cr8 = self.reg(UC_X86_REG_RAX)
            after = 4
        elif raw[:3] == b'\x0f\x20\xd0':                       # MOV RAX, CR2
            self.reg(UC_X86_REG_RAX, self.cr2)
            after = 3
        elif raw[:3] == b'\x0f\x21\xf1':                       # MOV RCX, DR6
            if self.kind == DR6_PASS and self.in_handler(address):
                self.to_dr6.add(self.count - self.entered - 1)
            self.sample()
            self.reg(UC_X86_REG_RCX, self.dr6)
            after = 3
        elif raw[:3] == b'\x0f\x23\xf1':                       # MOV DR6, RCX
            self.sample()
            self.dr6 = self.reg(UC_X86_REG_RCX)
            after = 3
        elif raw[:1] == b'\xc3' and address < CODE - PAGE or address >= CODE + PAGE:
            page = address // PAGE
            assert raw[:1] == b'\xc3' and not address % PAGE and page not in self.used, 'a page serves once'
            self.used.add(page)
            self.armed.add(page)
        if after:
            self.reg(UC_X86_REG_RIP, address + after)

    def run(self):
        self.uc.emu_start(CODE, CODE + PAGE)
        return self

    def reasons(self):
        return [self.reports[part][0] for part in PARTS]


def gates_of(text, names):
    """{vector: (offset, uses IST 1)}, None for the default gate."""
    words = struct.unpack_from(f'<{(names["FxGatesEnd"] - names["FxGates"]) // 4}I', text, names['FxGates'])
    return {None if vector == 0xffffffff else vector & 0xff: (offset, bool(vector & 0x100) and vector != 0xffffffff)
            for vector, offset in zip(words[::2], words[1::2])}


def constant(path, pattern):
    found = re.search(pattern, path.read_text(encoding='utf-8'), re.M)
    assert found, (str(path), pattern)
    return int(found.group(1), 0)


def check_sources(text, names):
    """The numbers this model shares with the two headers."""
    trap_pages = constant(FIXTURE, r'^    EF_TRAP_PAGES=(\d+),')
    assert P_CODE == 7 + trap_pages + 1, 'EF_P_CODE moved'
    assert names['FxEnd'] - names['FxStart'] <= PAGE, 'one code page'
    gates = gates_of(text, names)
    assert set(gates) == {None, 1, 3, 6, 14, 0x41, 0x42} and gates[14][1]
    assert constant(HEADER, r'StockFevtTimerVector = (0x[0-9a-f]+)') == 0x42
    header = HEADER.read_text(encoding='utf-8')
    order = re.search(r'why\[\] = \{(.*?)\}', header, re.S).group(1)
    assert re.findall(r'":(?:FAIL:)?(\w+)"', order) == ['PASS', 'LOST', 'EXTRA', 'INSIDE', 'EARLY', 'EVENT', 'RIP', 'RSP',
                                                        'ERROR', 'CR2', 'DR6'], 'the reasons are numbered alike'
    parts = re.search(r'part\[\] = \{(.*?)\}', header, re.S).group(1)
    assert re.findall(r'"(\w+)"', parts) == ['LOOP', 'INJECT', 'STEP', 'CLI', 'SHADOW', 'TPR'], 'and the parts'


# Defect -> (the part that must fail, its reason).
DEFECTS = {
    'lost tick': (LOOP, LOST),
    'double tick': (LOOP, EXTRA),
    'early tick': (LOOP, EARLY),
    'skipped INT': (INJECT, EVENT),
    'repeated INT': (INJECT, EVENT),
    'wrong RSP': (INJECT, RSP),
    'wrong error code': (INJECT, ERROR),
    'wrong CR2': (INJECT, CR2),
    'lost step': (STEP, RIP),
    'no DR6.BS': (STEP, DR6),
    'no DR6.BS in QUIET': (STEP, DR6),
    'ignored IF': (CLI, INSIDE),
    'ignored shadow': (SHADOW, INSIDE),
    'ignored TPR': (TPR, INSIDE),
}
# What HV_FEXIT_EVENTS = 2 plants (fexit_fixture.h), one per part.
NEGATIVE = ('lost tick', 'skipped INT', 'lost step', 'ignored IF', 'ignored shadow', 'ignored TPR')
# ticks armed, ticks taken, events taken of a part in which the guest finds nothing wrong
PASSED = {LOOP: (64, 64, 0), INJECT: (128, 128, 128), STEP: (48, 48, 48 * 14), CLI: (32, 32, 0), SHADOW: (64, 64, 0),
          TPR: (32, 32, 0)}
# (behind, plain) of Guest: is INJECT, is STEP shown? At once; one instruction late; as late as the boots of trial 291
# allow, whether every entry is late or only one with an event; the same with every other entry one instruction late: a
# hit behind each repeated INT 41h and INT3, which is none of an injected event, and in STEP the guest's own tick is
# taken first, so that the forced exit falls into its handler; and an interrupt that ends the delivery.
LATE = {(0, 0): (True, True), (1, 0): (False, False), (24, 24): (False, False), (5000, 0): (False, True),
        (5000, 1): (False, False), (CUT, 0): (True, True)}


def honest_run(text, names, behind=0, plain=0):
    """A run on a board without a defect."""
    guest = Guest(text, names, behind=behind, plain=plain).run()
    late = f'behind {behind}, plain {plain}'
    assert guest.calls[-1][0] == DONE, (late, guest.calls[-3:])
    for part, counts in PASSED.items():
        assert guest.reports[part] == (PASS, *counts, 0, 0), (late, part, guest.reports[part])
    held = {part: {kind: {code: n for (p, k, code), n in guest.ended.items() if (p, k) == (part, kind)}
                   for kind in range(kinds)} for part, kinds in ((INJECT, 4), (STEP, 3))}
    print(late)
    for part in PASSED:
        print(f'  part {part} shown {guest.shown(part)}', {name: guest.total(part, name) for name in
              ('FORCED', 'MET', 'HELD', 'CUT', 'SH', 'AT', 'TF')}, 'STALE', guest.stale[part], held.get(part, ''))
    for part, met in ((LOOP, 64), (CLI, 32), (TPR, 32)):
        assert guest.total(part, 'MET') == met, f'{late}: one forced exit per tick in the stretch of part {part}'
    assert all(ended == {'60h': 16} for ended in held[INJECT].values()), f'{late}: nothing else exits in INJECT'
    assert held[STEP][WAIT] == {'60h': 16}, f'{late}: nor in the held handler of a WAIT pass'
    assert [sum(ended.values()) for ended in held[STEP].values()] == [16] * 3, f'{late}: one held entry in every pass'
    assert guest.to_dr6 == {21, 22}, f'the control is not the handler of trial 291: {guest.to_dr6}'
    return guest, held[STEP]


def check_late(text, names):
    runs = {}
    for late, shown in LATE.items():
        guest, step = runs[late] = honest_run(text, names, *late)
        assert (guest.shown(INJECT), guest.shown(STEP)) == shown, late
        at = (guest.total(INJECT, 'AT'), guest.total(STEP, 'AT'))
        assert at == {(0, 0): (32, 48), (5000, 1): (32, 0)}.get(late, (0, 0)), (late, at, 'AT: the first instruction only')
        assert step[DR6_PASS] == ({'other': 16} if late[0] in (24, 5000) else {'60h': 16}), (late, step)
    assert all(runs[late][0].stale[STEP] >= 16 for late in ((24, 24), (5000, 0))), 'as in trial 291'
    late = runs[5000, 0][0]
    assert late.n[STEP, QUIET, 'TF'] == late.total(STEP, 'TF') >= 8, 'only QUIET brings trap flag and forced exit together'
    return runs[0, 0][0]


def check(text, names):
    check_sources(text, names)
    honest = check_late(text, names)
    print('INJECT moving events before and behind their tick:', honest.ticks_before[False], honest.ticks_before[True])
    assert min(honest.ticks_before.values()) >= 8, 'the moving events must fall on both sides of the tick'

    without = Guest(text, names, forced=False).run()
    for part in PASSED:
        reason, arms, ticks, _, found, want = without.reports[part]
        assert (reason, arms, ticks, found, want) == (LOST, 1, 0, 0, 1), (part, without.reports[part])

    for defect, (part, reason) in DEFECTS.items():
        guest = Guest(text, names, defects=(defect,)).run()
        wanted = [reason if p == part else PASS for p in PARTS]
        assert guest.reasons() == wanted, (defect, guest.reasons(), guest.reports)
        print(f'{defect}: {guest.reports[part]}')

    negative = Guest(text, names, defects=NEGATIVE).run()
    assert [DEFECTS[defect][0] for defect in NEGATIVE] == list(PASSED), 'one defect per part'
    assert negative.reasons() == [DEFECTS[defect][1] for defect in NEGATIVE], negative.reports
    assert negative.calls[-1][0] == DONE, negative.calls[-3:]


def main():
    failure = assemble(SRC, OBJ)
    if failure:
        print('FAIL: ' + failure)
        return 1
    text, names = load_coff(OBJ.read_bytes(), 'FxStart', 'FxEnd')
    try:
        check(text, names)
    except (AssertionError, KeyError, UcError) as error:
        import traceback
        traceback.print_exc()
        print(f'FAIL: {error}')
        return 1
    print(f'forced-exit guest: PASS (honest, without the forced exit, {len(DEFECTS)} defects)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
