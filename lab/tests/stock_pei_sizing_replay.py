"""Replay pinned PlatformPei sizing and Q35 window setup against the board, not a VM.

Requires an x64 C compiler, cffi, unicorn 2.1.4, and the #363 build/w01 input.
CFFI caches its local board binding under build. No network or physical I/O.
"""
from hashlib import sha256
from pathlib import Path
import re
import struct
import sys
import unittest
from uuid import UUID

from cffi import FFI
import unicorn as uc
from unicorn import x86_const as x86

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'firmware'))
import stock_pei_layout as layout

# Initial XIP addresses, verified against CODE_SHA256. These are host-test
# entry points only: neither addresses nor instruction bytes authorize I/O.
LOW, HIGH = 0x8421de, 0x83e53e
PEI_SERVICES, REP_INSB = 0x8375e0, 0x847b00
PLATFORM_GUID = UUID('dec9b486-1f16-47c7-8f68-df1a41888ba5').bytes_le


def local_headers(name):
    """Return `name` and every firmware header it reaches through quoted includes."""
    found, pending = set(), [name]
    while pending:
        header = pending.pop()
        path = ROOT / 'firmware' / header
        if header not in found and path.is_file():
            found.add(header)
            pending += re.findall(r'^\s*#\s*include\s+"([^"]+)"',
                                  path.read_text(encoding='utf-8'), re.MULTILINE)
    return sorted(found)


class SizingReplay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        """Authenticate before interpreting any code; compile the actual board."""
        with (ROOT / 'build/w01/W01CODE.FD').open('rb') as source:
            code = source.read(layout.FILES[0][1] + 1)
        if len(code) != layout.FILES[0][1] or layout.digest(code) != layout.CODE_SHA256:
            raise ValueError('wrong stock CODE')
        pei, _ = layout._extract(memoryview(code)[:layout.SEC_OFFSET])
        # CFFI loads an existing extension by module name before rebuilding it.
        # Include transitive local header identities in that name's source key.
        headers = local_headers('stock_pei_ports.h')
        header_key = ' '.join(sha256((ROOT / 'firmware' / f).read_bytes()).hexdigest()
                              for f in headers)
        cls.pei = bytes(pei)
        cls.ffi = FFI()
        cls.ffi.cdef('int cold(int bound); int bus(unsigned short, unsigned, int, unsigned int *);'
                     'int mmio_read(unsigned int gpa, unsigned int *value); unsigned int cursor(void);\n'
                     '#define STOCK_RAMFB_ITEM ...\n#define STOCK_RAMFB_BYTES ...\n'
                     '#define STOCK_ACPI_TABLES_ITEM ...\n#define STOCK_ACPI_LOADER_ITEM ...\n')
        cache = ROOT / 'build/stock-sizing-cffi'
        cache.mkdir(parents=True, exist_ok=True)
        cls.board = cls.ffi.verify(f'/* {header_key} */\n' + '''
            #include <stdint.h>
            /* UEFI 2.11 §2.3.1 base types the board headers expect from the EFI prelude. */
            typedef unsigned char BOOLEAN;
            typedef uint8_t UINT8;
            typedef uint16_t UINT16;
            typedef uint32_t UINT32;
            typedef uint64_t UINT64;
            typedef uintptr_t UINTN;
            #define FALSE 0
            #define TRUE 1
            #include "stock_pei_ports.h"
            static StockPeiPorts board;
            static Q35LowRam owner;
            static StockXapic apic = STOCK_XAPIC_COLD;
            int cold(int bound) {
                owner = (Q35LowRam){0};
                board = (StockPeiPorts)STOCK_PEI_COLD(&owner);
                if (stock_acpi_build(board.vcpus)) return 0; /* as stock_board_cold() does */
                return !bound || q35_low_ram_bind(&owner, UINT64_C(0x100000000), Q35_LOW_DRAM_BYTES);
            }
            int bus(unsigned short port, unsigned width, int input, unsigned int *value) {
                return stock_pei_port(&board,port,width,input,value);
            }
            int mmio_read(unsigned int gpa, unsigned int *value) {
                return stock_pei_mmio(&board,&apic,gpa,4,1,value);
            }
            unsigned int cursor(void) { return board.offset; }
        ''', include_dirs=[str(ROOT / 'firmware')], tmpdir=str(cache),
            depends=[str(ROOT / 'firmware' / f) for f in headers],
            extra_compile_args=['/std:c11'] if sys.platform == 'win32' else ['-std=c11'])

    def setUp(self):
        """Supply the minimum PEI Services and GUID HOB state, not a handoff result."""
        self.cpu = cpu = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        cpu.ctl_set_cpu_model(x86.UC_CPU_X86_EPYC)
        cpu.mem_map(layout.PEI_BASE, len(self.pei), uc.UC_PROT_READ | uc.UC_PROT_EXEC)
        cpu.mem_write(layout.PEI_BASE, self.pei)
        cpu.mem_map(0x800000, 0x30000, uc.UC_PROT_READ | uc.UC_PROT_WRITE)
        private_ps, idt, hob = 0x818000, 0x819008, 0x81a000
        guid_hob = hob + 56
        end = guid_hob + 192
        self.info = guid_hob + 24
        cpu.reg_write(x86.UC_X86_REG_IDTR, (0, idt, 0x7ff, 0))
        cpu.mem_write(idt-8, struct.pack('<Q', private_ps))
        # Linked PeiCore's GetHobList checks the PeiC signature and reads the
        # private HOB pointer at Ps+0xc0. Its actual services table runs here.
        cpu.mem_write(private_ps-8, struct.pack('<QQ', 0x43696550, PEI_SERVICES))
        cpu.mem_write(private_ps+0xc0, struct.pack('<Q', hob))
        cpu.mem_write(hob, struct.pack('<HHIII5Q', 1, 56, 0, 9, 0, 0x820000, hob,
                                       0x820000, end+8, end))
        cpu.mem_write(guid_hob, struct.pack('<HHI16s', 4, 192, 0, PLATFORM_GUID))
        cpu.mem_write(end, struct.pack('<HHI', 0xffff, 8, 0))
        cpu.mem_write(self.info+0x18, struct.pack('<H', 0x29c0))
        self.trace = []
        self.refused = None
        self.fifo_seen = False
        cpu.hook_add(uc.UC_HOOK_INSN, self.input_port, None, 1, 0, x86.UC_X86_INS_IN)
        cpu.hook_add(uc.UC_HOOK_INSN, self.output_port, None, 1, 0, x86.UC_X86_INS_OUT)
        cpu.hook_add(uc.UC_HOOK_CODE, self.fifo, None, REP_INSB, REP_INSB)

    def fifo(self, cpu, ip, size, context):
        self.fifo_seen = True

    def port(self, input_, port, size, value):
        """Stop on the first refused transaction; never substitute host I/O."""
        data = self.ffi.new('unsigned int *', value)
        if not self.board.bus(port, size, input_, data):
            self.refused = (input_, port, size)
            self.cpu.emu_stop()
        else:
            self.trace.append((input_, port, size, data[0]))
        return data[0]

    def input_port(self, cpu, port, size, context):
        return self.port(True, port, size, 0)

    def output_port(self, cpu, port, size, value, context):
        self.port(False, port, size, value)

    def call(self, entry):
        sp, end = 0x81ff08, 0x836fff
        self.cpu.mem_write(sp, struct.pack('<Q', end))
        self.cpu.reg_write(x86.UC_X86_REG_RSP, sp)
        self.cpu.reg_write(x86.UC_X86_REG_RCX, self.info)
        self.cpu.emu_start(entry, end, count=12000)
        if self.refused is None:
            self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RIP), end, 'did not return')
        return self.cpu.reg_read(x86.UC_X86_REG_RAX)

    def served(self, item):
        """Bytes the board delivers for fw_cfg `item` before its cursor stops at EOF."""
        value = self.ffi.new('unsigned int *', item)
        self.assertTrue(self.board.bus(0x510, 2, 0, value))
        length = -1
        while length != self.board.cursor():
            length = self.board.cursor()
            self.assertTrue(self.board.bus(0x511, 1, 1, value))
        return length

    def test_cold_pio_fallback(self):
        """PlatformPei finds no `etc/e820` in the file directory and sizes RAM from CMOS."""
        self.assertTrue(self.board.cold(1))
        self.call(LOW)
        self.assertIsNone(self.refused)
        self.assertEqual(struct.unpack('<I', self.cpu.mem_read(self.info+0x2c, 4))[0], 2**31)
        self.assertEqual(self.call(HIGH), 0)
        self.assertIsNone(self.refused)
        self.assertTrue(self.fifo_seen)
        # fw_cfg: signature, revision, then the file directory (item 0x19).
        head = []
        for item, payload in [(0, b'QEMU'), (1, b'\x01\0\0\0'), (0x19, b'')]:
            head.append((False, 0x510, 2, item))
            head.extend((True, 0x511, 1, b) for b in payload)
        cmos = []
        for reg, byte in [(0x34, 0), (0x35, 0x7f), (0x5d, 0), (0x5c, 0), (0x5b, 0)]:
            cmos.extend([(False, 0x70, 1, reg), (True, 0x71, 1, byte)])
        self.assertEqual(self.trace[:len(head)], head)
        self.assertEqual(self.trace[-len(cmos):], cmos)
        reads = self.trace[len(head):-len(cmos)]
        self.assertEqual({op[:3] for op in reads}, {(True, 0x511, 1)})
        directory = bytes(op[3] for op in reads)
        # QEMU fw_cfg: big-endian count, then 64-byte size/select/reserved/name entries.
        count = int.from_bytes(directory[:4], 'big')
        self.assertEqual(len(directory), 4 + 64 * count)
        entries = {}
        for size, item, name in struct.iter_unpack('>IH2x56s', directory[4:]):
            entries[name.rstrip(b'\0')] = (item, size)
        self.assertNotIn(b'etc/e820', entries, 'RAM would be sized from e820, not CMOS')
        self.assertEqual(count, 3)
        items = {b'etc/ramfb': self.board.STOCK_RAMFB_ITEM,
                 b'etc/acpi/tables': self.board.STOCK_ACPI_TABLES_ITEM,
                 b'etc/table-loader': self.board.STOCK_ACPI_LOADER_ITEM}
        self.assertEqual(entries, {name: (item, self.served(item)) for name, item in items.items()})
        self.assertEqual(entries[b'etc/ramfb'][1], self.board.STOCK_RAMFB_BYTES)

    def test_unbound_board_does_not_report_memory(self):
        self.assertTrue(self.board.cold(0))
        self.call(LOW)
        self.assertEqual(self.refused, (False, 0x510, 2))
        self.assertEqual(self.trace, [])
        self.assertEqual(self.cpu.mem_read(self.info+0x2c, 4), bytes(4))

    def test_linked_q35_window_setup(self):
        """The unmodified calls must enable both windows, not merely return."""
        for did in (0x1237, 0x29c0):
            with self.subTest(host_bridge=hex(did)):
                self.assertTrue(self.board.cold(1))
                value = self.ffi.new('unsigned int *', 0x8000f840)
                self.assertTrue(self.board.bus(0xcf8, 4, 0, value))
                value[0] = 0x601
                self.assertTrue(self.board.bus(0xcfc, 4, 0, value))
                self.cpu.mem_write(self.info+0x18, struct.pack('<H', did))
                self.cpu.reg_write(x86.UC_X86_REG_R14, self.info)
                self.cpu.reg_write(x86.UC_X86_REG_RSP, 0x81fe00)
                self.cpu.reg_write(x86.UC_X86_REG_EFLAGS, 0x202)
                self.trace.clear()
                # Enter at the HOB DID comparison; stop before the next PCD call.
                self.cpu.emu_start(0x845a15, 0x845a5c, count=2000)
                self.assertIsNone(self.refused)
                self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RIP), 0x845a5c)
                if did == 0x1237:
                    self.assertEqual(self.trace, [])
                else:
                    self.assertEqual([v for inp, port, size, v in self.trace
                                      if (inp, port, size) == (False, 0xcfc, 4)],
                                     [0xfed1c001, 0, 0, 0xe0000001])
                for gpa, expected in [(0xfed1f410, 0x20), (0xe00f8040, 0x601)]:
                    value[0] = 0xbaddecaf
                    self.assertEqual(bool(self.board.mmio_read(gpa, value)), did == 0x29c0)
                    self.assertEqual(value[0], expected if did == 0x29c0 else 0xbaddecaf)


if __name__ == '__main__':
    unittest.main()
