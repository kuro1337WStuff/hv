"""Stage trial 139's stock OVMF split flash in a new local attempt directory."""
import argparse
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from zipfile import BadZipFile, ZipFile


# GitHub Actions w01-split-flash, run 45867767076, artifact 15140669238.
ARCHIVE = (1132153, '574a18911cee58932377f6e484dfcdaa40853fb793a8c623d66715a037826d4d')
MEMBERS = {
    'W01CODE.FD': (0x37c000, '0d8702e744ae752ba72454a42613df0bf82c5a8831fd6ee52e3c55fa5ea4cfdf'),
    'W01VARS.FD': (0x84000, '5d2ac383371b408398accee7ec27c8c09ea5b74a0de0ceea6513388b15be5d1e'),
    'SECFV.Fv.map': (310, '34d7097ce4b0f80fa61193e7598f881ad2eb75839aabe30d01e16b85264659f0'),
}


def admitted(stream, name, pin):
    """Return the original bytes only when both size and digest match the build pin."""
    size, digest = pin
    data = stream.read(size + 1)
    if len(data) != size:
        raise ValueError(f'{name}: expected exactly {size} bytes')
    if sha256(data).hexdigest() != digest:
        raise ValueError(f'{name}: SHA-256 mismatch')
    return data


def read_members(open_member):
    """Read all published members before creating any destination files."""
    files = {}
    for name, pin in MEMBERS.items():
        with open_member(name) as stream:
            files[name] = admitted(stream, name, pin)
    return files


def stage(source, attempt):
    """Create independent CODE and VARS under a new, caller-controlled directory.

    A directory input authenticates the members, not their ZIP container. Once
    created, even a partially written attempt is never replaced or resumed.
    """
    if source.is_dir():
        files = read_members(lambda name: (source / name).open('rb'))
        witness = 'extracted members (archive not presented)'
    else:
        with source.open('rb') as stream:
            archive = admitted(stream, source, ARCHIVE)
        with ZipFile(BytesIO(archive)) as package:
            files = read_members(package.open)
        witness = 'archive 15140669238 and members'

    attempt.mkdir(mode=0o700)  # Exclusive claim; never resume or replace prior state.
    for name, mode in (('W01CODE.FD', 0o444), ('W01VARS.FD', 0o600)):
        destination = attempt / name
        with destination.open('xb') as stream:
            stream.write(files[name])
        destination.chmod(mode)
    return witness


def main():
    """Stage a cold firmware pair without opening a VM or accessing any disk image."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='original Actions ZIP or extracted W01 directory')
    parser.add_argument('attempt', type=Path, help='new directory under an existing private local parent')
    args = parser.parse_args()
    try:
        witness = stage(args.source, args.attempt)
    except (OSError, ValueError, BadZipFile, KeyError) as exc:
        parser.exit(1, f'Staging refused: {exc}\n')
    print(f'Staged {witness} in {args.attempt}')


if __name__ == '__main__':
    main()
