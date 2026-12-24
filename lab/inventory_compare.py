"""Compare what inventory.exe wrote without and with the hypervisor.

Usage:
    python lab/inventory_compare.py --without A1.txt A2.txt ... --with B1.txt B2.txt ... [--log SERIAL.log ...] [--known FILE]

Each arm needs at least two files, better one for each start of the machine: a value that changes by itself shows only
in a second file. All files have to be complete and written by the same revision with the same rights and kind of logon.

Printed are, in this order:

* NEW and KNOWN: facts that are the same in every file of an arm and differ between the arms. Known ones match an entry
  of the list, by default inventory_known.json beside this file, which is also the list of what is left to hide.
* VARIES ONLY WITH: facts that are the same in every file without the hypervisor and not with it. No entry covers them.
* VARIES: facts that already differ without the hypervisor, or change while the program runs. They prove nothing here,
  but SEPARATE marks those of which no value occurs in both arms: with more files they may turn out to be a difference.
* NOT ASKED: facts that are the same error in every file. Nothing is known about them, least of all that they are equal.
* TIME: the measured costs of both arms, side by side and without a verdict. The uptime that Windows logs is one too.
* UNSEEN: entries of the list that no difference matched.

An entry of the list has `key`, a pattern as of fnmatch, `reason`, `todo`, and one of these, which says what it covers:

* `change`: a regular expression for the whole text `<without> -> <with>`; a missing line is `absent`. A group and its
  \\1 hold what must not change.
* `clears`: hexadecimal digits, as many as the value has. Exactly these bits were set and are clear with the hypervisor.
* `memory`: true. The value is the one that follows from the value without the hypervisor and the memory that the
  hypervisor took. The serial logs of the starts with it name that (line HV:IP:MEM). Without --log it covers nothing.

Exit code: 0 no new difference, 1 at least one or a fact that varies only with the hypervisor, 2 the files or the list
cannot be used.
"""
import argparse
import fnmatch
import json
import os
import pathlib
import re
import sys

KNOWN = pathlib.Path(__file__).with_name('inventory_known.json')
KINDS = ('fact', 'cpu', 'vary', 'time', 'meta')
SAME_META = ('rev', 'rights', 'logon')
NEEDED_META = ('rev', 'rights')
MEASURED = 'event.EventLog.6013.*'  # "The system uptime is ... seconds"
ABSENT = 'absent'
VARYING = '(changes while the program runs) '
COVERS = ('change', 'clears', 'memory')
SHOWN = 300
PAGE = 0x1000
TAKEN = re.compile(r'HV:IP:MEM:BLOCK=([0-9A-F]+):BYTES=([0-9A-F]+):SHOWN=[0-9A-F]+:LOW=([0-9A-F]+)')
RESERVED = 'type:3:flags:0000'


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
        table[name] = VARYING + value if kind == 'vary' else value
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
        if set(entry) - {'key', 'reason', 'todo', *COVERS}:
            raise Unusable(f'{path}: unknown field in {entry}')
        if sum(name in entry for name in COVERS) != 1:
            raise Unusable(f'{path}: {entry["key"]} needs one of {", ".join(COVERS)}')
        try:
            re.compile(entry.get('change', ''))
            int(entry.get('clears', '0'), 16)
        except (re.error, ValueError) as error:
            raise Unusable(f'{path}: {entry["key"]}: {error}') from None
    return entries


def taken(paths):
    """The ranges [first, end) that the hypervisor took by these serial logs: the block with its shown pages and one more
    page, and the page below 1 MiB (firmware/ip_loader.c, the two calls of AllocatePages)."""
    found = set()
    for path in paths:
        try:
            lines = TAKEN.findall(pathlib.Path(path).read_bytes().decode('latin-1'))
        except OSError as error:
            raise Unusable(f'{path}: {error}') from None
        if not lines:
            raise Unusable(f'{path}: no line HV:IP:MEM')
        found.update(tuple(int(number, 16) for number in line) for line in lines)
    if len(found) > 1:
        raise Unusable('the logs name different blocks: compare the starts of each block apart')
    return [part for block, size, low in found for part in ((block, block + 2 * size + PAGE), (low, low + PAGE))]


def cut_out(ranges, first, end):
    """`ranges`, {first address: (end, type and flags)}, without [first, end)."""
    found = {}
    for start, (stop, kind) in ranges.items():
        if stop <= first or start >= end:
            found[start] = stop, kind
            continue
        if start < first:
            found[start] = first, kind
        if stop > end:
            found[end] = stop, kind
    return found


def join(ranges, first, end):
    """`ranges` with [first, end) as reserved memory. Windows shows reserved ranges that touch as one."""
    touching = {start: stop for start, (stop, kind) in ranges.items() if kind == RESERVED and start <= end and stop >= first}
    found = {start: value for start, value in ranges.items() if start not in touching}
    found[min([first, *touching])] = max([end, *touching.values()]), RESERVED
    return found


def lowered(value, at, size, less):
    """`value`, bytes as hexadecimal digits, with the little-endian number of `size` bytes at `at` lowered by `less`."""
    data = bytearray.fromhex(value)
    data[at:at + size] = (int.from_bytes(data[at:at + size], 'little') - less).to_bytes(size, 'little')
    return data.hex().upper()


SIZES = {
    'memory.usable': lambda value, less: f'{int(value, 16) - less:X}',
    'shared.physical-pages': lambda value, less: f'{int(value, 16) - less // PAGE:X}',
    'nt.basic': lambda value, less: lowered(value, 12, 4, less // PAGE),
    'nt.physical-memory': lambda value, less: lowered(value, 0, 8, less),
    'wmi.Win32_ComputerSystem.00.TotalPhysicalMemory': lambda value, less: str(int(value) - less),
}


def expected_memory(facts, parts):
    """What the lines about memory have to say once `parts` are taken: {key: value} from the facts without the hypervisor."""
    found, less = {}, 0
    for name, change in (('physical', cut_out), ('reserved', cut_out), ('loader-reserved', join)):
        before = {}
        for key, value in facts.items():
            if re.fullmatch(rf'map\.{name}\.[0-9A-F]{{12}}', key):
                stop, _, kind = value.partition(':')
                before[int(key[-12:], 16)] = int(stop, 16), kind
        after = before
        for first, end in parts:
            after = change(after, first, end)
        was, now = (sum(stop - start for start, (stop, _) in ranges.items()) for ranges in (before, after))
        found.update({f'map.{name}.{start:012X}': f'{stop:012X}:{kind}' for start, (stop, kind) in after.items()})
        found[f'map.{name}'] = f'ranges:{len(after)}:bytes:{now:X}'
        if name == 'physical':
            less = was - now
    for key, size in SIZES.items():
        if re.fullmatch('[0-9A-F]+', facts.get(key, '')):
            found[key] = size(facts[key], less)
    return found


def nature(values):
    """How a fact behaves in one arm: it `changes` while the program runs, is `steady`, or `varies` from file to file."""
    if all(value.startswith(VARYING) for value in values):
        return 'changes'
    return 'steady' if len(values) == 1 else 'varies'


def compare(without, with_):
    """Sort the facts of two lists of outputs: [(verdict, key, values without, values with)]. The verdict is `DIFFERS`,
    `VARIES ONLY WITH`, `VARIES SEPARATE`, `VARIES` or `NOT ASKED`; facts that are equal are left out."""
    found = []
    for key in sorted({key for run in without + with_ for key in run['fact']}):
        a, b = ({run['fact'].get(key, ABSENT) for run in arm} for arm in (without, with_))
        kinds = nature(a), nature(b)
        if kinds == ('steady', 'steady') and a == b:
            if all(part.startswith('error:') for part in next(iter(a)).split('|')):
                found.append(('NOT ASKED', key, a, b))
        elif kinds == ('changes', 'changes'):
            found.append(('VARIES', key, a, b))
        elif 'varies' not in kinds:
            found.append(('DIFFERS', key, a, b))
        elif kinds[0] == 'steady':
            found.append(('VARIES ONLY WITH', key, a, b))
        else:
            found.append(('VARIES' if a & b else 'VARIES SEPARATE', key, a, b))
    return found


def covers(entry, key, before, after, expected):
    """Whether the entry covers the change of this key from `before` to `after`."""
    if not fnmatch.fnmatchcase(key, entry['key']):
        return False
    if 'change' in entry:
        return bool(re.fullmatch(entry['change'], f'{before} -> {after}'))
    if 'memory' in entry:
        return bool(expected) and after == expected.get(key, ABSENT)
    bits = entry['clears']
    if not re.fullmatch(f'[0-9A-F]{{{len(bits)}}}', before) or len(after) != len(before):
        return False
    was, gone = int(before, 16), int(bits, 16)
    return was & gone == gone and after == f'{was & ~gone:0{len(bits)}X}'


def match(entries, key, before, after, expected=None):
    """The first entry that covers this change, or None."""
    return next((entry for entry in entries if covers(entry, key, before, after, expected)), None)


def check(paths, runs):
    for name in SAME_META:
        values = {run['meta'].get(name) for run in runs}
        if len(values) > 1 or name in NEEDED_META and None in values:
            listed = ', '.join(f'{path}: {run["meta"].get(name)}' for path, run in zip(paths, runs))
            raise Unusable(f'the files differ in {name}: {listed}')


def show(*arms):
    """The values of each arm as one text. Of long ones the part where they begin to differ, or the processors that do."""
    values = sorted(set().union(*arms))
    parts = [value.split('|') for value in values]
    if max(map(len, values)) <= SHOWN:
        def text(value):
            return value
    elif len(parts[0]) > 1 and len({len(part) for part in parts}) == 1:
        differ = [cpu for cpu, column in enumerate(zip(*parts)) if len(set(column)) > 1]

        def text(value):
            each = value.split('|')
            return ', '.join(f'processor {cpu}: {each[cpu]}' for cpu in differ[:8]) + (
                f', and {len(differ) - 8} more processors' if len(differ) > 8 else '')
    else:
        start = max(0, len(os.path.commonprefix(values)) - 40)

        def text(value):
            return ('...' if start else '') + value[start:start + SHOWN] + (
                '...' if len(value) > start + SHOWN else '') + f' ({len(value)} characters, from {start})'
    return [' / '.join(map(text, sorted(arm))) for arm in arms]


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--without', nargs='+', required=True, metavar='FILE')
    parser.add_argument('--with', nargs='+', required=True, metavar='FILE', dest='with_')
    parser.add_argument('--log', nargs='+', default=[], metavar='FILE')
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
        parts = taken(options.log)
    except Unusable as error:
        print(f'inventory_compare: {error}', file=sys.stderr)
        return 2
    expected = expected_memory(without[0]['fact'], parts) if parts else {}
    found = compare(without, with_)
    count, seen = dict.fromkeys(('NEW', 'KNOWN', 'VARIES ONLY WITH', 'VARIES SEPARATE', 'VARIES', 'NOT ASKED'), 0), []
    order = ('DIFFERS', 'VARIES ONLY WITH', 'VARIES SEPARATE', 'VARIES', 'NOT ASKED')
    for verdict, key, a, b in sorted(found, key=lambda row: order.index(row[0])):
        entry = None
        if verdict == 'DIFFERS':
            entry = match(entries, key, next(iter(a)), next(iter(b)), expected)
            verdict = 'KNOWN' if entry else 'NEW'
        count[verdict] += 1
        if verdict == 'NOT ASKED':
            print(f'NOT ASKED {key}: {show(a)[0]}')
            continue
        shown = show(a, b)
        print(f'{verdict} {key}\n    without: {shown[0]}\n    with:    {shown[1]}')
        if entry:
            seen.append(entry)
            print(f'    reason:  {entry["reason"]}\n    to do:   {entry["todo"]}')
    for key in sorted({key for run in without + with_ for key in run['time']}):
        print(f'TIME {key}')
        for name, arm in (('without:', without), ('with:   ', with_)):
            for run in arm:
                print(f'    {name} {run["time"].get(key, ABSENT)}')
    for entry in entries:
        if entry not in seen:
            print(f'UNSEEN {entry["key"]}: {entry["reason"]}')
    print(f'inventory_compare: {count["NEW"]} new, {count["KNOWN"]} known, {count["VARIES ONLY WITH"]} varying only with the '
          f'hypervisor, {count["VARIES SEPARATE"] + count["VARIES"]} varying, {count["NOT ASKED"]} not asked, {len(without)} files '
          f'without and {len(with_)} with the hypervisor, rights {without[0]["meta"]["rights"]}'
          + ('' if parts else ', no --log: the lines about memory are not covered'))
    return 1 if count['NEW'] or count['VARIES ONLY WITH'] else 0


if __name__ == '__main__':
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    sys.exit(main())
