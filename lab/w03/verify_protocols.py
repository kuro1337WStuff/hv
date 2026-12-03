"""Identify the protocol GUID arguments at two fixed W04 Windows EFI call sites, offline."""
import argparse
import json
from pathlib import Path
import struct
import sys
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'firmware'))
from w01_media import require
from w03_media import windows_pe


# Each LEA loads the second x64 EFI argument, RDX. The second call site is
# reachable on the first call's zero-status path; this is not an execution log.
SITES = (
    (0x31235, 0x31243, 'EFI_LOADED_IMAGE_PROTOCOL', UUID('5b1b31a1-9562-11d2-8e3f-00a0c969723b')),
    (0x3125e, 0x31288, 'EFI_DEVICE_PATH_PROTOCOL', UUID('09576e91-6d3f-11d2-8e39-00a0c969723b')),
)


def inspect(image):
    """Resolve RIP-relative GUIDs in the pinned input, not in guest memory.

    RVAs are image-relative. Both the instructions and GUID objects in this
    build are in the initialized entry section. Reject any DIR64 fixup that
    could overwrite the bytes used for identification when firmware rebases it.
    """
    pe = windows_pe(image)  # Whole-file SHA-256, initialized section bounds and relocation table.
    text = pe['text_rva']

    def referenced_bytes(rva, count):
        require(text <= rva and rva + count <= text + pe['text_len'], 'reference outside file-backed text')
        require(not any(at < rva + count and rva < at + 8 for at in pe['text_relocs']),
                'reference overlaps a loader relocation')
        offset = pe['text_file_offset'] + rva - text
        return image[offset:offset + count]

    sites = []
    for lea, call, protocol, expected in SITES:
        instruction = referenced_bytes(lea, 7)
        require(instruction[:3] == b'\x48\x8d\x15', 'expected LEA RDX,[RIP+disp32]')
        target = lea + len(instruction) + struct.unpack_from('<i', instruction, 3)[0]
        guid = UUID(bytes_le=referenced_bytes(target, 16))  # UEFI 2.11 appendix A, EFI_GUID.
        require(guid == expected, 'wrong UEFI protocol GUID for this site')
        require(referenced_bytes(call - 7, 9) == b'\x48\x8b\x80\x98\x00\x00\x00\xff\xd0',
                'expected x64 Boot Services slot +0x98 load followed by CALL RAX')
        sites.append({'call_rva': hex(call), 'guid_rva': hex(target), 'protocol': protocol, 'guid': str(guid)})
    return {'scope': 'static pinned image; no guest register, call, return or device observed',
            'image_sha256': pe['file_sha256'], 'sites': sites}


def main():
    """Print both static identifications as JSON; refuse an unreviewed image."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path, help='local W03 WINBOOT.EFI, never executed or modified')
    args = parser.parse_args()
    try:
        result = inspect(args.image.read_bytes())
    except (OSError, ValueError) as exc:
        parser.exit(1, f'W04 protocol inputs rejected: {exc}\n')
    print(json.dumps(result, sort_keys=True))


if __name__ == '__main__':
    main()
