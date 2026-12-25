"""Place the removable-media x64 EFI executable inside an El Torito FAT image.

The same inputs give the same ISO bytes on any host at any time. Every FAT
and ISO 9660 time field is MEDIA_TIME, with a zero offset from UTC, and the
FAT volume serial is the first four bytes of the SHA-256 of the EFI
executable. The pinned libraries take no time argument: pycdlib 1.22.0 reads
time.time() and converts with time.localtime(); pyfatfs 1.1.0 reads
DosDateTime.now(). pack() replaces those three reads while it runs and
restores them when it returns or raises. The serial is passed to mkfs()
explicitly because its default is not covered by that: without one, pyfatfs
builds the serial from time.localtime() called with no argument, which is the
real clock even while time.time() is replaced.
"""
import sys
import time
from contextlib import contextmanager
from datetime import datetime, timezone
from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import mock

import pycdlib
from pyfatfs.DosDateTime import DosDateTime
from pyfatfs.PyFat import PyFat
from pyfatfs.PyFatFS import PyFatFS

# The earliest instant a FAT directory entry can hold.
MEDIA_TIME = datetime(1980, 1, 1, tzinfo=timezone.utc)


@contextmanager
def media_clock():
    """Make both image writers see MEDIA_TIME in UTC instead of the host clock and time zone."""
    seconds = MEDIA_TIME.timestamp()
    fat_now = staticmethod(lambda tz=None: DosDateTime(1980, 1, 1, tzinfo=tz))
    with mock.patch.object(DosDateTime, 'now', fat_now), \
            mock.patch.object(time, 'time', lambda: seconds), \
            mock.patch.object(time, 'localtime', time.gmtime):
        yield


def volume_serial(binary: Path) -> int:
    """FAT volume serial for the image that boots `binary`: nonzero, from the file's SHA-256."""
    return int.from_bytes(sha256(binary.read_bytes()).digest()[:4], 'little') or 1


def pack(binary: Path, output: Path, root_files=(), *, esp_files=()) -> None:
    with TemporaryDirectory(dir=output.parent) as tmp, media_clock():
        esp = Path(tmp) / 'esp.img'
        esp.touch()
        fat = PyFat()
        serial = volume_serial(binary)
        if esp_files:
            fat.mkfs(str(esp), PyFat.FAT_TYPE_FAT16, size=32 * 1024 * 1024, label='HVPROBE', volume_id=serial)
        else:
            fat.mkfs(str(esp), PyFat.FAT_TYPE_FAT12, size=1440 * 1024, label='HVPROBE', volume_id=serial)
        fat.close()
        with PyFatFS(str(esp), utc=True) as fs:
            fs.makedirs('EFI/BOOT')
            with binary.open('rb') as src:
                fs.upload('EFI/BOOT/BOOTX64.EFI', src)
            for name, path in root_files:
                with path.open('rb') as src:
                    fs.upload(name, src)
            for name, contents in esp_files:
                if '/' in name:
                    fs.makedirs(name.rpartition('/')[0], recreate=True)
                fs.writebytes(name, contents)
        iso = pycdlib.PyCdlib()
        # Level 2 permits the four-character extension in limine.conf.
        iso.new(vol_ident='HVUEFIPROBE', interchange_level=2 if root_files else 1)
        try:
            iso.add_file(str(esp), iso_path='/ESP.IMG;1')
            for name, path in root_files:
                iso.add_file(str(path), iso_path=f'/{name.upper()};1')
            # The 32 MiB ESP is 65536 sectors, one beyond the catalog's u16.
            # UEFI defines count 0 as extending from the image to end of disc.
            iso.add_eltorito('/ESP.IMG;1', platform_id=0xef, efi=True,
                             boot_load_size=0 if esp_files else None)
            image = Path(tmp) / 'probe.iso'
            iso.write(str(image))
        finally:
            iso.close()
        image.replace(output)


if __name__ == '__main__':
    # Each further argument is <name on the medium>=<file>.
    more = [argument.partition('=') for argument in sys.argv[3:]]
    pack(Path(sys.argv[1]), Path(sys.argv[2]), esp_files=[(name, Path(file).read_bytes()) for name, _, file in more])
