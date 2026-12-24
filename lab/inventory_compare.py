"""Compare what inventory.exe wrote without and with the hypervisor.

Usage:
    python lab/inventory_compare.py --without A1.txt A2.txt ... --with B1.txt B2.txt ... [--known FILE]

Each arm needs at least two files, better one for each start of the machine: a value that changes by itself shows only
in a second file. All files have to be complete and written by the same revision with the same rights.

Printed are, in this order:

* NEW and KNOWN: facts that are the same in every file of an arm and differ between the arms. Known ones match an entry
  of the list, by default inventory_known.json beside this file, which is also the list of what is left to hide.
* VARIES: facts that already differ within an arm. They prove nothing here, but SEPARATE marks those of which no value
  occurs in both arms: with more files they may turn out to be a difference.
* TIME: the measured costs of both arms, side by side and without a verdict. The uptime that Windows logs is one too.
* UNSEEN: entries of the list that no difference matched.

An entry of the list has `key`, a pattern as of fnmatch, `reason`, `todo`, and optionally `with`, a regular expression
for the whole value with the hypervisor (`absent` for a missing line). With it the entry does not cover another value.

Exit code: 0 no new difference, 1 at least one, 2 the files or the list cannot be used.
"""
import argparse
import fnmatch
import json
import pathlib
import re
import sys

KNOWN = pathlib.Path(__file__).with_name('inventory_known.json')
KINDS = ('fact', 'cpu', 'vary', 'time', 'meta')
SAME_META = ('rev', 'rights')
MEASURED = 'event.EventLog.6013.*'  # "The system uptime is ... seconds"
ABSENT = 'absent'
VARYING = '(changes while the program runs)'


class Unusable(Exception):
    """The input does not allow a comparison."""


def read(path):
    """The lines of one output as {kind: {key: value}}; `cpu` and `vary` lines are among the facts. A key that is there
    again, as of two devices without a place, gets #2, #3 and so on."""
    found = {'fact': {}, 'time': {}, 'meta': {}}
    try:
        text = pathlib.Path(path).read_bytes().decode('utf-8', 'replace')
    except OSError as error:
        raise Unusable(f'{path}: {error}') from None
    for number, line in enumerate(text.split('\n'), 1):
        line = line.rstrip('\r')
        if not line:
            continue
        head, equals, value = line.partition('=')
        kind, space, key = head.partition(' ')
        if not equals or not space or kind not in KINDS:
            raise Unusable(f'{path}:{number}: not a line of inventory.exe')
        if fnmatch.fnmatchcase(key, MEASURED):
            kind = 'time'
        table = found[kind if kind in ('time', 'meta') else 'fact']
        name, again = key, 1
        while name in table:
            again += 1
            name = f'{key}#{again}'
        table[name] = VARYING if kind == 'vary' else value
    if found['meta'].get('end') != 'complete':
        raise Unusable(f'{path}: the output is not complete')
    return found


def known_list(path):
    """The checked entries of the list."""
    try:
        entries = json.loads(pathlib.Path(path).read_text(encoding='utf-8'))
    except (OSError, ValueError) as error:
        raise Unusable(f'{path}: {error}') from None
    for entry in entries:
        if not all(isinstance(entry.get(name), str) and entry[name].strip() for name in ('key', 'reason', 'todo')):
            raise Unusable(f'{path}: an entry needs key, reason and todo: {entry}')
        if set(entry) - {'key', 'reason', 'todo', 'with'}:
            raise Unusable(f'{path}: unknown field in {entry}')
        try:
            re.compile(entry.get('with', ''))
        except re.error as error:
            raise Unusable(f'{path}: {entry["key"]}: {error}') from None
    return entries


def compare(without, with_):
    """Sort the facts of two lists of outputs: (differences, varying), each a list of (key, values without, values with)."""
    differences, varying = [], []
    for key in sorted({key for run in without + with_ for key in run['fact']}):
        a, b = ({run['fact'].get(key, ABSENT) for run in arm} for arm in (without, with_))
        if len(a) > 1 or len(b) > 1:
            varying.append((key, a, b))
        elif a != b:
            differences.append((key, a, b))
    return differences, varying


def match(entries, key, value):
    """The first entry that covers this value of the arm with the hypervisor, or None."""
    for entry in entries:
        if fnmatch.fnmatchcase(key, entry['key']) and ('with' not in entry or re.fullmatch(entry['with'], value)):
            return entry
    return None


def check(paths, runs):
    for name in SAME_META:
        values = {run['meta'].get(name) for run in runs}
        if len(values) > 1 or None in values:
            listed = ', '.join(f'{path}: {run["meta"].get(name)}' for path, run in zip(paths, runs))
            raise Unusable(f'the files differ in {name}: {listed}')


def show(values):
    return ' / '.join(value if len(value) <= 300 else f'{value[:300]}... ({len(value)} characters)' for value in sorted(values))


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--without', nargs='+', required=True, metavar='FILE')
    parser.add_argument('--with', nargs='+', required=True, metavar='FILE', dest='with_')
    parser.add_argument('--known', default=KNOWN, metavar='FILE')
    options = parser.parse_args(arguments)
    try:
        if min(len(options.without), len(options.with_)) < 2:
            raise Unusable('each arm needs at least two files')
        paths = [pathlib.Path(path).resolve() for path in options.without + options.with_]
        if len(set(paths)) < len(paths):
            raise Unusable('a file is named twice')
        without, with_ = ([read(path) for path in arm] for arm in (options.without, options.with_))
        check(options.without + options.with_, without + with_)
        entries = known_list(options.known)
    except Unusable as error:
        print(f'inventory_compare: {error}', file=sys.stderr)
        return 2
    differences, varying = compare(without, with_)
    new, seen = 0, []
    for key, a, b in differences:
        entry = match(entries, key, next(iter(b)))
        if entry:
            seen.append(entry)
        else:
            new += 1
        print(f'{"KNOWN" if entry else "NEW"} {key}\n    without: {show(a)}\n    with:    {show(b)}')
        if entry:
            print(f'    reason:  {entry["reason"]}\n    to do:   {entry["todo"]}')
    for key, a, b in varying:
        print(f'VARIES{" SEPARATE" if not a & b else ""} {key}\n    without: {show(a)}\n    with:    {show(b)}')
    for key in sorted({key for run in without + with_ for key in run['time']}):
        print(f'TIME {key}')
        for name, arm in (('without:', without), ('with:   ', with_)):
            for run in arm:
                print(f'    {name} {run["time"].get(key, ABSENT)}')
    for entry in entries:
        if entry not in seen:
            print(f'UNSEEN {entry["key"]}: {entry["reason"]}')
    print(f'inventory_compare: {new} new, {len(differences) - new} known, {len(varying)} varying within an arm, '
          f'{len(without)} files without and {len(with_)} with the hypervisor, rights {without[0]["meta"]["rights"]}')
    return 1 if new else 0


if __name__ == '__main__':
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    sys.exit(main())
