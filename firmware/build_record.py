"""Write the record of one firmware build beside its image, and print it.

    python build_record.py --out FILE --command TEXT --image PATH... [--input PATH]... [--env NAME]...

A hash of an image repeats only for the same sources, inputs and tools. This
record names the tools and inputs, so a hash can be traced to them:

    command: the build command line, in lower case (build.cmd compares its
             arguments without regard to case)
    env NAME=VALUE: each --env variable, and each of CL, _CL_, LINK, _LINK_
             and ML (options the tools read from the environment), that is set
    cl / link / ml64: the version line each tool on PATH prints
    python, pycdlib, pyfatfs: the packer's interpreter and library versions
    input NAME: sha256=... bytes=...   each staged input file
    image NAME: sha256=... bytes=...   each output image

`cl`, `link` and `ml64` are the ones the build used only when this runs in the
environment that ran them, which is how firmware\\build.cmd calls it. The tool a
developer prompt put on PATH first wins over the one build.cmd asks for, so the
record reads the tools themselves and no installation path. It holds no time,
host name or path outside the checkout: one command in one environment gives
one record, wherever and whenever it runs. Nothing here goes into an image.

Not identified, although each can change an image: the source revision, the
edk2 header tree under build\\tools, and the Windows SDK and compiler headers of
the installation.

Exit status 1 when a tool is not on PATH or a named file is missing.
"""
import argparse
import os
import platform
import shutil
import subprocess
import sys
from hashlib import sha256
from importlib import metadata
from pathlib import Path


def tool_version(name):
    """The first line `name` prints when run without arguments (its version banner)."""
    path = shutil.which(name)
    if not path:
        raise SystemExit(f'build record: {name} is not on PATH')
    done = subprocess.run([path], capture_output=True, text=True, errors='replace', stdin=subprocess.DEVNULL)
    for line in (done.stderr + '\n' + done.stdout).splitlines():
        if 'Version' in line:
            return line.strip()
    raise SystemExit(f'build record: {name} printed no version line')


def file_line(kind, path):
    """`<kind> <file name>: sha256=<hex> bytes=<n>` for one file."""
    data = Path(path).read_bytes()
    return f'{kind} {Path(path).name}: sha256={sha256(data).hexdigest()} bytes={len(data)}'


# Options cl, link and ml64 take from the environment in addition to their command lines.
TOOL_ENV = ('CL', '_CL_', 'LINK', '_LINK_', 'ML')


def record(command, images, inputs, env_names):
    """The record as a list of lines, in a fixed order."""
    lines = [f'command: {command.lower()}']
    lines += [f'env {name}={os.environ[name]}' for name in (*env_names, *TOOL_ENV) if os.environ.get(name)]
    lines += [f'{name}: {tool_version(name)}' for name in ('cl', 'link', 'ml64')]
    lines.append(f'python: {platform.python_version()}')
    lines += [f'{name}: {metadata.version(name)}' for name in ('pycdlib', 'pyfatfs')]
    lines += [file_line('input', path) for path in inputs]
    lines += [file_line('image', path) for path in images]
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--command', required=True)
    parser.add_argument('--image', action='append', default=[], type=Path)
    parser.add_argument('--input', action='append', default=[], type=Path)
    parser.add_argument('--env', action='append', default=[])
    args = parser.parse_args()
    missing = [str(path) for path in args.image + args.input if not path.is_file()]
    if missing:
        raise SystemExit(f'build record: missing {", ".join(missing)}')
    text = '\n'.join(record(args.command, args.image, args.input, args.env)) + '\n'
    args.out.write_bytes(text.encode('ascii'))
    sys.stdout.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
