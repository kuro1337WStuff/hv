"""Verify the boot-catalog-selected stock W01 EFI and flash bytes offline.

Supply independent hashes for the complete ISO, EFI application, CODE and
VARS; do not derive expected values from the artifact being checked.
"""
import argparse
import hashlib
import io
from pathlib import Path
import re

import pycdlib
from fs.errors import FSError
from pycdlib.pycdlibexception import PyCdlibException
from pyfatfs import PyFATException
from pyfatfs.PyFatFS import PyFatBytesIOFS


ESP_PATH = '/ESP.IMG;1'
EFI_PATH = '/EFI/BOOT/BOOTX64.EFI'
FLASH = (('W01CODE.FD', 0x37c000), ('W01VARS.FD', 0x84000))


def verify(path: Path, iso_sha256: str, efi_sha256: str,
           code_sha256: str, vars_sha256: str) -> str:
    """Check the default EFI El Torito entry and exact boot-selected FAT payload.

    Hash arguments are externally pinned lowercase SHA-256 values. Verification
    parses one immutable in-memory ISO snapshot and refuses wrong catalog target,
    extra or missing FAT files, swapped content, and any digest/size mismatch.
    """
    expected = (iso_sha256, efi_sha256, code_sha256, vars_sha256)
    if any(not re.fullmatch(r'[0-9a-f]{64}', value) for value in expected):
        raise ValueError('expected SHA-256 values must be 64 lowercase hex digits')

    image = path.read_bytes()
    actual_iso = hashlib.sha256(image).hexdigest()
    if actual_iso != iso_sha256:
        raise ValueError('complete ISO SHA-256 mismatch')

    report = [f'ISO {actual_iso}  {len(image)} bytes  {path}']
    iso = pycdlib.PyCdlib()
    with io.BytesIO(image) as snapshot:
        iso.open_fp(snapshot)
        try:
            catalog = iso.eltorito_boot_catalog
            if catalog is None or catalog.validation_entry.platform_id != 0xef:
                raise ValueError('missing default EFI El Torito boot entry')
            if catalog.sections or catalog.standalone_entries:
                raise ValueError('unexpected alternate boot catalog entries')
            root = sorted(rec.file_identifier() for rec in iso.list_children(iso_path='/')
                          if not rec.is_dot() and not rec.is_dotdot())
            if root != [b'BOOT.CAT;1', b'ESP.IMG;1']:
                raise ValueError('unexpected ISO root contents')
            entry = catalog.initial_entry
            esp_record = iso.get_record(iso_path=ESP_PATH)
            if (entry.boot_indicator != 0x88 or entry.boot_media_type != 0 or entry.sector_count != 0 or
                    entry.load_rba != esp_record.extent_location()):
                raise ValueError('default EFI boot entry does not select the ESP image')

            with iso.open_file_from_iso(iso_path=ESP_PATH) as esp, PyFatBytesIOFS(esp) as fat:
                if sorted(fat.listdir('/')) != ['EFI', 'W01CODE.FD', 'W01VARS.FD']:
                    raise ValueError('unexpected FAT root contents')
                if fat.listdir('/EFI') != ['BOOT'] or fat.listdir('/EFI/BOOT') != ['BOOTX64.EFI']:
                    raise ValueError('unexpected EFI boot directory contents')

                pins = ((EFI_PATH, None, efi_sha256),
                        ('/W01CODE.FD', FLASH[0][1], code_sha256),
                        ('/W01VARS.FD', FLASH[1][1], vars_sha256))
                for name, expected_size, expected_hash in pins:
                    size = fat.getsize(name)
                    if expected_size is not None and size != expected_size:
                        raise ValueError(f'{name} size mismatch: expected {expected_size}, got {size}')
                    with fat.openbin(name, 'r') as member:
                        digest = hashlib.file_digest(member, 'sha256').hexdigest()
                    if digest != expected_hash:
                        raise ValueError(f'{name} SHA-256 mismatch')
                    report.append(f'FAT {digest}  {size} bytes  {name}')
        finally:
            iso.close()
    return '\n'.join(report)


def main() -> None:
    """CLI for an independent offline readback of a frozen public firmware ISO."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('iso', type=Path)
    parser.add_argument('--iso-sha256', required=True)
    parser.add_argument('--efi-sha256', required=True)
    parser.add_argument('--code-sha256', required=True)
    parser.add_argument('--vars-sha256', required=True)
    args = parser.parse_args()
    try:
        print(verify(args.iso, args.iso_sha256, args.efi_sha256,
                     args.code_sha256, args.vars_sha256))
    except (OSError, ValueError, RuntimeError, PyCdlibException, PyFATException, FSError) as err:
        parser.exit(1, f'verify_w01_media: {err}\n')


if __name__ == '__main__':
    main()
