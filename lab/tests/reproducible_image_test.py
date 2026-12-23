"""Build firmware images in two scratch trees and require byte-identical EFI and ISO files.

Run from any directory on a Windows host with the x64 MSVC build tools:

    python lab/tests/reproducible_image_test.py [--inputs DIR] [--keep] ["PROFILE ARGS" ...]

Each scratch tree is a copy of this checkout's ``firmware/`` (uncommitted edits
included) under a different path of a different length, with its own ``build/``.
``--inputs`` (default: this checkout's ``build``) supplies the staged inputs that
``firmware\\build.cmd`` does not create offline: ``tools`` (edk2 headers and the
pack environment; linked, not copied), ``w01`` and ``w01_pin.h`` (copied).
Every command is one ``firmware\\build.cmd`` argument list; the default is the
stock board's debug and release images and the four debug variants. The second
tree is built at least two seconds after the first, so a recorded time shows.

Pass: every ``build\\*.EFI``, link map (``build\\*.map``), ``build\\*.iso`` and
build record (``build\\*.build.txt``) exists in both trees with the same
SHA-256, and both controls differ. The objects are not compared: they hold a
time stamp and their absolute path. Equal hashes hold for one toolchain
version: the compiler, linker and assembler versions and the packer's library
versions are printed from the first build record. Each control rebuilds the
first command
in two fresh trees with one rule removed from the copied sources, because a
comparison that cannot see a time stamp proves nothing:

- link control: ``/Brepro`` removed from the ``link`` command of ``build.cmd``,
  the one tool that has it; the EFI must differ;
- pack control: the fixed media clock removed from ``pack_iso.py``; the EFI
  must still be equal and the ISO must differ.

Exit status 0 on pass, 1 on a difference, a failed build or a missing input.
The hashes are printed either way; nothing is written into the checkout.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import time
from hashlib import sha256
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_COMMANDS = (
    'l1-stock-uefi debug',
    'l1-stock-uefi release',
    'l1-stock-uefi release -smp',
    'l1-stock-uefi bench',
    'l1-stock-uefi debug profile-off',
    'l1-stock-uefi debug event-fixture',
    'l1-stock-uefi debug event-fixture-negative',
    'l1-stock-uefi debug event-fixture-sti',
)
# Two roots that differ in depth and length, so a recorded path cannot match by accident.
TREES = ('a', os.path.join('second-tree-with-a-longer-path', 'nested', 'b'))
# Control name -> (file under firmware/, bytes to find, replacement).
MUTATIONS = {
    'link': ('build.cmd', b' /Brepro ', b' '),
    'pack': ('pack_iso.py', b' as tmp, media_clock():', b' as tmp:'),
}


def make_tree(tree, inputs, control):
    """Create one scratch checkout: firmware/ copied, build/ with the staged inputs."""
    shutil.copytree(ROOT / 'firmware', tree / 'firmware')
    build = tree / 'build'
    build.mkdir()
    shutil.copy2(inputs / 'w01_pin.h', build / 'w01_pin.h')
    shutil.copytree(inputs / 'w01', build / 'w01')
    # A junction needs no privilege and keeps the pack environment's own paths valid.
    subprocess.run(['cmd', '/c', 'mklink', '/J', str(build / 'tools'), str((inputs / 'tools').resolve())],
                   check=True, capture_output=True)
    if control:
        name, find, replacement = MUTATIONS[control]
        source = tree / 'firmware' / name
        text = source.read_bytes()
        if find not in text:
            raise SystemExit(f'{control} control: {name} has no {find!r} to remove')
        source.write_bytes(text.replace(find, replacement))


def build(tree, command):
    """Run one firmware\\build.cmd command in `tree`; raise SystemExit with its output on failure."""
    env = {k: v for k, v in os.environ.items() if k.upper() != 'HV_STOCK_SMP'}
    done = subprocess.run(['cmd', '/c', 'firmware\\build.cmd', *command.split()], cwd=tree, env=env,
                          capture_output=True, text=True, errors='replace')
    if done.returncode:
        raise SystemExit(f'build failed in {tree}: firmware\\build.cmd {command}\n{done.stdout}{done.stderr}')


def images(tree):
    """SHA-256 of every EFI image, link map, ISO image and build record the builds left in `tree`."""
    found = sorted(p for p in (tree / 'build').iterdir() if p.suffix.lower() in ('.efi', '.map', '.iso', '.txt'))
    return {p.name: sha256(p.read_bytes()).hexdigest() for p in found}


def print_tools(tree):
    """Print the tool and library lines of the first build record in `tree`."""
    records = sorted((tree / 'build').glob('*.build.txt'))
    if not records:
        raise SystemExit(f'no build record in {tree}')
    for line in records[0].read_text(encoding='ascii').splitlines():
        if not line.startswith(('command:', 'env ', 'input ', 'image ')):
            print(line)


def run(scratch, inputs, commands, control=None):
    """Build `commands` in both trees under `scratch`; return the two name -> digest maps."""
    result = []
    for name in TREES:
        if result:
            time.sleep(2)  # one FAT time unit; ISO 9660 records whole seconds
        tree = scratch / name
        tree.mkdir(parents=True)
        make_tree(tree, inputs, control)
        for command in commands:
            build(tree, command)
        result.append(images(tree))
    return result


def remove(scratch):
    """Delete the scratch trees without following the tools junctions."""
    for link in scratch.rglob('build/tools'):
        os.rmdir(link)
    shutil.rmtree(scratch)


def control_failed(scratch, inputs, command, control, must_differ, must_match):
    """Run one control; print its verdict. True when a file that must differ did not, or the reverse."""
    first, second = run(scratch / control, inputs, [command], control)
    blind = [n for n in first if n.lower().endswith(must_differ) and first[n] == second.get(n)]
    moved = [n for n in first if n.lower().endswith(must_match) and first[n] != second.get(n)]
    seen = [n for n in first if n.lower().endswith(must_differ)]
    if not seen or blind or moved:
        print(f'FAIL {control} control: no difference in {blind or seen}, unexpected difference in {moved}')
        return True
    print(f'{control} control differs as required: {", ".join(sorted(seen))}')
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('commands', nargs='*', default=list(DEFAULT_COMMANDS),
                        help='firmware\\build.cmd argument lists, one quoted string each')
    parser.add_argument('--inputs', type=Path, default=ROOT / 'build',
                        help='directory holding tools, w01 and w01_pin.h')
    parser.add_argument('--keep', action='store_true', help='leave the scratch trees for inspection')
    args = parser.parse_args()
    for name in ('tools', 'w01', 'w01_pin.h'):
        if not (args.inputs / name).exists():
            raise SystemExit(f'missing staged input: {args.inputs / name}')

    failed = False
    scratch = Path(tempfile.mkdtemp(prefix='hv-repro-'))
    try:
        first, second = run(scratch / 'check', args.inputs, args.commands)
        print_tools(scratch / 'check' / TREES[0])
        if not first or first.keys() != second.keys():
            print(f'FAIL image sets differ: {sorted(first)} / {sorted(second)}')
            failed = True
        for name in sorted(first.keys() & second.keys()):
            same = first[name] == second[name]
            failed |= not same
            print(f'{"same" if same else "DIFF"} {name} {first[name]}' + ('' if same else f' {second[name]}'))
        failed |= control_failed(scratch, args.inputs, args.commands[0], 'link', '.efi', ())
        failed |= control_failed(scratch, args.inputs, args.commands[0], 'pack', '.iso', '.efi')
    finally:
        if args.keep:
            print(f'kept {scratch}')
        else:
            remove(scratch)
    print('FAIL' if failed else 'PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
