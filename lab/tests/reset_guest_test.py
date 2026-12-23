"""Replay of firmware/reset_guest.asm, the guest of the images reset-fixture[-kbc|-port92|-shutdown|-poweroff].

The assembled guest runs in an emulator; the test plays the ports. Checked for each way: the line it
prints, the exact port writes in their order (and no other), and that it says so and halts when nothing
happens. For the triple fault: the INT3 is reached with an IDT that covers vectors 3, 8 and 11, all three
gates 64-bit interrupt gates that are not present. How a processor shuts down is not shown here.

Needs unicorn, and ml64 on PATH or a current build/reset_guest_test.obj.
Run from the checkout root: python -B lab/tests/reset_guest_test.py
"""
import pathlib
import struct
import sys

from unicorn import Uc, UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_INSN, UC_MODE_64
from unicorn.x86_const import (UC_X86_INS_IN, UC_X86_INS_OUT, UC_X86_REG_IDTR, UC_X86_REG_RCX, UC_X86_REG_RIP,
                               UC_X86_REG_RSP)

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from stock_tsc_probe_guest_test import assemble, load_coff  # noqa: E402

SRC, OBJ = pathlib.Path('firmware/reset_guest.asm'), pathlib.Path('build/reset_guest_test.obj')
CODE, STACK = 0x1000000, 0x1100000
STILL = 'RESET:FIXTURE:FAIL:STILL RUNNING\r\n'
WAYS = {
    1: [(0xcf9, 1, 2), (0xcf9, 1, 6)],
    2: [(0x64, 1, 0xfe)],
    3: [(0x92, 1, 3)],
    4: [],
    5: [(0xcf8, 4, 0x8000f840), (0xcfc, 4, 0x600), (0xcf8, 4, 0x8000f844), (0xcfc, 1, 0x80),
        (0x604, 2, 0x1c00), (0x604, 2, 0x3c00)],
}


def run(blob, way, entry=0):
    """(serial text, other port writes, address of the instruction it ended at, emulator)."""
    uc = Uc(UC_ARCH_X86, UC_MODE_64)
    uc.mem_map(CODE, 0x1000)
    uc.mem_map(STACK, 0x1000)
    uc.mem_write(CODE, blob)
    uc.reg_write(UC_X86_REG_RCX, way)
    uc.reg_write(UC_X86_REG_RSP, STACK + 0x1000)
    serial, writes, steps = [], [], [0]

    def port_out(uc, port, size, value, data):
        if port == 0x3f8:
            assert size == 1
            serial.append(chr(value & 0xff))
        else:
            writes.append((port, size, value & ((1 << 8 * size) - 1)))

    def port_in(uc, port, size, data):
        assert (port, size) == (0x92, 1)
        return 2

    def instruction(uc, address, size, data):
        steps[0] += 1
        assert steps[0] < 5000, 'the guest does not end'
        if bytes(uc.mem_read(address, 1)) in (b'\xf4', b'\xcc'):  # HLT, INT3
            uc.emu_stop()

    uc.hook_add(UC_HOOK_INSN, port_out, None, 1, 0, UC_X86_INS_OUT)
    uc.hook_add(UC_HOOK_INSN, port_in, None, 1, 0, UC_X86_INS_IN)
    uc.hook_add(UC_HOOK_CODE, instruction)
    uc.emu_start(CODE + entry, CODE + 0x1000)
    return ''.join(serial), writes, uc.reg_read(UC_X86_REG_RIP), uc


def main():
    problem = assemble(SRC, OBJ)
    if problem:
        print(problem)
        return 77
    text, names = load_coff(OBJ.read_bytes(), 'RfStart', 'RfEnd')
    blob = text[names['RfStart']:names['RfEnd']]
    assert len(blob) <= 0x1000, 'the guest fills more than one page'
    for way, expected in WAYS.items():
        serial, writes, at, uc = run(blob, way)
        first = f'RESET:FIXTURE:WAY={way}\r\n'
        assert writes == expected, (way, writes)
        if way != 4:
            assert serial == first + STILL and uc.mem_read(at, 1) == b'\xf4', (way, serial)
            continue
        assert serial == first and uc.mem_read(at, 1) == b'\xcc', (way, serial)
        _, base, limit, _ = uc.reg_read(UC_X86_REG_IDTR)
        assert limit == 12 * 16 - 1 and STACK <= base < STACK + 0x1000
        for vector in (3, 8, 11):
            low, high = struct.unpack('<QQ', uc.mem_read(base + 16 * vector, 16))
            assert low >> 40 & 0x9f == 0x0e and low >> 16 & 0xffff == 8 and not high, (vector, hex(low))
    serial, writes, at, uc = run(blob, 1, names['RfTrap'] - names['RfStart'])
    assert serial == 'RESET:FIXTURE:FAIL:TRAP\r\n' and not writes and uc.mem_read(at, 1) == b'\xf4'
    gates = text[names['RfGates']:names['RfGatesEnd']]
    assert gates == struct.pack('<II', 0xffffffff, names['RfTrap'] - names['RfStart'])
    print('PASS reset_guest: five ways, their port writes, the not-present IDT, and what it says when nothing happens')
    return 0


if __name__ == '__main__':
    sys.exit(main())
