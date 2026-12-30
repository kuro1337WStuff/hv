"""What lab/guest/hvnotice.c saw in several boots, as a verdict for each row of the detection chart.

usage: python -B lab/hvnotice_rows.py without=FILE plain=FILE idle=FILE trap=FILE --orders FILE

The arms: `without` the hypervisor; above the `plain` image; above the image for analysts with no order given (`idle`); above that image with
traps at the places `site` and `fault` of the program (`trap`). Each FILE has the lines of hvnotice.exe, with or without a time in front.
--orders has the lines of hvorder.py in the arm `trap`, with one whole answer to `traps` in front of the first order and one behind each.

A verdict is
  equal        every arm shows what the arm without the hypervisor shows. For times: no access is found slower (slower()) that is not there too
  differs      an arm shows something else. `whose` says as far as the arms can tell; each arm is one boot
  not decided  an arm is missing or not whole, the arm without us is not as the program needs it, the traps were not at work, or two groups
               of samples that differ in nothing do differ
Times are compared inside one boot only, and between boots only whether a difference is there. How long an exit takes is the bench's too.

Exit code: 0 each row is equal or differs; 3 a row is not decided; 1 bad arguments."""
import re
import statistics
import sys
from pathlib import Path

ARMS = ('without', 'plain', 'idle', 'trap')
STEPS = ('bytes', 'none', 'beside', 'same', 'four', 'times')  # the orders of a run, by the word behind `done=`
PLACES = {'none': (), 'beside': ('ran', 'store', 'load'), 'same': ('ran', 'site', 'store'), 'four': ('ran', 'site', 'store', 'load')}
FLAGS = ('pushf-ran', 'pushf-site', 'fault-ran', 'fault-site')
RF = 0x10000
KINDS = tuple((op, page) for op in ('execute', 'read', 'write') for page in ('site', 'ran', 'data') if (op, page) != ('execute', 'data'))
CLOCKS = ('tsc', 'count')
# An access is called slower if its median is TWICE the other one or more, and it is the longer one in SHARE of all pairs. With 60 samples in
# each of two equal groups the share is .5 with a standard error of .053, so SHARE is more than three of them away.
TWICE, SHARE = 2, .7
SITE = re.compile(r'(?:\S+ )?trap site=\d+ id=\d+ address=0x(?P<address>\w+) .*? hits=(?P<hits>\d+) interrupted=(?P<interrupted>\d+) .*?'
                  r'visits=(?P<visits>\d+) resumed=\d+ waits=(?P<waits>\d+) silent=(?P<silent>\d+)(?P<paused> paused)?')
ROWS = ('mem_read_vs_execute', 'dbg_guest_hwbp_works', 'dbg_rf_visibility', 'mem_hook_latency')


def words(line):
    return dict(word.split('=', 1) for word in line.split() if '=' in word)


def read_run(text):
    """@return what one run of hvnotice.exe says, by its lines; ValueError if it is not whole"""
    run = {'places': {}, 'bytes': {}, 'changed': None, 'set': {}, 'seen': {}, 'times': {}, 'done': {}, 'negative': None}
    ended = False
    for line in text.splitlines():
        if m := re.search(r'\b(hvnotice begin|place=|bytes who=|changed |set phase=|seen phase=|time op=|done=|hvnotice-v1 )', line):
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
    the call as `silent`. In `four` both have to wait, and `waits` is all that says so.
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
        else:
            found[step] = None
    return found


def slower(a, b):
    """Is an access with the times `a` slower than one with `b`? TWICE and SHARE."""
    longer = sum((x > y) + (x == y) / 2 for x in a for y in b) / (len(a) * len(b))
    return statistics.median(a) >= TWICE * max(statistics.median(b), 1) and longer >= SHARE


def noisy(run):
    """@return the kinds whose two groups differ, though nothing is different between them"""
    pairs = (((*kind, clock), *(run['times'][(*kind, group, clock)] for group in (0, 1))) for kind in KINDS for clock in CLOCKS)
    return [' '.join(name) for name, a, b in pairs if slower(a, b) or slower(b, a)]


def slow(run):
    """@return which access takes longer on which page than on which other one, by which clock"""
    of = lambda op, page, clock: run['times'][op, page, 0, clock] + run['times'][op, page, 1, clock]
    return sorted(f'{op}: {a} slower than {b} by {clock}' for op, a in KINDS for o, b in KINDS if o == op and a != b
                  for clock in CLOCKS if slower(of(op, a, clock), of(op, b, clock)))


def shown(run, row):
    """@return what this run shows for a row, in a form that can be compared between boots"""
    wrong = {step: run['done'][step]['results_wrong'] for step in STEPS}
    if row == 'mem_read_vs_execute':
        return {'readers': run['bytes'], 'changed': run['changed'], 'results wrong': wrong['bytes']}
    if row == 'mem_hook_latency':
        return {'slower': slow(run), 'results wrong': wrong['times']}
    flags = row == 'dbg_rf_visibility'
    # how often a breakpoint came is of the row before it, so this one takes from its frame the flags alone
    return {phase: sorted((at, n if at in FLAGS else 0, seen) if flags else (at, n, dr6, dr7) for at, n, dr6, dr7, seen in lines if flags or at not in FLAGS)
            for phase, lines in run['seen'].items()} | {'results wrong': {phase: wrong[phase] for phase in PLACES}}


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
        return [f'without the hypervisor RF is not as in the manual at {sorted(odd)}'] if odd else []
    odd = {f'{phase} {at}' for phase, at, _, dr6, *_ in lines if at in PLACES['four'] and dr6 & 0xf != 1 << PLACES['four'].index(at)}
    return [f'without the hypervisor DR6 is not as in the manual at {sorted(odd)}'] if odd else []


def blame(arms, row):
    """@param arms the arms that show something else. @return whose it is, how sure, and what would settle it"""
    if 'plain' in arms:
        return {'whose': 'not known: the hypervisor or the bench', 'sure': 'open: a hypervisor inside VMware also changes what VMware does',
                'settles': 'the same arms on a real PC'}
    if row == 'mem_hook_latency':
        return {'whose': 'both: the exits are the hypervisor\'s, their length is the bench\'s too', 'sure': 'likely, from one boot for each arm',
                'settles': 'a second boot for each arm; for the length a real PC'}
    return {'whose': 'the hypervisor\'s', 'sure': 'likely, from one boot for each arm: ' + ('the plain image does not show it' if 'idle' in arms else
            'the same image without an order does not show it'), 'settles': 'a second boot for each arm'}


def judge(texts, orders):
    """@param texts {arm: what hvnotice.exe said}. @param orders what hvorder.py said in the arm `trap`.
    @return {row: {'verdict', 'why': [...], 'shown': {arm: ...}, 'notes': [...], and with `differs` what blame() says}}"""
    runs, why = {}, []
    for arm in ARMS:
        try:
            runs[arm] = read_run(texts[arm])
        except KeyError as error:
            why.append(f'{arm}: ' + ('there is no such arm' if arm not in texts else f'a line without {error}'))
        except ValueError as error:
            why.append(f'{arm}: {error}')
    if not why:
        counts = {arm: [(d['calls'], d['faults']) for d in run['done'].values()] for arm, run in runs.items()}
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
        others = [arm for arm in ARMS[1:] if seen and seen[arm] != seen['without']]
        verdict = 'not decided' if reasons else 'differs' if others else 'equal'
        found[row] = {'verdict': verdict, 'why': reasons or [f'{arm} shows something else than without the hypervisor' for arm in others], 'shown': seen,
                      'notes': notes(runs['without'], row) if not why else []}
        if verdict == 'differs':
            found[row] |= blame(others, row)
    return found


def medians(run):
    """@return the median time of each access, by both clocks: to look at, in one boot"""
    return {f'{op} {page}': [statistics.median(run['times'][op, page, 0, clock] + run['times'][op, page, 1, clock]) for clock in CLOCKS] for op, page in KINDS}


def report(texts, orders, out=print):
    """@return the exit code"""
    found = judge(texts, orders)
    for row, one in found.items():
        out(f'ROW {row}: {one["verdict"]}')
        for text in one['why'] + one['notes']:
            out(f'  {text}')
        for name in ('whose', 'sure', 'settles'):
            if name in one:
                out(f'  {name}: {one[name]}')
        if one['verdict'] != 'equal':
            for arm, what in one['shown'].items():
                out(f'  {arm}: {what}')
    for arm, text in texts.items():
        try:
            out(f'medians in `{arm}` (tsc, count), to compare inside this boot only: {medians(read_run(text))}')
        except (KeyError, ValueError):
            pass
    return 3 if any(one['verdict'] == 'not decided' for one in found.values()) else 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    orders = argv[argv.index('--orders') + 1:][:1] if '--orders' in argv else []
    arms = dict(word.split('=', 1) for word in argv if '=' in word)
    if set(arms) != set(ARMS) or not orders or len(argv) != len(ARMS) + 2:
        print(__doc__)
        return 1
    read = lambda path: Path(path).read_text(encoding='utf-8', errors='replace')
    return report({arm: read(path) for arm, path in arms.items()}, read(orders[0]))


if __name__ == '__main__':
    sys.exit(main())
