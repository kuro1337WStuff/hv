"""Index one pinned, detached, read-only VHDX for the installed-disk host control.

This is a strict intake profile, not a repair tool or a general VHDX driver.
The caller retains the original file and the two independently checked digests.
No virtual disk attachment, parent resolution, log replay or payload copy.
"""
import argparse
from hashlib import sha256
import mmap
import os
from pathlib import Path
import stat
import struct
from uuid import UUID


MIB = 1 << 20
BLOCK = 32 * MIB
BLOCKS = 1536
PAYLOAD = 4 * MIB
CHUNK = (1 << 23) * 512 // BLOCK
REGIONS = {
    UUID('2dc27766-f623-4200-9d64-115e9bfd4a08'): (3 * MIB, MIB, 1),  # BAT
    UUID('8b7ca206-4790-4b9a-b8fe-575f050f886e'): (2 * MIB, MIB, 1),  # metadata
}
# [MS-VHDX] 2.6.2. Accept exactly these system items, with no parent locator.
# Each value is (length, flags, required contents or None for the private ID).
ITEMS = {
    UUID('caa16737-fa36-4d43-b3b6-33f0aa44e76b'): (8, 4, struct.pack('<II', BLOCK, 0)),
    UUID('2fa54224-cd1b-4876-b211-5dbed83bf4b8'): (8, 6, struct.pack('<Q', BLOCKS * BLOCK)),
    UUID('8141bf1d-a96f-4709-ba47-f233a8faab5f'): (4, 6, struct.pack('<I', 512)),
    UUID('cda348c7-445d-4471-9cc9-e9885251c556'): (4, 6, struct.pack('<I', 4096)),
    UUID('beca12ab-b2e6-4523-93ef-c309e000c746'): (16, 6, None),
}


def checksum(record):
    """Return CRC-32C with the signature's following checksum field treated as zero."""
    crc = 0xffffffff
    for i, value in enumerate(record):
        if not 4 <= i < 8:
            crc ^= value
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82f63b78 if crc & 1 else 0)
    return crc ^ 0xffffffff


def checked_record(image, start, length, signature):
    """Require an intact copy; a damaged redundant record needs separate review."""
    record = image[start:start + length]
    if record[:4] != signature or checksum(record) != struct.unpack_from('<I', record, 4)[0]:
        raise ValueError('invalid VHDX header or region table')
    return record


def verify_layout(image):
    """Require a clean standalone export with a four-MiB non-payload prefix."""
    if image[:8] != b'vhdxfile':
        raise ValueError('not a VHDX')
    headers = [checked_record(image, i << 16, 4096, b'head') for i in (1, 2)]
    seq = [struct.unpack_from('<Q', header, 8)[0] for header in headers]
    if seq[0] == seq[1]:
        raise ValueError('ambiguous active VHDX header')
    active = headers[1] if seq[1] > seq[0] else headers[0]
    if active[48:64] != bytes(16) or struct.unpack_from('<HHIQ', active, 64) != (0, 1, MIB, MIB):
        raise ValueError('active log or unsupported VHDX layout')

    table = checked_record(image, 3 << 16, 1 << 16, b'regi')
    if table != image[4 << 16:5 << 16] or struct.unpack_from('<I', table, 8)[0] != len(REGIONS):
        raise ValueError('unexpected or inconsistent VHDX region tables')
    regions = {}
    for i in range(len(REGIONS)):
        key, offset, size, flags = struct.unpack_from('<16sQII', table, 16 + 32 * i)
        regions[UUID(bytes_le=key)] = (offset, size, flags)
    if regions != REGIONS:
        raise ValueError('unexpected VHDX region locations')

    meta = 2 * MIB
    if image[meta:meta + 8] != b'metadata' or struct.unpack_from('<H', image, meta + 10)[0] != len(ITEMS):
        raise ValueError('unexpected VHDX metadata table')
    pending = ITEMS.copy()
    spans = []
    for i in range(len(ITEMS)):
        key, offset, size, flags, reserved = struct.unpack_from('<16sIIII', image, meta + 32 * (i + 1))
        item = pending.pop(UUID(bytes_le=key), None)
        if item is None or (size, flags) != item[:2] or reserved or offset < 65536 or offset + size > MIB:
            raise ValueError('unsupported or invalid VHDX metadata item')
        if any(offset < end and start < offset + size for start, end in spans):
            raise ValueError('overlapping VHDX metadata')
        spans.append((offset, offset + size))
        if item[2] is not None and image[meta + offset:meta + offset + size] != item[2]:
            raise ValueError('expected parentless dynamic 48 GiB, 32 MiB blocks, 512/4096 sectors')


def payload_map(image):
    """Map logical blocks to one-based slots after the prefix, zero for holes.

    [MS-VHDX] 2.4–2.5.1: skip interleaved bitmap entries, not payload blocks.
    The dynamic profile selects zero for NOT_PRESENT, requires zero for ZERO
    and accepts only independent, fully present data in the dense payload area.
    """
    blocks, remainder = divmod(len(image) - PAYLOAD, BLOCK)
    if remainder or not 1 <= blocks <= BLOCKS:
        raise ValueError('invalid backing length')
    seen = set()
    slots = []
    bat = 3 * MIB
    for logical in range(BLOCKS):
        pos = bat + 8 * (logical + logical // CHUNK)
        if logical and not logical % CHUNK and struct.unpack_from('<Q', image, pos - 8)[0]:
            raise ValueError('unexpected sector bitmap in a dynamic disk')
        entry, = struct.unpack_from('<Q', image, pos)
        if entry in (0, 2):
            slots.append(0)
            continue
        if entry & (MIB - 1) != 6:
            raise ValueError('unsupported payload state or reserved BAT bits')
        slot, delta = divmod((entry & -MIB) - PAYLOAD, BLOCK)
        if delta or not 0 <= slot < blocks or slot in seen:
            raise ValueError('misplaced, repeated or out-of-file payload')
        seen.add(slot)
        slots.append(slot + 1)
    if len(seen) != blocks:
        raise ValueError('unaccounted payload in the backing')
    return struct.pack(f'<{BLOCKS}I', *slots)


def stage(source, expected, destination):
    """Create a private map once. A trusted source pin must precede intake."""
    if destination.exists():
        raise FileExistsError('refusing to replace an existing disk map')
    with source.open('rb') as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_mode & 0o222:
            raise ValueError('expected a detached read-only regular file')
        if not PAYLOAD + BLOCK <= info.st_size <= PAYLOAD + BLOCKS * BLOCK:
            raise ValueError('invalid VHDX size')
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as image:
            verify_layout(image)
            digest = sha256(image).digest()
            if digest.hex() != expected.lower():
                raise ValueError('VHDX SHA-256 mismatch')
            data = digest + payload_map(image)
    with destination.open('xb') as output:
        output.write(data)
    destination.chmod(0o400)
    return sha256(data).hexdigest()


def main():
    """Print only the map digest. Never emit a disk path or identifier on success."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='detached read-only dynamic VHDX')
    parser.add_argument('sha256', help='independent SHA-256 of that exact VHDX')
    parser.add_argument('destination', type=Path, help='new file under a private local directory')
    args = parser.parse_args()
    try:
        print(stage(args.source, args.sha256, args.destination))
    except (OSError, ValueError) as exc:
        parser.exit(1, f'Disk intake refused: {exc}\n')


if __name__ == '__main__':
    main()
