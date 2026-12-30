"""Makes the start medium of an in-place image with `link` as a CD image, from the start files that bcdboot has written.

usage: python -B lab/make_cd.py <tree> <loader> <new .iso>

  <tree>    the files of the volume that `bcdboot C:\\Windows /s M: /f UEFI` wrote to, with EFI\\Microsoft\\Boot\\bootmgfw.efi
            renamed to hvbootmg.efi, the name that the loader starts
  <loader>  build\\IPLINK-<ID>.EFI of `firmware\\build.cmd inplace port-<ID> link`, or with the word packets behind it
            build\\IPLINKN-<ID>.EFI, which reads hvlink.txt in the root of the tree, and so do IPLINKI-<ID>.EFI (iommu behind
            packets) and its negative IPLINKC-<ID>.EFI (port-common). No other loader is taken: those of the bench do not
            close the port, or go back to the firmware from a refusal, and Windows would start with it open

The tree is on the CD twice, with the same bytes:
  - in a FAT image behind the El Torito entry with platform EFh. The firmware reads this one and starts \\EFI\\BOOT\\BOOTX64.EFI;
  - in the CD's own file systems, ISO 9660 and UDF 1.02, the form of Microsoft's installation media
    (learn.microsoft.com, "UEFI Installation Media Format and default boot behavior").
Windows starts from such a CD, with the loader in front of it (trials 513 and 517, observed on VMware nested SVM). In which of the two
the boot manager looks for its BCD is not known.
BOOTX64.EFI becomes the loader, and only the FAT image has it: a firmware that reads UDF would offer it on a second volume, which is
another way to start something, LINK WINDOWS ALONE. What Windows left on the medium for itself stays out.

It runs on Windows only, whose IMAPI2 writes the image, and needs pyfatfs: build\\tools\\packenv, which firmware\\build.cmd makes, has it.
An ISO that is there already is never written over, and a run that fails leaves none.
"""
import base64
import hashlib
import shutil
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from pyfatfs.PyFat import PyFat
from pyfatfs.PyFatFS import PyFatFS

LEFT_OUT = {'$recycle.bin', 'system volume information'}
FOR_A_PORT = b'HV:IP:LINK:FOR:ID='  # a line of the log that only an image with HV_IP_PORT_ID has (firmware/ip_loader.c)
SIZE = 31 * 2**20  # below 65536 sectors of 512 bytes, so that the catalog's 16-bit count can hold it
WRITE = r'''
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Runtime.InteropServices.ComTypes;
public static class Cd {
  public static void Save(object from, string to, int block, int count) {
    IStream s = (IStream)from; byte[] b = new byte[block]; IntPtr got = Marshal.AllocHGlobal(4);
    try { using (FileStream f = File.Create(to)) for (int i = 0; i < count; ++i) {
      s.Read(b, block, got); int n = Marshal.ReadInt32(got); if (n != block) throw new IOException("short read"); f.Write(b, 0, n); } }
    finally { Marshal.FreeHGlobal(got); } } }
'@
$fat = New-Object -ComObject ADODB.Stream
$fat.Open(); $fat.Type = 1; $fat.LoadFromFile('@FAT@')
$boot = New-Object -ComObject IMAPI2FS.BootOptions
$boot.AssignBootImage($fat); $boot.PlatformId = 0xEF; $boot.Emulation = 0; $boot.Manufacturer = 'HV'
$cd = New-Object -ComObject IMAPI2FS.MsftFileSystemImage
$cd.FileSystemsToCreate = 5; $cd.UDFRevision = 0x102; $cd.VolumeName = 'HVMEDIUM'
$cd.Root.AddTree('@TREE@', $false)
$cd.BootImageOptions = $boot
$made = $cd.CreateResultImage()
[Cd]::Save($made.ImageStream, '@ISO@', $made.BlockSize, $made.TotalBlocks)
'''


def make(tree, loader, iso):
    """@return the number of files in the FAT image; SystemExit with a sentence if there is no new ISO."""
    tree, loader, iso = (Path(x).resolve() for x in (tree, loader, iso))
    if iso.exists():
        raise SystemExit(f'{iso} is there already')
    windows = tree / 'EFI' / 'Microsoft' / 'Boot'
    if (windows / 'bootmgfw.efi').exists() or not (windows / 'hvbootmg.efi').is_file():
        raise SystemExit(f'{windows}: bootmgfw.efi has to be renamed to hvbootmg.efi, or the loader refuses')
    if FOR_A_PORT not in loader.read_bytes():
        raise SystemExit(f'{loader}: not the loader of `inplace port-<ID> link`, so it may start Windows with the port open')
    with TemporaryDirectory(dir=iso.parent) as folder:
        clean, fat, made = (Path(folder) / name for name in ('tree', 'boot.img', 'cd.iso'))
        shutil.copytree(tree, clean, ignore=lambda _, names: [n for n in names if n.lower() in LEFT_OUT])
        (clean / 'EFI' / 'Boot').mkdir(exist_ok=True)
        shutil.copyfile(loader, clean / 'EFI' / 'Boot' / 'BOOTX64.EFI')
        fat.touch()
        volume = PyFat()
        volume.mkfs(str(fat), PyFat.FAT_TYPE_FAT16, size=SIZE, label='HVMEDIUM')
        volume.close()
        files = sorted(p for p in clean.rglob('*') if p.is_file())
        with PyFatFS(str(fat)) as fs:
            for path in files:
                name = path.relative_to(clean).as_posix()
                fs.makedirs(name.rpartition('/')[0], recreate=True)
                fs.writebytes(name, path.read_bytes())
        with PyFatFS(str(fat), read_only=True) as fs:
            wrong = [p.name for p in files if fs.readbytes(p.relative_to(clean).as_posix()) != p.read_bytes()]
        if wrong:
            raise SystemExit(f'not the same in the FAT image: {wrong}')
        shutil.rmtree(clean / 'EFI' / 'Boot')
        script = WRITE
        for mark, path in (('@FAT@', fat), ('@TREE@', clean), ('@ISO@', made)):
            script = script.replace(mark, str(path).replace("'", "''"))
        code = base64.b64encode(script.encode('utf-16-le')).decode()
        done = subprocess.run(['powershell.exe', '-NoProfile', '-EncodedCommand', code], capture_output=True, text=True,
                              errors='replace', stdin=subprocess.DEVNULL)
        if done.returncode or done.stderr.strip() or not made.is_file():
            raise SystemExit(f'IMAPI2: {done.returncode} {done.stderr.strip()[:1500]}')
        made.rename(iso)
    return len(files)


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    iso = Path(sys.argv[3])
    count = make(*sys.argv[1:])
    with iso.open('rb') as file:
        print(f'{iso.name}: {iso.stat().st_size} bytes, {count} files in its FAT image\nSHA-256 {hashlib.file_digest(file, "sha256").hexdigest()}')


if __name__ == '__main__':
    main()
