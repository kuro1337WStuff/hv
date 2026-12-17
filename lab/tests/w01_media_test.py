"""Exercise W01 ISO readback against a synthetic, boot-catalog-selected FAT image."""
import hashlib
from pathlib import Path
import tempfile
import sys

import pycdlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'firmware'))

from pack_iso import pack
from verify_w01_media import verify
from w01_media import STOCK_CODE_SHA256, STOCK_VARS_SHA256, pack_and_verify, require_stock_pair


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def rejected(callable_) -> None:
    try:
        callable_()
    except ValueError:
        return
    raise AssertionError('invalid stock media was accepted')


def main() -> None:
    efi = b'EFI fixture: not executable firmware'
    code = b'C' * 0x37c000
    vars_data = b'V' * 0x84000
    efi_sha, code_sha, vars_sha = map(digest, (efi, code, vars_data))
    pins = tuple(map(bytes.fromhex, (STOCK_CODE_SHA256, STOCK_VARS_SHA256)))
    require_stock_pair(pins)
    rejected(lambda: require_stock_pair(pins[::-1]))
    rejected(lambda: require_stock_pair((pins[0], bytes(32))))

    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        efi_path = root / 'BOOTX64.EFI'
        efi_path.write_bytes(efi)
        iso_path = root / 'stock.iso'
        files = (('W01CODE.FD', code), ('W01VARS.FD', vars_data))
        flash_digests = (hashlib.sha256(code).digest(), hashlib.sha256(vars_data).digest())
        report = pack_and_verify(efi_path, iso_path, files, flash_digests)
        iso_sha = digest(iso_path.read_bytes())
        assert verify(iso_path, iso_sha, efi_sha, code_sha, vars_sha) == report
        assert f'FAT {efi_sha}  {len(efi)} bytes  /EFI/BOOT/BOOTX64.EFI' in report
        assert f'FAT {code_sha}  {len(code)} bytes  /W01CODE.FD' in report
        assert f'FAT {vars_sha}  {len(vars_data)} bytes  /W01VARS.FD' in report

        rejected(lambda: verify(iso_path, iso_sha, efi_sha, vars_sha, code_sha))
        rejected(lambda: verify(iso_path, iso_sha, vars_sha, code_sha, vars_sha))
        rejected(lambda: verify(iso_path, '0' * 64, efi_sha, code_sha, vars_sha))
        # A catalog RBA can match ESP.IMG even when its *length* is wrong.
        with iso_path.open('rb') as src:
            catalog_iso = pycdlib.PyCdlib()
            catalog_iso.open_fp(src)
            catalog_offset = catalog_iso.get_record(iso_path='/BOOT.CAT;1').extent_location() * 2048
            outer_extra = root / 'extra-iso-file.iso'
            catalog_iso.add_file(str(efi_path), iso_path='/EXTRA.BIN;1')
            catalog_iso.write(str(outer_extra))
            catalog_iso.close()
        rejected(lambda: verify(outer_extra, digest(outer_extra.read_bytes()), efi_sha, code_sha, vars_sha))
        truncated = bytearray(iso_path.read_bytes())
        truncated[catalog_offset + 32 + 6:catalog_offset + 32 + 8] = b'\x01\x00'
        truncated_path = root / 'short-catalog.iso'
        truncated_path.write_bytes(truncated)
        rejected(lambda: verify(truncated_path, digest(truncated), efi_sha, code_sha, vars_sha))

        extra_path = root / 'extra.iso'
        pack(efi_path, extra_path,
             esp_files=(('W01CODE.FD', code), ('W01VARS.FD', vars_data), ('EXTRA.BIN', b'extra')))
        extra = extra_path.read_bytes()
        rejected(lambda: verify(extra_path, digest(extra), efi_sha, code_sha, vars_sha))

        swapped_efi = root / 'swapped.efi'
        swapped_efi.write_bytes(vars_data)
        swapped = root / 'swapped.iso'
        pack(swapped_efi, swapped, esp_files=(('W01CODE.FD', code), ('W01VARS.FD', efi)))
        rejected(lambda: verify(swapped, digest(swapped.read_bytes()), efi_sha, code_sha, vars_sha))

    print('W01 media readback: selected EFI boot image and exact EFI/CODE/VARS pins verified; swapped pins and extra payload refused.')


if __name__ == '__main__':
    main()
