"""Decode one copied #363 RELEASE status HOB or runtime table, offline.

Inputs are the exact allocation bytes, not a memory dump to search. A collector
must independently bind the paused instance, run, producer, pointer, ownership
and allocation extent. A decoded record alone is not evidence of guest execution.
ABI: edk2 556dcfb4, MdeModulePkg/Include/Guid/MemoryStatusCodeRecord.h.
"""
import argparse
import json
from pathlib import Path
from struct import Struct
from uuid import UUID


GUID = UUID('060cc026-4c0d-4dda-8f41-595fef00a502').bytes_le
HOB = Struct('<HHI16s')
PEI = Struct('<HHI')
DXE = Struct('<III')
RECORD = Struct('<III')
STORAGE = 1024  # Pinned handlers allocate one KiB, including 4 trailing bytes.
CAPACITY = STORAGE // RECORD.size
SIZES = {'pei-hob': HOB.size + PEI.size + STORAGE, 'dxe-table': DXE.size + STORAGE}
PEI_HANDOFF = (1, 0x03021001, 0)
DXE_HANDOFF = (1, 0x03041001, 0)
BDS_CONNECT = (1, 0x03051005, 0)


def decode(kind, blob):
    """Return active-record matches in oldest-first order. Refuse malformed headers.

    The cold capture must precede overflow of PacketIndex (PEI) or NumberOfRecords
    (DXE). Never interpret unused slots or allocation padding as status records.
    """
    if kind not in SIZES or len(blob) != SIZES[kind]:
        raise ValueError('unexpected kind or allocation extent')
    if kind == 'pei-hob':
        if HOB.unpack_from(blob) != (4, len(blob), 0, GUID):
            raise ValueError('not the pinned GUID extension HOB')
        wraps, index, capacity = PEI.unpack_from(blob, HOB.size)
        count = CAPACITY if wraps else index
        start = index if wraps else 0
        offset = HOB.size + PEI.size
        names = {PEI_HANDOFF: 'pei-handoff'}
    else:
        index, total, capacity = DXE.unpack_from(blob)
        if index != total % CAPACITY:
            raise ValueError('inconsistent runtime record count/cursor')
        count = min(total, CAPACITY)
        start = index if total >= CAPACITY else 0
        offset = DXE.size
        names = {DXE_HANDOFF: 'dxe-handoff', BDS_CONNECT: 'bds-connect'}
    if capacity != CAPACITY or index >= capacity:
        raise ValueError('unexpected record capacity/cursor')
    matches = []
    handoff = ordered = False
    for logical in range(count):
        slot = (start + logical) % capacity
        name = names.get(RECORD.unpack_from(blob, offset + slot * RECORD.size))
        if name is not None:
            matches.append({'logical_index': logical, 'event': name})
            if name == 'dxe-handoff':
                handoff = True
            elif name == 'bds-connect' and handoff:
                ordered = True
    result = {'source': kind, 'active_records': count, 'matches': matches}
    if kind == 'dxe-table':
        result['handoff_before_connect'] = ordered
    return result


def main():
    """Read at most the exact pinned size plus one byte to reject oversized input."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kind', choices=SIZES)
    parser.add_argument('capture', type=Path)
    args = parser.parse_args()
    try:
        with args.capture.open('rb') as source:
            result = decode(args.kind, source.read(SIZES[args.kind] + 1))
    except (OSError, ValueError) as exc:
        parser.exit(1, f'status records refused: {exc}\n')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
