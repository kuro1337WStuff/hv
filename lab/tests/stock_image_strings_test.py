"""Check that a stock firmware image holds exactly the `HV:` lines its configuration allows.

    python lab/tests/stock_image_strings_test.py                 the rules, on synthetic images
    python lab/tests/stock_image_strings_test.py IMAGE.EFI...    built images, by their names
    python lab/tests/stock_image_strings_test.py --matrix [--inputs DIR]

The configuration of an image is read from its name, `L1STOCKUEFI-<tag>.EFI`
as `firmware\\build.cmd l1-stock-uefi` writes it (preset, `-NAME-on` /
`-NAME-off`, fixture, fault word, `-tsc-probe[-negative]`,
`-fexit-events[-negative|-lost]`, `-breakpoints[-negative]` or
`-reset-fixture[-kbc|-port92|-shutdown|-poweroff]`, `-apstart-observe`,
`-smp0`, `-smp1` or `-smp2`, `-wire-off`, `-forced-exit[-off]`, `-disk-cache`),
so the check also holds the name to the contents. For each image:

- a string of a component that is off must not be in the image (FAMILIES,
  MARKERS): a switched-off component leaves no string behind;
- every family of a component that is on, and every line that is never
  switched (stop lines, `HV:NVME:LOST`, `HV:NVME:SLOW`, `HV:NVME:ERROR`,
  `HV:NVME:FLUSHERROR`, `HV:NVME:FORMAT`, `HV:WIRE`,
  `HV:STOCK:RUN`, `HV:CFG`), must be there. These five disk lines are exact
  entries, and so is `HV:NVME:FLUSH` of component `counters`; every other
  `HV:NVME:` string belongs to component `disk`;
- the `HV:FAULT:TSC:` line belongs to the build word `clock-fault` alone and
  the `HV:FAULT:LAG:` line to `clock-fault-cross`: each must be in an image
  with that word in its name, whatever its components, and in no other image.
  `disk-lost` and `dxe-core-changed` have no string of their own;
- the `HV:FEXIT:` lines and the stop names of the forced exit belong to the
  images that have it, by default or by word (FAMILIES, FORCED); of the lines, those of a sound
  run also need `boot` or `counters`. Two of the names may also be
  in an image with bring-up, whose own code uses them (FORCED_OR_SMP,
  with HV_STOCK_SMP = 2 also FORCED_OR_SMP2);
- the `HV:TSCP:` families belong to the build words `tsc-probe` and
  `tsc-probe-negative`, `HV:TSCP:SMP:` to those words with bring-up;
- the `HV:APSTART:` family belongs to the build word `apstart-observe` alone;
- the `HV:FEVT:` lines belong to the build words `fexit-events`,
  `fexit-events-negative` and `fexit-events-lost`;
- an image built with `-wire` (`-wire-off` in its name) holds no `HV:WIRE:`
  line, no `HV:XPROF:NOTE`, no `HV:FEXIT:HOLD` and none of the wire's three 64-bit words (WIRE_WORDS);
  every other image holds them all;
- every `HV:` string must be registered in FAMILIES. A new serial line is added
  there with its component, or it fails here.

It prints the expected `HV:CFG` line, not a boot observation. Its FIX field is
the fixture guest's mode (1 to 3 event fixtures, 4 and 5 the multiprocessor
fixture), 10h for a clock-fault image and 11h for a clock-fault-cross image,
20h for a disk-lost image, 31h or 32h
for a TSC probe or its negative, 41h to 43h for a nokick, editlive or noflush
image of that fixture, 51h to 53h for the forced-exit guest (fexit-events,
-negative, -lost), 61h for the stress guest and 62h to 67h for its six fault
images, 70h for the observation of the processor start, 71h to 74h for an
apstart-high, apstart-pages, apstart-io or apstart-real image, 75h for
smp-fixture-storm, 80h for a dxe-core-changed image, 91h and 94h for a
wrongfault image of the event and of the multiprocessor fixture, A1h or A2h for
the breakpoint guest or its negative, B1h to B5h for the reset fixture, 0
otherwise. The MASK field of an image with the forced exit has bit 8 set, and
DEF where that is the default. The MASK field of an image that resets the
machine for its guest has bit 9 set, that of a disk-cache image bit 10, that of
reset-fixture-shutdown bit 11 too, that of a wire-off image bit 12, DEF none of
them; the disk-cache word adds no string.
Strings do not prove the absence of code; that rests on the HV_LOG macros
removing their body in the preprocessor (firmware/hv_config.h,
lab/tests/hv_config_test.c), and for the fault words on `#if HV_FAULT_CLOCK`
and its neighbours around their code.

`--matrix` needs the x64 MSVC build tools and the staged stock inputs (`tools`,
`w01`, `w01_pin.h` under --inputs, default this checkout's `build`). In one
scratch copy of `firmware/` it builds every preset, every preset with one
component flipped, the fixtures, the clock fault, the TSC probe and per-processor bring-up, under the
compiler's /W4 /WX, and checks each image. It exercises refused commands,
a failed rebuild, the configuration header and the event fixture callers
with diagnostics on and off. Nothing is written into the checkout.

Exit status 0 on pass, 1 otherwise.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import unittest
from hashlib import sha256
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Component names in bit order of the HV:CFG mask (hv_config.h) and in the
# order build.cmd appends them to an image name.
COMPONENTS = ('npt', 'event', 'cpu', 'fwcfg', 'disk', 'boot', 'counters', 'profile')
PRESETS = {
    'debug': dict.fromkeys(COMPONENTS, 1),
    'release': dict.fromkeys(COMPONENTS, 0),
    'bench': {**dict.fromkeys(COMPONENTS, 0), 'profile': 1},
}
FIXTURES = {'event-fixture': 1, 'event-fixture-negative': 2, 'event-fixture-sti': 3}
# The multiprocessor fixture: built with HV_STOCK_SMP = 2 only.
SMP_FIXTURES = {'smp-fixture': 4, 'smp-fixture-absent': 5, 'smp-stress': 6, 'apstart-high': 7, 'apstart-pages': 8,
                'apstart-io': 9, 'apstart-real': 10, 'smp-fixture-storm': 11}
# Those whose start pages the board must refuse: the guest of smp-fixture, so only FIX and the name tell them apart.
# The last one is the #DB storm.
APSTART_FIX = {7: 0x71, 8: 0x72, 9: 0x73, 10: 0x74, 11: 0x75}
# Faults of a board with several vCPUs: HV_FAULT_SMP, with these guests only.
SMP_FAULTS = {'nokick': 1, 'editlive': 2, 'noflush': 3, 'dropevent': 4, 'keepvector': 5, 'nearflush': 6}
SMP_FAULT_GUESTS = {**dict.fromkeys(SMP_FAULTS, ('smp-fixture', 'smp-stress')),
                    **dict.fromkeys(('dropevent', 'keepvector', 'nearflush'), ('smp-stress',))}
# The fault of refused registers, HV_FAULT_REG: it stands where a fault of SMP_FAULTS stands, but is no value of
# HV_FAULT_SMP and has the event fixture as a second guest. FIX is the guest's own plus REG_FIX.
REG_FAULT, REG_FIX = 'wrongfault', 0x90
SMP_FAULT_GUESTS[REG_FAULT] = ('event-fixture', 'smp-fixture')
STRESS_FIX = 0x61    # FIX of the stress guest; its fault images follow it
# Fault word -> (FIX field of its image (hv_config.h: HV_CFG_FIXTURE), its define, the word in refusals).
FAULTS = {
    'clock-fault': (0x10, 'HV_FAULT_CLOCK', 'clock'),
    'clock-fault-cross': (0x11, 'HV_FAULT_CLOCK', 'clock'),
    'disk-lost': (0x20, 'HV_FAULT_DISK', 'disk'),
    'dxe-core-changed': (0x80, 'HV_FAULT_DXE_CORE', 'DXE core'),
}
CROSS = 'clock-fault-cross'  # the one fault of a board with several vCPUs, HV_FAULT_CLOCK = 2
# Probe word -> (FIX field of its image, the value of HV_TSC_PROBE).
TSC_PROBES = {'tsc-probe': (0x31, 1), 'tsc-probe-negative': (0x32, 2)}
# The forced-exit guest's words take the same place; HV_FEXIT_EVENTS has the value.
FEXIT_GUESTS = {'fexit-events': (0x51, 1), 'fexit-events-negative': (0x52, 2), 'fexit-events-lost': (0x53, 3)}
# And the reset fixture's, the one guest whose images reset the machine; HV_RESET_FIXTURE has the value.
RESET_GUESTS = {'reset-fixture': (0xb1, 1), 'reset-fixture-kbc': (0xb2, 2), 'reset-fixture-port92': (0xb3, 3),
                'reset-fixture-shutdown': (0xb4, 4), 'reset-fixture-poweroff': (0xb5, 5)}
# And the breakpoint guest's; HV_BREAKPOINTS has the value.
BREAKPOINT_GUESTS = {'breakpoints': (0xa1, 1), 'breakpoints-negative': (0xa2, 2)}
PROBES = {**TSC_PROBES, **FEXIT_GUESTS, **RESET_GUESTS, **BREAKPOINT_GUESTS}
# The observation image of the processor start (HV_APSTART_OBSERVE) and its FIX field.
OBSERVE, OBSERVE_FIX = 'apstart-observe', 0x70
ALWAYS = 'always'    # never switched

# HV_WIRE_SENTINEL, _ACCEPTED and _REJECTED (stock_hypercall.h), as the image holds them.
WIRE_WORDS = tuple(value.to_bytes(8, 'little') for value in (0x4856523353454e54, 0x4856523341435054, 0x4856523352454a54))

# (text, owner, condition). A text ending in '*' is a family: every string that
# starts with the part before it. Otherwise the whole string, which belongs to
# that entry even when a family also covers it. Trailing CR LF of a literal is
# not part of the text. condition: None, 'smp', 'smp2' (HV_STOCK_SMP = 2 only),
# 'fixture' (an event fixture), 'probe', 'probe-smp', 'fexit-guest',
# 'forced-exit' (on, by default or by word), 'observe' or a word of FAULTS (that
# build word), 'wire' (without -wire), 'forced-exit-wire' (both), 'guest-reset'
# (HV_GUEST_RESET: every image without a fixture guest, and the reset fixture).
FAMILIES = (
    ('HV:', ALWAYS, None),                    # prefix of every marker line, stock_exit_mark
    ('HV:CFG:V=', ALWAYS, None),
    ('HV:STOCK:RUN', ALWAYS, None),
    ('HV:STOCK:STOP:', ALWAYS, None),
    ('HV:STOCK:FAIL:', ALWAYS, None),
    ('HV:STOCK:RESET:HOW=', ALWAYS, 'guest-reset'),   # the guest's reset or power-off, done on the machine
    ('HV:STOCK:POWEROFF', ALWAYS, 'guest-reset'),
    ('HV:STOCK:FIRMWARE:', ALWAYS, 'guest-reset'),    # before the first runtime service of a reset or power-off
    ('HV:STOCK:BOOTCURRENT=', ALWAYS, 'guest-reset'), # gone when the hand-off does not keep the services
    ('HV:HANDOFF', ALWAYS, None),             # a screen row, not a serial line
    ('HV:NPF:GPA=', ALWAYS, None),
    ('HV:NPF:CLASS=', ALWAYS, None),
    ('HV:NPT:REFUSED:L2M=', ALWAYS, None),
    ('HV:FWIMAGE:REFUSED:GPA=', ALWAYS, None),  # firmware code refused before the DXE core runs
    ('HV:FWIMAGE:VOID:GPA=', ALWAYS, None),     # a firmware image that something else wrote to
    ('HV:IOFAIL=', ALWAYS, None),
    ('HV:REPEXE:P=', ALWAYS, None),
    ('HV:CC:IC=', ALWAYS, None),
    ('HV:XSTATE:P1ECX=', ALWAYS, None),
    ('HV:MEMTYPE:REFUSED:CPU=', ALWAYS, None),  # a page VMRUN uses is not writeback (stock_memory_type.h)
    ('HV:WIRE:RCX=', ALWAYS, 'wire'),
    ('HV:WIRE:LIMIT:ACCEPTED=', ALWAYS, 'wire'),
    ('HV:FAULT:TSC:*', ALWAYS, 'clock-fault'),  # the injected backward TSC values, first four of a run
    ('HV:FAULT:LAG:*', ALWAYS, CROSS),        # the late TSC values of vCPU 1, first four of a run
    ('HV:NVME:LOST:W=', ALWAYS, None),        # a disk command whose completion was not seen
    ('HV:NVME:SLOW:W=', ALWAYS, None),        # a disk command that took 1 s or longer
    ('HV:NVME:ERROR:W=', ALWAYS, None),       # a read or write that the drive failed
    ('HV:NVME:FLUSHERROR:ST=', ALWAYS, None), # a flush that the drive failed
    ('HV:NVME:FORMAT:NSZE=', ALWAYS, None),   # a drive the board refuses, before the stop
    ('HV:TSCP:CPU0:*', ALWAYS, 'probe'),      # the TSC probe's lines (stock_tsc_probe.h)
    ('HV:TSCP:NOEXIT:*', ALWAYS, 'probe'),
    ('HV:TSCP:OFFSET:*', ALWAYS, 'probe'),
    ('HV:TSCP:TIMER:*', ALWAYS, 'probe'),
    ('HV:TSCP:DONE:*', ALWAYS, 'probe'),
    ('HV:TSCP:TRAP:*', ALWAYS, 'probe'),
    ('HV:TSCP:SMP:*', ALWAYS, 'probe-smp'),
    ('HV:FEXIT:SETUP:*', 'boot', 'forced-exit'),    # the forced exit's lines (stock_uefi.h)
    ('HV:FEXIT:ON:X2=', 'boot', 'forced-exit'),
    ('HV:FEXIT:N=', 'counters', 'forced-exit'),
    ('HV:FEXIT:SAMERIP=', 'counters', 'forced-exit'),
    ('HV:FEXIT:TOTAL:EXITS=', 'counters', 'forced-exit'),
    ('HV:FEXIT:HOLD:TSC=', 'counters', 'forced-exit-wire'),  # printed at the end of a wire session only
    ('HV:FEXIT:SAMERIP:NOW=', ALWAYS, 'forced-exit'),   # these five say that something is wrong
    ('HV:FEXIT:LOST:NOW=', ALWAYS, 'forced-exit'),
    ('HV:FEXIT:TEST:PASSES=', ALWAYS, 'forced-exit'),
    ('HV:FEXIT:STRAY:VECTOR=', ALWAYS, 'forced-exit'),
    ('HV:FEXIT:GATE:VECTOR=', ALWAYS, 'forced-exit'),
    ('HV:FEVT:*', ALWAYS, 'fexit-guest'),     # the forced-exit guest's lines (fexit_fixture.h)
    ('HV:SHADOW:*', 'npt', None),
    ('HV:PEIBA=', 'npt', None),
    ('HV:MW:LV=', 'npt', None),
    ('HV:NPT:RETRY:CLASS=', 'npt', None),
    ('HV:NPT:AGAIN:*', 'npt', 'smp2'),        # a nested fault that came again on a board with several vCPUs
    ('HV:NPT:LOOP:P=', ALWAYS, 'smp2'),       # an execute page that came back 1000 times to one vCPU; no stop
    ('HV:NPT:INTSHADOW:*', 'npt', None),
    ('HV:DBG1=', 'npt', None),
    ('HV:DA:*', 'npt', None),
    ('HV:LAZYFAIL:GPA=', 'npt', None),
    ('HV:EVT:GATE:F=', 'event', None),
    ('HV:EVT:ID:EX=', 'event', None),
    ('HV:EVT:INT1:', 'event', None),
    ('HV:EVT:TPR:TAKEN:V=', 'event', None),
    ('HV:EVT:FIXTURE:MODE=', 'event', 'fixture'),
    ('HV:APICW=', 'event', None),
    ('HV:HLT:RIP=', 'event', None),
    ('HV:EXC=', 'event', None),
    ('HV:MSR:SAME:MSR=', 'cpu', None),
    ('HV:CPU:VECTOR5=', 'cpu', None),
    ('HV:MSR:NEW:*', 'cpu', None),            # each MSR and direction refused for the first time
    ('HV:EX:', 'cpu', None),
    ('HV:FWCFG:ITEM=', 'fwcfg', None),
    ('HV:RAMFBDIR:O=', 'fwcfg', None),
    ('HV:RAMFB:*', 'fwcfg', None),
    ('HV:PIO:', 'fwcfg', None),
    ('HV:DISK:*', 'disk', None),
    ('HV:PCI:NOHANDLES', 'disk', None),
    ('HV:NVME:FLUSH:N=', 'counters', None),   # flushes of the drive so far and the longest one
    ('HV:NVME:*', 'disk', None),
    ('HV:RTC:NODATE:WHY=', ALWAYS, None),     # the machine's clock chip gave no date
    ('HV:RTC:DATE=', 'boot', None),
    ('HV:CPUID:HOST', 'boot', None),          # the machine's CPUID and the one the guest is shown
    ('HV:NPT:PLAN:L2M=', 'boot', None),
    ('HV:MEMTYPE:WB:PAT=', 'boot', None),
    ('HV:DXECORE:BASE=', 'boot', None),
    ('HV:SMP:*', 'boot', 'smp'),
    ('HV:SMP:LEFTOUT:VCPUS=', ALWAYS, 'smp2'),          # a processor of the machine runs no vCPU; no stop
    ('HV:SMP:STOP:LOCK HOLDER:CPU=', ALWAYS, 'smp2'),   # the stop lines of a board with several vCPUs
    ('HV:SMP:STOP:CPU=0:NO ANSWER:MARK=', ALWAYS, 'smp2'),
    ('HV:SMP:STOP:SILENT=', ALWAYS, 'smp2'),
    ('HV:SMP:STOP:NO ANSWER:CPU=', ALWAYS, 'smp2'),
    ('HV:SMP:STOP:NPT EDIT:BY=', ALWAYS, 'smp2'),
    ('HV:SMP:STOP:STALE EPOCH:VCPU=', ALWAYS, 'smp2'),
    ('HV:SMP:STOP:AP START:VCPU=', ALWAYS, 'smp2'),
    ('HV:APSTART:*', ALWAYS, 'observe'),      # the steps of a processor start (stock_apstart.h)
    ('HV:XPROF:BEGIN:V=', 'profile', None),
    ('HV:XPROF:K=', 'profile', None),
    ('HV:XPROF:FAST:N=', 'profile', None),
    ('HV:XPROF:OVF:N=', 'profile', None),
    ('HV:XPROF:NOTE:M=', 'profile', 'wire'),
    ('HV:XPROF:VCPU:ID=', 'profile', None),
    ('HV:XPROF:NOBOARD', 'profile', None),
    ('HV:XPROF:END:ROWS=', 'profile', None),
)
# C strings printed after a separate prefix, stop reasons and screen rows.
MARKERS = {
    ALWAYS: ('UNH', 'UNH:COMPLETE', 'UNH:UNLISTED', 'UNH:UNOWNED',
             'UNH:UNREQUESTED', 'MSR WRITE REFUSED', 'NESTED PAGE FAULT',
             'DXE CORE CONTENT', 'FIRMWARE FETCH BEFORE DXE CORE',
             'VIRTUAL INTERRUPT NOT REQUESTED', 'VIRTUAL INTERRUPT DELIVERED WITH V_IRQ SET'),
    'cpu': ('MSR:UNLISTED', 'MSR:DENIED', 'CR8:GP', 'CR4:GP', 'RDPMC:GP', 'XSETBV:UD', 'SVM:UD', 'VMMCALL:UD', 'RDTSCP:UD',
            'RSM:UD', 'RDPRU:UD', 'MONITOR:UD', 'MWAIT:UD', 'TLB:UD', 'CPUID:ZERO'),
    'counters': ('IO EXITS ', 'NPF EXITS ', 'CPU RETIRED '),
    'event': ('REEXEC', 'RETIRED', 'AMBIGUOUS', 'NEITHER', 'UNREAD'),
}
# Stop names of the forced exit (stock_forced_exit.h): C strings of an image
# that has it and, except for the names below, of no other.
FORCED = ('HOST APIC DISABLED', 'HOST APIC UNMAPPED', 'HOST TIMER LVT', 'HOST INIT REDIRECT', 'HOST TIMER RATE',
          'HOST TIMER', 'INTR NOT TAKEN', 'HOST VECTOR', 'PHYSICAL NMI', 'PHYSICAL INIT')
# Per-processor bring-up refuses under the same two names (stock_smp.h: stock_smp_start).
FORCED_OR_SMP = ('HOST APIC DISABLED', 'HOST APIC UNMAPPED')
# The run loop of several vCPUs stops under this one (stock_kick.h: stock_kick_stop_name).
FORCED_OR_SMP2 = ('PHYSICAL NMI',)
# Guest assembly strings in the fixture object are not NUL-terminated. The first
# one has its line end: without it, it is also the start of the line with RAN.
GUEST = ('EVENT:FIXTURE:PASS\r\n', 'EVENT:FIXTURE:FAIL:TRAP:', 'EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE',
         'EVENT:FIXTURE:REG:OK:CASE=', 'EVENT:FIXTURE:REG:RAN:CASE=', 'EVENT:FIXTURE:REG:FAIL:CASE=', 'EVENT:FIXTURE:PASS:RAN=',
         'EVENT:FIXTURE:DR:GP:CASE=', 'EVENT:FIXTURE:PASS:GP=',
         'EVENT:FIXTURE:TPR:RAISE:OK:', 'EVENT:FIXTURE:TPR:MASKED:OK:', 'EVENT:FIXTURE:TPR:AFTER:OK:',
         'EVENT:FIXTURE:STI:PASS', 'EVENT:FIXTURE:STI:FAIL:TRAP:')
# The same for smp_guest.asm: in both variants, and in the absent one alone.
SMP_GUEST = ('SMP:FIXTURE:PASS', 'SMP:FIXTURE:REALGP:PASS:SP=', 'SMP:FIXTURE:SPIN:PASS', 'SMP:FIXTURE:APSTART:PASS',
             'SMP:FIXTURE:FAIL:TRAP:')
SMP_GUEST_ABSENT = ('SMP:FIXTURE:ABSENT:SENT:ID=',)
SMP_GUEST_STORM = ('SMP:FIXTURE:STORM:CODE:PASS:RAN=', 'SMP:FIXTURE:STORM:STACK:PASS:RAN=')
# Two parts that need the forced exit: with `+forced-exit` only, and not in the absent or the storm variant
# (SMP_FIXTURE_FEXIT).
SMP_GUEST_FEXIT = ('SMP:FIXTURE:COMPUTE:PASS', 'SMP:FIXTURE:RTC:PASS')
# And for smp_stress_guest.asm.
STRESS_GUEST = ('SMP:STRESS:PASS', 'SMP:STRESS:MESSAGES:PASS:SENT=', 'SMP:STRESS:TOUCH:PASS:CHECKS=',
                'SMP:STRESS:RACE:PASS:ROUNDS=', 'SMP:STRESS:EVENTS:PASS', 'SMP:STRESS:EVENTS:SHOWS-NOTHING',
                'SMP:STRESS:EVENTS:NOT-COUNTED', 'SMP:STRESS:INIT:PASS:STARTS=', 'SMP:STRESS:NO-VERDICT')


# And for reset_guest.asm.
RESET_GUEST = ('RESET:FIXTURE:WAY=', 'RESET:FIXTURE:FAIL:STILL RUNNING', 'RESET:FIXTURE:FAIL:TRAP')


def guest_markers(config):
    """The guest strings of the configuration's fixture, and those it must not hold."""
    fixture = config.fixture
    wanted = (GUEST if fixture in FIXTURES.values() else
              STRESS_GUEST if fixture == SMP_FIXTURES['smp-stress'] else
              SMP_GUEST + (SMP_GUEST_ABSENT if fixture == SMP_FIXTURES['smp-fixture-absent'] else
                           SMP_GUEST_STORM if fixture == SMP_FIXTURES['smp-fixture-storm'] else
                           SMP_GUEST_FEXIT if config.forced else ())
              if fixture in SMP_FIXTURES.values() else ())
    every = GUEST + SMP_GUEST + SMP_GUEST_ABSENT + SMP_GUEST_STORM + SMP_GUEST_FEXIT + STRESS_GUEST
    return wanted, tuple(m for m in every if m not in wanted)


def smp_default(fixture, fault, probe, observe):
    """HV_STOCK_SMP where no word names it: one vCPU per processor for the board at the reset vector and for what needs
    several, one vCPU for an event fixture, a probe and a fault of the one-processor board."""
    if fixture in SMP_FIXTURES.values() or observe or fault == CROSS:
        return 2
    return 0 if fixture or fault or probe else 2


def smp_unnamed(fixture, fault, probe, observe):
    """The value of HV_STOCK_SMP that an image name leaves out."""
    return 0 if fixture or fault or probe or observe else 2


class Config:
    """One build configuration: preset base, component switches, fixture mode, bring-up (HV_STOCK_SMP), fault word
    of the board at the reset vector or of the table protocol, probe word, forced exit, observation word, reported
    cache, diagnostic wire."""

    def __init__(self, base, switches, fixture=0, smp=0, fault='', smp_fault='', probe='', forced=None, observe='', cache=0,
                 wire=1):
        self.base, self.switches, self.fixture, self.smp, self.fault = base, dict(switches), fixture, smp, fault
        self.smp_fault, self.probe, self.observe, self.cache, self.wire = smp_fault, probe, observe, cache, wire
        self.forced = self.forced_default if forced is None else forced

    @property
    def forced_default(self):
        """The forced exit is on for the board at the reset vector (hv_config.h: HV_FORCED_EXIT_DEFAULT)."""
        return int(not (self.fixture or self.probe or self.observe))

    @property
    def debug(self):
        return int(self.base == 'debug')

    @property
    def reset(self):
        """HV_GUEST_RESET: 0 in an image with a fixture guest other than the reset fixture."""
        return int(not self.fixture and (not self.probe or self.probe in RESET_GUESTS))

    @property
    def fault_reset(self):
        """HV_TRIPLE_FAULT_RESET: 1 in the image whose guest asks by a triple fault, and in no other."""
        return int(self.probe == 'reset-fixture-shutdown')

    def mask(self, switches=None):
        switches = self.switches if switches is None else switches
        return sum(1 << bit for bit, name in enumerate(COMPONENTS) if switches[name])

    def name(self):
        """The image name build.cmd gives this configuration."""
        tag = self.base
        for name in COMPONENTS:
            if self.switches[name] != PRESETS[self.base][name]:
                tag += f'-{name}-{"on" if self.switches[name] else "off"}'
        for word, mode in {**FIXTURES, **SMP_FIXTURES}.items():
            if mode == self.fixture:
                tag += '-' + word
        for word in (self.fault, self.smp_fault, self.probe, self.observe):
            if word:
                tag += '-' + word
        forced = '' if self.forced == self.forced_default else '-forced-exit' if self.forced else '-forced-exit-off'
        smp = '' if self.smp == smp_unnamed(self.fixture, self.fault, self.probe, self.observe) else f'-smp{self.smp}'
        return (f'L1STOCKUEFI-{tag}{smp}{"" if self.wire else "-wire-off"}{forced}'
                f'{"-disk-cache" if self.cache else ""}.EFI')

    def cfg_line(self):
        """The `HV:CFG` line the image prints (l1_handoff.c: stock_config_line)."""
        default = PRESETS['debug' if self.debug else 'release']
        fix = (FAULTS[self.fault][0] if self.fault else
               REG_FIX + self.fixture if self.smp_fault == REG_FAULT else
               STRESS_FIX + SMP_FAULTS.get(self.smp_fault, 0) if self.fixture == SMP_FIXTURES['smp-stress'] else
               0x40 + SMP_FAULTS[self.smp_fault] if self.smp_fault else
               PROBES[self.probe][0] if self.probe else OBSERVE_FIX if self.observe else
               APSTART_FIX.get(self.fixture, self.fixture))
        fields = (('V', 1), ('DEBUG', self.debug),
                  ('MASK', self.mask() | self.forced << 8 | self.reset << 9 | self.cache << 10 | self.fault_reset << 11 |
                           (not self.wire) << 12),
                  ('DEF', self.mask(default) | self.forced_default << 8),
                  ('OPT', 1 if self.debug else 2), ('FIX', fix), ('SMP', self.smp))
        return 'HV:CFG' + ''.join(f':{key}={value:016X}' for key, value in fields)


def config_of_words(words):
    """The configuration `build.cmd l1-stock-uefi <words>` builds; ValueError if it refuses them."""
    preset, *rest = words
    if preset not in PRESETS:
        raise ValueError(f'preset: {preset}')
    asked, fixture, fault, smp_fault, probe, observe = {}, 0, '', '', '', ''
    for word in rest:
        if word == 'profile-off':
            word = '-profile'
        if word in FIXTURES or word in SMP_FIXTURES:
            if fixture:
                raise ValueError('a second fixture')
            fixture = {**FIXTURES, **SMP_FIXTURES}[word]
        elif word in FAULTS:
            if fault:
                raise ValueError(f'a second fault word, {word}')
            fault = word
        elif word in SMP_FAULT_GUESTS:
            if smp_fault:
                raise ValueError(f'a second fault word, {word}')
            smp_fault = word
        elif word in PROBES:
            if probe:
                raise ValueError(f'a second probe word, {word}')
            probe = word
        elif word == OBSERVE:
            if observe:
                raise ValueError('a second observation word')
            observe = word
        elif word == '+smp2' or word[:1] in '+-' and word[1:] in COMPONENTS + ('smp', 'wire', 'forced-exit', 'disk-cache'):
            name, value = ('smp', 2) if word == '+smp2' else (word[1:], int(word[0] == '+'))
            if asked.setdefault(name, value) != value:
                raise ValueError(f'contradictory: {name}')
        else:
            raise ValueError(f'word: {word}')
    smp = asked.pop('smp', smp_default(fixture, fault, probe, observe))
    forced, wire = asked.pop('forced-exit', None), asked.pop('wire', 1)
    cache = asked.pop('disk-cache', 0)
    switches = {**PRESETS[preset], **asked}
    return validated(Config(base_of(preset, switches), switches, fixture, smp, fault, smp_fault, probe, forced, observe,
                            cache, wire))


def validated(config):
    """`config`; ValueError if build.cmd refuses the combination of its words."""
    if config.fixture in SMP_FIXTURES.values() and config.smp != 2:
        raise ValueError('a multiprocessor fixture without HV_STOCK_SMP = 2')
    if config.fixture in FIXTURES.values() and config.smp:
        raise ValueError('a fixture with smp')
    if config.fault and (config.fixture or config.smp != (2 if config.fault == CROSS else 0)):
        raise ValueError(f'the {FAULTS[config.fault][2]} fault with a fixture or another HV_STOCK_SMP')
    guests = SMP_FAULT_GUESTS.get(config.smp_fault, ())
    if config.smp_fault and config.fixture not in [{**FIXTURES, **SMP_FIXTURES}[guest] for guest in guests]:
        raise ValueError(f'the {config.smp_fault} fault without the {" or ".join(guests)} guest')
    if config.probe and (config.fixture or config.fault or config.smp == 2):
        raise ValueError('a probe word with a fixture, a fault or HV_STOCK_SMP = 2')
    if config.observe and (not config.debug or config.smp != 2 or config.fixture or config.fault or
                           config.smp_fault or config.probe):
        raise ValueError('the observation image without debug or HV_STOCK_SMP = 2, or with another guest or fault')
    if config.probe and config.probe not in TSC_PROBES and config.smp:
        raise ValueError('the forced-exit guest, the breakpoint guest or the reset fixture with smp')
    if config.forced and config.observe:
        raise ValueError('the observation image with the forced exit')
    if not config.wire and config.fixture == SMP_FIXTURES['smp-stress']:
        raise ValueError('the stress guest without the diagnostic wire')
    return config


def base_of(preset, switches):
    """The base name of a configuration: release with the exit profile on is bench."""
    return 'debug' if preset == 'debug' else 'bench' if switches['profile'] else 'release'


NAME = re.compile(r'L1STOCKUEFI-(debug|release|bench)((?:-(?:%s)-(?:on|off))*)(?:-(%s))?(?:-(%s))?(?:-(%s))?'
                  r'(?:-(apstart-observe))?(?:-smp([012]))?(-wire-off)?(-forced-exit(?:-off)?)?(-disk-cache)?\.EFI\Z'
                  % ('|'.join(COMPONENTS), '|'.join(sorted((*FIXTURES, *SMP_FIXTURES), key=len, reverse=True)),
                     '|'.join((*FAULTS, *SMP_FAULT_GUESTS)), '|'.join(sorted(PROBES, key=len, reverse=True))), re.I)


def config_of_name(file_name):
    """The configuration an image name states; ValueError unless it is the canonical name."""
    match = NAME.match(file_name)
    if not match:
        raise ValueError(f'not a stock image name: {file_name}')
    base, deviations, fixture, fault, probe, observe, smp, no_wire, forced, cache = match.groups()
    switches = dict(PRESETS[base.lower()])
    for name, state in re.findall(r'-(\w+)-(on|off)', deviations.lower()):
        switches[name] = int(state == 'on')
    fault = (fault or '').lower()
    config = validated(Config(base_of(base.lower(), switches), switches,
                              {**FIXTURES, **SMP_FIXTURES}[fixture.lower()] if fixture else 0,
                              int(smp) if smp else smp_unnamed(fixture, fault, probe, observe),
                              fault if fault in FAULTS else '', fault if fault in SMP_FAULT_GUESTS else '',
                              (probe or '').lower(), int(not forced.lower().endswith('-off')) if forced else None,
                              (observe or '').lower(), int(bool(cache)), int(not no_wire)))
    if config.name().lower() != file_name.lower():
        raise ValueError(f'{file_name} is not the name of its configuration ({config.name()})')
    return config


def hv_strings(image):
    """Every string of `image` that starts with `HV:`, without its trailing CR LF."""
    return sorted({m.group().decode('latin-1').rstrip('\r\n') for m in re.finditer(rb'HV:[^\x00]*', image)})


def owners(text):
    """The FAMILIES entries a string belongs to: its exact entry, else every family that covers it."""
    return ([entry for entry in FAMILIES if entry[0] == text] or
            [entry for entry in FAMILIES if entry[0].endswith('*') and text.startswith(entry[0][:-1])])


def allowed(config, owner, condition):
    """Whether a family may, and therefore must, be in an image of `config`."""
    if (condition == 'smp' and not config.smp or condition == 'smp2' and config.smp != 2 or
            condition == 'fixture' and config.fixture not in FIXTURES.values() or
            condition == 'observe' and not config.observe or
            condition == 'probe' and config.probe not in TSC_PROBES or
            condition == 'probe-smp' and not (config.probe in TSC_PROBES and config.smp) or
            condition == 'fexit-guest' and config.probe not in FEXIT_GUESTS or
            condition == 'forced-exit' and not config.forced or
            condition == 'wire' and not config.wire or
            condition == 'forced-exit-wire' and not (config.forced and config.wire) or
            condition == 'guest-reset' and not config.reset or
            condition in FAULTS and config.fault != condition):
        return False
    return owner == ALWAYS or bool(config.switches[owner])


def check(image, config):
    """Return the list of violations of `image` (bytes) against `config`; empty when it conforms."""
    errors = []
    found = hv_strings(image)
    seen = set()
    for text in found:
        entries = owners(text)
        if len(entries) != 1:
            errors.append(f'{"unregistered" if not entries else "ambiguous"} string {text!r}')
            continue
        seen.add(entries[0])
        if not allowed(config, *entries[0][1:]):
            errors.append(f'{text!r} is in the image but {entries[0][1]} is off or its build option is not set')
    for entry in FAMILIES:
        if allowed(config, *entry[1:]) and entry not in seen:
            errors.append(f'{entry[0]!r} ({entry[1]}) is missing')
    for owner, markers in MARKERS.items():
        for marker in markers:
            present = b'\0' + marker.encode() + b'\0' in image
            if present != allowed(config, owner, None):
                errors.append(f'{marker!r} ({owner}) is {"unexpected" if present else "missing"}')
    for marker in FORCED:
        present = b'\0' + marker.encode() + b'\0' in image
        shared = config.smp and marker in FORCED_OR_SMP or config.smp == 2 and marker in FORCED_OR_SMP2
        if present != bool(config.forced) and not (present and shared):
            errors.append(f'{marker!r} (forced exit) is {"unexpected" if present else "missing"}')
    for word in WIRE_WORDS:
        if (word in image) != bool(config.wire):
            errors.append(f'{word[::-1]!r} (diagnostic wire) is {"missing" if config.wire else "unexpected"}')
    wanted, unwanted = guest_markers(config)
    errors += [f'{m!r} (fixture guest) is missing' for m in wanted if m.encode() not in image]
    errors += [f'{m!r} (fixture guest) is unexpected' for m in unwanted if m.encode() in image]
    errors += [f'{m!r} (reset fixture) is in the wrong image or missing' for m in RESET_GUEST
               if (m.encode() in image) != (config.probe in RESET_GUESTS)]
    return errors


def check_file(path, image=None):
    """Check one built image by its name; print the verdict. True when it conforms."""
    try:
        config = config_of_name(path.name)
    except ValueError as error:
        print(f'FAIL {path.name}: {error}')
        return False
    errors = check(path.read_bytes() if image is None else image, config)
    print(f'{"FAIL" if errors else "ok"} {path.name} {config.cfg_line()}')
    for error in errors:
        print(f'     {error}')
    return not errors


MATRIX = (*([base] for base in PRESETS),
          *([base, ('-' if value else '+') + name] for base, switches in PRESETS.items()
            for name, value in switches.items()),
          *([base, fixture] for base in PRESETS for fixture in FIXTURES),
          *([base, fault] for base in PRESETS for fault in FAULTS), ['release', '+cpu', 'clock-fault'],
          ['release', '+disk', 'disk-lost'],
          ['debug', 'profile-off', 'event-fixture'], ['release', '+event', '+cpu', '+npt', 'event-fixture'],
          ['debug', '+smp'], ['release', '+smp'], ['release', '+boot', '+smp'],
          *([base, '-smp'] for base in PRESETS), ['release', '+boot', '-smp'], ['release', '+counters', '-smp'],
          *([base, '-smp', '-forced-exit'] for base in PRESETS),
          *([base, probe] for base in PRESETS for probe in (*TSC_PROBES, *FEXIT_GUESTS, *BREAKPOINT_GUESTS)),
          ['debug', 'reset-fixture'], *(['release', guest] for guest in RESET_GUESTS),
          *(['debug', probe, '+smp'] for probe in TSC_PROBES), ['release', '+smp', 'tsc-probe'],
          *([base, '-forced-exit'] for base in PRESETS), ['release', '+counters', '-forced-exit'],
          ['release', '+boot', '-forced-exit'], ['release', 'event-fixture', '+forced-exit'],
          *(['release', probe, '+forced-exit'] for probe in (*TSC_PROBES, *FEXIT_GUESTS, *BREAKPOINT_GUESTS)),
          ['release', 'reset-fixture', '+forced-exit'], ['release', '+smp', '-forced-exit'],
          # Without the wire no line of the forced exit comes during the run: +counters is the build that shows it.
          *([base, '-wire'] for base in PRESETS), ['release', '-wire', '-forced-exit'], ['release', '+counters', '-wire'],
          ['release', '-wire', '-smp'], ['debug', '-wire', '-smp'], ['debug', '-wire', '-smp', '-forced-exit'],
          ['release', '-wire', 'event-fixture'],
          *([base, fixture] for base in PRESETS for fixture in SMP_FIXTURES),
          *(['release', 'smp-stress', fault] for fault in SMP_FAULTS),
          *([base, guest, REG_FAULT] for base in ('debug', 'release') for guest in SMP_FAULT_GUESTS[REG_FAULT]),
          ['debug', OBSERVE], ['debug', '-npt', '-boot', OBSERVE],
          *(['debug', fixture, '+forced-exit'] for fixture in SMP_FIXTURES),
          *(['release', 'smp-stress', fault, '+forced-exit'] for fault in SMP_FAULTS),
          *([base, '+disk-cache'] for base in PRESETS), ['release', '+disk', '+counters', '+disk-cache'],
          ['release', '+disk', '+counters', '-smp', '+disk-cache'])
# Command suffix, environment HV_STOCK_SMP, expected reason.
REFUSED = (
    ('', '', 'requires debug, release or bench'),
    ('fast', '', 'requires debug, release or bench'),
    ('debug +unknown', '', 'Unexpected stock firmware build argument'),
    ('bench +boot -boot', '', 'Contradictory stock firmware build arguments for boot'),
    ('debug profile-off +profile', '', 'Contradictory stock firmware build arguments for profile'),
    ('release event-fixture event-fixture-sti', '', 'a second fixture'),
    ('debug event-fixture +smp', '', 'not built with per-processor bring-up'),
    ('release event-fixture', '1', 'not built with per-processor bring-up'),
    ('bench clock-fault clock-fault', '', 'a second fault word, clock-fault'),
    ('release disk-lost disk-lost', '', 'a second fault word, disk-lost'),
    ('release disk-lost clock-fault', '', 'a second fault word, clock-fault'),
    ('release clock-fault disk-lost', '', 'a second fault word, disk-lost'),
    ('release disk-lost event-fixture', '', 'The disk fault is not built with a fixture guest'),
    ('debug event-fixture-negative disk-lost', '', 'The disk fault is not built with a fixture guest'),
    ('release +smp disk-lost', '', 'The disk fault is not built with per-processor bring-up'),
    ('release disk-lost', '1', 'The disk fault is not built with per-processor bring-up'),
    ('release dxe-core-changed disk-lost', '', 'a second fault word, disk-lost'),
    ('release clock-fault dxe-core-changed', '', 'a second fault word, dxe-core-changed'),
    ('release dxe-core-changed event-fixture', '', 'The DXE core fault is not built with a fixture guest'),
    ('debug +smp dxe-core-changed', '', 'The DXE core fault is not built with per-processor bring-up'),
    ('release tsc-probe dxe-core-changed', '', 'The TSC probe is not built with a fault word'),
    ('bench clock-fault event-fixture', '', 'The clock fault is not built with a fixture guest'),
    ('release event-fixture-sti clock-fault', '', 'The clock fault is not built with a fixture guest'),
    ('bench +smp clock-fault', '', 'The clock fault is not built with per-processor bring-up'),
    ('release clock-fault', '1', 'The clock fault is not built with per-processor bring-up'),
    ('release +smp2 clock-fault', '', 'The clock fault is not built with per-processor bring-up'),
    ('release clock-fault-cross -smp', '', 'The clock-fault-cross image is built with HV_STOCK_SMP = 2 only'),
    ('bench +smp clock-fault-cross', '', 'The clock-fault-cross image is built with HV_STOCK_SMP = 2 only'),
    ('release clock-fault-cross', '0', 'The clock-fault-cross image is built with HV_STOCK_SMP = 2 only'),
    ('release clock-fault-cross clock-fault', '', 'a second fault word, clock-fault'),
    ('debug clock-fault-cross smp-fixture', '', 'The clock fault is not built with a fixture guest'),
    ('release +smp2', '0', 'Contradictory stock firmware build arguments for smp'),
    ('debug smp-fixture', '0', 'The smp-fixture guest is built with HV_STOCK_SMP = 2 only'),
    ('release -smp', '1', 'Contradictory stock firmware build arguments for smp'),
    ('debug', '3', 'HV_STOCK_SMP must be unset, 0, 1 or 2'),
    ('debug +smp +smp2', '', 'Contradictory stock firmware build arguments for smp'),
    ('release +smp', '2', 'Contradictory stock firmware build arguments for smp'),
    ('debug event-fixture +smp2', '', 'not built with per-processor bring-up'),
    ('release smp-fixture event-fixture', '', 'a second fixture'),
    ('debug smp-fixture +smp', '', 'The smp-fixture guest is built with HV_STOCK_SMP = 2 only'),
    ('release smp-fixture-absent -smp', '', 'The smp-fixture-absent guest is built with HV_STOCK_SMP = 2 only'),
    ('debug smp-fixture', '1', 'The smp-fixture guest is built with HV_STOCK_SMP = 2 only'),
    ('debug nokick', '', 'The nokick fault is built with the smp-fixture or smp-stress guest only'),
    ('debug +smp2 editlive', '', 'The editlive fault is built with the smp-fixture or smp-stress guest only'),
    ('debug smp-fixture-absent noflush', '', 'The noflush fault is built with the smp-fixture or smp-stress guest only'),
    ('release dropevent', '', 'The dropevent fault is built with the smp-stress guest only'),
    ('debug smp-fixture dropevent', '', 'The dropevent fault is built with the smp-stress guest only'),
    ('debug smp-stress dropevent nokick', '', 'a second fault word, nokick'),
    ('release +smp2 keepvector', '', 'The keepvector fault is built with the smp-stress guest only'),
    ('debug keepvector smp-fixture', '', 'The keepvector fault is built with the smp-stress guest only'),
    ('debug nearflush smp-fixture', '', 'The nearflush fault is built with the smp-stress guest only'),
    ('debug smp-fixture nokick editlive', '', 'a second fault word, editlive'),
    ('release wrongfault', '', 'The wrongfault fault is built with the event-fixture or smp-fixture guest only'),
    ('debug +smp2 wrongfault', '', 'The wrongfault fault is built with the event-fixture or smp-fixture guest only'),
    ('debug smp-stress wrongfault', '', 'The wrongfault fault is built with the event-fixture or smp-fixture guest only'),
    ('debug wrongfault event-fixture-negative', '',
     'The wrongfault fault is built with the event-fixture or smp-fixture guest only'),
    ('debug event-fixture nokick', '', 'The nokick fault is built with the smp-fixture or smp-stress guest only'),
    ('debug smp-fixture wrongfault nokick', '', 'a second fault word, nokick'),
    ('debug smp-stress smp-fixture', '', 'a second fixture'),
    ('release smp-stress +smp', '', 'The smp-stress guest is built with HV_STOCK_SMP = 2 only'),
    ('release smp-stress disk-lost', '', 'The disk fault is not built with a fixture guest'),
    ('release smp-stress dxe-core-changed', '', 'The DXE core fault is not built with a fixture guest'),
    ('release smp-stress tsc-probe', '', 'The TSC probe is not built with a fixture guest'),
    ('debug smp-stress apstart-observe', '', 'The apstart-observe image is not built with a fixture guest'),
    ('debug smp-fixture apstart-io', '', 'a second fixture, apstart-io'),
    ('release apstart-high +smp', '', 'The apstart-high guest is built with HV_STOCK_SMP = 2 only'),
    ('debug apstart-pages', '1', 'The apstart-pages guest is built with HV_STOCK_SMP = 2 only'),
    ('debug apstart-real', '1', 'The apstart-real guest is built with HV_STOCK_SMP = 2 only'),
    ('debug apstart-pages nokick', '', 'The nokick fault is built with the smp-fixture or smp-stress guest only'),
    ('debug smp-fixture-storm nokick', '', 'The nokick fault is built with the smp-fixture or smp-stress guest only'),
    ('debug apstart-io apstart-observe', '', 'The apstart-observe image is not built with a fixture guest'),
    ('release apstart-io disk-lost', '', 'The disk fault is not built with a fixture guest'),
    ('release smp-fixture clock-fault', '', 'The clock fault is not built with a fixture guest'),
    ('release +smp2 disk-lost', '', 'The disk fault is not built with per-processor bring-up'),
    ('release smp-fixture dxe-core-changed', '', 'The DXE core fault is not built with a fixture guest'),
    ('release +smp2 dxe-core-changed', '', 'The DXE core fault is not built with per-processor bring-up'),
    ('release tsc-probe tsc-probe-negative', '', 'a second probe word, tsc-probe-negative'),
    ('release tsc-probe event-fixture', '', 'The TSC probe is not built with a fixture guest'),
    ('debug event-fixture-sti tsc-probe-negative', '', 'The TSC probe is not built with a fixture guest'),
    ('bench tsc-probe clock-fault', '', 'The TSC probe is not built with a fault word'),
    ('release disk-lost tsc-probe-negative', '', 'The TSC probe is not built with a fault word'),
    ('release fexit-events tsc-probe', '', 'a second probe word, tsc-probe'),
    ('release fexit-events event-fixture', '', 'The forced-exit guest is not built with a fixture guest'),
    ('bench fexit-events-negative clock-fault', '', 'The forced-exit guest is not built with a fault word'),
    ('release dxe-core-changed fexit-events', '', 'The forced-exit guest is not built with a fault word'),
    ('debug fexit-events +smp', '', 'The forced-exit guest is not built with per-processor bring-up'),
    ('release +forced-exit fexit-events-negative', '1', 'The forced-exit guest is not built with per-processor bring-up'),
    ('debug fexit-events +smp2', '', 'The forced-exit guest is not built with per-processor bring-up'),
    ('release reset-fixture reset-fixture-kbc', '', 'a second probe word, reset-fixture-kbc'),
    ('debug reset-fixture-shutdown +smp2', '', 'The reset fixture is not built with per-processor bring-up'),
    ('release reset-fixture disk-lost', '', 'The reset fixture is not built with a fault word'),
    ('release breakpoints breakpoints-negative', '', 'a second probe word, breakpoints-negative'),
    ('debug breakpoints event-fixture', '', 'The breakpoint guest is not built with a fixture guest'),
    ('release breakpoints-negative disk-lost', '', 'The breakpoint guest is not built with a fault word'),
    ('debug breakpoints +smp2', '', 'The breakpoint guest is not built with per-processor bring-up'),
    ('debug apstart-observe +forced-exit', '', 'The apstart-observe image is not built with the forced exit'),
    ('release tsc-probe +smp2', '', 'The TSC probe is not built with HV_STOCK_SMP = 2'),
    ('debug tsc-probe-negative', '2', 'The TSC probe is not built with HV_STOCK_SMP = 2'),
    ('release apstart-observe', '', 'The apstart-observe image is built with debug only'),
    ('bench apstart-observe', '2', 'The apstart-observe image is built with debug only'),
    ('debug apstart-observe +smp', '', 'The apstart-observe image is built with HV_STOCK_SMP = 2 only'),
    ('debug apstart-observe', '1', 'The apstart-observe image is built with HV_STOCK_SMP = 2 only'),
    ('debug smp-fixture apstart-observe', '', 'The apstart-observe image is not built with a fixture guest'),
    ('debug apstart-observe apstart-observe', '', 'a second observation word, apstart-observe'),
    ('debug apstart-observe tsc-probe', '', 'The TSC probe is not built with HV_STOCK_SMP = 2'),
    ('debug apstart-observe disk-lost', '', 'The disk fault is not built with per-processor bring-up'),
    ('debug apstart-observe clock-fault-cross', '', 'The apstart-observe image is not built with a fault word'),
    ('bench "" +event', '', 'Unexpected empty stock firmware build argument'),
    ('release +forced-exit -forced-exit', '', 'Contradictory stock firmware build arguments for forced-exit'),
    ('release +disk-cache -disk-cache', '', 'Contradictory stock firmware build arguments for disk-cache'),
    ('release -wire +wire', '', 'Contradictory stock firmware build arguments for wire'),
    ('debug smp-stress -wire', '', 'The smp-stress guest needs the diagnostic wire'),
)
# Commands the parser accepts: in an empty tree they reach the first missing input.
ACCEPTED = (
    ('bench', ''), ('debug +smp2', ''), ('release', '2'), ('debug smp-fixture', ''), ('release smp-fixture +smp2', ''),
    ('debug smp-fixture-absent', '2'), ('debug smp-fixture nokick', ''), ('release editlive smp-fixture', ''),
    ('debug smp-fixture noflush', ''), ('release smp-stress', ''), ('debug noflush smp-stress +smp2', ''),
    ('debug dropevent smp-stress', ''), ('release smp-stress keepvector', ''), ('debug smp-stress nearflush', ''),
    ('debug apstart-observe', ''), ('debug +smp2 apstart-observe', '2'),
    ('debug apstart-high', ''), ('release apstart-pages +smp2', ''), ('debug apstart-io', '2'),
    ('debug apstart-real', ''), ('release smp-fixture-storm', ''),
    ('release event-fixture wrongfault', ''), ('debug wrongfault smp-fixture', ''),
    ('release +smp2 -forced-exit', ''), ('debug event-fixture +forced-exit', ''), ('release breakpoints +forced-exit', ''),
    ('release -smp', ''), ('debug', '0'), ('release clock-fault', '0'),
    ('release clock-fault-cross', ''), ('bench clock-fault-cross +smp2', '2'),
    ('bench -forced-exit', ''), ('bench -smp', ''), ('release +smp', ''), ('release', '1'), ('debug', ''),
    ('release tsc-probe', ''), ('release tsc-probe +smp', ''), ('debug event-fixture', ''), ('release disk-lost', ''),
    # the order of the words at the end of a name, and the reset fixture's defaults
    ('release -forced-exit -wire', ''), ('debug +disk-cache -forced-exit -wire -smp', ''), ('release +disk-cache', ''),
    ('release reset-fixture', ''), ('release +forced-exit reset-fixture-poweroff', ''),
)
# lab/host_tests.py builds every entry too: add a documented variant here, not there.
HOST_CASES = (
    ('hv_config', ''),
    ('hv_config', '/DHV_BUILD_DEBUG=0 /DEXPECT_MASK=0 /DEXPECT_DEF=0x100'),
    ('hv_config', '/DHV_BUILD_DEBUG=0 /DHV_WITH_EXIT_PROFILE=1 /DEXPECT_MASK=0x80 /DEXPECT_DEF=0x100'),
    ('hv_config', '/DHV_BUILD_DEBUG=0 /DHV_DBG_NPT=1 /DHV_DBG_BOOT=1 /DEXPECT_MASK=0x21 /DEXPECT_DEF=0x100'),
    ('hv_config', '/DHV_DBG_CPU=0 /DHV_DBG_BOOT=0 /DEXPECT_MASK=0xdb /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_BUILD_DEBUG=0 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x100 /DEXPECT_DEF=0x100'),
    ('hv_config', '/DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_STOCK_SMP=1 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DEXPECT_MASK=0xff /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_FAULT_CLOCK=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0x1ff /DEXPECT_FIX=0x10'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_FAULT_CLOCK=2 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0x1ff /DEXPECT_FIX=0x11'),
    ('hv_config', '/DHV_EVENT_FIXTURE=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=1'),
    ('hv_config', '/DHV_TSC_PROBE=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x31'),
    ('hv_config', '/DHV_FEXIT_EVENTS=1 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x51'),
    ('hv_config', '/DHV_BUILD_DEBUG=0 /DHV_DISK_CACHE=1 /DEXPECT_MASK=0x400 /DEXPECT_DEF=0x100'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_FORCED_EXIT=1 /DHV_DISK_CACHE=1 /DEXPECT_MASK=0x5ff /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_GUEST_RESET=0 /DEXPECT_RESET=0'), ('hv_config', '/DHV_TRIPLE_FAULT_RESET=1 /DEXPECT_FAULT_RESET=1'),
    ('hv_config', '/DHV_RESET_FIXTURE=5 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0xb5'),
    ('hv_config', '/DHV_RESET_FIXTURE=4 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0xb4'),
    ('hv_config', '/DHV_RESET_FIXTURE=1 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0xff /DEXPECT_FIX=0xb1'),
    ('stock_machine_end', ''), ('stock_machine_end', '/DHV_TRIPLE_FAULT_RESET=1'), ('stock_machine_end', '/DHV_STOCK_SMP=2'),
    ('hv_config', '/DHV_FAULT_DISK=1 /DEXPECT_FIX=0x20'),
    ('event_fixture', ''), ('event_fixture', '/DHV_BUILD_DEBUG=0'),
    ('event_fixture', '/DHV_BUILD_DEBUG=0 /DHV_WITH_EXIT_PROFILE=1'),
    ('event_fixture', '/DHV_FAULT_REG=1'), ('event_fixture', '/DHV_BUILD_DEBUG=0 /DHV_FAULT_REG=1'),
    ('stock_lazy_shadow', ''), ('stock_lazy_shadow', '/DHV_DBG_EVENT=0'),
    ('hv_config', '/DHV_WIRE=0 /DEXPECT_MASK=0x10ff /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1100 /DEXPECT_DEF=0x100'),
    ('stock_cpu_exit', ''), ('stock_cpu_exit', '/DHV_DBG_CPU=0'), ('stock_cpu_exit', '/DHV_WIRE=0'),
    ('stock_exit_handlers', ''), ('stock_exit_handlers', '/DHV_BUILD_DEBUG=0'),
    ('stock_exit_handlers', '/DHV_FORCED_EXIT=1'), ('stock_exit_handlers', '/DHV_BUILD_DEBUG=0 /DHV_FORCED_EXIT=1'),
    ('stock_step_trap', ''), ('stock_step_trap', '/DHV_BUILD_DEBUG=0'),
    ('stock_step_trap', '/DHV_FORCED_EXIT=1'), ('stock_step_trap', '/DHV_BUILD_DEBUG=0 /DHV_FORCED_EXIT=1'),
    ('stock_firmware_image', ''), ('stock_firmware_image', '/DHV_BUILD_DEBUG=0'),
    ('stock_firmware_image', '/DHV_FAULT_DXE_CORE=1'),
    ('stock_firmware_image', '/DHV_BUILD_DEBUG=0 /DHV_FAULT_DXE_CORE=1'),
    ('stock_firmware_image', '/DHV_STOCK_SMP=1'), ('stock_firmware_image', '/DHV_STOCK_SMP=2'),
    ('stock_firmware_image', '/DHV_STOCK_SMP=2 /DHV_BUILD_DEBUG=0'),
    ('stock_firmware_image', '/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1'),
    ('stock_exit_profile', '/DHV_FORCED_EXIT=1'),
    ('stock_exit_profile', '/DHV_BUILD_DEBUG=0'),
    ('stock_exit_profile', '/DHV_BUILD_DEBUG=0 /DHV_WITH_EXIT_PROFILE=1'),
    ('stock_exit_profile', '/DHV_WITH_EXIT_PROFILE=0'),
    ('ip_hmac', ''), ('ip_hmac', '/O1 /GS-'),  # as the firmware is built: what stays on the stack depends on it
    ('ip_fixture_delivery', ''), ('ip_fixture_delivery', '/DHV_IP_SCREEN=1'),  # INT1 is the last kind there
    ('ip_fixture_serial_run', ''), ('ip_fixture_serial_run', '/DHV_IP_ORDERS=2'), ('ip_fixture_serial_run', '/DHV_IP_ORDERS=7'),
    ('ip_iommu_take', ''), ('ip_iommu_take', '/DHV_INPLACE=1 /DHV_IP_IOMMU=2'), ('ip_iommu_take', '/DHV_INPLACE=1 /DHV_IP_IOMMU=3'),
    # as in an image with a unit and a network port of its own
    ('ip_iommu_map', ''), ('ip_iommu_map', '/DHV_UNIT_PORT=1'), ('ip_iommu_start', ''), ('ip_iommu_start', '/DHV_UNIT_PORT=1'),
    ('ip_iommu_take', '/DHV_INPLACE=1 /DHV_IP_IOMMU=6 /DHV_UNIT_PORT=1'),
    # the fixture, its three negatives and that of the image for real use
    ('ip_iommu_port', ''), ('ip_iommu_port', '/DHV_IP_IOMMU=6'), ('ip_iommu_port', '/DHV_IP_IOMMU=8'),
    ('ip_iommu_port', '/DHV_IP_IOMMU=9'), ('ip_iommu_port', '/DHV_IP_IOMMU=10'), ('ip_iommu_port', '/DHV_IP_IOMMU=11'),
    ('ip_pci_hide', ''), ('ip_pci_hide', '/DHV_INPLACE=1 /DHV_IP_IOMMU=1'),
    ('stock_clock_fault', ''),
    ('stock_hypercall', ''), ('stock_hypercall', '/DHV_STOCK_SMP=2'),
    ('stock_hypercall', '/DHV_STOCK_SMP=2 /DHV_DBG_BOOT=0'),
    ('stock_tsc_probe', '/DHV_TSC_PROBE=1'), ('stock_tsc_probe', '/DHV_TSC_PROBE=2'),
    ('fexit_fixture', '/DHV_FEXIT_EVENTS=1'), ('fexit_fixture', '/DHV_FEXIT_EVENTS=1 /DHV_FORCED_EXIT=1'),
    ('fexit_fixture', '/DHV_FEXIT_EVENTS=2'), ('fexit_fixture', '/DHV_FEXIT_EVENTS=2 /DHV_FORCED_EXIT=1'),
    ('outer_nvme', ''), ('outer_nvme', '/DHV_FAULT_DISK=1'), ('outer_nvme', '/DHV_DISK_CACHE=1'),
    ('stock_disk_stop', '/DHV_DISK_CACHE=1'), ('stock_disk_stop', '/DHV_BUILD_DEBUG=0 /DHV_DISK_CACHE=1'),
    ('stock_ahci_lost', ''),
    ('stock_disk_stop', ''), ('stock_disk_stop', '/DHV_BUILD_DEBUG=0'),
    ('stock_disk_stop', '/DHV_BUILD_DEBUG=0 /DHV_DBG_DISK=1'),
    ('stock_disk_stop', '/DHV_FAULT_DISK=1'),
    ('stock_disk_stop', '/DHV_BUILD_DEBUG=0 /DHV_FAULT_DISK=1'),
    ('stock_disk_stop', '/DHV_FORCED_EXIT=1'), ('stock_disk_stop', '/DHV_BUILD_DEBUG=0 /DHV_FORCED_EXIT=1'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0x1ff'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=4'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=2 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=5'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=3 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x71'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=6 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x74'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=7 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x75'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_SMP=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x41'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_SMP=3 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x43'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x61'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_SMP=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x62'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_SMP=3 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x64'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_SMP=4 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x65'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_SMP=5 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x66'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_SMP=6 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x67'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x70'),
    ('hv_config', '/DHV_BREAKPOINTS=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0xa1'),
    ('hv_config', '/DHV_BREAKPOINTS=2 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0xa2'),
    ('hv_config', '/DHV_BREAKPOINTS=1 /DHV_FORCED_EXIT=1 /DEXPECT_MASK=0x1ff /DEXPECT_DEF=0xff /DEXPECT_FIX=0xa1'),
    ('hv_config', '/DHV_EVENT_FIXTURE=1 /DHV_FAULT_REG=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x91'),
    ('hv_config', '/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_REG=1 /DEXPECT_MASK=0xff /DEXPECT_DEF=0xff /DEXPECT_FIX=0x94'),
    ('stock_apstart', ''), ('stock_apstart', '/DHV_BUILD_DEBUG=0'), ('stock_apstart', '/DHV_APSTART_OBSERVE=1'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_DELIVERY=1 /DHV_IP_SCREEN=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x89 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_DELIVERY=4 /DHV_IP_SCREEN=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x8c /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_BREAKPOINT=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc3 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_BREAKPOINT=5 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc7 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_ORDERS=1 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc8 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_ORDERS=1 /DHV_TRAP_PARTS=1 /DEXPECT_MASK=0x11000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc8 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_ORDERS=4 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xcb /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_ORDERS=5 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x9c /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_ORDERS=6 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x7b /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_ORDERS=7 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x7c /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_PORT_OPEN=1 /DEXPECT_MASK=0x9000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x81 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x87 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x88 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_PACKETS=5 /DEXPECT_MASK=0x9000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x85 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_PACKETS=6 /DEXPECT_MASK=0x9000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x9d /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_VIEW=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xcc /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_VIEW=2 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xcd /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_VIEW=4 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xcf /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_VIEW=5 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc2 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0c03 /DHV_IP_LINK=1 /DEXPECT_MASK=0x3000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xa3 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=5 /DHV_IP_LINK_SHARED=1 /DEXPECT_MASK=0x7000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xa7 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0c03 /DHV_IP_LINK=11 /DEXPECT_MASK=0x3000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xad /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=1 /DHV_IP_LINK_SHARED=1 /DHV_FAULT_IP=19 /DEXPECT_MASK=0x7000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xae /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=11 /DHV_FAULT_IP=19 /DEXPECT_MASK=0x3000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xaf /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0c03 /DHV_IP_LINK=1 /DHV_IP_LINK_START=2 /DEXPECT_MASK=0x3000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xbe /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DHV_IP_LINK_START=3 /DEXPECT_MASK=0x3000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x86 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DEXPECT_MASK=0x3000 /DEXPECT_DEF=0 /DEXPECT_FIX=0xa3 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_TRACK=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xb9 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_TRACK=4 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xbc /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_TRACK=5 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x9f /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_COPY=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xb6 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_COPY=3 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xb8 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_TRAP=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x99 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_TRAP=3 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x9b /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_TRAP=4 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x9e /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_CALLS=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x76 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_CALLS=3 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x78 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_IOMMU=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x8d /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_IOMMU=3 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x8f /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x97 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=5 /DEXPECT_MASK=0x1000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x98 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_IOMMU=6 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x7e /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_IOMMU=7 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x7f /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_IP_PACKETS=1 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x6c /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=11 /DHV_IP_PACKETS=1 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x6b /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=6 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x6d /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=8 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x68 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=9 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x69 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_WIRE=0 /DHV_IP_IOMMU=10 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DEXPECT_MASK=0xb000 /DEXPECT_DEF=0 /DEXPECT_FIX=0x6a /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_ASK_CPU=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x79 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_ASK_CPU=2 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x7a /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_NET=1 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc0 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_NET=2 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xc1 /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_NET=3 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0xbf /DEXPECT_RESET=0'),
    ('hv_config', '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_IP_NET=4 /DEXPECT_MASK=0 /DEXPECT_DEF=0 /DEXPECT_FIX=0x95 /DEXPECT_RESET=0'),
    ('ip_outside_run', '/DHV_IP_TRAP=1 /DHV_CALLS=1'),  # a second root in an image without orders and without copies
    ('ip_outside_run', '/DHV_IP_VIEW=1'),  # and in one without tracking
    ('ip_outside_run', '/DHV_TRAP_PARTS=1'),  # and the parts of a page trap
    ('ip_trapping', '/DHV_CALLS=1'),  # and this the exits of the call view
)
# Defines hv_config.h must refuse to compile, with the start of its #error text.
INVALID_CASES = (
    ('/DHV_IP_LINK=12', 'hv_config.h: HV_IP_LINK is 0 to 11'),
    ('/DHV_INPLACE=1 /DHV_FAULT_IP=20', 'hv_config.h: HV_FAULT_IP is 0 to 19'),
    ('/DHV_INPLACE=1 /DHV_FAULT_IP=19', 'hv_config.h: HV_FAULT_IP = 19 is built with HV_IP_LINK = 1 or 11'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=2 /DHV_FAULT_IP=19',
     'hv_config.h: HV_FAULT_IP = 19 is built with HV_IP_LINK = 1 or 11'),
    ('/DHV_INPLACE=1 /DHV_IP_HIDE_CLASS=0x0403 /DHV_FAULT_IP=18', 'hv_config.h: HV_IP_HIDE_CLASS is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_LINK=1', 'hv_config.h: HV_IP_LINK is built with HV_INPLACE = 1 and HV_IP_HIDE_CLASS'),
    ('/DHV_INPLACE=1 /DHV_IP_HIDE_CLASS=0x0c03 /DHV_IP_LINK=1', 'hv_config.h: HV_IP_LINK is built with HV_WIRE = 0'),
    ('/DHV_INPLACE=1 /DHV_IP_PORT_ID=0x10d38086', 'hv_config.h: HV_IP_PORT_ID is built with HV_IP_LINK = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=1',
     'hv_config.h: HV_IP_PORT_ID is built with HV_IP_LINK = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=2', 'hv_config.h: HV_IP_PORT_ID is built with HV_IP_LINK = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DHV_IP_LINK_SHARED=1',
     'hv_config.h: HV_IP_PORT_ID is built with HV_IP_LINK = 1'),
    ('/DHV_IP_LINK_START=4', 'hv_config.h: HV_IP_LINK_START is 0 to 3'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=1 /DHV_IP_LINK_START=3',
     'hv_config.h: HV_IP_LINK_START is built with HV_IP_LINK = 1'),
    ('/DHV_IP_LINK_START=1', 'hv_config.h: HV_IP_LINK_START is built with HV_IP_LINK = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=2 /DHV_IP_LINK_START=2',
     'hv_config.h: HV_IP_LINK_START is built with HV_IP_LINK = 1'),
    ('/DHV_IP_LINK_SHARED=2', 'hv_config.h: HV_IP_LINK_SHARED is 0 or 1'),
    ('/DHV_IP_LINK_SHARED=1', 'hv_config.h: HV_IP_LINK_SHARED is built with HV_IP_LINK'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0c03 /DHV_IP_LINK=4 /DHV_IP_LINK_SHARED=1',
     'hv_config.h: HV_IP_LINK_SHARED is built with HV_IP_LINK'),
    ('/DHV_DBG_NPT=2', 'hv_config.h: HV_BUILD_DEBUG'),
    ('/DHV_FORCED_EXIT=2', 'hv_config.h: HV_FORCED_EXIT is 0 or 1'),
    ('/DHV_GUEST_RESET=2', 'hv_config.h: HV_GUEST_RESET is 0 or 1'),
    ('/DHV_TRIPLE_FAULT_RESET=2', 'hv_config.h: HV_TRIPLE_FAULT_RESET is 0 or 1'),
    ('/DHV_TRIPLE_FAULT_RESET=1 /DHV_GUEST_RESET=0', 'hv_config.h: HV_TRIPLE_FAULT_RESET is built with HV_GUEST_RESET'),
    ('/DHV_RESET_FIXTURE=6', 'hv_config.h: HV_RESET_FIXTURE is 0 to 5'),
    ('/DHV_RESET_FIXTURE=1 /DHV_STOCK_SMP=2', 'hv_config.h: HV_RESET_FIXTURE is not built with HV_STOCK_SMP'),
    ('/DHV_RESET_FIXTURE=1 /DHV_FAULT_DISK=1', 'hv_config.h: HV_RESET_FIXTURE is not built together'),
    ('/DHV_RESET_FIXTURE=1 /DHV_BREAKPOINTS=1', 'hv_config.h: HV_RESET_FIXTURE is not built together'),
    ('/DHV_DISK_CACHE=2', 'hv_config.h: HV_DISK_CACHE is 0 or 1'),
    ('/DHV_WIRE=2', 'hv_config.h: HV_WIRE is 0 or 1'),
    ('/DHV_WIRE=0 /DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1', 'hv_config.h: HV_SMP_STRESS needs HV_WIRE = 1'),
    ('/DHV_FAULT_CLOCK=3', 'hv_config.h: HV_FAULT_CLOCK is 0, 1 or 2'),
    ('/DHV_FAULT_CLOCK=2', 'hv_config.h: HV_FAULT_CLOCK = 2 is built with HV_STOCK_SMP = 2 only'),
    ('/DHV_STOCK_SMP=1 /DHV_FAULT_CLOCK=2', 'hv_config.h: HV_FAULT_CLOCK = 2 is built with HV_STOCK_SMP = 2 only'),
    ('/DHV_FAULT_CLOCK=1 /DHV_EVENT_FIXTURE=1', 'hv_config.h: HV_FAULT_CLOCK is not built together'),
    ('/DHV_FAULT_DISK=2', 'hv_config.h: HV_FAULT_DISK is 0 or 1'),
    ('/DHV_FAULT_DISK=1 /DHV_EVENT_FIXTURE=1', 'hv_config.h: HV_FAULT_DISK is not built together with HV_EVENT_FIXTURE'),
    ('/DHV_FAULT_DISK=1 /DHV_FAULT_CLOCK=1', 'hv_config.h: HV_FAULT_DISK is not built together with HV_FAULT_CLOCK'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=8', 'hv_config.h: HV_SMP_FIXTURE is 1 to 7'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=0', 'hv_config.h: HV_SMP_FIXTURE is 1 to 7'),
    ('/DHV_FAULT_DXE_CORE=2', 'hv_config.h: HV_FAULT_DXE_CORE is 0 or 1'),
    ('/DHV_FAULT_DXE_CORE=1 /DHV_EVENT_FIXTURE=1',
     'hv_config.h: HV_FAULT_DXE_CORE is not built together with HV_EVENT_FIXTURE'),
    ('/DHV_FAULT_DXE_CORE=1 /DHV_FAULT_CLOCK=1', 'hv_config.h: HV_FAULT_DXE_CORE is not built together with another'),
    ('/DHV_FAULT_DXE_CORE=1 /DHV_FAULT_DISK=1', 'hv_config.h: HV_FAULT_DXE_CORE is not built together with another'),
    ('/DHV_TSC_PROBE=1 /DHV_FAULT_DXE_CORE=1', 'hv_config.h: HV_TSC_PROBE is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_DXE_CORE=1', 'hv_config.h: HV_SMP_FIXTURE is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_DXE_CORE=1', 'hv_config.h: HV_SMP_STRESS is not built together'),
    ('/DHV_STOCK_SMP=1 /DHV_SMP_FIXTURE=1', 'hv_config.h: HV_SMP_FIXTURE is built with HV_STOCK_SMP = 2 only'),
    ('/DHV_SMP_FIXTURE=1', 'hv_config.h: HV_SMP_FIXTURE is built with HV_STOCK_SMP = 2 only'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_EVENT_FIXTURE=1', 'hv_config.h: HV_SMP_FIXTURE is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_DISK=1', 'hv_config.h: HV_SMP_FIXTURE is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_SMP=7', 'hv_config.h: HV_FAULT_SMP is 0 to 6'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_SMP=4', 'hv_config.h: HV_FAULT_SMP = 4 to 6 is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_SMP=6', 'hv_config.h: HV_FAULT_SMP = 4 to 6 is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_FAULT_SMP=1', 'hv_config.h: HV_FAULT_SMP is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=2 /DHV_FAULT_SMP=2', 'hv_config.h: HV_FAULT_SMP is built with the guest'),
    ('/DHV_EVENT_FIXTURE=1 /DHV_FAULT_REG=2', 'hv_config.h: HV_FAULT_REG is 0 or 1'),
    ('/DHV_FAULT_REG=1', 'hv_config.h: HV_FAULT_REG is built with the guest'),
    ('/DHV_EVENT_FIXTURE=2 /DHV_FAULT_REG=1', 'hv_config.h: HV_FAULT_REG is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=2 /DHV_FAULT_REG=1', 'hv_config.h: HV_FAULT_REG is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_REG=1', 'hv_config.h: HV_FAULT_REG is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=1 /DHV_FAULT_SMP=1 /DHV_FAULT_REG=1',
     'hv_config.h: HV_FAULT_REG is not built together with HV_FAULT_SMP'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=2', 'hv_config.h: HV_SMP_STRESS is 0 or 1'),
    ('/DHV_STOCK_SMP=1 /DHV_SMP_STRESS=1', 'hv_config.h: HV_SMP_STRESS is built with HV_STOCK_SMP = 2 only'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_SMP_FIXTURE=1', 'hv_config.h: HV_SMP_STRESS is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_STRESS=1 /DHV_FAULT_DISK=1', 'hv_config.h: HV_SMP_STRESS is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_SMP_FIXTURE=4 /DHV_FAULT_SMP=1', 'hv_config.h: HV_FAULT_SMP is built with the guest'),
    ('/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=2', 'hv_config.h: HV_APSTART_OBSERVE is 0 or 1'),
    ('/DHV_APSTART_OBSERVE=1', 'hv_config.h: HV_APSTART_OBSERVE is built with HV_STOCK_SMP = 2 only'),
    ('/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1 /DHV_BUILD_DEBUG=0',
     'hv_config.h: HV_APSTART_OBSERVE is built with HV_BUILD_DEBUG = 1 only'),
    ('/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1 /DHV_SMP_FIXTURE=1', 'hv_config.h: HV_APSTART_OBSERVE is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1 /DHV_SMP_STRESS=1', 'hv_config.h: HV_APSTART_OBSERVE is not built together'),
    ('/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1 /DHV_FAULT_DXE_CORE=1',
     'hv_config.h: HV_APSTART_OBSERVE is not built together'),
    ('/DHV_TSC_PROBE=3', 'hv_config.h: HV_TSC_PROBE is 0, 1 or 2'),
    ('/DHV_TSC_PROBE=1 /DHV_EVENT_FIXTURE=1', 'hv_config.h: HV_TSC_PROBE is not built together'),
    ('/DHV_TSC_PROBE=2 /DHV_FAULT_CLOCK=1', 'hv_config.h: HV_TSC_PROBE is not built together'),
    ('/DHV_TSC_PROBE=1 /DHV_FAULT_DISK=1', 'hv_config.h: HV_TSC_PROBE is not built together'),
    ('/DHV_FEXIT_EVENTS=4', 'hv_config.h: HV_FEXIT_EVENTS is 0 to 3'),
    ('/DHV_FEXIT_EVENTS=1 /DHV_TSC_PROBE=1', 'hv_config.h: HV_FEXIT_EVENTS is not built together'),
    ('/DHV_FEXIT_EVENTS=2 /DHV_EVENT_FIXTURE=1', 'hv_config.h: HV_FEXIT_EVENTS is not built together'),
    ('/DHV_FEXIT_EVENTS=1 /DHV_FAULT_CLOCK=1', 'hv_config.h: HV_FEXIT_EVENTS is not built together'),
    ('/DHV_FEXIT_EVENTS=1 /DHV_FAULT_DISK=1', 'hv_config.h: HV_FEXIT_EVENTS is not built together'),
    ('/DHV_FEXIT_EVENTS=1 /DHV_FAULT_DXE_CORE=1', 'hv_config.h: HV_FEXIT_EVENTS is not built together'),
    ('/DHV_FEXIT_EVENTS=1 /DHV_STOCK_SMP=1', 'hv_config.h: HV_FEXIT_EVENTS is not built with HV_STOCK_SMP = 1 or 2'),
    ('/DHV_BREAKPOINTS=3', 'hv_config.h: HV_BREAKPOINTS is 0, 1 or 2'),
    ('/DHV_BREAKPOINTS=1 /DHV_EVENT_FIXTURE=1', 'hv_config.h: HV_BREAKPOINTS is not built together'),
    ('/DHV_BREAKPOINTS=1 /DHV_FEXIT_EVENTS=1', 'hv_config.h: HV_BREAKPOINTS is not built together'),
    ('/DHV_BREAKPOINTS=2 /DHV_FAULT_DISK=1', 'hv_config.h: HV_BREAKPOINTS is not built together'),
    ('/DHV_BREAKPOINTS=1 /DHV_STOCK_SMP=2', 'hv_config.h: HV_BREAKPOINTS is not built with HV_STOCK_SMP = 1 or 2'),
    ('/DHV_STOCK_SMP=2 /DHV_APSTART_OBSERVE=1 /DHV_FORCED_EXIT=1', 'hv_config.h: HV_APSTART_OBSERVE is not built together'),
    ('/DHV_TSC_PROBE=1 /DHV_STOCK_SMP=2', 'hv_config.h: HV_TSC_PROBE is not built with HV_STOCK_SMP = 2'),
    ('/DHV_INPLACE=1 /DHV_IP_SCREEN=1', 'hv_config.h: HV_IP_SCREEN is built with HV_IP_DELIVERY = 1 to 4'),
    ('/DHV_INPLACE=1 /DHV_IP_DELIVERY=1 /DHV_IP_SCREEN=2', 'hv_config.h: HV_IP_SCREEN is 0 or 1'),
    ('/DHV_INPLACE=1 /DHV_IP_BREAKPOINT=6', 'hv_config.h: HV_IP_BREAKPOINT is 0 to 5'),
    ('/DHV_IP_BREAKPOINT=1', 'hv_config.h: HV_IP_BREAKPOINT is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_BREAKPOINT=1 /DHV_IP_DELIVERY=1', 'hv_config.h: HV_IP_BREAKPOINT is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_BREAKPOINT=1 /DHV_WIRE=0', 'hv_config.h: HV_IP_BREAKPOINT needs HV_WIRE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_BREAKPOINT=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_ORDERS=8', 'hv_config.h: HV_IP_ORDERS is 0 to 7'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_ORDERS=1 /DHV_TRAP_PARTS=2', 'hv_config.h: HV_TRAP_PARTS is 0 or 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRAP=1 /DHV_TRAP_PARTS=1', 'hv_config.h: HV_TRAP_PARTS needs HV_IP_ORDERS'),
    ('/DHV_WIRE=0 /DHV_IP_ORDERS=1', 'hv_config.h: HV_IP_ORDERS is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_ORDERS=1 /DHV_IP_DELIVERY=1', 'hv_config.h: HV_IP_ORDERS is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_ORDERS=1', 'hv_config.h: HV_IP_ORDERS is built with HV_WIRE = 0'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_ORDERS=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=7', 'hv_config.h: HV_IP_PACKETS is 0 to 6'),
    ('/DHV_WIRE=0 /DHV_IP_PACKETS=2', 'hv_config.h: HV_IP_PACKETS is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=2 /DHV_IP_ORDERS=1', 'hv_config.h: HV_IP_PACKETS is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1', 'hv_config.h: HV_IP_PACKETS = 1 needs HV_IP_HIDE_CLASS'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=2 /DHV_IP_HIDE_CLASS=0x0200', 'hv_config.h: HV_IP_PACKETS = 1 needs HV_IP_HIDE_CLASS'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200', 'hv_config.h: HV_IP_PORT_OPEN = 1 is HV_IP_PACKETS = 1 without'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DHV_IP_PORT_OPEN=1',
     'hv_config.h: HV_IP_PORT_OPEN = 1 is HV_IP_PACKETS = 1 without'),
    ('/DHV_IP_PORT_OPEN=2', 'hv_config.h: HV_IP_PORT_OPEN is 0 or 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=3',
     'hv_config.h: HV_IP_PACKETS is built with HV_IP_LINK = 1 or 2'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DHV_IP_LINK_SHARED=1',
     'hv_config.h: HV_IP_PACKETS is built with HV_IP_LINK = 1 or 2'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DHV_IP_LINK_START=3',
     'hv_config.h: HV_IP_PACKETS is built with HV_IP_LINK = 1 or 2'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=1',
     'hv_config.h: HV_IP_PACKETS for the system on the disk needs HV_IP_PORT_ID'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=1 /DHV_IP_PORT_ID=0x15f28086 /DHV_IP_LINK=1',
     'hv_config.h: HV_IP_PACKETS has a driver for HV_IP_PORT_ID = 0x10d38086 only'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=2 /DHV_IP_NET=1', 'hv_config.h: HV_IP_NET is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DHV_IP_NET=1',
     'hv_config.h: HV_IP_PORT_ID is built with HV_IP_LINK = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_PACKETS=2', 'hv_config.h: HV_IP_PACKETS is built with HV_WIRE = 0'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PACKETS=2 /DHV_IP_COPY=1', 'hv_config.h: HV_IP_COPY is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_VIEW=6', 'hv_config.h: HV_IP_VIEW is 0 to 5'),
    ('/DHV_IP_VIEW=1', 'hv_config.h: HV_IP_VIEW is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_VIEW=1 /DHV_IP_BREAKPOINT=1', 'hv_config.h: HV_IP_VIEW is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_VIEW=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_VIEW=1 /DHV_WIRE=0', 'hv_config.h: HV_IP_VIEW needs HV_WIRE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRACK=6', 'hv_config.h: HV_IP_TRACK is 0 to 5'),
    ('/DHV_IP_TRACK=1', 'hv_config.h: HV_IP_TRACK is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_TRACK=1 /DHV_IP_VIEW=1', 'hv_config.h: HV_IP_TRACK is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRACK=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRACK=1 /DHV_WIRE=0', 'hv_config.h: HV_IP_TRACK needs HV_WIRE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_COPY=4', 'hv_config.h: HV_IP_COPY is 0 to 3'),
    ('/DHV_IP_COPY=1', 'hv_config.h: HV_IP_COPY is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_COPY=1 /DHV_IP_TRACK=1', 'hv_config.h: HV_IP_COPY is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_COPY=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_COPY=1 /DHV_WIRE=0', 'hv_config.h: HV_IP_COPY needs HV_WIRE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRAP=5', 'hv_config.h: HV_IP_TRAP is 0 to 4'),
    ('/DHV_IP_TRAP=1', 'hv_config.h: HV_IP_TRAP is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_TRAP=1 /DHV_IP_TRACK=1', 'hv_config.h: HV_IP_TRAP is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRAP=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_TRAP=1 /DHV_WIRE=0', 'hv_config.h: HV_IP_TRAP needs HV_WIRE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_CALLS=4', 'hv_config.h: HV_IP_CALLS is 0 to 3'),
    ('/DHV_IP_CALLS=1', 'hv_config.h: HV_IP_CALLS is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_CALLS=1 /DHV_IP_TRAP=1', 'hv_config.h: HV_IP_CALLS is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_CALLS=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_COST is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_CALLS=1 /DHV_WIRE=0', 'hv_config.h: HV_IP_CALLS needs HV_WIRE = 1'),
    ('/DHV_INPLACE=1 /DHV_CALLS=1', 'hv_config.h: HV_CALLS needs HV_TRAPS'),
    ('/DHV_INPLACE=1 /DHV_IP_ASK_CPU=3', 'hv_config.h: HV_IP_ASK_CPU is 0 to 2'),
    ('/DHV_IP_ASK_CPU=1', 'hv_config.h: HV_IP_ASK_CPU is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_ASK_CPU=1 /DHV_IP_COST=1', 'hv_config.h: HV_IP_ASK_CPU is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_ASK_CPU=1 /DHV_IP_IOMMU=1', 'hv_config.h: HV_IP_ASK_CPU is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_ASK_CPU=1 /DHV_IP_CALLS=1', 'hv_config.h: HV_IP_ASK_CPU is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=12', 'hv_config.h: HV_IP_IOMMU is 0 to 11'),
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=4', 'hv_config.h: HV_IP_IOMMU for the system on the disk is built with HV_WIRE = 0'),
    ('/DHV_IP_IOMMU=1', 'hv_config.h: HV_IP_IOMMU is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=1 /DHV_IP_COPY=1', 'hv_config.h: HV_IP_IOMMU is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=1 /DHV_IP_TRAP=1', 'hv_config.h: HV_IP_IOMMU is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=1 /DHV_IP_CALLS=1', 'hv_config.h: HV_IP_IOMMU is built with HV_INPLACE = 1'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_IP_ORDERS=1', 'hv_config.h: HV_IP_IOMMU is built with HV_INPLACE = 1'),
    # with a device of its own: the closed port that takes orders, and nothing less
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=1 /DHV_IP_HIDE_CLASS=0x0403', 'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_IP_PACKETS=2', 'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1',
     'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_PORT_OPEN=1',
     'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=5 /DHV_IP_PACKETS=1 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1',
     'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_IP_IOMMU=8', 'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=9 /DHV_IP_PACKETS=1 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1',
     'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=11 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2',
     'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_IOMMU=7 /DHV_IP_PACKETS=1 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2',
     'hv_config.h: HV_IP_IOMMU with a device of its own'),
    ('/DHV_INPLACE=1 /DHV_IP_NET=5', 'hv_config.h: HV_IP_NET is 0 to 4'),
    ('/DHV_IP_NET=1', 'hv_config.h: HV_IP_NET is built with HV_INPLACE = 1 and no other variant'),
    ('/DHV_INPLACE=1 /DHV_IP_NET=1 /DHV_IP_LOOK=1', 'hv_config.h: HV_IP_NET is built with HV_INPLACE = 1'),
)


def host_cases(scratch):
    """Run the header and caller tests and require a bad switch to fail in the header."""
    lines = ['@echo off',
             'set "VSWHERE=%ProgramFiles(x86)%\\Microsoft Visual Studio\\Installer\\vswhere.exe"',
             'for /f "usebackq delims=" %%v in (`"%VSWHERE%" -latest -products * -requires '
             'Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do '
             'set "VCVARS=%%v\\VC\\Auxiliary\\Build\\vcvars64.bat"',
             'call "%VCVARS%" >nul || exit /b 1']
    for index, (name, flags) in enumerate(HOST_CASES):
        lines.extend([f'echo {name} {flags}',
                      f'cl /nologo /std:c11 /O2 /W4 /WX /TC {flags} "{ROOT}\\lab\\tests\\{name}_test.c" '
                      f'/Fo{index}.obj /Fe{index}.exe || exit /b 1',
                      f'{index}.exe || exit /b 1'])
    for flags, text in INVALID_CASES:
        lines.extend([f'cl /nologo /std:c11 /c {flags} "{ROOT}\\lab\\tests\\hv_config_test.c" >invalid.txt 2>&1',
                      'if not errorlevel 1 exit /b 1',
                      f'findstr /c:"{text}" invalid.txt >nul || (type invalid.txt & exit /b 1)',
                      f'echo ok {flags} rejected by hv_config.h'])
    lines.append('exit /b 0')
    script = scratch / 'host_cases.cmd'
    script.write_text('\r\n'.join(lines) + '\r\n', newline='')
    return subprocess.run(['cmd', '/c', script.name], cwd=scratch).returncode == 0


def outputs_of(name):
    """The files that build.cmd makes for the image called `name`, and removes before it builds them."""
    tag = name[len('L1STOCKUEFI-'):-len('.EFI')]
    return (f'L1STOCKUEFI-{tag}.EFI', f'L1STOCKUEFI-{tag}.map', f'hv-l1-stock-uefi-{tag}.iso', f'hv-l1-stock-uefi-{tag}.iso.build.txt')


def refused_cases(scratch):
    """Check the actual parser and stale-output handling without any staged inputs. An accepted command removes the outputs
    of its own name and no others, which shows the name that build.cmd gives it."""
    import shutil
    (scratch / 'firmware').mkdir()
    shutil.copy2(ROOT / 'firmware' / 'build.cmd', scratch / 'firmware')
    build = scratch / 'build'
    build.mkdir()
    by_environment = {'': [], '0': ['-smp'], '1': ['+smp'], '2': ['+smp2']}
    own = {(words, smp): {build / name for name in outputs_of(config_of_words(words.split() + by_environment[smp]).name())}
           for words, smp in ACCEPTED}
    stale = set().union(*own.values())
    for path in stale:
        path.write_bytes(b'stale')
    accepted = [(words, smp, 'Missing prepared W01 flash pin') for words, smp in ACCEPTED]
    for words, smp, reason in (*REFUSED, *accepted):
        done = subprocess.run(f'cmd /d /c firmware\\build.cmd l1-stock-uefi {words}', cwd=scratch,
                              env={**os.environ, 'HV_STOCK_SMP': smp}, capture_output=True, text=True, errors='replace')
        gone = {path for path in stale if not path.exists()}
        if done.returncode != 1 or reason not in done.stdout or gone != own.get((words, smp), set()):
            print(f'FAIL refusal: {words} HV_STOCK_SMP={smp}: removed {sorted(p.name for p in gone)}: {done.stdout}{done.stderr}')
            return False
        for path in gone:
            path.write_bytes(b'stale')
    print('ok refused arguments and stale stock outputs')
    return True


def matrix(inputs):
    """Build MATRIX in one scratch tree and check every image and the header cases. True on pass."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import reproducible_image_test as builder
    for name in ('tools', 'w01', 'w01_pin.h'):
        if not (inputs / name).exists():
            raise SystemExit(f'missing staged input: {inputs / name}')
    scratch = Path(tempfile.mkdtemp(prefix='hv-matrix-'))
    good = True
    try:
        tree = scratch / 'tree'
        tree.mkdir()
        builder.make_tree(tree, inputs, None)
        good &= refused_cases(scratch)
        good &= host_cases(scratch)
        for words in MATRIX:
            config = config_of_words(words)
            command = 'l1-stock-uefi ' + ' '.join(words)
            image = tree / 'build' / config.name()
            record = image.with_name('hv-l1-stock-uefi-' + image.stem.removeprefix('L1STOCKUEFI-') + '.iso.build.txt')
            record.unlink(missing_ok=True)
            image.unlink(missing_ok=True)
            builder.build(tree, command)
            if not image.is_file() or not record.is_file():
                print(f'FAIL {command}: build.cmd wrote no {config.name()} or record')
                good = False
                continue
            lines = record.read_text(encoding='ascii').splitlines()
            data = image.read_bytes()
            digest = sha256(data).hexdigest()
            if (f'command: firmware\\build.cmd {command}' not in lines or
                    f'image {image.name}: sha256={digest} bytes={len(data)}' not in lines):
                print(f'FAIL stale record: {command}')
                good = False
            good &= check_file(image, data)
    finally:
        builder.remove(scratch)
    return good


def image_of(config, extra=(), without=()):
    """A synthetic image: the strings `config` must hold, NUL-separated, with edits for a test."""
    texts = [text.rstrip('*') + ('X' if text.endswith('*') else '') for text, owner, condition in FAMILIES
             if allowed(config, owner, condition) and text not in without]
    texts += [marker for owner, markers in MARKERS.items() if allowed(config, owner, None)
              for marker in markers if marker not in without]
    texts += [marker for marker in guest_markers(config)[0] if marker not in without]
    if config.probe in RESET_GUESTS:
        texts += [marker for marker in RESET_GUEST if marker not in without]
    if config.forced:
        texts += [marker for marker in FORCED if marker not in without]
    return (b'\0' + b'\0'.join(text.encode() for text in (*texts, *extra)) + b'\0' +
            (b'\0'.join(WIRE_WORDS) + b'\0' if config.wire else b''))


class Rules(unittest.TestCase):
    def test_conforming_images(self):
        for words in MATRIX:
            config = config_of_words(words)
            self.assertEqual(check(image_of(config), config), [], words)
            self.assertEqual(config_of_name(config.name()).cfg_line(), config.cfg_line(), words)

    def test_off_component_string_is_refused(self):
        release = config_of_words(['release'])
        for text in ('HV:SHADOW:F=', 'HV:FWCFG:ITEM=', 'HV:NVME:CAP=', 'HV:MSR:SAME:MSR=',
                     'HV:XPROF:K=', 'SVM:UD', 'HV:NPT:PLAN:L2M=', 'CPU RETIRED ', 'REEXEC'):
            self.assertTrue(check(image_of(release, extra=[text]), release), text)

    def test_cr8_fault_marker_follows_cpu_only(self):
        for words in (['release'], ['bench'], ['debug', '-cpu']):
            quiet = config_of_words(words)
            self.assertTrue(check(image_of(quiet, extra=['CR8:GP']), quiet), words)
        for words in (['debug'], ['release', '+cpu'], ['bench', '+cpu']):
            tracing = config_of_words(words)
            self.assertTrue(check(image_of(tracing, without=['CR8:GP']), tracing), words)

    def test_event_families_and_guest_verdicts(self):
        for base in ('release', 'bench'):
            quiet = config_of_words([base, 'event-fixture'])
            tracing = config_of_words([base, '+event', 'event-fixture'])
            for text in ('HV:EVT:GATE:F=', 'HV:EVT:ID:EX=', 'HV:EVT:INT1:', 'HV:EVT:FIXTURE:MODE=',
                         'HV:EVT:TPR:TAKEN:V=', 'HV:APICW=', 'HV:HLT:RIP=', 'HV:EXC='):
                self.assertTrue(check(image_of(quiet, extra=[text]), quiet), text)
                self.assertTrue(check(image_of(tracing, without=[text]), tracing), text)
            for text in (*GUEST, *MARKERS[ALWAYS]):
                self.assertTrue(check(image_of(quiet, without=[text]), quiet), text)

    def test_only_the_profile_distinguishes_bench(self):
        release, bench = config_of_words(['release']), config_of_words(['bench'])
        self.assertEqual(release.mask(), 0)
        self.assertEqual(bench.mask(), 0x80)
        for text in ('HV:XPROF:BEGIN:V=', 'HV:XPROF:K=', 'HV:XPROF:END:ROWS='):
            self.assertTrue(check(image_of(bench, without=[text]), bench), text)
        self.assertTrue(check(image_of(bench, extra=['HV:NPT:PLAN:L2M=']), bench))

    def test_never_switched_lines_are_required(self):
        for words in (['debug'], ['release'], ['bench'], ['bench', 'clock-fault'], ['release', 'disk-lost'],
                      ['release', 'dxe-core-changed'], ['release', 'tsc-probe'], ['release', 'tsc-probe-negative', '+smp']):
            config = config_of_words(words)
            for text, owner, condition in FAMILIES:
                if owner == ALWAYS and allowed(config, owner, condition):
                    self.assertTrue(check(image_of(config, without=[text]), config), text)

    def test_disk_stop_lines_are_in_every_image_and_the_other_disk_lines_are_not(self):
        lines = ['HV:NVME:LOST:W=', 'HV:NVME:SLOW:W=', 'HV:NVME:ERROR:W=', 'HV:NVME:FLUSHERROR:ST=', 'HV:NVME:FORMAT:NSZE=']
        for words in (['debug'], ['release'], ['bench'], ['release', 'disk-lost'], ['debug', '-disk']):
            config = config_of_words(words)
            image = image_of(config)
            self.assertEqual(check(image, config), [], words)
            for text in lines:
                self.assertIn(b'\0' + text.encode() + b'\0', image, words)
                self.assertEqual(check(image_of(config, without=[text]), config),
                                 [f'{text!r} (always) is missing'], words)
        for words in (['release'], ['bench'], ['release', 'disk-lost'], ['debug', '-disk']):
            config = config_of_words(words)
            for text in ('HV:NVME:INIT=', 'HV:NVME:CAP=', 'HV:NVME:LOST=', 'HV:NVME:SLOW:'):
                self.assertEqual(check(image_of(config, extra=[text]), config),
                                 [f'{text!r} is in the image but disk is off or its build option is not set'], words)
        # With the component on, the two stop lines do not stand in for its own lines.
        debug = config_of_words(['debug'])
        self.assertEqual(check(image_of(debug, without=['HV:NVME:*']), debug), ["'HV:NVME:*' (disk) is missing"])

    def test_clock_fault_line_follows_its_build_word_only(self):
        for base in PRESETS:
            for extra in ([], ['+cpu'], ['-profile']):
                for word, board, line in (('clock-fault', '-smp', 'HV:FAULT:TSC:'), (CROSS, '+smp2', 'HV:FAULT:LAG:')):
                    plain, fault = config_of_words([base, *extra, board]), config_of_words([base, *extra, word])
                    self.assertTrue(check(image_of(plain, extra=[line + 'N=']), plain), (base, word))
                    self.assertTrue(check(image_of(fault, without=[line + '*']), fault), (base, word))
                    # Nothing else differs: the plain image fails as a clock-fault image on that line alone.
                    self.assertEqual(check(image_of(plain), fault), [f"'{line}*' (always) is missing"], (base, word))
                    other = 'HV:FAULT:LAG:N=' if word != CROSS else 'HV:FAULT:TSC:N='
                    self.assertTrue(check(image_of(fault, extra=[other]), fault), (base, word))
        for words in (['debug', 'event-fixture'], ['debug', '+smp'], ['debug', 'disk-lost']):
            other = config_of_words(words)
            self.assertTrue(check(image_of(other, extra=['HV:FAULT:TSC:N=']), other), words)

    def test_fixture_guests_do_not_stand_in_for_each_other(self):
        guests = (['debug', 'event-fixture'], ['debug', 'smp-fixture'], ['debug', 'smp-fixture-absent'],
                  ['debug', 'smp-fixture-storm'], ['debug', 'smp-stress'])
        for words in (['debug'], *guests):
            config = config_of_words(words)
            for other in guests:
                image = image_of(config_of_words(other))
                if other != words:
                    self.assertTrue(check(image, config), (words, other))
        # An HV_STOCK_SMP = 2 image of the multiprocessor fixture holds no event fixture receipt.
        smp = config_of_words(['debug', 'smp-fixture'])
        self.assertTrue(check(image_of(smp, extra=['HV:EVT:FIXTURE:MODE=']), smp))

    def test_probe_lines_follow_the_probe_words_only(self):
        lines = ('HV:TSCP:CPU0:INV=', 'HV:TSCP:NOEXIT:PASS:CASE=', 'HV:TSCP:OFFSET:FAIL:CASE=',
                 'HV:TSCP:TIMER:FREE:RESULT', 'HV:TSCP:DONE:FAIL=', 'HV:TSCP:TRAP:FRAME=')
        peer = 'HV:TSCP:SMP:AGREE:CPU='
        for words in (['debug'], ['release', '+smp'], ['debug', 'event-fixture'], ['bench', 'clock-fault']):
            config = config_of_words(words)
            for text in (*lines, peer):
                self.assertTrue(check(image_of(config, extra=[text]), config), (words, text))
        for word, (fix, _) in TSC_PROBES.items():
            one, many = config_of_words(['release', word]), config_of_words(['release', word, '+smp'])
            self.assertEqual(one.name(), f'L1STOCKUEFI-release-{word}.EFI')
            self.assertEqual(many.name(), f'L1STOCKUEFI-release-{word}-smp1.EFI')
            self.assertIn(f':FIX={fix:016X}:SMP={1:016X}', config_of_name(many.name()).cfg_line())
            self.assertTrue(check(image_of(one, extra=[peer]), one))
            self.assertTrue(check(image_of(many, without=['HV:TSCP:SMP:*']), many))
            self.assertTrue(check(image_of(one, without=['HV:TSCP:TIMER:*']), one))

    def test_observation_lines_follow_their_word_only(self):
        observing = config_of_words(['debug', OBSERVE])
        self.assertEqual(observing.name(), 'L1STOCKUEFI-debug-apstart-observe-smp2.EFI')
        self.assertTrue(config_of_name(observing.name()).cfg_line().endswith(':FIX=%016X:SMP=%016X' % (0x70, 2)))
        self.assertEqual(check(image_of(observing), observing), [])
        self.assertTrue(check(image_of(observing, without=['HV:APSTART:*']), observing))
        for words in (['debug', '+smp2'], ['release', '+smp2'], ['debug', 'smp-fixture'], ['debug']):
            config = config_of_words(words)
            self.assertTrue(check(image_of(config, extra=['HV:APSTART:V=']), config), words)
        for words in (['release', OBSERVE], ['bench', OBSERVE], ['debug', OBSERVE, '+smp'], ['debug', OBSERVE, '-smp'],
                      ['debug', OBSERVE, OBSERVE], ['debug', OBSERVE, 'smp-fixture'], ['debug', OBSERVE, 'event-fixture'],
                      ['debug', OBSERVE, 'nokick'], ['debug', OBSERVE, 'disk-lost'], ['debug', OBSERVE, 'tsc-probe']):
            self.assertRaises(ValueError, config_of_words, words)
        for bad in ('L1STOCKUEFI-debug-apstart-observe.EFI', 'L1STOCKUEFI-release-apstart-observe-smp2.EFI',
                    'L1STOCKUEFI-debug-smp-fixture-apstart-observe-smp2.EFI'):
            self.assertRaises(ValueError, config_of_name, bad)

    def test_sources_agree_on_the_observation_word(self):
        header = (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        self.assertIn(f'#elif HV_APSTART_OBSERVE\n#define HV_CFG_FIXTURE 0x{OBSERVE_FIX:x}\n', header)
        self.assertIn(f'if /i "%WORD%"=="{OBSERVE}" goto :stock_observe\n', script)
        self.assertIn(f'  set "STOCK_TAG=%STOCK_TAG%-{OBSERVE}"\n'
                      '  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_APSTART_OBSERVE=1"\n', script)

    def test_fexit_guest_lines_follow_its_words_only(self):
        for words in (['release'], ['debug', '+forced-exit'], ['debug', 'event-fixture'], ['release', 'tsc-probe']):
            config = config_of_words(words)
            self.assertTrue(check(image_of(config, extra=['HV:FEVT:DONE:FAIL=']), config), words)
        for word, (fix, mode) in FEXIT_GUESTS.items():
            for extra in ([], ['+forced-exit']):
                config = config_of_words(['release', word, *extra])
                self.assertEqual(config.name(), f'L1STOCKUEFI-release-{word}{"-forced-exit" if extra else ""}.EFI')
                self.assertIn(f':FIX={fix:016X}:', config_of_name(config.name()).cfg_line())
                self.assertTrue(check(image_of(config, without=['HV:FEVT:*']), config), word)
                self.assertTrue(check(image_of(config, extra=['HV:TSCP:DONE:FAIL=']), config), word)
            self.assertRaises(ValueError, config_of_words, ['release', word, '+smp'])
            self.assertRaises(ValueError, config_of_name, f'L1STOCKUEFI-release-{word}-smp1.EFI')
            self.assertEqual(fix, 0x50 + mode)

    def test_reset_lines_and_the_reset_fixture(self):
        lines = ('HV:STOCK:RESET:HOW=', 'HV:STOCK:POWEROFF', 'HV:STOCK:FIRMWARE:', 'HV:STOCK:BOOTCURRENT=')
        for words in (['release'], ['debug', '+smp2'], ['release', 'disk-lost'], ['release', 'reset-fixture']):
            config = config_of_words(words)
            for text in lines:
                self.assertTrue(check(image_of(config, without=[text]), config), (words, text))
        for words in (['release', 'event-fixture'], ['debug', 'smp-fixture'], ['release', 'tsc-probe'],
                      ['release', 'fexit-events'], ['release', 'breakpoints']):
            config = config_of_words(words)
            self.assertFalse(config.reset, words)
            for text in lines:
                self.assertTrue(check(image_of(config, extra=[text]), config), (words, text))
        for word, (fix, mode) in RESET_GUESTS.items():
            config = config_of_words(['release', word])
            self.assertEqual((config.name(), fix), (f'L1STOCKUEFI-release-{word}.EFI', 0xb0 + mode))
            self.assertIn(f':MASK={0xa00 if mode == 4 else 0x200:016X}:DEF={0:016X}:OPT={2:016X}:FIX={fix:016X}:',
                          config_of_name(config.name()).cfg_line())
            self.assertEqual(check(image_of(config), config), [])
            self.assertTrue(check(image_of(config, without=[RESET_GUEST[0]]), config))
            self.assertRaises(ValueError, config_of_words, ['release', word, '+smp2'])
        release = config_of_words(['release'])
        self.assertTrue(check(image_of(release, extra=[RESET_GUEST[0]]), release))

    def test_forced_exit_strings_follow_the_switch_only(self):
        for words in (['release', '-smp', '-forced-exit'], ['debug', '-smp', '-forced-exit'],
                      ['bench', 'clock-fault', '-forced-exit'], ['release', 'tsc-probe'], ['debug', 'event-fixture'],
                      ['release', 'reset-fixture']):
            config = config_of_words(words)
            for text in ('HV:FEXIT:ON:X2=', 'HV:FEXIT:N=', 'HV:FEXIT:TOTAL:EXITS=', *FORCED):
                self.assertTrue(check(image_of(config, extra=[text]), config), (words, text))
        for base in PRESETS:
            forced = config_of_words([base])
            for text in ('HV:FEXIT:LOST:NOW=', 'HV:FEXIT:GATE:VECTOR=', *FORCED):
                self.assertTrue(check(image_of(forced, without=[text]), forced), (base, text))
        # The lines of a sound run belong to a component each: there with it, absent without it.
        for text, owner in (('HV:FEXIT:SETUP:*', 'boot'), ('HV:FEXIT:ON:X2=', 'boot'), ('HV:FEXIT:N=', 'counters'),
                            ('HV:FEXIT:SAMERIP=', 'counters'), ('HV:FEXIT:TOTAL:EXITS=', 'counters'), ('HV:FEXIT:HOLD:TSC=', 'counters')):
            on, off = config_of_words(['release', f'+{owner}']), config_of_words(['release'])
            self.assertTrue(check(image_of(on, without=[text]), on), text)
            self.assertTrue(check(image_of(off, extra=[text.replace('*', 'APIC')]), off), text)
        # Bring-up has two of the names itself: allowed there, and only those two.
        for words in (['release', '+smp', '-forced-exit'], ['debug', '+smp', '-forced-exit'], ['release', '+smp', 'tsc-probe']):
            smp = config_of_words(words)
            self.assertEqual(check(image_of(smp, extra=['HOST APIC DISABLED', 'HOST APIC UNMAPPED']), smp), [], words)
            for text in ('HV:FEXIT:ON:X2=', *FORCED[2:]):
                self.assertTrue(check(image_of(smp, extra=[text]), smp), (words, text))
        both = config_of_words(['release', '+smp'])
        for text in FORCED:
            self.assertTrue(check(image_of(both, without=[text]), both), text)
        # Several vCPUs have a third name themselves; with the forced exit they have all of them.
        several = config_of_words(['release', '-forced-exit'])
        for text in FORCED:
            self.assertEqual(not check(image_of(several, extra=[text]), several),
                             text in ('HOST APIC DISABLED', 'HOST APIC UNMAPPED', 'PHYSICAL NMI'), text)
        for words in (['release'], ['debug', 'smp-fixture', '+forced-exit']):
            several = config_of_words(words)
            for text in FORCED:
                self.assertTrue(check(image_of(several, without=[text]), several), (words, text))
        self.assertEqual(config_of_words(['release', '+smp2', '+forced-exit']).name(), 'L1STOCKUEFI-release.EFI')
        # The two parts of the fixture guest that need it: there with the word, absent without it and in the absent variant.
        for words, there in ((['debug', 'smp-fixture', '+forced-exit'], True), (['debug', 'smp-fixture'], False),
                             (['debug', 'smp-fixture-absent', '+forced-exit'], False)):
            guest = config_of_words(words)
            for text in SMP_GUEST_FEXIT:
                changed = image_of(guest, without=[text]) if there else image_of(guest, extra=[text])
                self.assertTrue(check(changed, guest), (words, text))
        self.assertRaises(ValueError, config_of_words, ['debug', OBSERVE, '+forced-exit'])

    def test_sources_agree_on_the_probe_words(self):
        header = (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        self.assertIn('#elif HV_TSC_PROBE\n#define HV_CFG_FIXTURE (0x30 + HV_TSC_PROBE)\n', header)
        for word, (fix, mode) in TSC_PROBES.items():
            self.assertEqual(fix, 0x30 + mode)
        self.assertIn('#elif HV_FEXIT_EVENTS\n#define HV_CFG_FIXTURE (0x50 + HV_FEXIT_EVENTS)\n', header)
        self.assertIn('#elif HV_RESET_FIXTURE\n#define HV_CFG_FIXTURE (0xb0 + HV_RESET_FIXTURE)\n', header)
        self.assertIn('#elif HV_BREAKPOINTS\n#define HV_CFG_FIXTURE (0xa0 + HV_BREAKPOINTS)\n', header)
        for word, (_, mode) in PROBES.items():
            self.assertIn(f'if /i "%WORD%"=="{word}" set "PROBE_MODE={mode}"', script)
        for define in ('HV_TSC_PROBE', 'HV_FEXIT_EVENTS', 'HV_BREAKPOINTS', 'HV_RESET_FIXTURE'):
            self.assertIn(f'set "PROBE_DEFINE={define}"\n', script)
        self.assertIn('  set "STOCK_FLAGS=%STOCK_FLAGS% /D%PROBE_DEFINE%=%STOCK_PROBE_MODE%"\n', script)

    def test_on_component_family_is_required(self):
        debug = config_of_words(['debug'])
        for text in ('HV:SHADOW:*', 'HV:XPROF:K=', 'HV:NPT:PLAN:L2M=', 'SVM:UD'):
            self.assertTrue(check(image_of(debug, without=[text]), debug), text)

    def test_unregistered_string_is_refused(self):
        debug = config_of_words(['debug'])
        self.assertTrue(check(image_of(debug, extra=['HV:NEWLINE=']), debug))
        self.assertTrue(check(image_of(debug, extra=['HV:WIRE:']), debug))  # a prefix of a registered text

    def test_build_option_lines(self):
        debug, smp = config_of_words(['debug', '-smp']), config_of_words(['debug', '+smp'])
        self.assertTrue(check(image_of(debug, extra=['HV:SMP:CPU=']), debug))
        self.assertTrue(check(image_of(debug, extra=['HV:EVT:FIXTURE:MODE=']), debug))
        self.assertEqual(check(image_of(smp), smp), [])
        quiet = config_of_words(['release', '+smp'])
        self.assertTrue(check(image_of(quiet, extra=['HV:SMP:CPU=']), quiet))

    def test_stop_lines_of_several_vcpus_follow_the_run_loop_only(self):
        lines = [(text, owner) for text, owner, condition in FAMILIES if condition == 'smp2']
        stops = [owner for text, owner in lines if text.startswith('HV:SMP:STOP:')]
        self.assertTrue(stops)
        self.assertEqual(set(stops), {ALWAYS})      # a stop line is never gated
        for words in (['release', '+smp2'], ['bench', '+smp2'], ['debug', '+smp2'], ['release', 'smp-fixture'],
                      ['release', 'smp-stress', 'noflush']):
            config = config_of_words(words)
            for text, owner in lines:      # a line of a component is there with that component only
                missing = [f'{text!r} ({owner}) is missing'] if owner == ALWAYS or config.switches[owner] else []
                self.assertEqual(check(image_of(config, without=[text]), config), missing, words)
        for words in (['release', '-smp'], ['debug', '-smp'], ['release', '+smp'], ['debug', '+smp']):
            config = config_of_words(words)
            for text, _ in lines:
                self.assertTrue(check(image_of(config, extra=[text]), config), (words, text))

    def test_the_matrix_builds_every_guest_and_fault_word(self):
        built = {word for words in MATRIX for word in words}
        self.assertEqual({*FIXTURES, *SMP_FIXTURES, *FAULTS, *SMP_FAULT_GUESTS, *PROBES, OBSERVE} - built, set())

    def test_names_and_lines(self):
        line = lambda *words: config_of_words(words).cfg_line()
        name = lambda *words: config_of_words(words).name()
        self.assertEqual(name('debug'), 'L1STOCKUEFI-debug.EFI')
        self.assertEqual(name('debug', 'profile-off'), 'L1STOCKUEFI-debug-profile-off.EFI')
        self.assertEqual(name('debug', 'event-fixture-negative'), 'L1STOCKUEFI-debug-event-fixture-negative.EFI')
        self.assertEqual(name('debug', '+smp'), 'L1STOCKUEFI-debug-smp1.EFI')
        self.assertEqual(name('release', '+profile'), 'L1STOCKUEFI-bench.EFI')
        self.assertEqual(name('bench', '-profile'), 'L1STOCKUEFI-release.EFI')
        self.assertEqual(name('release', '+event', '+npt'), 'L1STOCKUEFI-release-npt-on-event-on.EFI')
        self.assertEqual(name('debug', '+npt'), 'L1STOCKUEFI-debug.EFI')
        self.assertEqual(name('bench', '-boot', 'event-fixture-sti'), 'L1STOCKUEFI-bench-event-fixture-sti.EFI')
        self.assertEqual(name('release', '+boot'), 'L1STOCKUEFI-release-boot-on.EFI')
        self.assertEqual(name('release', 'profile-off'), 'L1STOCKUEFI-release.EFI')
        self.assertEqual(name('release', 'clock-fault'), 'L1STOCKUEFI-release-clock-fault.EFI')
        self.assertEqual(name('release', 'clock-fault', '+profile'), 'L1STOCKUEFI-bench-clock-fault.EFI')
        self.assertEqual(name('debug', 'clock-fault', '-cpu'), 'L1STOCKUEFI-debug-cpu-off-clock-fault.EFI')
        self.assertEqual(name('release', '+smp2'), 'L1STOCKUEFI-release.EFI')
        self.assertEqual(name('release', '-smp'), 'L1STOCKUEFI-release-smp0.EFI')
        self.assertEqual(name('bench', '+counters', '-smp', '-forced-exit'), 'L1STOCKUEFI-bench-counters-on-smp0-forced-exit-off.EFI')
        self.assertEqual(name('release', 'clock-fault', '-smp'), 'L1STOCKUEFI-release-clock-fault.EFI')
        self.assertEqual(name('release', CROSS), 'L1STOCKUEFI-release-clock-fault-cross-smp2.EFI')
        self.assertEqual(name('debug', 'event-fixture', '-smp'), 'L1STOCKUEFI-debug-event-fixture.EFI')
        self.assertEqual(name('debug', 'smp-fixture'), 'L1STOCKUEFI-debug-smp-fixture-smp2.EFI')
        self.assertEqual(name('release', 'smp-fixture-absent', '+smp2'),
                         'L1STOCKUEFI-release-smp-fixture-absent-smp2.EFI')
        self.assertEqual(name('debug', 'noflush', 'smp-fixture'), 'L1STOCKUEFI-debug-smp-fixture-noflush-smp2.EFI')
        self.assertEqual(config_of_name('L1STOCKUEFI-debug-smp-fixture-nokick-smp2.EFI').smp_fault, 'nokick')
        self.assertTrue(line('debug', 'smp-fixture').endswith(':FIX=%016X:SMP=%016X' % (4, 2)))
        self.assertTrue(line('release', 'smp-fixture', 'editlive').endswith(':FIX=%016X:SMP=%016X' % (0x42, 2)))
        self.assertEqual(name('release', 'smp-stress'), 'L1STOCKUEFI-release-smp-stress-smp2.EFI')
        self.assertEqual(name('debug', 'nokick', 'smp-stress'), 'L1STOCKUEFI-debug-smp-stress-nokick-smp2.EFI')
        self.assertEqual(config_of_name('L1STOCKUEFI-release-smp-stress-editlive-smp2.EFI').smp_fault, 'editlive')
        for words, fix in (((), 0x61), (('nokick',), 0x62), (('editlive',), 0x63), (('noflush',), 0x64),
                           (('dropevent',), 0x65), (('keepvector',), 0x66), (('nearflush',), 0x67)):
            self.assertTrue(line('release', 'smp-stress', *words).endswith(':FIX=%016X:SMP=%016X' % (fix, 2)))
        for word, fix in (('apstart-high', 0x71), ('apstart-pages', 0x72), ('apstart-io', 0x73),
                          ('apstart-real', 0x74)):
            self.assertEqual(name('debug', word), f'L1STOCKUEFI-debug-{word}-smp2.EFI')
            self.assertTrue(line('debug', word).endswith(':FIX=%016X:SMP=%016X' % (fix, 2)))
            self.assertEqual(config_of_name(f'L1STOCKUEFI-release-{word}-smp2.EFI').cfg_line(), line('release', word))
        for guest, tag, fix, smp in (('event-fixture', 'event-fixture-wrongfault', 0x91, 0),
                                     ('smp-fixture', 'smp-fixture-wrongfault-smp2', 0x94, 2)):
            self.assertEqual(name('debug', 'wrongfault', guest), f'L1STOCKUEFI-debug-{tag}.EFI')
            self.assertTrue(line('debug', guest, 'wrongfault').endswith(':FIX=%016X:SMP=%016X' % (fix, smp)))
            self.assertEqual(config_of_name(f'L1STOCKUEFI-release-{tag}.EFI').cfg_line(), line('release', guest, 'wrongfault'))
        self.assertEqual(name('release', 'disk-lost'), 'L1STOCKUEFI-release-disk-lost.EFI')
        self.assertEqual(name('release', 'disk-lost', '+profile'), 'L1STOCKUEFI-bench-disk-lost.EFI')
        self.assertEqual(config_of_name('L1STOCKUEFI-debug-cpu-off-disk-lost.EFI').fault, 'disk-lost')
        zero = '0' * 14
        on = '0' * 13 + '1'     # the forced exit's bit, 100h
        both = '0' * 13 + '3'   # and the guest reset's, 200h: every image without a fixture guest, in MASK only
        self.assertIn(f':MASK={both}00:DEF={on}00:OPT={zero}02:FIX={zero}20:', line('release', 'disk-lost'))
        self.assertEqual(name('release', 'dxe-core-changed'), 'L1STOCKUEFI-release-dxe-core-changed.EFI')
        self.assertEqual(config_of_name('L1STOCKUEFI-debug-dxe-core-changed.EFI').fault, 'dxe-core-changed')
        self.assertIn(f':MASK={both}00:DEF={on}00:OPT={zero}02:FIX={zero}80:', line('release', 'dxe-core-changed'))
        self.assertEqual(line('debug'), f'HV:CFG:V={zero}01:DEBUG={zero}01:MASK={both}FF:DEF={on}FF'
                                        f':OPT={zero}01:FIX={zero}00:SMP={zero}02')
        self.assertEqual(line('release'), f'HV:CFG:V={zero}01:DEBUG={zero}00:MASK={both}00:DEF={on}00'
                                          f':OPT={zero}02:FIX={zero}00:SMP={zero}02')
        self.assertEqual(line('release', '-smp'), line('release')[:-1] + '0')
        self.assertEqual(line('release', '+smp'), line('release')[:-1] + '1')
        self.assertTrue(line('bench', CROSS).endswith(f':MASK={both}80:DEF={on}00:OPT={zero}02:FIX={zero}11:SMP={zero}02'))
        self.assertIn(f':MASK={both}80:DEF={on}00:', line('bench'))
        self.assertIn(f':MASK={both}21:DEF={on}00:', line('release', '+npt', '+boot'))
        self.assertIn(f':MASK={zero}7F:DEF={zero}FF:OPT={zero}01:FIX={zero}02:', line('debug', 'profile-off', 'event-fixture-negative'))
        self.assertEqual(line('bench', 'clock-fault'), f'HV:CFG:V={zero}01:DEBUG={zero}00:MASK={both}80:DEF={on}00'
                                                       f':OPT={zero}02:FIX={zero}10:SMP={zero}00')
        self.assertIn(f':MASK={both}00:DEF={on}00:OPT={zero}02:FIX={zero}10:', line('release', 'clock-fault'))
        for words in (['fast'], ['debug', 'frob'], ['debug', '+frob'], ['debug', '+npt', '-npt'],
                      ['debug', 'event-fixture', 'event-fixture-sti'], ['debug', '+smp', 'event-fixture'],
                      ['bench', 'clock-fault', 'clock-fault'], ['bench', 'clock-fault', 'event-fixture'],
                      ['release', 'event-fixture-negative', 'clock-fault'], ['bench', 'clock-fault', '+smp'],
                      ['bench', 'clock-faults'], ['bench', '+clock-fault'], ['bench', 'clock-fault', '+smp2'],
                      ['release', CROSS, '-smp'], ['release', CROSS, '+smp'], ['release', CROSS, 'clock-fault'],
                      ['debug', CROSS, 'smp-fixture'], ['debug', CROSS, OBSERVE], ['release', CROSS, 'tsc-probe'],
                      ['release', 'disk-lost', 'disk-lost'], ['release', 'disk-lost', 'clock-fault'],
                      ['release', 'disk-lost', 'event-fixture'], ['release', 'disk-lost', '+smp'], ['release', '+disk-lost'],
                      ['release', 'dxe-core-changed', 'disk-lost'], ['release', 'dxe-core-changed', '+smp'],
                      ['release', 'dxe-core-changed', 'event-fixture'], ['release', 'tsc-probe', 'dxe-core-changed'],
                      ['release', 'dxe-core-changed', '+smp2'], ['debug', 'smp-fixture', 'dxe-core-changed'],
                      ['debug', 'smp-fixture', '+smp'], ['debug', 'smp-fixture', '-smp'], ['debug', '+smp', '+smp2'],
                      ['debug', 'event-fixture', '+smp2'], ['debug', 'nokick'], ['debug', 'smp-fixture-absent', 'nokick'],
                      ['debug', 'smp-fixture', 'nokick', 'noflush'], ['debug', 'smp-fixture', 'disk-lost'],
                      ['debug', 'smp-fixture', 'apstart-high'], ['debug', 'apstart-pages', '+smp'],
                      ['debug', 'apstart-io', 'noflush'], ['debug', 'apstart-high', OBSERVE],
                      ['release', 'disk-lost', '+smp2'],
                      ['release', 'tsc-probe', 'tsc-probe'], ['release', 'tsc-probe', 'event-fixture'],
                      ['release', 'tsc-probe-negative', 'clock-fault'], ['release', 'tsc-probe', 'disk-lost'],
                      ['release', 'tsc-probe', '+smp2'], ['debug', 'smp-fixture', 'tsc-probe'],
                      ['debug', 'smp-stress', '+smp'], ['debug', 'smp-stress', 'smp-fixture'],
                      ['debug', 'smp-stress', 'clock-fault'], ['debug', 'dropevent'],
                      ['debug', 'smp-fixture', 'dropevent'], ['debug', '+smp2', 'keepvector'],
                      ['release', 'smp-fixture', 'nearflush'], ['release', 'wrongfault'], ['debug', '+smp2', 'wrongfault'],
                      ['debug', 'smp-stress', 'wrongfault'], ['debug', 'event-fixture-negative', 'wrongfault'],
                      ['debug', 'event-fixture', 'nokick'], ['debug', 'smp-fixture', 'wrongfault', 'nokick']):
            self.assertRaises(ValueError, config_of_words, words)
        for bad in ('L1STOCKUEFI-debug-npt-on.EFI', 'L1STOCKUEFI-release-profile-on.EFI',
                    'L1STOCKUEFI-release-smp2.EFI', 'L1STOCKUEFI-release-clock-fault-smp0.EFI',
                    'L1STOCKUEFI-release-clock-fault-smp2.EFI', 'L1STOCKUEFI-release-clock-fault-cross.EFI',
                    'L1STOCKUEFI-debug-event-fixture-smp0.EFI', 'L1STOCKUEFI-debug-smp-fixture-smp0.EFI',
                    'L1STOCKUEFI-release-boot-off.EFI', 'L1STOCKUEFI-debug-event-fixture-smp1.EFI',
                    'L1STOCKUEFI-release-event-on-npt-on.EFI', 'L1STOCKRAM.EFI',
                    'L1STOCKUEFI-bench-clock-fault-smp1.EFI', 'L1STOCKUEFI-bench-event-fixture-clock-fault.EFI',
                    'L1STOCKUEFI-bench-clock-fault-event-fixture.EFI', 'L1STOCKUEFI-bench-clock-fault-cpu-on.EFI',
                    'L1STOCKUEFI-release-disk-lost-smp1.EFI', 'L1STOCKUEFI-release-clock-fault-disk-lost.EFI',
                    'L1STOCKUEFI-release-dxe-core-changed-smp1.EFI', 'L1STOCKUEFI-release-disk-lost-dxe-core-changed.EFI',
                    'L1STOCKUEFI-release-event-fixture-disk-lost.EFI', 'L1STOCKUEFI-debug-smp-fixture.EFI',
                    'L1STOCKUEFI-debug-smp-fixture-smp1.EFI', 'L1STOCKUEFI-debug-nokick-smp2.EFI',
                    'L1STOCKUEFI-debug-smp-fixture-absent-noflush-smp2.EFI',
                    'L1STOCKUEFI-debug-smp-fixture-dropevent-smp2.EFI',
                    'L1STOCKUEFI-release-smp-fixture-keepvector-smp2.EFI',
                    'L1STOCKUEFI-debug-smp-fixture-nearflush-smp2.EFI',
                    'L1STOCKUEFI-debug-event-fixture-smp2.EFI',
                    'L1STOCKUEFI-release-event-fixture-tsc-probe.EFI', 'L1STOCKUEFI-release-clock-fault-tsc-probe.EFI',
                    'L1STOCKUEFI-release-tsc-probe-smp1-negative.EFI', 'L1STOCKUEFI-release-tsc-probe-smp2.EFI'):
            self.assertRaises(ValueError, config_of_name, bad)

    def test_forced_exit_word(self):
        zero = '0' * 14
        for words, mask, default, name in (
                (['release'], 0x300, 0x100, 'release'), (['release', '+forced-exit'], 0x300, 0x100, 'release'),
                (['release', '-forced-exit'], 0x200, 0x100, 'release-forced-exit-off'),
                (['bench', '-forced-exit'], 0x280, 0x100, 'bench-forced-exit-off'),
                (['debug', '-forced-exit'], 0x2ff, 0x1ff, 'debug-forced-exit-off'),
                (['release', 'clock-fault'], 0x300, 0x100, 'release-clock-fault'),
                (['release', '+smp'], 0x300, 0x100, 'release-smp1'),
                (['release', '+smp', '-forced-exit'], 0x200, 0x100, 'release-smp1-forced-exit-off'),
                (['release', '-smp'], 0x300, 0x100, 'release-smp0'),
                (['release', '-smp', '-forced-exit'], 0x200, 0x100, 'release-smp0-forced-exit-off'),
                (['release', '+smp2'], 0x300, 0x100, 'release'),
                (['release', '+smp2', '-forced-exit'], 0x200, 0x100, 'release-forced-exit-off'),
                (['release', '+counters', '+smp2', '+forced-exit'], 0x340, 0x100, 'release-counters-on'),
                (['release', CROSS], 0x300, 0x100, 'release-clock-fault-cross-smp2'),
                # off by default: a fixture guest, a probe, the observation of the processor start
                (['debug', OBSERVE], 0x2ff, 0xff, 'debug-apstart-observe-smp2'),
                (['release', 'event-fixture'], 0, 0, 'release-event-fixture'),
                (['release', 'event-fixture', '+forced-exit'], 0x100, 0, 'release-event-fixture-forced-exit'),
                (['release', 'fexit-events'], 0, 0, 'release-fexit-events'),
                (['release', 'breakpoints'], 0, 0, 'release-breakpoints'),
                (['release', 'breakpoints', '+forced-exit'], 0x100, 0, 'release-breakpoints-forced-exit'),
                (['release', 'reset-fixture'], 0x200, 0, 'release-reset-fixture'),
                (['release', 'reset-fixture', '+forced-exit'], 0x300, 0, 'release-reset-fixture-forced-exit'),
                (['release', 'event-fixture', 'wrongfault'], 0, 0, 'release-event-fixture-wrongfault'),
                (['release', 'smp-fixture-storm'], 0, 0, 'release-smp-fixture-storm-smp2'),
                (['release', 'tsc-probe', '+smp'], 0, 0, 'release-tsc-probe-smp1'),
                (['debug', 'smp-fixture'], 0xff, 0xff, 'debug-smp-fixture-smp2')):
            config = config_of_words(words)
            self.assertIn(f':MASK={mask:016X}:DEF={default:016X}:', config.cfg_line(), words)
            self.assertEqual(config.name(), f'L1STOCKUEFI-{name}.EFI', words)
            self.assertEqual(config_of_name(config.name()).cfg_line(), config.cfg_line(), words)
        both = config_of_words(['release', '+forced-exit', 'tsc-probe-negative'])
        self.assertEqual(both.name(), 'L1STOCKUEFI-release-tsc-probe-negative-forced-exit.EFI')
        self.assertIn(f':FIX={zero}32:', both.cfg_line())
        self.assertRaises(ValueError, config_of_words, ['release', '+forced-exit', '-forced-exit'])
        for bad in ('release-forced-exit-off-smp1', 'release-forced-exit', 'release-smp1-forced-exit',
                    'release-event-fixture-forced-exit-off', 'release-smp2-forced-exit-off'):
            self.assertRaises(ValueError, config_of_name, f'L1STOCKUEFI-{bad}.EFI')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        self.assertIn('  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_FORCED_EXIT=1"\n', script)
        # build.cmd's default and the one hv_config.h prints as DEF name the same cases.
        self.assertIn('set "DEF_forced-exit=1"\nif defined STOCK_FIXTURE set "DEF_forced-exit=0"\n'
                      'if defined STOCK_PROBE set "DEF_forced-exit=0"\nif defined STOCK_OBSERVE set "DEF_forced-exit=0"\n', script)
        self.assertIn('#if defined(HV_EVENT_FIXTURE) || defined(HV_SMP_FIXTURE) || HV_SMP_STRESS || HV_TSC_PROBE || HV_FEXIT_EVENTS || \\\n'
                      '    HV_BREAKPOINTS || HV_RESET_FIXTURE || HV_APSTART_OBSERVE || HV_INPLACE\n#define HV_FORCED_EXIT_DEFAULT 0\n',
                      (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8'))

    def test_disk_cache_word(self):
        for words, mask, default, name in ((['release'], 0x700, 0x100, 'release'), (['debug'], 0x7ff, 0x1ff, 'debug'),
                                           (['release', '-forced-exit'], 0x600, 0x100, 'release-forced-exit-off'),
                                           (['release', '-smp'], 0x700, 0x100, 'release-smp0'),
                                           (['release', '-smp', '-forced-exit'], 0x600, 0x100, 'release-smp0-forced-exit-off')):
            config = config_of_words([*words, '+disk-cache'])
            self.assertEqual(config.name(), f'L1STOCKUEFI-{name}-disk-cache.EFI')
            self.assertIn(f':MASK={mask:016X}:DEF={default:016X}:', config.cfg_line())
            self.assertEqual(config_of_name(config.name()).cfg_line(), config.cfg_line())
            self.assertIn(f':MASK={mask & ~0x400:016X}:DEF={default:016X}:', config_of_words(words).cfg_line())
        self.assertRaises(ValueError, config_of_name, 'L1STOCKUEFI-release-disk-cache-forced-exit-off.EFI')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        self.assertIn('  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_DISK_CACHE=1"\n', script)

    def test_wire_word(self):
        for words, mask in ((['release', '-wire'], 0x1300), (['bench', '-wire'], 0x1380), (['debug', '-wire'], 0x13ff),
                            (['release', '-wire', '-forced-exit'], 0x1200), (['release', '-smp', '-wire'], 0x1300),
                            (['release', '+counters', '-wire'], 0x1340)):
            config, full = config_of_words(words), config_of_words([word for word in words if word != '-wire'])
            self.assertIn(f':MASK={mask:016X}:', config.cfg_line(), words)
            self.assertEqual(config_of_name(config.name()).cfg_line(), config.cfg_line())
            self.assertEqual(check(image_of(config), config), [])
            self.assertTrue(check(image_of(config, extra=['HV:WIRE:RCX=']), config))
            self.assertTrue(check(image_of(full, without=['HV:WIRE:LIMIT:ACCEPTED=']), full))
            for word in WIRE_WORDS:
                self.assertTrue(check(image_of(config) + word, config))
                self.assertTrue(check(image_of(full).replace(word, b''), full))
        self.assertEqual(config_of_words(['release', '-wire', '+smp', '-forced-exit']).name(),
                         'L1STOCKUEFI-release-smp1-wire-off-forced-exit-off.EFI')
        self.assertEqual(config_of_words(['debug', '-wire', '-smp', '-forced-exit', '+disk-cache']).name(),
                         'L1STOCKUEFI-debug-smp0-wire-off-forced-exit-off-disk-cache.EFI')
        self.assertRaises(ValueError, config_of_name, 'L1STOCKUEFI-release-forced-exit-off-wire-off.EFI')
        silent = config_of_words(['release', '+counters', '-wire'])
        self.assertTrue(check(image_of(silent, extra=['HV:FEXIT:HOLD:TSC=']), silent))
        self.assertEqual(config_of_words(['release', '+wire']).name(), 'L1STOCKUEFI-release.EFI')
        self.assertRaises(ValueError, config_of_words, ['release', 'smp-stress', '-wire'])
        self.assertRaises(ValueError, config_of_words, ['release', '+wire', '-wire'])
        header = (ROOT / 'firmware' / 'stock_hypercall.h').read_text(encoding='utf-8')
        for name, word in zip(('SENTINEL', 'ACCEPTED', 'REJECTED'), WIRE_WORDS):
            self.assertRegex(header, rf'#define HV_WIRE_{name}\s+0x{int.from_bytes(word, "little"):x}ull')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        self.assertIn('  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_WIRE=0"\n', script)

    def test_sources_agree_on_the_components(self):
        """hv_config.h bit order, build.cmd's component list and its cl flags name the same components."""
        header = (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8')
        bits = dict(re.findall(r'HvCfg(\w+)\s*=\s*1 << (\d+)', header))
        self.assertEqual(bits.pop('ForcedExit'), '8')  # not a component: a word of its own
        self.assertEqual(bits.pop('GuestReset'), '9')  # nor is this one: it follows from the guest
        self.assertEqual(bits.pop('DiskCache'), '10')  # nor this one
        self.assertEqual(bits.pop('TripleFaultReset'), '11')  # nor this one
        self.assertEqual(bits.pop('NoWire'), '12')     # the same
        self.assertEqual(bits.pop('Link'), '13')       # the same
        self.assertEqual(bits.pop('LinkShared'), '14') # the same
        self.assertEqual(bits.pop('Packets'), '15')    # the same
        self.assertEqual(bits.pop('TrapParts'), '16')  # the same
        self.assertEqual([name.lower() for name, bit in sorted(bits.items(), key=lambda item: int(item[1]))],
                         list(COMPONENTS))
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        self.assertEqual(re.search(r'set "STOCK_COMPONENTS=([a-z ]+)"', script).group(1).split(), list(COMPONENTS))
        flags = re.search(r'set "STOCK_FLAGS=(/DHV_BUILD_DEBUG=[^"]+)"', script).group(1)
        defines = ['HV_WITH_EXIT_PROFILE' if name == 'profile' else f'HV_DBG_{name.upper()}' for name in COMPONENTS]
        self.assertEqual(re.findall(r'/D(HV_(?:DBG_\w+|WITH_EXIT_PROFILE))=%SW_(\w+)%', flags),
                         list(zip(defines, COMPONENTS)))
        for define in defines:
            self.assertIn(f'#ifndef {define}\n', header)

    def test_sources_agree_on_the_multiprocessor_words(self):
        """build.cmd's words select the modes modelled here, and hv_config.h turns them into these FIX values."""
        header = (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        for word, mode in SMP_FIXTURES.items():
            self.assertIn(f'if /i "%WORD%"=="{word}" set "FIXTURE_MODE={mode}"', script)
        for word, mode in SMP_FAULTS.items():
            self.assertIn(f'if /i "%WORD%"=="{word}" set "SMP_FAULT={word}" & set "SMP_FAULT_MODE={mode}"', script)
        self.assertIn(f'if /i "%WORD%"=="{REG_FAULT}" set "SMP_FAULT={REG_FAULT}" & set "SMP_FAULT_MODE=reg"\n', script)
        self.assertIn('if "%STOCK_SMP_FAULT_MODE%"=="reg" set "SMP_FAULT_FLAG=/DHV_FAULT_REG=1"\n', script)
        self.assertIn(f'#if HV_FAULT_REG && defined(HV_EVENT_FIXTURE)\n#define HV_CFG_FIXTURE (0x{REG_FIX:x} + HV_EVENT_FIXTURE)\n'
                      f'#elif HV_FAULT_REG\n#define HV_CFG_FIXTURE (0x{REG_FIX + 3:x} + HV_SMP_FIXTURE)\n', header)
        self.assertIn('  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_SMP_STRESS=1"\n', script)
        for value in (1, 2):  # what the name says is what cl is told; refused_cases() checks the name
            self.assertIn(f'if "%SW_smp%"=="{value}" (\n  set "STOCK_FLAGS=%STOCK_FLAGS% /DHV_STOCK_SMP={value}"\n', script)
        self.assertIn(f'#elif HV_SMP_STRESS\n#define HV_CFG_FIXTURE (0x{STRESS_FIX:x} + HV_FAULT_SMP)\n', header)
        self.assertIn('#elif HV_FAULT_SMP\n#define HV_CFG_FIXTURE (0x40 + HV_FAULT_SMP)\n', header)
        self.assertIn('#elif defined(HV_SMP_FIXTURE)\n#define HV_CFG_FIXTURE (3 + HV_SMP_FIXTURE)\n', header)
        self.assertIn('#elif defined(HV_SMP_FIXTURE) && HV_SMP_FIXTURE > 2\n#define HV_CFG_FIXTURE (0x6e + HV_SMP_FIXTURE)\n',
                      header)
        modes = dict(re.findall(r'if "%STOCK_FIXTURE_MODE%"=="(\d+)" set "SMP_GUEST=(\d)"', script))
        self.assertEqual({int(mode): 0x6e + int(guest) for mode, guest in modes.items() if int(guest) > 2}, APSTART_FIX)

    def test_a_fixture_guest_keeps_its_own_define_with_the_forced_exit(self):
        """build.cmd has one variable for ml64's define, and +forced-exit writes it last: not for a guest that has its own."""
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        own = dict(re.findall(r'^if "%SMP_GUEST%"=="(\w+)" set "EXTRA_ASM_FLAGS=/D(\w+)"$', script, re.M))
        self.assertEqual(own, {'2': 'SMP_FIXTURE_ABSENT', '7': 'SMP_FIXTURE_STORM'})
        rule, = re.findall(r'^if "%SW_forced-exit%"=="1" if defined SMP_GUEST (.*)set "EXTRA_ASM_FLAGS=/DSMP_FIXTURE_FEXIT"$',
                           script, re.M)
        self.assertEqual(set(re.findall(r'if not "%SMP_GUEST%"=="(\w+)" ', rule)), {*own, 'stress'})

    def test_no_two_images_share_a_fix_value(self):
        """hv_config.h: a value of HV_CFG_FIXTURE, the FIX field of the HV:CFG line, names one kind of image."""
        header = (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8')

        def upto(name, least=1):  # up to the greatest value that the header's own range check admits
            return range(least, int(re.search(rf'^#if {name} < \d+ \|\| {name} > (\d+)$', header, re.M)[1]) + 1)

        # What a build can give the selector of each expression. An expression that is not here has to be a number.
        selected = {
            'HV_EVENT_FIXTURE': FIXTURES.values(),
            '(0x90 + HV_EVENT_FIXTURE)': (1,),        # HV_FAULT_REG: guest 1 of either kind
            '(0x93 + HV_SMP_FIXTURE)': (1,),
            '(3 + HV_SMP_FIXTURE)': (1, 2),           # from 3 on the branch below it
            '(0x6e + HV_SMP_FIXTURE)': upto('HV_SMP_FIXTURE', 3),
            '(0x40 + HV_FAULT_SMP)': range(1, 4),     # from 4 on the stress guest only
            '(0x61 + HV_FAULT_SMP)': upto('HV_FAULT_SMP', 0),
            '(0x30 + HV_TSC_PROBE)': upto('HV_TSC_PROBE'),
            '(0x50 + HV_FEXIT_EVENTS)': upto('HV_FEXIT_EVENTS'),
            '(0xa0 + HV_BREAKPOINTS)': upto('HV_BREAKPOINTS'),
            '(0xb0 + HV_RESET_FIXTURE)': upto('HV_RESET_FIXTURE'),
            '(0xa2 + HV_IP_LINK)': upto('HV_IP_LINK'),
            '(0xbc + HV_IP_LINK_START)': range(1, 3),  # 3 has a line of its own
            '(0xc2 + HV_IP_BREAKPOINT)': upto('HV_IP_BREAKPOINT'),
            '(0xc7 + HV_IP_ORDERS)': range(1, 5),     # 5 has a line of its own
            '(0x75 + HV_IP_ORDERS)': upto('HV_IP_ORDERS', 6),
            '(0x80 + HV_IP_PACKETS)': range(1, 6),    # 6 has a line of its own
            '(0x86 + HV_IP_LINK)': range(1, 3),       # with HV_IP_PACKETS = 1; from 3 on not built with it
            '(0x6b + HV_IP_LINK)': range(1, 3),       # HV_UNIT_PORT
            '(0x60 + HV_IP_IOMMU)': range(8, 12),     # its negatives
            '(0xcb + HV_IP_VIEW)': range(1, 5),       # 5 has a line of its own
            '(0xb8 + HV_IP_TRACK)': range(1, 5),      # 5 has a line of its own
            '(0xb5 + HV_IP_COPY)': upto('HV_IP_COPY'),
            '(0x98 + HV_IP_TRAP)': range(1, 4),       # 4 has a line of its own
            '(0x75 + HV_IP_CALLS)': upto('HV_IP_CALLS'),
            '(0x8c + HV_IP_IOMMU)': range(1, 4),      # from 4 on in the two branches above it
            '(0x93 + HV_IP_IOMMU)': range(4, 6),
            '(0x78 + HV_IP_IOMMU)': range(6, 8),      # from 8 on with HV_UNIT_PORT only
            '(0x78 + HV_IP_ASK_CPU)': upto('HV_IP_ASK_CPU'),
            '(0xbf + HV_IP_NET)': range(1, 3),        # 3 and 4 have a line of their own
            '(0xd0 + HV_FAULT_IP)': range(17),        # from 17 on the branch below it
            '(0xea + HV_FAULT_IP)': range(17, 19),    # 19 has two lines of its own
            '(0xe2 + HV_FAULT_GUEST)': upto('HV_FAULT_GUEST', 0),
            '(0xe8 + HV_IP_HIDE_OPEN)': upto('HV_IP_HIDE_OPEN', 0),
            '(0xea + HV_IP_DELIVERY)': upto('HV_IP_DELIVERY'),
            '(0x88 + HV_IP_DELIVERY)': upto('HV_IP_DELIVERY'),  # HV_IP_SCREEN
            '(0xf0 + HV_IP_REFUSE)': range(1, 8),     # 8 has a line of its own
            '(0xf8 + HV_IP_PAGE_FAULT)': upto('HV_IP_PAGE_FAULT'),
        }
        fixes = []
        for expression in re.findall(r'^#define HV_CFG_FIXTURE (\([^)\n]*\)|\w+)', header, re.M):
            if expression in selected:
                base = re.match(r'\((\w+) \+ ', expression)
                fixes += [(int(base[1], 0) if base else 0) + value for value in selected[expression]]
            else:
                fixes.append(int(expression, 0))
        self.assertEqual(sorted({fix for fix in fixes if fixes.count(fix) > 1}), [])

    def test_sources_agree_on_the_fault_words(self):
        """build.cmd's words, their cl flags and the FIX values in hv_config.h are the ones modelled here."""
        header = (ROOT / 'firmware' / 'hv_config.h').read_text(encoding='utf-8')
        script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
        for word, (fix, define, _) in FAULTS.items():
            value = 2 if word == CROSS else 1
            self.assertIn(f'#elif {define}{" == 2" if value == 2 else ""}\n#define HV_CFG_FIXTURE 0x{fix:x}\n', header)
            self.assertIn(f'#ifndef {define}\n#define {define} 0\n', header)
            self.assertIn(f'if /i "%WORD%"=="{word}" set "FAULT={word}"', script)
            self.assertIn(f'  set "STOCK_TAG=%STOCK_TAG%-{word}"\n  set "STOCK_FLAGS=%STOCK_FLAGS% /D{define}={value}"\n',
                          script)


def main():
    if len(sys.argv) == 1:
        return unittest.main()
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('images', nargs='*', type=Path, help='L1STOCKUEFI-<tag>.EFI files')
    parser.add_argument('--matrix', action='store_true', help='build and check every preset and single switch')
    parser.add_argument('--inputs', type=Path, default=ROOT / 'build', help='directory holding tools, w01 and w01_pin.h')
    args = parser.parse_args()
    good = all([check_file(path) for path in args.images])
    if args.matrix:
        good &= matrix(args.inputs)
    print('PASS' if good else 'FAIL')
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
