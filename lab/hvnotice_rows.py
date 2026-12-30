"""What lab/guest/hvnotice.c saw in several boots, as a verdict for each row of the detection chart.

usage: python -B lab/hvnotice_rows.py without=FILE plain=FILE idle=FILE trap=FILE --orders FILE [and the same again for each further round]

The arms: `without` the hypervisor; above the `plain` image; above the image for analysts with no order given (`idle`); above that image with
traps at the places `site` and `fault` of the program (`trap`). Each FILE has the lines of hvnotice.exe, with or without a time in front.
--orders has the lines of hvorder.py in the arm `trap`, with one whole answer to `traps` in front of the first order and one behind each.
One boot of each arm is a round. The first file of each arm is of the first round, the second one of the second.

A verdict of a round is
  equal        every arm shows what the arm without the hypervisor shows. For times: no access is found slower (slower()) that is not there too,
               by both clocks
  differs      an arm shows something else. `whose` says as far as the arms can tell
  not decided  an arm is missing or not whole, the arm without us is not as the program needs it, the traps were not at work, two groups of
               samples that differ in nothing do differ, or a clock stood still and the other one shows no difference
and that of several rounds is what those that have decided say together: `not decided` if they do not say the same.
Times are compared inside one boot only, and between boots only whether a difference is there. How long an exit takes is the bench's too.

A clock can stand still while the program measures: the counting thread is one of Windows, and its processor one of the bench. The program says
for each burst of samples how far the count came. Samples of a burst in which a clock stood still (still()) are no samples of that clock, and
with fewer than LEAST of them left in a group it decides nothing. It is named, and never taken for `no difference`.

Exit code: 0 each row is equal or differs; 3 a row is not decided; 1 bad arguments."""
import re
import statistics
import sys
from pathlib import Path

ARMS = ('without', 'plain', 'idle', 'trap')
STEPS = ('bytes', 'none', 'beside', 'same', 'four', 'times', 'frames')  # the orders of a run, by the word behind `done=`
PLACES = {'none': (), 'beside': ('ran', 'store', 'load'), 'same': ('ran', 'site', 'store'), 'four': ('ran', 'site', 'store', 'load')}
FLAGS = ('pushf-ran', 'pushf-site', 'fault-ran', 'fault-site')
RF = 0x10000
KINDS = tuple((op, page) for op in ('execute', 'read', 'write') for page in ('site', 'ran', 'data') if (op, page) != ('execute', 'data'))
CLOCKS = ('tsc', 'count')
# An access is called slower if its median is TWICE the other one or more, and it is the longer one in SHARE of all pairs. With 60 samples in
# each of two equal groups the share is .5 with a standard error of .053, so SHARE is more than three of them away.
TWICE, SHARE = 2, .7
LEAST = 38  # samples in a group: with fewer, SHARE is less than three standard errors from .5
SLOW_COUNT = .5  # a burst with less than this part of the usual count for its TSC ticks: the count stood still in some of it
STOPS = ('site', 'string')
SITE = re.compile(r'(?:\S+ )?trap site=\d+ id=\d+ address=0x(?P<address>\w+) .*? hits=(?P<hits>\d+) interrupted=(?P<interrupted>\d+) .*?'
                  r'visits=(?P<visits>\d+) resumed=\d+ waits=(?P<waits>\d+) silent=(?P<silent>\d+)(?P<paused> paused)?')
ROWS = ('mem_read_vs_execute', 'dbg_guest_hwbp_works', 'dbg_rf_visibility', 'mem_hook_latency')


def words(line):
    return dict(word.split('=', 1) for word in line.split() if '=' in word)


def read_run(text):
    """@return what one run of hvnotice.exe says, by its lines; ValueError if it is not whole"""
    run = {'places': {}, 'bytes': {}, 'changed': None, 'set': {}, 'seen': {}, 'times': {}, 'bursts': None, 'stopped': {}, 'done': {}, 'negative': None}
    ended = False
    for line in text.splitlines():
        if m := re.search(r'\b(hvnotice begin|place=|bytes who=|changed |set phase=|seen phase=|bursts n=|time op=|stopped at=|done=|hvnotice-v1 )', line):
            line = line[m.start():]
            w = words(line)
        else:
            continue
        if ended:
            raise ValueError('lines behind the end')
        if m[1] == 'hvnotice begin':
            run['negative'] = w['negative']
        elif m[1] == 'place=':
            run['places'][w['place']] = int(w['address'], 16)
        elif m[1] == 'bytes who=':
            run['bytes'][w['who']] = {'passes': int(w['passes']), 'differ': int(w['differ']), 'as filed': w['read'] == w['file']}
        elif m[1] == 'changed ':
            run['changed'] = {k: int(v) for k, v in w.items()}
        elif m[1] == 'set phase=':
            run['set'][w['phase']] = int(w['wanted'], 16), int(w['dr7'], 16)
        elif m[1] == 'seen phase=':
            run['seen'].setdefault(w['phase'], []).append((w['at'], int(w['n']), int(w['dr6'], 16), int(w['dr7'], 16), int(w['flags'], 16)))
        elif m[1] == 'bursts n=':
            run['bursts'] = {k: [int(x) for x in w[k].split(',')] for k in ('waited', 'ticks', 'moved')} | {'rounds': int(w['rounds'])}
            if any(len(run['bursts'][k]) != int(w['n']) for k in ('waited', 'ticks', 'moved')):
                raise ValueError(f'the line of the bursts has not {w["n"]} of each number')
        elif m[1] == 'stopped at=':
            run['stopped'][w['at']] = {k: int(w[k]) for k in ('stops', 'there', 'rf')}
        elif m[1] == 'time op=':
            values = [int(x) for x in w['values'].split(',')]
            if len(values) != int(w['n']):
                raise ValueError(f'{len(values)} samples where the line says {w["n"]}')
            run['times'][w['op'], w['page'], int(w['group']), w['clock']] = values
        elif m[1] == 'done=':
            if w['done'] in run['done']:
                raise ValueError(f'the order {w["done"]} came twice')
            run['done'][w['done']] = {k: int(w[k]) for k in ('calls', 'faults', 'results_wrong')}
        else:
            if w['result'] != 'DONE':
                raise ValueError(f'the program ended with {w["result"]}')
            ended = True
    if not ended or tuple(run['done']) != STEPS:
        raise ValueError(f'the program has done {list(run["done"])}, and its end is {"there" if ended else "missing"}')
    if set(run['bytes']) != {'inside', 'outside', 'other'} or not run['changed'] or set(run['set']) != set(PLACES) or set(run['seen']) != set(PLACES):
        raise ValueError('lines are missing')
    if set(run['times']) != {(*kind, group, clock) for kind in KINDS for group in (0, 1) for clock in CLOCKS}:
        raise ValueError('times are missing')
    if not run['bursts'] or any((len(x) - 1) // run['bursts']['rounds'] + 1 != len(run['bursts']['moved']) for x in run['times'].values()):
        raise ValueError('the bursts are missing, or not those of the times')
    if set(run['stopped']) != set(STOPS):
        raise ValueError('the stops are missing')
    return run


def read_traps(text):
    """@return for each whole answer to `traps` that says they are on, {address: its counts}"""
    found, rows = [], {}
    for line in text.splitlines():
        if m := SITE.match(line):
            rows[int(m['address'], 16)] = {k: int(m[k]) for k in ('hits', 'interrupted', 'visits', 'waits', 'silent')} | {'paused': bool(m['paused'])}
        elif m := re.match(r'(?:\S+ )?traps (on )?', line):
            if m[1]:
                found.append(rows)
            rows = {}
    return found


def at_work(run, looks):
    """Were the traps at work in each order? A register is free for one trap in `beside` and `same`, and for none in `four`; `site` was
    ordered first, so it gets the free one. In `same` the program's own breakpoint is at the same place and comes first, and the trap counts
    the call as `silent`. In `four` both have to wait, and `waits` is all that says so. In `frames` an interrupt has to come at a resume.
    @return {order: why not, or None}"""
    if len(looks) != len(STEPS) + 1:
        return dict.fromkeys(STEPS, f'{len(looks)} answers to `traps`, not {len(STEPS) + 1}')
    found = {}
    for step, a, b in zip(STEPS, looks, looks[1:]):
        try:
            more = {name: {k: b[at][k] - a[at][k] for k in ('hits', 'interrupted', 'visits', 'waits', 'silent')}
                    for name, at in ((name, run['places'][name]) for name in ('site', 'fault'))}
            paused = [name for name in more if b[run['places'][name]]['paused']]
        except KeyError:
            found[step] = 'a trap is missing'
            continue
        passed = {name: x['hits'] - x['interrupted'] + x['silent'] for name, x in more.items()}
        calls, faults = run['done'][step]['calls'], run['done'][step]['faults']
        if paused:
            found[step] = f'the traps are paused: {paused}'
        elif step == 'four':
            found[step] = None if more['site']['visits'] >= calls and more['site']['waits'] and more['fault']['waits'] else f'the traps did not wait in the page: {more}'
        elif passed['site'] != calls or step == 'none' and passed['fault'] != faults:
            found[step] = f'{calls} calls and {faults} faults, and the traps have seen {passed}'
        elif step == 'frames' and more['site']['interrupted'] < 1:
            found[step] = 'no interrupt came when the hypervisor resumed the instruction'
        else:
            found[step] = None
    return found


def slower(a, b):
    """Is an access with the times `a` slower than one with `b`? TWICE and SHARE."""
    if statistics.median(a) < TWICE * max(statistics.median(b), 1):
        return False
    return sum((x > y) + (x == y) / 2 for x in a for y in b) >= SHARE * len(a) * len(b)


def still(run, clock):
    """@return the bursts in which this clock stood still, by their numbers from 0. The TSC: if it came nowhere. The count: also if it came much
    less far than in the usual burst that takes so many TSC ticks, for then it stood in a part of the burst"""
    ticks, moved = run['bursts']['ticks'], run['bursts']['moved']
    if clock == 'tsc':
        return [n for n, t in enumerate(ticks) if not t]
    rates = [m / max(t, 1) for m, t in zip(moved, ticks)]
    usual = statistics.median([x for x in rates if x] or [0])
    return [n for n, x in enumerate(rates) if not x or x < SLOW_COUNT * usual]


def samples(run, op, page, group, clock):
    """@return the samples of the bursts in which the clock went on"""
    out, rounds = set(still(run, clock)), run['bursts']['rounds']
    return [x for n, x in enumerate(run['times'][op, page, group, clock]) if n // rounds not in out]


def usable(run):
    """@return the clocks that can decide in this run"""
    return [clock for clock in CLOCKS if len(samples(run, *KINDS[0], 0, clock)) >= LEAST]  # each kind and group has one sample in a round


def noisy(run):
    """@return the kinds whose two groups differ, though nothing is different between them"""
    pairs = (((*kind, clock), *(samples(run, *kind, group, clock) for group in (0, 1))) for kind in KINDS for clock in usable(run))
    return [' '.join(name) for name, a, b in pairs if slower(a, b) or slower(b, a)]


def slow(run, clocks):
    """@return which access takes longer on which page than on which other one, by which of these clocks"""
    of = {(*kind, clock): samples(run, *kind, 0, clock) + samples(run, *kind, 1, clock) for kind in KINDS for clock in clocks}
    return sorted(f'{op}: {a} slower than {b} by {clock}' for op, a in KINDS for o, b in KINDS if o == op and a != b
                  for clock in clocks if slower(of[op, a, clock], of[op, b, clock]))


def shown(run, row):
    """@return what this run shows for a row, in a form that can be compared between boots"""
    wrong = {step: run['done'][step]['results_wrong'] for step in STEPS}
    if row == 'mem_read_vs_execute':
        return {'readers': run['bytes'], 'changed': run['changed'], 'results wrong': wrong['bytes']}
    if row == 'mem_hook_latency':
        return {'slower': slow(run, usable(run)), 'clocks': usable(run), 'results wrong': wrong['times']}
    flags = row == 'dbg_rf_visibility'
    # how often a breakpoint came is of the row before it, so this one takes from its frame the flags alone
    return {phase: sorted((at, n if at in FLAGS else 0, seen) if flags else (at, n, dr6, dr7) for at, n, dr6, dr7, seen in lines if flags or at not in FLAGS)
            for phase, lines in run['seen'].items()} | {'results wrong': {phase: wrong[phase] for phase in (*PLACES, *(['frames'] if flags else []))}} | (
        {'interrupt with RF = 1': {at: run['stopped'][at]['rf'] > 0 for at in STOPS if run['stopped'][at]['there']}} if flags else {})


def unlike(run, without, row):
    """@return whether this run shows something else than the one without the hypervisor, as far as both can tell"""
    a, b = shown(run, row), shown(without, row)
    if row == 'mem_hook_latency':
        clocks = [clock for clock in usable(run) if clock in usable(without)]
        return a['results wrong'] != b['results wrong'] or slow(run, clocks) != slow(without, clocks)
    if row == 'dbg_rf_visibility':  # a place where no stop fell in one of the runs says nothing: uncovered()
        both = [at for at in STOPS if run['stopped'][at]['there'] and without['stopped'][at]['there']]
        a, b = ({**x, 'interrupt with RF = 1': {at: x['interrupt with RF = 1'][at] for at in both}} for x in (a, b))
    return a != b


def uncovered(runs, work):
    """@return why this round says nothing about the frame of an interrupt that comes at the resumed instruction, which is one part of the row
    dbg_rf_visibility. The others stand without it, so these are notes"""
    why = [f'{arm}: no stop fell at `{at}`' for arm, run in runs.items() for at in STOPS if not run['stopped'][at]['there']]
    why += [f'{arm}: a stop in a string instruction that had RF = 1 does not always show it, so one at `site` need not either' for arm, run in runs.items()
            if run['stopped']['string']['rf'] < run['stopped']['string']['there']]
    if work['frames']:
        why.append(f'trap, frames: {work["frames"]}')
    return [f'the frame of an interrupt is not covered: {x}' for x in why]


def unfit(run, row):
    """@return why this run cannot be the measure for a row, though it is whole: what the program needs is not there without us either"""
    if row == 'mem_read_vs_execute':
        if any(r['differ'] or not r['as filed'] or r['passes'] != run['bytes']['inside']['passes'] for r in run['bytes'].values()):
            return 'the bytes are not those of the file without the hypervisor either'
        return 'the changed code was wrong without the hypervisor too' if run['changed']['read_wrong'] or run['changed']['ran_wrong'] else None
    if row == 'mem_hook_latency':
        return None
    passes = run['done']['none']['calls']
    for phase, places in PLACES.items():
        came = {at: sum(n for where, n, *_ in run['seen'][phase] if where == at) for at in (*places, *FLAGS)}
        if set(came.values()) != {passes} or {at for at, *_ in run['seen'][phase]} != set(came):
            return f'in the phase `{phase}` not each place was reported once in a pass without the hypervisor either: {came}'
    return None


def notes(run, row):
    """@return what the run without the hypervisor shows otherwise than the manual pages in hvnotice.c say: then `equal` is equal to that"""
    if not row.startswith('dbg_'):
        return []
    lines = [(phase, *line) for phase in PLACES for line in run['seen'][phase]]
    if row == 'dbg_rf_visibility':
        odd = {at for _, at, _, _, _, flags in lines if at in FLAGS and bool(flags & RF) != at.startswith('fault')}
        if run['stopped']['site']['rf']:
            odd.add('an interrupt in front of site')
        return [f'without the hypervisor RF is not as in the manual at {sorted(odd)}'] if odd else []
    odd = {f'{phase} {at}' for phase, at, _, dr6, *_ in lines if at in PLACES['four'] and dr6 & 0xf != 1 << PLACES['four'].index(at)}
    return [f'without the hypervisor DR6 is not as in the manual at {sorted(odd)}'] if odd else []


def blame(arms, row, boots=1):
    """@param arms the arms that show something else. @param boots of each arm that say so. @return whose it is, how sure, and what would settle it"""
    from_boots = f'likely, from {boots} boot{"s" * (boots > 1)} for each arm'
    more = f'{"more boots" if boots > 1 else "a second boot"} for each arm'
    if 'plain' in arms:
        return {'whose': 'not known: the hypervisor or the bench', 'sure': 'open: a hypervisor inside VMware also changes what VMware does',
                'settles': 'the same arms on a real PC'}
    if row == 'mem_hook_latency':
        return {'whose': 'both: the exits are the hypervisor\'s, their length is the bench\'s too', 'sure': from_boots, 'settles': f'{more}; for the length a real PC'}
    return {'whose': 'the hypervisor\'s', 'sure': f'{from_boots}: ' + ('the plain image does not show it' if 'idle' in arms else
            'the same image without an order does not show it'), 'settles': more}


def judge(texts, orders):
    """One round. @param texts {arm: what hvnotice.exe said}. @param orders what hvorder.py said in the arm `trap`.
    @return {row: {'verdict', 'arms': those that differ, 'why': [...], 'shown': {arm: ...}, 'notes': [...], and with `differs` what blame() says}}"""
    runs, why = {}, []
    for arm in ARMS:
        try:
            runs[arm] = read_run(texts[arm])
        except KeyError as error:
            why.append(f'{arm}: ' + ('there is no such arm' if arm not in texts else f'a line without {error}'))
        except ValueError as error:
            why.append(f'{arm}: {error}')
    if not why:
        counts = {arm: [(d['calls'], d['faults']) for step, d in run['done'].items() if step != 'frames'] + [x['stops'] for x in run['stopped'].values()]
                  for arm, run in runs.items()}  # in `frames` a loop runs until it is stopped, so its calls are never the same
        if len({str(x) for x in counts.values()}) > 1:
            why.append(f'the arms were not given the same orders: {counts}')
    work = at_work(runs['trap'], read_traps(orders)) if not why else {}
    found = {}
    for row in ROWS:
        reasons = list(why)
        seen = {arm: shown(run, row) for arm, run in runs.items()} if not why else {}
        if not why:
            steps = {'mem_read_vs_execute': ('bytes',), 'mem_hook_latency': ('times',)}.get(row, tuple(PLACES))
            reasons += [f'trap, {step}: {work[step]}' for step in steps if work[step]]
            if text := unfit(runs['without'], row):
                reasons.append(text)
            for arm, run in runs.items():
                if row.startswith('dbg_'):
                    reasons += [f'{arm}: the phase `{phase}` has set {had:#x}, not {wanted:#x}' for phase, (wanted, had) in run['set'].items() if had != wanted]
                    reasons += [f'{arm}: more kinds of reports than the program keeps' for lines in run['seen'].values() for at, *_ in lines if at == 'lost']
                elif row == 'mem_hook_latency' and (kinds := noisy(run)):
                    reasons.append(f'{arm}: two groups that differ in nothing do differ: {kinds}')
        others = [arm for arm in ARMS[1:] if seen and unlike(runs[arm], runs['without'], row)]
        said = notes(runs['without'], row) if not why else []
        if not why and row == 'dbg_rf_visibility':
            said += uncovered(runs, work)
        if not why and row == 'mem_hook_latency':
            stood = [f'{arm}: {told_of(run, clock)}' for arm, run in runs.items() for clock in CLOCKS if clock not in usable(run)]
            said += stood
            if stood and not others:  # the other clock alone says nothing against the one that stood still
                reasons += [f'no difference is found, but {x}' for x in stood]
        verdict = 'not decided' if reasons else 'differs' if others else 'equal'
        found[row] = {'verdict': verdict, 'arms': others, 'why': reasons or [f'{arm} shows something else than without the hypervisor' for arm in others], 'shown': seen,
                      'notes': said}
        if verdict == 'differs':
            found[row] |= blame(others, row)
    return found


def together(rounds):
    """@param rounds what judge() says of each. @return {row: {'verdict', 'why', and with `differs` what blame() says}}"""
    found = {}
    for row in ROWS:
        decided = [(n, one[row]) for n, one in enumerate(rounds, 1) if one[row]['verdict'] != 'not decided']
        said = {(one['verdict'], *one['arms']) for _, one in decided}
        why = [f'round {n} has not decided' for n, one in enumerate(rounds, 1) if one[row]['verdict'] == 'not decided']
        if len(said) > 1:
            why += [f'round {n}: {one["verdict"]} {" ".join(one["arms"])}'.rstrip() for n, one in decided]
        found[row] = {'verdict': decided[0][1]['verdict'] if len(said) == 1 else 'not decided', 'why': why}
        if found[row]['verdict'] == 'differs':
            found[row] |= {'arms': decided[0][1]['arms']} | blame(decided[0][1]['arms'], row, len(decided))
    return found


def told_of(run, clock):
    """@return how often a clock stood still in this run, in words"""
    bursts, out = len(run['bursts']['moved']), still(run, clock)
    return f'the clock `{clock}` stood still in {len(out)} of {bursts} bursts, {len(samples(run, *KINDS[0], 0, clock))} samples of a group are left, and it needs {LEAST}'


def medians(run):
    """@return the median time of each access, by both clocks, where they did not stand still: to look at, in one boot"""
    middle = lambda values: statistics.median(values) if values else None
    return {f'{op} {page}': [middle(samples(run, op, page, 0, clock) + samples(run, op, page, 1, clock)) for clock in CLOCKS] for op, page in KINDS}


def tell(found, out):
    for row, one in found.items():
        out(f'ROW {row}: {one["verdict"]}')
        for text in one['why'] + one.get('notes', []):
            out(f'  {text}')
        for name in ('whose', 'sure', 'settles'):
            if name in one:
                out(f'  {name}: {one[name]}')
        if one['verdict'] != 'equal':
            for arm, what in one.get('shown', {}).items():
                out(f'  {arm}: {what}')


def report(rounds, out=print):
    """@param rounds a list of what judge() takes. @return the exit code"""
    found = [judge(*one) for one in rounds]
    for n, ((texts, _), one) in enumerate(zip(rounds, found), 1):
        out(f'-- round {n}')
        tell(one, out)
        for arm, text in texts.items():
            try:
                run = read_run(text)
            except (KeyError, ValueError):
                continue
            bursts = run['bursts']
            out(f'bursts in `{arm}`: {told_of(run, "count")}')
            out(f'  of each burst, its count for a tick {[round(m / max(t, 1), 2) for m, t in zip(bursts["moved"], bursts["ticks"])]}')
            out(f'  and in front of it the ticks until the count moved {bursts["waited"]}')
            out(f'medians in `{arm}` (tsc, count), to compare inside this boot only: {medians(run)}')
    both = together(found)
    if len(rounds) > 1:
        out(f'-- {len(rounds)} rounds together')
        tell(both, out)
    return 3 if any(one['verdict'] == 'not decided' for one in both.values()) else 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    orders = [b for a, b in zip(argv, argv[1:]) if a == '--orders']
    files = {arm: [word.partition('=')[2] for word in argv if word.startswith(f'{arm}=')] for arm in ARMS}
    if not orders or any(len(x) != len(orders) for x in files.values()) or len(argv) != len(orders) * (len(ARMS) + 2):
        print(__doc__)
        return 1
    read = lambda path: Path(path).read_text(encoding='utf-8', errors='replace')
    return report([({arm: read(files[arm][n]) for arm in ARMS}, read(path)) for n, path in enumerate(orders)])


if __name__ == '__main__':
    sys.exit(main())
