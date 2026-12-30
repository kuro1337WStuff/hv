"""Where the ticks of one trapped call go: what lab/guest/hvonecall.c measured against the lines HV:IP:TRAP:PARTS= of the same boot.

The image of `inplace serial-parts` counts the parts of a trap's exits since its start (firmware/ip_trap_parts.h) and prints them for each order
`traps`. One such order in front of the calls and one behind them give the parts of these calls alone. The program has timed every one of them,
so its sum can be set against theirs:

    guest = IN whole + HIT outside + HIT whole + OUT outside + OUT whole + rest

`rest` is what no reading of the hypervisor covers: the way from the call to the first reading of the way in, the way back from the last reading
of the way out, whatever interrupted the program, and `outside` of an exit that had another one in front of it. The way back is an entry with a
flush, as the one behind the way in is, whose time is in `outside` of the hit. So the two should be about as long.

Everything here is ticks of the TSC of one bench. A number is compared inside one boot, or with the other boots of the same run."""
import re
from statistics import mean, median

KINDS = ('IN', 'HIT', 'OUT')
PIECES = ('EXIT', 'TAKE', 'JUDGE', 'CONTROL', 'DONE', 'LOOK', 'ORDER', 'ENTER', 'STORE', 'ROOT', 'READ', 'SITES', 'WRITE', 'CHECK', 'LAST')
PARTS = (*PIECES, 'WHOLE', 'OUTSIDE')
WORDS = ('SUM', 'LEAST', 'MOST')
HEAD = 'HV:IP:TRAP:PARTS='
LINE = re.compile(HEAD + r'([0-9A-F]{16}):(IN|HIT|OUT):(SUM|LEAST|MOST):EXITS=([0-9A-F]{16}):GAPS=([0-9A-F]{16})((?::[A-Z]+=[0-9A-F]{16})+)')
STORED = 'HV:IP:TRAP:STORED='
TIME = re.compile(r'(?m)^time phase=(\w+) op=(\w+) page=(\w+) n=(\d+) values=([\d,]+)$')
DONE = re.compile(r'(?m)^done=(\w+) phase=(\w+) n=(\d+) wrong=(\d+) ms=')


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_parts(serial):
    """@return {number of the order: {kind: {'exits', 'gaps', 'SUM', 'LEAST', 'MOST'}}}, the last three each {part: ticks}"""
    orders = {}
    for line in serial.splitlines():
        if HEAD not in line:
            continue
        m = LINE.fullmatch(line.strip())
        require(m, f'a line of the parts is not whole: {line.strip()[:80]}')
        number, exits, gaps = (int(m[i], 16) for i in (1, 4, 5))
        fields = re.findall(r':([A-Z]+)=([0-9A-F]{16})', m[6])
        require(tuple(name for name, _ in fields) == PARTS, f'order {number}, {m[2]} {m[3]}: other parts than this reader knows')
        kind = orders.setdefault(number, {}).setdefault(m[2], {'exits': exits, 'gaps': gaps})
        require(m[3] not in kind, f'order {number}: {m[2]} {m[3]} is there twice')
        require((kind['exits'], kind['gaps']) == (exits, gaps), f'order {number}: the lines of {m[2]} have other counts')
        kind[m[3]] = {name: int(value, 16) for name, value in fields}
    for number, kinds in orders.items():
        for name in KINDS:
            require(set(WORDS) <= set(kinds.get(name, ())), f'order {number}: the lines of {name} are not all there')
            row = kinds[name]['SUM']
            require(sum(row[x] for x in PIECES) == row['WHOLE'], f'order {number}: the parts of {name} do not add up to the whole')
    require(sorted(orders) == list(range(1, len(orders) + 1)), f'the orders are {sorted(orders)}')
    return orders


def read_stored(serial):
    """@return {number of the order: the entries that the hypervisor has stored in the tables of its traps since the start}. Empty for an
    image of trial 657, which did not count them"""
    stored = {}
    for line in serial.splitlines():
        if STORED not in line:
            continue
        m = re.fullmatch(STORED + r'([0-9A-F]{16}):ENTRIES=([0-9A-F]{16})', line.strip())
        require(m, f'a line of the stored entries is not whole: {line.strip()[:80]}')
        number, entries = (int(x, 16) for x in m.groups())
        require(number not in stored, f'order {number}: the stored entries are there twice')
        stored[number] = entries
    require(sorted(stored) == list(range(1, len(stored) + 1)), f'the orders with stored entries are {sorted(stored)}')
    require(list(stored.values()) == sorted(stored.values()), 'the count of stored entries went back')
    return stored


def read_program(text):
    """@return {(phase, op, page): [ticks]} of hvonecall.exe"""
    require('hvonecall ready' in text, 'the program was not ready')
    found = {}
    for phase, op, page, n, values in TIME.findall(text):
        ticks = [int(x) for x in values.split(',')]
        require(len(ticks) == int(n), f'{phase}: {len(ticks)} times and n={n}')
        require((phase, op, page) not in found, f'{phase}: {op} of {page} is there twice')
        found[phase, op, page] = ticks
    for order, phase, n, wrong in DONE.findall(text):
        require(wrong == '0', f'{order} {phase}: {wrong} calls returned something else')
        require(all(len(v) == int(n) for (p, op, _), v in found.items() if p == phase and f'{op}s' == order), f'{order} {phase}: not every one was timed')
    return found


def between(a, b):
    """@return what came between two orders: {kind: {'exits', 'gaps', 'ticks': {part: sum}, 'fresh'}}. `fresh`: there was none before, so the
    least and the most of `b` are those of this time alone"""
    came = {}
    for kind in KINDS:
        ticks = {part: b[kind]['SUM'][part] - a[kind]['SUM'][part] for part in PARTS}
        came[kind] = {'exits': b[kind]['exits'] - a[kind]['exits'], 'gaps': b[kind]['gaps'] - a[kind]['gaps'], 'ticks': ticks, 'fresh': not a[kind]['exits']}
        require(came[kind]['exits'] >= 0 and min(ticks.values()) >= 0, f'{kind}: a sum went back')
    return came


def account(came, times):
    """One call. @param came between() around these calls. @param times the program's, every one of them. @return ticks for each call"""
    calls = len(times)
    require(calls and came['IN']['exits'], 'no trapped call')
    each = {kind: {part: came[kind]['ticks'][part] / calls for part in PARTS} for kind in KINDS}
    whole, outside = (sum(each[kind][part] for kind in KINDS) for part in ('WHOLE', 'OUTSIDE'))
    guest = sum(times) / calls
    return {'calls': calls, 'guest': guest, 'median': median(times), 'parts': each, 'whole': whole, 'outside': outside, 'rest': guest - whole - outside,
            'exits': {kind: came[kind]['exits'] for kind in KINDS}, 'gaps': {kind: came[kind]['gaps'] for kind in KINDS}}


def largest(one, n=6):
    """@return the parts of a call that took most, as (kind, part, ticks for each call)"""
    rows = [(kind, part, one['parts'][kind][part]) for kind in KINDS for part in (*PIECES, 'OUTSIDE')]
    return sorted(rows, key=lambda row: -row[2])[:n]


def differences(one):
    """What is not as declaration.md of the course expects. Nothing here is a failure. @return a line for each"""
    said, calls, guest = [], one['calls'], one['guest']
    for kind, low, high in (('IN', 1, 1.05), ('HIT', 1, 1.05), ('OUT', 1, 1.05)):
        if not low <= one['exits'][kind] / calls <= high:
            said.append(f'{one["exits"][kind]} exits {kind} for {calls} calls, one for each was expected')
    for kind in ('HIT', 'OUT'):
        if (missed := one['exits'][kind] - one['gaps'][kind]) > calls * .05:
            said.append(f'{missed} exits {kind} had another exit in front, so the time outside of them is in the rest')
    outside = one['parts']['HIT']['OUTSIDE']
    if one['rest'] < 0:
        said.append(f'the parts are {-one["rest"]:.0f} ticks more than the guest measured')
    elif not .5 * outside <= one['rest'] <= 2 * outside:
        said.append(f'the rest is {one["rest"]:.0f} ticks and OUTSIDE of HIT {outside:.0f}: each has one entry with a flush, so about the same was expected')
    kind, part, ticks = largest(one, 1)[0]
    if (kind, part) != ('IN', 'STORE'):
        said.append(f'the largest part is {part} of {kind} with {100 * ticks / guest:.1f}%, and STORE of IN was expected')
    return said


def table(one, say):
    """Each part in ticks for one call, and its share of what the guest measured."""
    say(f'one call: {one["guest"]:.0f} ticks measured by the guest (mean of {one["calls"]}, median {one["median"]:.0f}); exits ' +
        ', '.join(f'{kind} {one["exits"][kind]}' for kind in KINDS))
    say(f'{"":8}' + ''.join(f'{kind:>12}' for kind in KINDS) + f'{"together":>12}{"share":>8}')
    for part in PARTS:
        row = [one['parts'][kind][part] for kind in KINDS]
        say(f'{part:8}' + ''.join(f'{x:12.0f}' for x in row) + f'{sum(row):12.0f}{100 * sum(row) / one["guest"]:7.1f}%')
    say(f'{"rest":8}{"":36}{one["rest"]:12.0f}{100 * one["rest"] / one["guest"]:7.1f}%')


def exits_of(text, processor):
    """@return the exits of this processor in each answer to `processors` of hvorder.py"""
    return [int(x) for x in re.findall(rf'(?m)^processor {processor} id=\d+ state=\w+ exits=(\d+)', text)]


def controls(times):
    """What a trap should not make slower, inside one boot. @return a line for each that it did"""
    said, ran = [], median(times['before', 'call', 'ran'])
    for key, words in ((('before', 'call', 'site'), '`site` without a trap'), (('trap', 'call', 'ran'), '`ran` beside the trap')):
        if (now := median(times[key])) > 2 * ran + 100:
            said.append(f'a call of {words} takes {now:.0f} ticks, and one of `ran` before the trap {ran:.0f}')
    was, now = (median(times[phase, 'write', 'ran']) for phase in ('before', 'trap'))
    if not .5 * was <= now <= 2 * was:
        said.append(f'a write to the tracked page takes {now:.0f} ticks with the trap and {was:.0f} before it')
    return said


def own_cost(bare, parts):
    """The instrument itself. @param bare,parts for each boot of an image the times of its trapped calls. @return a line, and one more if it is
    more than a tenth: then the shares are those of the instrument too"""
    a, b = (mean(median(times) for times in boots) for boots in (bare, parts))
    spread = max((max(x) - min(x) for x in ([median(t) for t in boots] for boots in (bare, parts))), default=0)
    said = [f'a trapped call takes {a:.0f} ticks without the instrument and {b:.0f} with it, {100 * (b - a) / a:+.1f}%; two boots of one image differ by up to {spread:.0f}']
    if abs(b - a) > .1 * a:
        said.append('the instrument changes the time by more than a tenth')
    return said
