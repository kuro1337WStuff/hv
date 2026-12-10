"""Verify a stopped stock PEI Core shadow against independently pinned CODE.

Usage: python lab/stock_pei_shadow.py CODE.FD SHADOW.bin LOAD_BASE HOBS.bin HOB_GPA
Supply eight pages in image order and the stopped guest's contiguous PI HOB
list (PHIT through END), captured separately from its PEI Services pointer.
The two addresses refer to the guest, not the host or an inferred fault RIP.
This checks image bytes and the guest's allocation claim, not NPT ownership,
translation, common run provenance or execution. It never patches the input.
"""
import argparse
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'firmware'))
import stock_pei_layout as layout

SOURCE_HASH = '9228c47bfd196c599a15bfbb164e5e1b128d5481cc802c7b92f3eb0aabf885b0'
PREFERRED = 0x830140
IMAGE_BYTES, SPAN_BYTES = 0x7800, 0x8000
MIN_BASE, RAM_END = 0x1780000, 0x80000000  # End of DXEFV; actual allocation still required.


def original(code):
    """Return the pinned XIP PEI Core from the authenticated RELEASE flash input."""
    layout.require(len(code) == layout.FILES[0][1] and layout.digest(code) == layout.CODE_SHA256,
                   'CODE size/SHA-256 mismatch')
    pei, _ = layout._extract(memoryview(code)[:layout.SEC_OFFSET])
    for foff, guid, kind, body in layout.files(pei, layout.PEIFV):
        if guid != layout.CORE or kind != 4:
            continue
        for soff, typ, payload in layout.sections(body):
            if typ == 0x10:
                layout.require(layout.PEI_BASE + foff + 24 + soff + 4 == PREFERRED and
                               len(payload) == IMAGE_BYTES and layout.digest(payload) == SOURCE_HASH,
                               'unexpected PEI Core')
                return payload
    raise ValueError('missing pinned PEI Core')


def verify(code, captured, base):
    """Check every byte, including the portion of the last page outside the PE.

    Reconstruct edk2 BasePeCoffLib's ImageBase update and PE32+ DIR64 fixes
    solely from authenticated input. The pinned image's FileAlignment and
    SectionAlignment are both 64, with equal raw/virtual sizes and offsets.
    The allocation tail has no PE-defined value: require zero as a separate
    board policy, not as a PE/COFF guarantee. Return SHA-256 of all eight
    verified pages; refuse stale addresses, incomplete or altered captures.
    """
    layout.require(MIN_BASE <= base <= RAM_END - SPAN_BYTES and base % 4096 == 0,
                   'load base outside aligned permanent-memory aperture')
    layout.require(len(captured) == SPAN_BYTES, 'expected exactly eight shadow pages')
    src = original(code)
    expected = bytearray(SPAN_BYTES)
    expected[:IMAGE_BYTES] = src
    nt = layout.le(src, 60, 4)
    opt = nt + 24
    expected[opt+24:opt+32] = base.to_bytes(8, 'little')
    directory = opt + 112 + 5 * 8
    offset, length = (layout.le(src, directory + i, 4) for i in (0, 4))
    # Exactly one SHA-pinned block in this build, not a generic PE loader.
    page = layout.le(src, offset, 4)
    layout.require((page, length, layout.le(src, offset+4, 4)) == (0x7000, 0xc0, 0xc0),
                   'unexpected PEI Core relocation block')
    for record in range(offset + 8, offset + length, 2):
        entry = layout.le(src, record, 2)
        if entry == 0:  # IMAGE_REL_BASED_ABSOLUTE padding
            continue
        layout.require(entry >> 12 == 10, 'unsupported PEI Core relocation')
        target = page + (entry & 0xfff)
        value = layout.le(src, target, 8) - PREFERRED
        layout.require(0 <= value < IMAGE_BYTES, 'relocation outside PEI Core')
        expected[target:target+8] = (base+value).to_bytes(8, 'little')
    if expected != captured:
        at = next(i for i, (a, b) in enumerate(zip(expected, captured)) if a != b)
        raise ValueError(f'shadow mismatch at RVA {at:#x} (guest address {base+at:#x})')
    return layout.digest(captured)


MAX_HOB_BYTES = 2 << 20  # Capture limit, not a PI limit.


def check_allocation(hobs, hob_gpa, base):
    """Corroborate the exact normal, non-binned EfiBootServicesCode allocation.

    PI Vol. III ch. 5 and pinned PeiAllocatePages/InternalBuildMemoryAllocationHob.
    Walk length-delimited records only; a byte pattern inside another HOB or
    an UNUSED descriptor is not a receipt. Unknown record payloads are opaque.
    The caller must establish where the list came from and own its backing.
    """
    require = layout.require
    require(64 <= len(hobs) <= MAX_HOB_BYTES and MIN_BASE <= hob_gpa and not hob_gpa % 8,
            'invalid permanent HOB capture')
    kind, size, reserved, version, mode, top, bottom, free_top, free_bottom, end = (
        struct.unpack_from('<HHIII5Q', hobs))
    require((kind, size, reserved, version, mode) == (1, 56, 0, 9, 0), 'not cold PHIT')
    require(MIN_BASE <= bottom <= hob_gpa and hob_gpa + len(hobs) == end + 8 and
            end + 8 <= free_bottom <= free_top <= base and
            base % 4096 == 0 and base + SPAN_BYTES <= top <= RAM_END, 'PHIT range mismatch')
    off, matches = size, 0
    while off < len(hobs):
        require(off + 8 <= len(hobs), 'short HOB header')
        kind, size, reserved = struct.unpack_from('<HHI', hobs, off)
        require(not reserved and size >= 8 and not size % 8 and
                off + size <= len(hobs) and kind != 1, 'invalid HOB header')
        if kind == 0xffff:
            require(size == 8 and off + 8 == len(hobs) and matches == 1,
                    'missing or ambiguous shadow allocation')
            return
        if kind == 2:
            require(size >= 48, 'short allocation HOB')
            name, start, length, memtype, pad = struct.unpack_from('<16sQQII', hobs, off+8)
            require(not pad and length and start + length <= 1 << 64, 'invalid allocation extent')
            if start < base + SPAN_BYTES and base < start + length:
                require((size, name, start, length, memtype) == (48, bytes(16), base, SPAN_BYTES, 3),
                        'conflicting shadow allocation')
                matches += 1
        off += size
    raise ValueError('missing HOB end')


def read_bounded(path, size):
    """Read at most one extra byte so verification can reject trailing data."""
    with path.open('rb') as f:
        return f.read(size + 1)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('code', type=Path)
    p.add_argument('shadow', type=Path)
    p.add_argument('base', type=lambda s: int(s, 0))
    p.add_argument('hobs', type=Path)
    p.add_argument('hob_gpa', type=lambda s: int(s, 0))
    args = p.parse_args()
    try:
        check_allocation(read_bounded(args.hobs, MAX_HOB_BYTES), args.hob_gpa, args.base)
        print(verify(read_bounded(args.code, layout.FILES[0][1]),
                     read_bounded(args.shadow, SPAN_BYTES), args.base))
    except (ValueError, OSError) as exc:
        p.exit(1, f'PEI Core shadow refused: {exc}\n')
