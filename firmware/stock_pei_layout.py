"""Inspect the #363 X64 RELEASE CODE, without writing, mapping or running firmware.

Usage: python firmware/stock_pei_layout.py build/w01/W01CODE.FD
Stdout defaults to JSON; --format c emits the build's RO+X seal candidates and
the pins of the images the firmware loads into memory: the relocatable PEI
modules and the DXE core, by the bytes of their files and without an address.
All intervals are half-open L2 GPAs in the *initial* PEIFV copy, never L1 addresses.
PE characteristics describe file-backed bytes, not actual writes or retired
instructions. A PE section may contain compiler/linker padding not identifiable
from its headers. Opaque PI RAW payloads are not assumed to be executable, PE
writable data, or padding merely because they contain zeros. No DXE module,
relocation, shadowing, HOB, subsequent write or live handoff is qualified.
Only the measured FFS2, LZMA-alone and identity-mapped PE32+ forms are supported.
"""
import argparse
from hashlib import sha256
import json
import lzma
from pathlib import Path
from uuid import UUID

from w01_media import (FILES, SEC_OFFSET, STOCK_CODE_SHA256 as CODE_SHA256,
                       align, fv_header, inspect_code, le, require, span)


PEI_BASE, PEI_SIZE = 0x830000, 0xd0000
EXPANDED_SIZE = 0xf50090
FFS2 = {UUID('8c8ce578-8a3d-4f1c-9935-896185c32dd3').bytes_le}
COMPACT = '48db5e17-707c-472d-91cd-1613e7ef51b0'
PEIFV = '6938079b-b503-4e3d-9d24-b28337a25806'
DXEFV = '7cb8bdc9-f8eb-4f34-aaea-3ee4af6516a1'
CORE = '52c05b14-0b98-496c-bc3b-04b50211d680'
DXE_CORE_TYPE = 5  # EFI_FV_FILETYPE_DXE_CORE


def digest(b):
    return sha256(b).hexdigest()


def guid(b, offset):
    return str(UUID(bytes_le=bytes(span(b, offset, 16))))


def volume(fv, name):
    header = fv_header(fv, FFS2)
    ext = le(fv, 52, 2)
    require(ext == header + 24 and guid(fv, ext) == name and le(fv, ext + 16, 4) == 20,
            'unexpected FV extension')
    return header


def files(fv, name):
    off = volume(fv, name)
    seen = set()
    while off < len(fv):
        h = span(fv, off, 24)
        if h == b'\xff' * 24:
            require(all(v == 255 for v in fv[off:]), 'non-erased FV free space')
            return
        size, kind, attrs = le(h, 20, 3), h[18], h[19]
        require(h[23] == 0xf8 and attrs in (0, 0x10) and 24 <= size < 0xffffff,
                'unsupported FFS header/state')
        require((sum(h) - h[17] - h[23]) % 256 == 0 and h[17] == 0xaa, 'FFS checksum')
        body = span(fv, off + 24, size - 24)
        key = guid(h, 0)
        if kind == 0xf0:
            require(h[:16] == b'\xff' * 16 and attrs == 0, 'invalid pad file')
            if off == le(fv, 48, 2):
                require(len(body) == 20, 'extension outside first pad file')
            else:
                require(all(v == 255 for v in body), 'unexpected pad file body')
        else:
            require(off != le(fv, 48, 2) and key not in seen, 'missing pad or duplicate FFS identity')
            seen.add(key)
        end = off + size
        gap = span(fv, end, align(end, 8) - end)
        require(all(v == 255 for v in gap), 'invalid FFS alignment fill')
        yield off, key, kind, body
        off = end + len(gap)


def sections(body):
    off = 0
    while off < len(body):
        h = span(body, off, 4)
        size = le(h, 0, 3)
        require(4 <= size < 0xffffff, 'invalid or extended PI section')
        payload = span(body, off + 4, size - 4)
        yield off, h[3], payload
        off += size
        if off != len(body):
            pad = span(body, off, align(off, 4) - off)
            require(not any(pad), 'invalid PI alignment fill')
            off += len(pad)


def _inflate(stream):
    require(span(stream, 0, 5) == b'\x5d\x00\x00\x00\x01' and le(stream, 5, 8) == EXPANDED_SIZE,
            'unsupported LZMA properties, dictionary or output length')
    decoder = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE, memlimit=32 << 20)
    try:
        expanded = decoder.decompress(stream, max_length=EXPANDED_SIZE + 1)
    except lzma.LZMAError as exc:
        raise ValueError('invalid LZMA stream') from exc
    require(len(expanded) == EXPANDED_SIZE and decoder.eof and not decoder.unused_data,
            'incomplete or trailing LZMA stream')
    return memoryview(expanded)


def _volumes(compact):
    """The PEI and the DXE volume of the expanded firmware, and where the stream lay."""
    streams = []
    for off, key, kind, body in files(compact, COMPACT):
        if kind == 0xf0:
            continue
        require(kind == 11 and key == '9e21fd93-9c72-4c15-8c4b-e77f1db2d792', 'unexpected compact file')
        for pos, typ, guided in sections(body):
            require(typ == 2 and guid(guided, 0) == 'ee4e5898-3914-4259-9d6e-dc7bd79403cf'
                    and le(guided, 16, 2) == 24 and le(guided, 18, 2) == 1, 'unexpected guided section')
            streams.append((off + 24 + pos + 24, guided[20:]))
    require(len(streams) == 1, 'expected one compressed stream')
    origin, stream = streams[0]
    expanded = _inflate(stream)
    nested = list(sections(expanded))
    require([s[1] for s in nested] == [0x19, 0x17, 0x19, 0x17]
            and not any(nested[0][2]) and not any(nested[2][2]), 'unexpected encapsulation')
    pos, _, pei = nested[1]
    dxe = nested[3][2]
    require(len(pei) == PEI_SIZE and len(dxe) == 0xe80000, 'unexpected nested volume size')
    volume(dxe, DXEFV)
    return pei, dxe, {'lzma_code_offset': origin, 'lzma_bytes': len(stream), 'lzma_sha256': digest(stream),
                      'expanded_bytes': len(expanded), 'expanded_sha256': digest(expanded),
                      'pei_expanded_offset': pos + 4}


def _extract(compact):
    pei, _, metadata = _volumes(compact)
    return pei, metadata


def _loadable(b, key, ui, core):
    """The pin of an image the firmware loads into memory, or None if it has no relocations.

    PEI runs an image without them in place (edk2 556dcfb4 MdeModulePkg/Core/Pei/Image/Image.c, RelocationsStripped).
    What is required here is what firmware/stock_image_pin.h needs to undo a load: sections that lie in the file as in
    memory, at most one writable section and no code in it, a relocation table behind everything it changes, and only
    ascending 64-bit fixups.
    """
    h = le(b, 60, 4)
    opt = h + 24
    require(span(b, h, 6) == b'PE\0\0\x64\x86' and le(b, h + 20, 2) == 240 and le(b, opt, 2) == 0x20b
            and le(b, opt + 108, 4) >= 6, 'unsupported loadable image')
    headers, size = le(b, opt + 60, 4), le(b, opt + 56, 4)
    require(size == len(b) and size % 64 == 0 and headers <= 4096, 'loadable image is not laid out as in memory')
    writable = 0
    for i in range(le(b, h + 6, 2)):
        s = span(b, opt + 240 + 40*i, 40)
        require(le(s, 8, 4) == le(s, 16, 4) and le(s, 12, 4) == le(s, 20, 4), 'section moves when loaded')
        flags = le(s, 36, 4)
        writable += flags >> 31
        require(writable <= 1 and flags & 0xa0000000 != 0xa0000000, 'two writable sections, or code in one')
    table, length = le(b, opt + 152, 4), le(b, opt + 156, 4)
    if not length:
        return None
    pos, end, floor = table, table + length, headers
    require(headers <= table, 'relocation table in the headers')  # span() refuses one that leaves the file
    while pos < end:
        page, block = le(b, pos, 4), le(b, pos + 4, 4)
        require(8 <= block <= end - pos and block % 4 == 0, 'invalid relocation block')
        for at in range(pos + 8, pos + block, 2):
            fix = le(b, at, 2)
            if fix >> 12:
                target = page + (fix & 0xfff)
                require(fix >> 12 == 10 and floor <= target <= table - 8, 'unsupported relocation')
                floor = target + 8
        pos += block
    return dict(ffs_guid=key, ui=ui, core=core, image_size=size, entry_rva=le(b, opt + 16, 4),
                preferred=le(b, opt + 24, 8), image_sha256=digest(b))


def _loadable_images(pei, dxe):
    """Pins of every relocatable PEI module, the PEI Core apart (stock_shadow_seal.h), and of the one DXE core."""
    pins = []
    for fv, name, wanted in ((pei, PEIFV, 6), (dxe, DXEFV, DXE_CORE_TYPE)):
        for _, key, kind, body in files(fv, name):
            if kind != wanted:
                continue
            parts = [(typ, payload) for _, typ, payload in sections(body)]
            images = [payload for typ, payload in parts if typ == 0x10]
            names = [bytes(payload).decode('utf-16-le').rstrip('\0') for typ, payload in parts if typ == 0x15]
            require(len(images) == 1 and len(names) == 1, 'expected one image and one name')
            pin = _loadable(images[0], key, names[0], kind == DXE_CORE_TYPE)
            if pin:
                pins.append(pin)
    require(sum(p['core'] for p in pins) == 1, 'expected one DXE core')
    require(len({(p['image_size'], p['entry_rva']) for p in pins}) == len(pins), 'two images of one size and entry')
    return pins


def _image(b, base, key, add):
    require(span(b, 0, 2) == b'MZ', 'not DOS/PE')
    h = le(b, 60, 4)
    require(h >= 64 and span(b, h, 6) == b'PE\0\0\x64\x86', 'not AMD64 PE')
    opt = h + 24
    require(le(b, h+20, 2) == 240 and le(b, opt, 2) == 0x20b, 'unsupported PE optional header')
    entry = base + le(b, opt+16, 4)
    require(le(b, opt+24, 8) == base and le(b, opt+32, 4) == le(b, opt+36, 4) == 64
            and base % 64 == 0 and le(b, opt+56, 4) == len(b), 'not a fixed XIP image')
    count = le(b, h+6, 2)
    table = opt + 240
    cursor = le(b, opt+60, 4)
    header_end = table + 40*count
    require(0 < count <= 96 and header_end <= cursor <= len(b) and cursor % 64 == 0
            and not any(b[header_end:cursor]), 'invalid PE headers')
    add(base, base + header_end, 'pe-headers', key)
    add(base + header_end, base + cursor, 'padding', key)
    executable = []
    for i in range(count):
        s = span(b, table + 40*i, 40)
        size, rva, raw, offset = (le(s, j, 4) for j in (8, 12, 16, 20))
        require(size == raw > 0 and offset == rva == cursor and raw % 64 == 0,
                'overlap, gap, zero-fill or non-XIP section')
        span(b, offset, raw)
        flags = le(s, 36, 4)
        name = bytes(s[:8]).rstrip(b'\0').decode('ascii')
        require((name, flags) in {('.text', 0x60000020), ('.data', 0xc0000040),
                                  ('.reloc', 0x42000040)}, 'unsupported PE section characteristics')
        kind = {'.text': 'exec', '.data': 'write', '.reloc': 'read'}[name]
        start, end = base + rva, base + rva + raw
        add(start, end, kind, key, section=name, characteristics=flags, image_offset=offset)
        if kind == 'exec':
            executable.append((start, end))
        cursor += raw
    require(cursor == len(b) and any(a <= entry < z for a, z in executable), 'invalid image end/entry')
    return {'image_gpa': base, 'entry_gpa': entry, 'image_size': len(b), 'image_sha256': digest(b)}


def _inventory(pei):
    intervals, modules = [], []

    def add(start, end, kind, owner=None, **extra):
        if start < end:
            require(start == (intervals[-1]['end'] if intervals else PEI_BASE), 'layout gap/overlap')
            row = dict(start=start, end=end, kind=kind, **extra)
            if owner:
                row['ffs_guid'] = owner
            intervals.append(row)

    add(PEI_BASE, PEI_BASE + le(pei, 48, 2), 'fv-header')
    for off, key, kind, body in files(pei, PEIFV):
        start = PEI_BASE + off
        base = start + 24
        end = base + len(body)
        add(start, base, 'ffs-header', key)
        if kind == 0xf0:
            add(base, end, 'fv-extension' if off == le(pei, 48, 2) else 'padding')
        else:
            require(kind in (2, 4, 6), 'unexpected PEI file type')
            image, ui = None, None
            for pos, typ, payload in sections(body):
                section = base + pos
                add(intervals[-1]['end'], section, 'padding')
                add(section, section + 4, 'pi-section-header', key)
                if typ == 0x10:
                    require(kind != 2 and image is None, 'unexpected/duplicate PE image')
                    image = _image(payload, section + 4, key, add)
                else:
                    kinds = {0x19: 'pi-raw', 0x1b: 'pei-depex', 0x15: 'pi-ui', 0x14: 'pi-version'}
                    require(typ in kinds and (kind != 2 or typ == 0x19), 'unsupported PEI section')
                    add(section + 4, section + 4 + len(payload), kinds[typ], key)
                    if typ == 0x15:
                        name = bytes(payload).decode('utf-16-le')
                        require(ui is None and name.endswith('\0') and '\0' not in name[:-1], 'invalid UI')
                        ui = name[:-1]
            if kind != 2:
                require(image is not None and ui and (kind == 4) == (key == CORE), 'missing image/PEI identity')
                modules.append(dict(ffs_guid=key, ffs_type=kind, ffs_gpa=start, ffs_size=end-start,
                                    ffs_sha256=digest(pei[off:end-PEI_BASE]), ui=ui, **image))
        add(end, align(end, 8), 'padding')
    add(intervals[-1]['end'], PEI_BASE + PEI_SIZE, 'erased')
    cores = [m for m in modules if m['ffs_type'] == 4]
    require(len(cores) == 1, 'expected one PEI Core')
    pages = []
    for base in range(PEI_BASE, PEI_BASE + PEI_SIZE, 4096):
        kinds = sorted({r['kind'] for r in intervals if r['start'] < base+4096 and base < r['end']})
        if 'exec' in kinds:
            cls = ('mixed-exec-write' if 'write' in kinds else
                   'text-only' if kinds == ['exec'] else 'exec-with-nontext')
        else:
            cls = 'write' if 'write' in kinds else 'neither'
        offset = base - PEI_BASE
        pages.append(dict(gpa=base, classification=cls, kinds=kinds,
                          sha256=digest(pei[offset:offset+4096])))
    return dict(pei_entry_gpa=cores[0]['entry_gpa'], pei_gpa=PEI_BASE, pei_bytes=len(pei),
                pei_sha256=digest(pei), modules=modules, intervals=intervals, pages=pages)


def inspect(code):
    require(len(code) == FILES[0][1] and digest(code) == CODE_SHA256, 'CODE size/SHA-256 mismatch')
    sec = inspect_code(code)
    require(sec == 0xfffd44d4, 'SEC map entry mismatch')
    pei, dxe, metadata = _volumes(memoryview(code)[:SEC_OFFSET])
    return dict(code_sha256=CODE_SHA256, sec_entry_gpa=sec, **metadata, **_inventory(pei),
                loadable=_loadable_images(pei, dxe))


def c_exec_pins(report):
    """Only intersecting executable sections, but always hash the *whole* page.

    Mixed pages are candidates for a read-only seal, not permission to write an
    executable page. A later write or a change before seal must still refuse.
    """
    lines = ['static const W01ExecPagePin stock_pei_exec_pins[] = {']
    for page in report['pages']:
        if 'exec' in page['kinds']:
            digest = ','.join(f'0x{x:02x}' for x in bytes.fromhex(page['sha256']))
            lines.append(f'    {{0x{page["gpa"]:08x}ULL, {{{digest}}}}},')
    return '\n'.join([*lines, '};'])


def c_image_pins(report):
    """One StockImagePin (firmware/stock_image_pin.h) per image the firmware loads into memory.

    No address: the rows hold what the file says, and the loader's changes are undone before the hash.
    """
    def octets(b):
        return ','.join(f'0x{x:02x}' for x in b)
    lines = ['static const StockImagePin stock_image_pins[] = {']
    for p in report['loadable']:
        lines.append(f'    /* {p["ui"]} */ {{0x{p["image_size"]:x}, 0x{p["entry_rva"]:x}, 0x{p["preferred"]:x}ULL, '
                     f'{int(p["core"])}, {{{octets(UUID(p["ffs_guid"]).bytes_le)}}}, '
                     f'{{{octets(bytes.fromhex(p["image_sha256"]))}}}}},')
    return '\n'.join([*lines, '};'])


def c_pins(report):
    """The whole generated header."""
    return '\n'.join(['/* Generated from the authenticated #363 firmware volumes. Do not edit. */',
                      '#ifndef HV_STOCK_PEI_PINS_H', '#define HV_STOCK_PEI_PINS_H',
                      c_exec_pins(report), c_image_pins(report), '#endif'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('code', type=Path)
    parser.add_argument('--format', choices=('json', 'c'), default='json')
    args = parser.parse_args()
    try:
        with args.code.open('rb') as source:
            result = inspect(source.read(FILES[0][1] + 1))
        print(c_pins(result) if args.format == 'c' else json.dumps(result, indent=2))
    except (ValueError, OSError) as exc:
        parser.exit(1, f'stock PEI layout refused: {exc}\n')
