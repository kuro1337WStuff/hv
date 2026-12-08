"""Host-only stock PEI shadow controls. Requires staged CODE, pefile and Unicorn."""
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
import tempfile
import sys
import unittest

import pefile
import unicorn as uc
from unicorn import x86_const as x

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'lab'))
import stock_pei_shadow as shadow


def load_independently(src, base):
    """Use pefile's loader and serializer, not the verifier's expected bytes."""
    pe = pefile.PE(data=bytes(src))
    pe.relocate_image(base)
    return bytes(pe.write()).ljust(shadow.SPAN_BYTES, b'\0')


class ShadowReplay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.code = (ROOT / 'build/w01/W01CODE.FD').read_bytes()
        cls.src = shadow.original(cls.code)
        cls.base = 0x7ff74000  # One earlier host model; not a runtime admission address.
        cls.sample = load_independently(cls.src, cls.base)

    @classmethod
    def allocate(cls, free_top):
        """Execute the linked PeiAllocatePages service on a fresh, authored PHIT.
        No allocation HOB is supplied. Fetch the service from the pinned table
        and inspect both its returned GPA and the new guest-produced record."""
        cpu = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        cpu.mem_map(0x830000, 0x8000, uc.UC_PROT_READ | uc.UC_PROT_EXEC)
        cpu.mem_write(shadow.PREFERRED, bytes(cls.src))
        rw = uc.UC_PROT_READ | uc.UC_PROT_WRITE
        cpu.mem_map(0x300000, 0x6000, rw)
        hob, ps, idt, out, sp = 0x1800000, 0x301008, 0x302008, 0x303000, 0x304f08
        cpu.mem_map(hob, 4096, rw)
        cpu.mem_write(hob, struct.pack('<HHIII5Q', 1,56,0,9,0, free_top,hob,
                                       free_top,hob+64,hob+56) + struct.pack('<HHI', 0xffff,8,0))
        cpu.reg_write(x.UC_X86_REG_IDTR, (0,idt,0x7ff,0))
        cpu.mem_write(idt-8, struct.pack('<Q', ps))
        table = shadow.PREFERRED + 0x74a0
        cpu.mem_write(ps-8, struct.pack('<QQ', 0x43696550, table))
        cpu.mem_write(ps+0xc0, struct.pack('<Q', hob))
        cpu.mem_write(ps+0xc9, bytes([1]))  # PeiMemoryInstalled; no bins.
        stop = shadow.PREFERRED + 0x240
        cpu.mem_write(sp, struct.pack('<Q', stop))
        for r, v in ((x.UC_X86_REG_RCX,ps), (x.UC_X86_REG_RDX,3), (x.UC_X86_REG_R8,8),
                     (x.UC_X86_REG_R9,out), (x.UC_X86_REG_RSP,sp)):
            cpu.reg_write(r,v)
        entry = int.from_bytes(cpu.mem_read(table+0x78, 8), 'little')
        cpu.emu_start(entry, stop, count=12000)
        if cpu.reg_read(x.UC_X86_REG_RIP) != stop or cpu.reg_read(x.UC_X86_REG_RAX) != 0:
            raise ValueError('linked PeiAllocatePages did not return EFI_SUCCESS')
        end = int.from_bytes(cpu.mem_read(hob+48,8), 'little')
        if not hob+56 <= end <= hob+4096-8:
            raise ValueError('linked allocator returned invalid HOB bounds')
        return int.from_bytes(cpu.mem_read(out,8),'little'), hob, bytes(cpu.mem_read(hob,end+8-hob))

    def test_guest_allocator_record_not_just_matching_bytes(self):
        base, where, hobs = self.allocate(self.base + shadow.SPAN_BYTES)
        self.assertEqual(base, self.base)
        shadow.check_allocation(hobs, where, base)
        for offset, width, value in ((56,2,0xfffe), (96,4,4), (80,8,base+4096)):
            bad = bytearray(hobs)
            bad[offset:offset+width] = value.to_bytes(width, 'little')
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                shadow.check_allocation(bad, where, base)
        with self.assertRaises(ValueError):
            shadow.check_allocation(hobs, where+8, base)
        duplicate = bytearray(hobs[:-8] + hobs[56:-8] + hobs[-8:])
        struct.pack_into('<QQ', duplicate, 40, where+len(duplicate), where+len(duplicate)-8)
        with self.assertRaisesRegex(ValueError, 'ambiguous'):
            shadow.check_allocation(duplicate, where, base)

    def test_two_load_addresses(self):
        for base in (self.base, 0x1ffc000):  # Second image spans a 2 MiB boundary.
            with self.subTest(base=hex(base)):
                captured = load_independently(self.src, base)
                self.assertEqual(shadow.verify(self.code, captured, base), sha256(captured).hexdigest())
        with self.assertRaisesRegex(ValueError, 'shadow mismatch'):
            shadow.verify(self.code, self.sample, 0x1ffc000)

    def test_wrong_bytes_and_bounds(self):
        for offset in (0x5457, 0x7090, 0x7748, 0x7fff):  # code, relocated pointer, table, page tail
            with self.subTest(offset=hex(offset)):
                bad = bytearray(self.sample)
                bad[offset] ^= 1
                with self.assertRaisesRegex(ValueError, f'shadow mismatch at RVA {offset:#x} '):
                    shadow.verify(self.code, bad, self.base)
        with self.assertRaisesRegex(ValueError, 'eight shadow pages'):
            shadow.verify(self.code, self.sample[:shadow.IMAGE_BYTES], self.base)
        with self.assertRaisesRegex(ValueError, 'load base'):
            shadow.verify(self.code, self.sample, 0x7ffff000)
        with self.assertRaisesRegex(ValueError, 'SHA-256'):
            shadow.verify(self.code[:-1], self.sample, self.base)

    def restart(self, last_nx):
        """Start at relocated PeiCore, not _ModuleEntryPoint. Stop at the end
        of the post-shadow structure copies, before SIDT or library/device use.
        Authored old state is not evidence that a guest installed memory."""
        base, img = self.base, self.sample
        shadow.verify(self.code, img, base)
        cpu = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        rx = uc.UC_PROT_READ | uc.UC_PROT_EXEC
        rw = uc.UC_PROT_READ | uc.UC_PROT_WRITE
        cpu.mem_map(base, len(img), rx)
        cpu.mem_write(base, img)
        if last_nx:
            cpu.mem_protect(base+0x7000, 4096, uc.UC_PROT_READ)
        handoff, private, sp = 0x200000, 0x201000, 0x303ff8
        cpu.mem_map(handoff, 8192, rw)
        cpu.mem_map(0x300000, 0x4000, rw)
        handoff_data = bytes(range(0x48))
        old = bytearray(0x4d0)
        old[0x240:0x248] = (base+0x5457).to_bytes(8, 'little')
        old[0x190:0x1a0] = b'kept cpu pci ptr'  # Saved, copied, not dereferenced in this slice.
        cpu.mem_write(handoff, handoff_data)
        cpu.mem_write(private, bytes(old))
        for reg, val in ((x.UC_X86_REG_RCX,handoff), (x.UC_X86_REG_R8,private), (x.UC_X86_REG_RSP,sp)):
            cpu.reg_write(reg, val)
        if last_nx:
            fetches = []
            def deny(cpu, access, address, size, value, context):
                fetches.append(address)
                return False
            cpu.hook_add(uc.UC_HOOK_MEM_FETCH_PROT, deny)
            with self.assertRaises(uc.UcError) as err:
                cpu.emu_start(base+0x5457, base+0x5934, count=4096)
            self.assertEqual(err.exception.errno, uc.UC_ERR_FETCH_PROT)
            self.assertEqual([a & ~4095 for a in fetches], [base+0x7000])
            self.assertEqual(cpu.mem_read(sp-8-0x5b8, 0x48), bytes(0x48))
        else:
            cpu.emu_start(base+0x5457, base+0x5934, count=4096)
            self.assertEqual(cpu.reg_read(x.UC_X86_REG_RIP), base+0x5934)
            rbp = cpu.reg_read(x.UC_X86_REG_RBP)
            self.assertEqual(cpu.mem_read(rbp-0x5b8, 0x48), handoff_data)
            self.assertEqual(cpu.mem_read(rbp-0x3e0, 16), old[0x190:0x1a0])
            self.assertEqual(cpu.mem_read(rbp-0x488, 0x20), img[0x74a0:0x74c0])
            self.assertEqual(cpu.mem_read(base, len(img)), img)

    def test_restart_copies_with_read_only_code(self):
        self.restart(False)

    def test_data_page_also_contains_required_instructions(self):
        self.restart(True)


def native_seal(executable):
    """Feed the native NPT control an independent relocation and the actual
    output of the pinned allocator in the host replay, not a self-issued pin."""
    ShadowReplay.setUpClass()
    base, _, hobs = ShadowReplay.allocate(0x2004000)
    if base != 0x1ffc000:
        raise ValueError('allocator did not return the two-directory test interval')
    media = ROOT / 'build/w01'
    with tempfile.TemporaryDirectory() as tmp:
        paths = [Path(tmp) / name for name in ('source.pe', 'shadow.bin', 'hobs.bin')]
        for path, data in zip(paths, (ShadowReplay.src, load_independently(ShadowReplay.src, base), hobs)):
            path.write_bytes(data)
        subprocess.run([executable, media/'W01CODE.FD', media/'W01VARS.FD', *paths], check=True)


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--native':
        native_seal(Path(sys.argv[2]).resolve(strict=True))
    else:
        unittest.main()
