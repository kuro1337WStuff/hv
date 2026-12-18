"""Build firmware images in two scratch trees and require byte-identical EFI files.

Run from any directory on a Windows host with the x64 MSVC build tools:

    python lab/tests/reproducible_image_test.py [--inputs DIR] [--keep] ["PROFILE ARGS" ...]

Each scratch tree is a copy of this checkout's ``firmware/`` (uncommitted edits
included) under a different path of a different length, with its own ``build/``.
``--inputs`` (default: this checkout's ``build``) supplies the staged inputs that
``firmware\\build.cmd`` does not create offline: ``tools`` (edk2 headers and the
pack environment; linked, not copied), ``w01`` and ``w01_pin.h`` (copied).
Every command is one ``firmware\\build.cmd`` argument list; the default is the
stock board's debug and release images and the three debug variants.

Pass: every ``build\\*.EFI`` exists in both trees with the same SHA-256, and the
control differs. The control rebuilds the first command in both trees with
``/Brepro`` removed from the copied ``build.cmd`` and requires different EFI
bytes there: a comparison that cannot see a link time stamp proves nothing.

Only EFI images are compared. The ISO around an image is not reproducible: the
FAT and ISO 9660 writers record the time of packing.

Exit status 0 on pass, 1 on a difference, a failed build or a missing input.
The hashes are printed either way; nothing is written into the checkout.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from hashlib import sha256
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_COMMANDS = (
    'l1-stock-uefi debug',
    'l1-stock-uefi release',
    'l1-stock-uefi debug profile-off',
    'l1-stock-uefi debug event-fixture',
    'l1-stock-uefi debug event-fixture-negative',
)
# Two roots that differ in depth and length, so a recorded path cannot match by accident.
TREES = ('a', os.path.join('second-tree-with-a-longer-path', 'nested', 'b'))


def make_tree(tree, inputs, strip_repro):
    """Create one scratch checkout: firmware/ copied, build/ with the staged inputs."""
    shutil.copytree(ROOT / 'firmware', tree / 'firmware')
    build = tree / 'build'
    build.mkdir()
    shutil.copy2(inputs / 'w01_pin.h', build / 'w01_pin.h')
    shutil.copytree(inputs / 'w01', build / 'w01')
    # A junction needs no privilege and keeps the pack environment's own paths valid.
    subprocess.run(['cmd', '/c', 'mklink', '/J', str(build / 'tools'), str((inputs / 'tools').resolve())],
                   check=True, capture_output=True)
    if strip_repro:
        script = tree / 'firmware' / 'build.cmd'
        text = script.read_bytes()
        if b' /Brepro ' not in text:
            raise SystemExit('control: build.cmd has no /Brepro to remove')
        script.write_bytes(text.replace(b' /Brepro ', b' '))


def build(tree, command):
    """Run one firmware\\build.cmd command in `tree`; raise SystemExit with its output on failure."""
    env = {k: v for k, v in os.environ.items() if k.upper() != 'HV_STOCK_SMP'}
    done = subprocess.run(['cmd', '/c', 'firmware\\build.cmd', *command.split()], cwd=tree, env=env,
                          capture_output=True, text=True, errors='replace')
    if done.returncode:
        raise SystemExit(f'build failed in {tree}: firmware\\build.cmd {command}\n{done.stdout}{done.stderr}')


def images(tree):
    """SHA-256 of every EFI image the builds left in `tree`."""
    return {p.name: sha256(p.read_bytes()).hexdigest() for p in sorted((tree / 'build').glob('*.EFI'))}


def run(scratch, inputs, commands, strip_repro):
    """Build `commands` in both trees under `scratch`; return the two name -> digest maps."""
    result = []
    for name in TREES:
        tree = scratch / name
        tree.mkdir(parents=True)
        make_tree(tree, inputs, strip_repro)
        for command in commands:
            build(tree, command)
        result.append(images(tree))
    return result


def remove(scratch):
    """Delete the scratch trees without following the tools junctions."""
    for link in scratch.rglob('build/tools'):
        os.rmdir(link)
    shutil.rmtree(scratch)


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
        first, second = run(scratch / 'check', args.inputs, args.commands, strip_repro=False)
        if not first or first.keys() != second.keys():
            print(f'FAIL image sets differ: {sorted(first)} / {sorted(second)}')
            failed = True
        for name in sorted(first.keys() & second.keys()):
            same = first[name] == second[name]
            failed |= not same
            print(f'{"same" if same else "DIFF"} {name} {first[name]}' + ('' if same else f' {second[name]}'))
        first, second = run(scratch / 'control', args.inputs, args.commands[:1], strip_repro=True)
        blind = [name for name in first if first[name] == second.get(name)]
        if not first or blind:
            print(f'FAIL control: images without /Brepro did not differ: {blind}')
            failed = True
        else:
            print(f'control differs without /Brepro: {", ".join(sorted(first))}')
    finally:
        if args.keep:
            print(f'kept {scratch}')
        else:
            remove(scratch)
    print('FAIL' if failed else 'PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
