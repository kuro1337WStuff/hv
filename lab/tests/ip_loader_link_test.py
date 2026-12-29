"""Link the in-place loader with orders, and with it the call view, as firmware\\build.cmd does.

    python lab/tests/ip_loader_link_test.py [--keep DIR]

The host tests are built with /O2 and have a C runtime. The loader is built with /O1 and has none, so an
intrinsic that becomes a call there passes every host test and ends in LNK2019 in the image. The compiler
and linker commands are read from build.cmd. Nothing is packed and nothing is written into the checkout.
It needs `cl`, `link` and `ml64` on PATH and the EDK II headers under build/tools.

Exit status 0 if it links, 1 if a command fails or build.cmd no longer has these lines.
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ORDERS = '2'  # `build.cmd inplace orders`


def one(pattern, text):
    found = re.search(pattern, text, re.M | re.S)
    if not found:
        raise SystemExit(f'FAIL build.cmd has no {pattern}')
    return found[1]


def run(command):
    done = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if done.returncode:
        missing = sorted(set(re.findall(r'unresolved external symbol [^\r\n]*', done.stdout)))
        if missing:  # what this test looks for: a call that only a C runtime could take
            raise SystemExit('FAIL the image does not link: ' + '; '.join(missing))
        print(done.stdout)
        raise SystemExit(f'FAIL {command[0]} exited {done.returncode}')


def link(out):
    script = (ROOT / 'firmware' / 'build.cmd').read_text(encoding='ascii')
    objects = []
    for name in one(r'^  set "SRC=ip_loader"\n  set "EXTRA_ASM=([^"\n]*)"', script).split():
        objects.append(str(out / f'{name}.obj'))
        run(['ml64', '/nologo', '/c', '/Ifirmware', '/Fo' + objects[-1], f'firmware\\{name}.asm'])
    flags = one(r'^if defined ORDERS \(\n(?:  [^\n]*\n)*?  set "CASE_FLAGS=([^"\n]*)"', script)
    values = {'%OPT%': one(r'^set "OPT=([^"\n]*)"', script), '%SRC%': 'ip_loader', '%EFI%': 'loader',
              '%INC_EDK%': 'build\\tools\\edk2\\MdePkg\\Include'}
    lists = {'%CASE_FLAGS%': flags.replace('%ORDERS%', ORDERS).split(), '%EXTRA_OBJS%': objects, '%ASM_OBJ%': [], '%CPUID_OBJ%': []}
    for line in (one(r'^(cl [^\n]* firmware\\%SRC%\.c) \|\|', script), one(r'^(link [^\n]*%EXTRA_OBJS%) \|\|', script)):
        command = []
        for word in line.replace('"', '').split():
            if word not in lists:
                word = word.replace('build\\%EFI%', str(out / 'loader'))
                for name, value in values.items():
                    word = word.replace(name, value)
            command += lists.get(word, [word])
        run(command)
    if not (out / 'loader.EFI').is_file():
        raise SystemExit('FAIL link wrote no image')


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--keep', type=Path, help='an existing directory for the objects, the map and the image')
    keep = parser.parse_args().keep
    if keep:
        link(keep.resolve())
    else:
        with tempfile.TemporaryDirectory() as directory:
            link(Path(directory))
    print('ip_loader_link: the loader with orders links without a C runtime')
    return 0


if __name__ == '__main__':
    sys.exit(main())
