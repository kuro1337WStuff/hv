"""Offline #363 SEC-entry witness controls. No reset, paging, SVM, or PEI run.

Replay the 32-bit BFV search and the separate non-TDX x64 SEC entry from
pinned CODE. Zeroed L1 memory is not evidence of guest initialization.
"""
from pathlib import Path
import sys
import unittest

import unicorn as uc
from unicorn import x86_const as x86

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'firmware'))
import stock_pei_layout as layout
import w01_media as media

ENTRY, STORE, AFTER_STORE, C_ENTRY = 0xfffd44d4, 0xfffd4512, 0xfffd4515, 0xfffd238b
BASE, END, PAGE = 0x814000, 0x820000, 4096
PATTERN = bytes.fromhex('a5 5a a5 5a a5 5a a5 5a')


class SecEntryReplay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        """Bind host replay addresses to the authenticated stock SEC executable."""
        cls.code = (ROOT / 'build/w01/W01CODE.FD').read_bytes()
        if layout.digest(cls.code) != layout.CODE_SHA256 or media.inspect_code(cls.code) != ENTRY:
            raise ValueError('wrong stock SEC input')

        # Top-down VTF search, stop after MOV EBP,EAX and before its return
        # jump. Carry forward the observed register, not the expected base.
        search = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_32)
        search.mem_map(media.CODE_BASE, len(cls.code), uc.UC_PROT_READ | uc.UC_PROT_EXEC)
        search.mem_write(media.CODE_BASE, cls.code)
        search.emu_start(0xfffff450, 0xfffff4c2, count=8192)
        if search.reg_read(x86.UC_X86_REG_EIP) != 0xfffff4c2:
            raise ValueError('pinned BFV search did not return')
        cls.bfv = search.reg_read(x86.UC_X86_REG_EBP)
    def setUp(self):
        """Supply only the non-TDX work byte, BFV argument and guarded RAM."""
        self.cpu = cpu = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        bfv = self.bfv
        self.assertEqual(bfv, 0xfffcc000)
        cpu.mem_map(bfv, 2**32-bfv, uc.UC_PROT_READ | uc.UC_PROT_EXEC)
        cpu.mem_write(bfv, self.code[media.SEC_OFFSET:])
        cpu.mem_map(0x80b000, PAGE, uc.UC_PROT_READ)
        cpu.mem_map(BASE-PAGE, END-BASE+2*PAGE, uc.UC_PROT_READ | uc.UC_PROT_WRITE)
        cpu.mem_write(BASE-8, b'before!!')
        cpu.mem_write(END, b'after!!!')
        cpu.reg_write(x86.UC_X86_REG_RBP, bfv)
        cpu.reg_write(x86.UC_X86_REG_EFLAGS, 2 | (1 << 10))  # SEC must clear DF.

    def test_pattern_before_stack_use(self):
        self.cpu.emu_start(ENTRY, AFTER_STORE, count=8192)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RIP), AFTER_STORE)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RCX), 0)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RDI), END)
        self.assertEqual(self.cpu.mem_read(BASE-8, END-BASE+16),
                         b'before!!' + PATTERN*((END-BASE)//8) + b'after!!!')
        self.cpu.emu_start(AFTER_STORE, C_ENTRY, count=16)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RIP), C_ENTRY)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RCX), 0xfffcc000)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RDX), END)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RSP), END-0x28)
        self.assertEqual(int.from_bytes(self.cpu.mem_read(END-0x28, 8), 'little'), 0xfffd452a)

    def test_partial_store_is_not_completion(self):
        self.cpu.mem_protect(END-PAGE, PAGE, uc.UC_PROT_READ)
        with self.assertRaises(uc.UcError) as fault:
            self.cpu.emu_start(ENTRY, AFTER_STORE, count=8192)
        self.assertEqual(fault.exception.errno, uc.UC_ERR_WRITE_PROT)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RIP), STORE)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RDI), END-PAGE)
        self.assertEqual(self.cpu.reg_read(x86.UC_X86_REG_RCX), PAGE//8)
        self.assertEqual(self.cpu.mem_read(END-PAGE-8, 16), PATTERN + bytes(8))


if __name__ == '__main__':
    unittest.main()
