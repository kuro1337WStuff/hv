"""What lab/guest/hvnotice.c saw in several boots, as a verdict for each row of the detection chart.

usage: python -B lab/hvnotice_rows.py without=FILE plain=FILE idle=FILE trap=FILE --orders FILE [and the same again for each further round]
       python -B lab/hvnotice_rows.py --negatives GOOD BAD [BAD ...]      does each negative build show in its row, against the good one?

The arms: `without` the hypervisor; above the `plain` image; above the image for analysts with no order given (`idle`); above that image with
traps at the places `site` and `fault` of the program (`trap`). Each FILE has the lines of hvnotice.exe, with or without a time in front.
--orders has the lines of hvorder.py in the arm `trap`, with one whole answer to `traps` in front of the first order and one behind each.
One boot of each arm is a round. The first file of each arm is of the first round, the second one of the second.

A verdict of a round is
  equal        every arm shows what the arm without the hypervisor shows. For times it is a rule about medians and shares, by both clocks, and not
               about each access: MEANS has it in words. One that is longer by less is a note
  equal by the TSC alone    as `equal`, but the count stood still so often in an arm that only the TSC was left. For times only, and never `equal`
  differs      an arm shows something else. `whose` says as far as the arms can tell
  not decided  an arm is missing or not whole, the arm without us is not as the program needs it, the traps were not at work, two groups of
               samples that differ in nothing do differ, the TSC stood still and the count shows no difference, an arm is slow by a clock that has
               no samples without the hypervisor, or RF = 1 was seen at `site` in one arm and no stop fell there in the other
and that of several rounds is what they say together. Any `equal` needs every round: with one that has not decided the row is `not decided`, and
so it is if two do not say the same. A difference stands with the rounds that have found it. A round that has not decided is named with its
reasons. What a round has not covered is a note, the joined verdict has the notes of all rounds, and an `equal` with notes says so in its line.
Times are compared inside one boot only, and between boots only whether a difference is there. How long an exit takes is the bench's too.

A clock can stand still while the program measures: the counting thread is one of Windows, and its processor one of the bench. The program says
for each burst of samples how far the count came, and from form 3 on how often it took the burst again for a better count. Samples of a burst in
which a clock stood still (still()) are no samples of that clock, and with fewer than LEAST of them left in a group it decides nothing. It is
named, and never taken for `no difference`.

What it cannot see: an access that is slower on each of the pages alike, for each is compared with the same one on another page; and an address in
DR0 to DR3 in the phase `none`. The lines of `none` are compared like the others, but where this was tried Windows gave 0 for an address that it had
been told with DR7 = 0, so 0 there says nothing about the processor.

Exit code: 0 each row is decided in each round and in all together; 3 a row is not, or a negative does not show; 1 bad arguments. The last line says
the same in words, and names each row that is equal by the TSC alone."""
import re
import statistics
import sys
from bisect import bisect_left, bisect_right
from pathlib import Path

ARMS = ('without', 'plain', 'idle', 'trap')
STEPS = ('bytes', 'none', 'beside', 'same', 'four', 'times', 'frames')  # the orders of a run, by the word behind `done=`
PLACES = {'none': (), 'beside': ('ran', 'store', 'load'), 'same': ('ran', 'site', 'store'), 'four': ('ran', 'site', 'store', 'load')}
FLAGS = ('pushf-ran', 'pushf-site', 'fault-ran', 'fault-site')
REGISTERS = {'none': '0,0,0,0', 'beside': 'ran,0,store,load', 'same': 'ran,site,store,0', 'four': 'ran,site,store,load'}  # DR0 to DR3 as set
RF = 0x10000
KINDS = tuple((op, page) for op in ('execute', 'read', 'write') for page in ('site', 'ran', 'data') if (op, page) != ('execute', 'data'))
CLOCKS = ('tsc', 'count')
# An access is called slower if its median is TWICE the other one or more, and it is the longer one in SHARE of all pairs. With 60 samples in
# each of two equal groups the share is .5 with a standard error of .053, so SHARE is more than three of them away.
TWICE, SHARE = 2, .7
LEAST = 38  # samples in a group: with fewer, SHARE is less than three standard errors from .5
# That does not see an access that is quick most of the time. One is often long if it takes LONG times its own median in OFTEN more of its samples
# than without the hypervisor. In the 31 runs of trials 653 and 656 that was at most .051 of the samples of an access, and .051 between two groups.
LONG, OFTEN = 10, .15
BY_TSC = 'equal by the TSC alone'
MEANS = (f'by the rule for times: no access has {TWICE} times the median of the same one on another page and is the longer one in {SHARE:.0%} of the pairs, and none '
         f'takes {LONG} times its own median in {OFTEN:.0%} more of its samples than without the hypervisor. Single slow accesses and smaller differences can be there')
SLOW_COUNT = .5  # a burst with less than this part of the usual count for its TSC ticks: the count stood still in some of it
ZEROS = .25  # and one in which this part of the samples or more has a count of 0: a quick access takes some 100 counts. Chosen, not derived
OLD_BURST = 3  # rounds in a burst of the program of form 0, which does not print it
CALLS = 8  # of `site` in one round of `times`: in front of each of the three accesses to its page and the timed one, in both groups
STOPS = ('site', 'string')
SITE = re.compile(r'(?:\S+ )?trap site=\d+ id=\d+ address=0x(?P<address>\w+) .*? hits=(?P<hits>\d+) interrupted=(?P<interrupted>\d+) .*?'
                  r'visits=(?P<visits>\d+) resumed=\d+ waits=(?P<waits>\d+) silent=(?P<silent>\d+)(?P<paused> paused)?')
ROWS = ('mem_read_vs_execute', 'dbg_guest_hwbp_works', 'dbg_rf_visibility', 'mem_hook_latency')
# The negative builds of hvnotice.c: the row in which each has to show, in which part of what shown() gives, and whether its own defect is there. A
# part can differ for another reason too: with another DR7 alone, or with one report that is missing.
NEGATIVES = {'one-byte': ('mem_read_vs_execute', 'readers', lambda run: all(r['differ'] for r in run['bytes'].values())),
             'old-code': ('mem_read_vs_execute', 'changed', lambda run: run['changed']['read_wrong'] and run['changed']['ran_wrong']),
             'three': ('dbg_guest_hwbp_works', 'four', lambda run: all(at != 'load' for at, *_ in run['seen']['four'])),
             'address': ('dbg_guest_hwbp_works', 'beside', lambda run: all(regs == REGISTERS['four'] for at, *_, regs in run['seen']['beside'] if at in PLACES['beside'])),
             'slow': ('mem_hook_latency', 'slower', lambda run: any(x.startswith('read: site slower') for x in slow(run, usable(run))))}


def words(line):
    return dict(word.split('=', 1) for word in line.split() if '=' in word)


def read_run(text):
    """@return what one run of hvnotice.exe says, by its lines; ValueError if it is not whole. The program of form 2 (trial 656) took no burst again.
    That of form 1 (trial 653) has no DR0 to DR3 and no strays: None. That of form 0 (trial 652) has no order `frames` and no line of the bursts
    either. What a form has not is named in notes()"""
    run = {'form': 1, 'places': {}, 'bytes': {}, 'changed': None, 'set': {}, 'seen': {}, 'times': {}, 'bursts': None, 'stopped': {}, 'done': {}, 'negative': None}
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
            run['negative'], run['form'] = w['negative'], int(w.get('form', 1))
        elif m[1] == 'place=':
            run['places'][w['place']] = int(w['address'], 16)
        elif m[1] == 'bytes who=':
            run['bytes'][w['who']] = {'passes': int(w['passes']), 'differ': int(w['differ']), 'as filed': w['read'] == w['file']}
        elif m[1] == 'changed ':
            run['changed'] = {k: int(v) for k, v in w.items()}
        elif m[1] == 'set phase=':
            run['set'][w['phase']] = int(w['wanted'], 16), int(w['dr7'], 16), w['regs'] if run['form'] > 1 else None
        elif m[1] == 'seen phase=':
            run['seen'].setdefault(w['phase'], []).append((w['at'], int(w['n']), int(w['dr6'], 16), int(w['dr7'], 16), int(w['flags'], 16),
                                                               w['regs'] if run['form'] > 1 else None))
        elif m[1] == 'bursts n=':
            run['bursts'] = {k: [int(x) for x in w[k].split(',')] for k in ('waited', 'ticks', 'moved', *(['again'] if run['form'] > 2 else []))}
            run['bursts'] = {'again': [0] * int(w['n'])} | run['bursts'] | {'rounds': int(w['rounds'])}
            if any(len(run['bursts'][k]) != int(w['n']) for k in ('waited', 'ticks', 'moved', 'again')):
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
            run['done'][w['done']] = {k: int(w[k]) for k in ('calls', 'faults', 'results_wrong')} | {'strays': int(w['strays']) if run['form'] > 1 else None}
        else:
            if w['result'] != 'DONE':
                raise ValueError(f'the program ended with {w["result"]}')
            ended = True
    if run['form'] == 1 and not run['bursts'] and not run['stopped'] and 'frames' not in run['done']:
        run['form'] = 0
    if not ended or tuple(run['done']) != (STEPS if run['form'] else STEPS[:-1]):
        raise ValueError(f'the program has done {list(run["done"])}, and its end is {"there" if ended else "missing"}')
    if set(run['bytes']) != {'inside', 'outside', 'other'} or not run['changed'] or set(run['set']) != set(PLACES) or set(run['seen']) != set(PLACES):
        raise ValueError('lines are missing')
    if set(run['times']) != {(*kind, group, clock) for kind in KINDS for group in (0, 1) for clock in CLOCKS}:
        raise ValueError('times are missing')
    if not run['form']:
        number = (len(run['times'][*KINDS[0], 0, 'count']) - 1) // OLD_BURST + 1
        run['bursts'] = {'rounds': OLD_BURST, 'again': [0] * number} | {k: [None] * number for k in ('waited', 'ticks', 'moved')}
        run['stopped'] = {at: {'stops': 0, 'there': 0, 'rf': 0} for at in STOPS}
    if not run['bursts'] or any((len(x) - 1) // run['bursts']['rounds'] + 1 != len(run['bursts']['moved']) for x in run['times'].values()):
        raise ValueError('the bursts are missing, or not those of the times')
    rounds, size = len(run['times'][*KINDS[0], 0, 'tsc']), run['bursts']['rounds']
    made = rounds + sum(n * min(size, rounds - size * burst) for burst, n in enumerate(run['bursts']['again']))
    if run['form'] > 2 and run['done']['times']['calls'] != CALLS * made:
        raise ValueError(f'{run["done"]["times"]["calls"]} calls in `times`, where its {made} rounds have {CALLS * made}')
    if set(run['stopped']) != set(STOPS):
        raise ValueError('the stops are missing')
    run['still'] = {clock: still(run, clock) for clock in CLOCKS}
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
    steps = tuple(run['done'])
    if len(looks) != len(steps) + 1:
        return dict.fromkeys(steps, f'{len(looks)} answers to `traps`, not {len(steps) + 1}')
    found = {}
    for step, a, b in zip(steps, looks, looks[1:]):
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


def orders_of(run):
    """@return what this run was told to do, to compare it with another one. In `frames` a loop runs until it is stopped, so its calls are never the
    same, and in `times` a burst that was taken again has more of them: there the samples count"""
    return [(step, d['calls'], d['faults']) for step, d in run['done'].items() if step not in ('times', 'frames')] + [
        len(run['times'][*KINDS[0], 0, 'tsc'])] + [x['stops'] for x in run['stopped'].values()]


def share(a, b):
    """@return the part of all pairs in which the time of `a` is the longer one; an equal pair is half of one"""
    b = sorted(b)
    return sum(bisect_left(b, x) + bisect_right(b, x) for x in a) / (2 * len(a) * len(b))


def slower(a, b):
    """Is an access with the times `a` slower than one with `b`? TWICE and SHARE."""
    if statistics.median(a) < TWICE * max(statistics.median(b), 1):
        return False
    return share(a, b) >= SHARE


def still(run, clock):
    """@return the bursts in which this clock stood still, by their numbers from 0. Either clock: if it came nowhere, or if many samples are 0, for
    then it stood in a part of the burst. The count: also if it came much less far than in the usual burst that takes so many TSC ticks. In a run of
    form 0 the samples of 0 are all that tells it"""
    ticks, moved, size = run['bursts']['ticks'], run['bursts']['moved'], run['bursts']['rounds']
    values = [[v for (*_, by), x in run['times'].items() if by == clock for v in x[n * size:(n + 1) * size]] for n in range(len(ticks))]
    zeros = {n for n, x in enumerate(values) if x.count(0) >= ZEROS * len(x)}
    if not run['form']:
        return sorted(zeros)
    if clock == 'tsc':
        return [n for n, t in enumerate(ticks) if not t or n in zeros]
    rates = [m / max(t, 1) for m, t in zip(moved, ticks)]
    usual = statistics.median([x for x in rates if x] or [0])
    return [n for n, x in enumerate(rates) if not x or x < SLOW_COUNT * usual or n in zeros]


def samples(run, op, page, group, clock):
    """@return the samples of the bursts in which the clock went on"""
    out, rounds = set(run['still'][clock]), run['bursts']['rounds']
    return [x for n, x in enumerate(run['times'][op, page, group, clock]) if n // rounds not in out]


def usable(run):
    """@return the clocks that can decide in this run"""
    return [clock for clock in CLOCKS if len(samples(run, *KINDS[0], 0, clock)) >= LEAST]  # each kind and group has one sample in a round


def long_part(values, usual):
    """@return the part of these times that are LONG times the usual one or more"""
    return sum(x >= LONG * max(usual, 1) for x in values) / len(values)


def noisy(run):
    """@return the kinds whose two groups differ, though nothing is different between them"""
    pairs = (((*kind, clock), *(samples(run, *kind, group, clock) for group in (0, 1))) for kind in KINDS for clock in usable(run))
    return [' '.join(name) for name, a, b in pairs if slower(a, b) or slower(b, a)
            or abs(long_part(a, statistics.median(a + b)) - long_part(b, statistics.median(a + b))) >= OFTEN]


def long_parts(run, clocks):
    """@return {(access, page, clock): the part of its samples that are LONG times their own median or more}. It has no unit, so it can be compared
    between boots, which no time can"""
    both = {(*kind, clock): samples(run, *kind, 0, clock) + samples(run, *kind, 1, clock) for kind in KINDS for clock in clocks}
    return {name: long_part(x, statistics.median(x)) for name, x in both.items()}


def often_long(run, without, clocks):
    """@return which access is often long here and not in the run without the hypervisor, by which of these clocks: LONG and OFTEN"""
    here, there = long_parts(run, clocks), long_parts(without, clocks)
    return sorted(f'{op} {page} by {clock}' for (op, page, clock), part in here.items() if part - there[op, page, clock] >= OFTEN)


def unmatched(runs):
    """@return what an arm shows by a clock that cannot decide without the hypervisor. It is no difference, for nothing says that the access is not
    so there too; and with it the arms are not `equal` by the other clock alone"""
    clocks = {arm: [x for x in usable(run) if x not in usable(runs['without'])] for arm, run in runs.items()}
    return [f'{arm}: {x}, and `without` has no samples by this clock to compare it with' for arm, run in runs.items() for x in (
        *slow(run, clocks[arm]), *(f'{op} {page} often long by {clock}' for (op, page, clock), part in long_parts(run, clocks[arm]).items() if part >= OFTEN))]


def beside(run, clocks):
    """@return for each access on two pages, by each of these clocks: (access, page, other page, clock, times, times on the other page)"""
    of = {(*kind, clock): samples(run, *kind, 0, clock) + samples(run, *kind, 1, clock) for kind in KINDS for clock in clocks}
    return [(op, a, b, clock, of[op, a, clock], of[op, b, clock]) for op, a in KINDS for o, b in KINDS if o == op and a != b for clock in clocks]


def slow(run, clocks):
    """@return which access is slower() on which page than on which other one, by which of these clocks"""
    return sorted(f'{op}: {a} slower than {b} by {clock}' for op, a, b, clock, x, y in beside(run, clocks) if slower(x, y))


def longer(run):
    """@return what slower() does not call slower and is not alike either, and what only one of two clocks calls slower: notes for the row"""
    clocks = usable(run)
    found = [f'{op}: {a} is the longer one than {b} in {share(x, y):.0%} of the pairs by {clock}, with {statistics.median(x) / max(statistics.median(y), 1):.2f} '
             f'times the median: less than {TWICE} times, so it is not called slower' for op, a, b, clock, x, y in beside(run, clocks)
             if share(x, y) >= SHARE and not slower(x, y)]
    by = {}
    for text in slow(run, clocks):
        name, _, clock = text.rpartition(' by ')
        by.setdefault(name, []).append(clock)
    return found + [f'the two clocks do not agree: {name} by {said[0]} alone' for name, said in by.items() if len(said) < len(clocks)]


def added(lines):
    """@param lines (place, how often, what a row compares...). @return them with one line for each different set, sorted. A line of the program is one
    set of all that it keeps, so two of its lines can be the same one for a row: their flags are of dbg_rf_visibility, and their registers are of
    dbg_guest_hwbp_works"""
    found = {}
    for at, n, *what in lines:
        found[at, *what] = found.get((at, *what), 0) + n
    return sorted((at, n, *what) for (at, *what), n in found.items())


def said_of(stopped):
    """@return in how many of its stops a place showed RF = 1, in words"""
    return 'in none' if not stopped['rf'] else 'in each' if stopped['rf'] == stopped['there'] else f'in {stopped["rf"]} of {stopped["there"]}'


def other_part(a, b):
    """@param a the stops at one place in a run, b those without the hypervisor, one or more in each. @return whether RF = 1 came in another part of
    them: in none of one and in some of the other, or in each without the hypervisor and not in each here. If only some had it there, the parts have to be
    more than three standard errors apart, for the number of stops at a place is not the same in two runs"""
    x, y = a['rf'] / a['there'], b['rf'] / b['there']
    if x == y or not x or not y or y == 1:
        return x != y
    both = (a['rf'] + b['rf']) / (a['there'] + b['there'])
    return abs(x - y) > 3 * (both * (1 - both) * (1 / a['there'] + 1 / b['there'])) ** .5


def shown(run, row):
    """@return what this run shows for a row, in a form that can be compared between boots"""
    wrong = {step: done['results_wrong'] for step, done in run['done'].items()}
    if row == 'mem_read_vs_execute':
        return {'readers': run['bytes'], 'changed': run['changed'], 'results wrong': wrong['bytes']}
    if row == 'mem_hook_latency':
        often = [f'{op} {page} by {clock}: {part:.0%}' for (op, page, clock), part in long_parts(run, usable(run)).items() if part >= OFTEN]
        return {'slower': slow(run, usable(run)), 'often long': often, 'clocks': usable(run), 'results wrong': wrong['times']}
    flags = row == 'dbg_rf_visibility'
    # how often a breakpoint came is of the row before it, so for this one it counts as 0
    return {phase: added((at, n if at in FLAGS else 0, seen) if flags else (at, n, dr6, dr7, regs) for at, n, dr6, dr7, seen, regs in lines if flags or at not in FLAGS)
            for phase, lines in run['seen'].items()} | {'results wrong': {phase: wrong[phase] for phase in (*PLACES, *(['frames'] if flags and run['form'] else []))}} | (
        {'interrupt with RF = 1': {at: said_of(run['stopped'][at]) for at in STOPS if run['stopped'][at]['there']}} if flags else
        {'DR7 and DR0 to DR3 read back': {phase: had for phase, (_, *had) in run['set'].items()},
         'DR0 to DR3 at a page fault': {phase: sorted({(at, regs) for at, *_, regs in lines if at.startswith('fault-')}) for phase, lines in run['seen'].items()},
         'strays': {step: done['strays'] for step, done in run['done'].items()}})


def unlike(run, without, row):
    """@return what this run shows otherwise than the one without the hypervisor, one text for each part of the row, as far as both can tell"""
    a, b = shown(run, row), shown(without, row)
    if row == 'mem_hook_latency':
        clocks = [clock for clock in usable(run) if clock in usable(without)]
        a, b = ({'slower': slow(x, clocks), 'often long': often_long(x, other, clocks), 'results wrong': x['done']['times']['results_wrong']}
                for x, other in ((run, without), (without, run)))
    if row == 'dbg_rf_visibility':  # a place where no stop fell in one of the runs says nothing: uncovered()
        apart = [at for at in STOPS if run['stopped'][at]['there'] and without['stopped'][at]['there']
                 and other_part(run['stopped'][at], without['stopped'][at])]
        a, b = ({**x, 'interrupt with RF = 1': {at: x['interrupt with RF = 1'][at] for at in apart}} for x in (a, b))
    return [f'{part}: {a[part]}, against {b[part]}' for part in a if a[part] != b[part]]


def alone(runs):
    """@return where RF = 1 was seen in a stop at `site` in one arm, and no stop fell there in the one to compare it with. By the manual RF is 0
    there, so this is no sign that they are equal"""
    site = {arm: run['stopped']['site'] for arm, run in runs.items()}
    pairs = [pair for arm in ARMS[1:] for pair in ((arm, 'without'), ('without', arm))]
    return [f'{one}: RF = 1 in {site[one]["rf"]} of {site[one]["there"]} stops at `site`, and in `{other}` no stop fell there to compare it with'
            for one, other in pairs if site[one]['rf'] and not site[other]['there']]


def uncovered(runs, work, resumes):
    """@param resumes how many interrupts the hypervisor counted at a resume of `site` in `frames`. @return why this round says nothing or little about
    the frame of an interrupt that comes at the resumed instruction, which is one part of the row dbg_rf_visibility. The others stand without it, so
    these are notes"""
    if not runs['trap']['form']:
        return ['the frame of an interrupt is not covered: this program does not look at it']
    why = [f'{arm}: no stop fell at `{at}`' for arm, run in runs.items() for at in STOPS if not run['stopped'][at]['there']]
    why += [f'{arm}: a stop in a string instruction that had RF = 1 does not always show it, so one at `site` need not either' for arm, run in runs.items()
            if run['stopped']['string']['rf'] < run['stopped']['string']['there']]
    if work['frames']:
        why.append(f'trap, frames: {work["frames"]}')
    why = [f'the frame of an interrupt is not covered: {x}' for x in why]
    if not work['frames']:
        why.append(f'the frame of an interrupt at the resume is thinly covered: {resumes} came when the hypervisor resumed `site`, and nothing says that one of the '
                   f'{runs["trap"]["stopped"]["site"]["there"]} stops there was one of them')
    return why


def unfit(run, row):
    """@return why this run cannot be the measure for a row, though it is whole: what the program needs is not there without us either"""
    steps = {'mem_read_vs_execute': ('bytes',), 'mem_hook_latency': ('times',)}.get(row, tuple(PLACES))
    if row == 'dbg_rf_visibility' and run['form']:
        steps += 'frames',
    if any(run['done'][step]['results_wrong'] for step in steps):
        return 'a call returned something wrong without the hypervisor too'
    if row == 'mem_read_vs_execute':
        if any(r['differ'] or not r['as filed'] or r['passes'] != run['bytes']['inside']['passes'] for r in run['bytes'].values()):
            return 'the bytes are not those of the file without the hypervisor either'
        return 'the changed code was wrong without the hypervisor too' if run['changed']['read_wrong'] or run['changed']['ran_wrong'] else None
    if row == 'mem_hook_latency':
        found = shown(run, row)
        if found['slower']:
            return f'an access is slower without the hypervisor too: {found["slower"]}'
        return f'an access is often long without the hypervisor too: {found["often long"]}' if found['often long'] else None
    if row == 'dbg_guest_hwbp_works' and run['form'] > 1:
        if any(done['strays'] for done in run['done'].values()):
            return 'a #DB came that no breakpoint of the program explains, without the hypervisor too'
        if had := {phase: regs for phase, (*_, regs) in run['set'].items() if regs != REGISTERS[phase]}:
            return f'DR0 to DR3 are not as the program has set them without the hypervisor either: {had}'
    passes = run['done']['none']['calls']
    for phase, places in PLACES.items():
        came = {at: sum(n for where, n, *_ in run['seen'][phase] if where == at) for at in (*places, *FLAGS)}
        if set(came.values()) != {passes} or {at for at, *_ in run['seen'][phase]} != set(came):
            return f'in the phase `{phase}` not each place was reported once in a pass without the hypervisor either: {came}'
    return None


def notes(run, row):
    """@return what the run without the hypervisor shows otherwise than the manual pages in hvnotice.c say: then `equal` is equal to that. And what
    a program of an older form does not say"""
    if not row.startswith('dbg_'):
        return []
    lines = [(phase, *line) for phase in PLACES for line in run['seen'][phase]]
    if row == 'dbg_rf_visibility':
        odd = {at for _, at, _, _, _, flags, _ in lines if at in FLAGS and bool(flags & RF) != at.startswith('fault')}
        if run['stopped']['site']['rf']:
            odd.add('an interrupt in front of site')
        return [f'without the hypervisor RF is not as in the manual at {sorted(odd)}'] if odd else []
    odd = {f'{phase} {at}' for phase, at, _, dr6, *_ in lines if at in PLACES['four'] and dr6 & 0xf != 1 << PLACES['four'].index(at)}
    other = {f'{phase} {at}: {regs}' for phase, at, *_, regs in lines if run['form'] > 1 and regs not in ('-', REGISTERS[phase])}
    return ([f'without the hypervisor DR6 is not as in the manual at {sorted(odd)}'] if odd else []) + (
        [f'without the hypervisor DR0 to DR3 are not as the program has set them at {sorted(other)}'] if other else []) + (
        ['DR0 to DR3, and a #DB outside of the phases, were not looked at: this program does not print them'] if run['form'] < 2 else [])


def blame(arms, row, boots=1):
    """@param arms the arms that show something else. @param boots of each arm that say so. @return whose it is, how sure, and what would settle it"""
    from_boots = f'likely, from {boots} boot{"s" * (boots > 1)} for each arm'
    more = f'{"more boots" if boots > 1 else "a second boot"} for each arm'
    if 'plain' in arms:
        return {'whose': 'not known: the hypervisor or the bench', 'sure': 'open: a hypervisor inside VMware also changes what VMware does',
                'settles': 'the same arms on a real PC'}
    if 'trap' not in arms:
        return {'whose': 'not known: the hypervisor or the bench', 'sure': 'open: the same image with the traps on does not show it', 'settles': more}
    if row == 'mem_hook_latency':
        return {'whose': 'both: the exits are the hypervisor\'s, their length is the bench\'s too', 'sure': from_boots, 'settles': f'{more}; for the length a real PC'}
    return {'whose': 'the hypervisor\'s', 'sure': f'{from_boots}: ' + ('the plain image does not show it' if 'idle' in arms else
            'the same image without an order does not show it'), 'settles': more}


def judge(texts, orders):
    """One round. @param texts {arm: what hvnotice.exe said}. @param orders what hvorder.py said in the arm `trap`.
    @return {row: {'verdict', 'arms': those that differ, 'what': {arm: what unlike() says}, 'why': [...], 'shown': {arm: ...}, 'notes': [...], and with
    `differs` what blame() says}}"""
    runs, why = {}, []
    for arm in ARMS:
        try:
            runs[arm] = read_run(texts[arm])
        except KeyError as error:
            why.append(f'{arm}: ' + ('there is no such arm' if arm not in texts else f'a line without {error}'))
        except ValueError as error:
            why.append(f'{arm}: {error}')
    if not why:
        counts = {arm: orders_of(run) for arm, run in runs.items()}
        if len({str(x) for x in counts.values()}) > 1:
            why.append(f'the arms were not given the same orders: {counts}')
        if len(kinds := {(run['negative'], run['form']) for run in runs.values()}) > 1 or runs['without']['negative'] != 'none':
            why.append(f'the arms did not all run the good program: {sorted(kinds)}')
    looks = read_traps(orders)
    work = at_work(runs['trap'], looks) if not why else {}
    found = {}
    for row in ROWS:
        reasons, by_tsc = list(why), False
        seen = {arm: shown(run, row) for arm, run in runs.items()} if not why else {}
        if not why:
            steps = {'mem_read_vs_execute': ('bytes',), 'mem_hook_latency': ('times',)}.get(row, tuple(PLACES))
            reasons += [f'trap, {step}: {work[step]}' for step in steps if work[step]]
            if text := unfit(runs['without'], row):
                reasons.append(text)
            for arm, run in runs.items():
                if row.startswith('dbg_'):
                    if arm == 'without' or row == 'dbg_rf_visibility':  # in another arm it is a difference of the row dbg_guest_hwbp_works
                        reasons += [f'{arm}: the phase `{phase}` has set {had:#x}, not {wanted:#x}' for phase, (wanted, had, _) in run['set'].items() if had != wanted]
                    reasons += [f'{arm}: more kinds of reports than the program keeps' for lines in run['seen'].values() for at, *_ in lines if at == 'lost']
                elif row == 'mem_hook_latency' and (kinds := noisy(run)):
                    reasons.append(f'{arm}: two groups that differ in nothing do differ: {kinds}')
        what = {arm: found_in for arm in ARMS[1:] if seen and (found_in := unlike(runs[arm], runs['without'], row))}
        others = list(what)
        said = notes(runs['without'], row) if not why else []
        if not why and row == 'dbg_rf_visibility':
            site = runs['trap']['places']['site']
            said += uncovered(runs, work, 0 if work.get('frames') else looks[-1][site]['interrupted'] - looks[-2][site]['interrupted'])
            if any(run['stopped']['site']['rf'] for run in runs.values()):
                said.append('RF = 1 in the frame of an interrupt in front of `site`: ' + ', '.join(
                    f'{arm} in {run["stopped"]["site"]["rf"]} of {run["stopped"]["site"]["there"]} stops' for arm, run in runs.items()))
            if others:
                said += alone(runs)
            else:
                reasons += alone(runs)
        if not why and row == 'mem_hook_latency':
            if not runs['without']['form']:
                said.append('where a clock stood still is taken from the samples of 0 alone: this program does not print the bursts')
            said += [f'{arm}: {x}' for arm, run in runs.items() for x in longer(run)]
            said += [f'{arm}: {sum(run["bursts"]["again"])} bursts were taken again, for the count stood still or jumped' for arm, run in runs.items()
                     if any(run['bursts']['again'])]
            said += [f'{arm}: {told_of(run, clock)}' for arm, run in runs.items() for clock in usable(run) if run['still'][clock]]
            stood = {clock: [f'{arm}: {told_of(run, clock)}' for arm, run in runs.items() if clock not in usable(run)] for clock in CLOCKS}
            said += stood['tsc'] + stood['count']
            if stood['tsc'] and not others:  # the count can stand still by itself, so alone it is no evidence for `equal`
                reasons += [f'no difference is found, but {x}' for x in stood['tsc']]
            (said if others else reasons).extend(unmatched(runs))
            by_tsc = bool(stood['count'])
        verdict = 'not decided' if reasons else 'differs' if others else BY_TSC if by_tsc else 'equal'
        found[row] = {'verdict': verdict, 'arms': others, 'what': what, 'shown': seen, 'notes': said,
                      'why': reasons or [f'{arm} shows something else than without the hypervisor: {x}' for arm in others for x in what[arm]]}
        if verdict == 'differs':
            found[row] |= blame(others, row)
    return found


def together(rounds):
    """@param rounds what judge() says of each. Any `equal` needs all of them; a difference stands though a round has not decided, which is named.
    @return {row: {'verdict', 'why', 'notes': those of every round, and with `differs` what blame() says}}"""
    found = {}
    for row in ROWS:
        decided = [(n, one[row]) for n, one in enumerate(rounds, 1) if one[row]['verdict'] != 'not decided']
        said = {(one['verdict'] == 'differs', *one['arms']) for _, one in decided}
        why = [f'round {n} has not decided: {"; ".join(one[row]["why"])}' for n, one in enumerate(rounds, 1) if one[row]['verdict'] == 'not decided']
        if len(said) != 1 or why and decided[0][1]['verdict'] != 'differs':
            verdict = 'not decided'
        else:
            verdict = next((one['verdict'] for _, one in decided if one['verdict'] == BY_TSC), decided[0][1]['verdict'])
        if len(said) > 1:
            why += [f'round {n}: {one["verdict"]} {" ".join(one["arms"])}'.rstrip() for n, one in decided]
        elif any(one['what'] != decided[0][1]['what'] for _, one in decided):
            why += [f'the rounds do not differ in the same: round {n}, {arm}: {x}' for n, one in decided for arm, texts in one['what'].items() for x in texts]
        found[row] = {'verdict': verdict, 'why': why,
                      'notes': [f'round {n}: {x}' for n, one in enumerate(rounds, 1) for x in one[row]['notes']]}
        if found[row]['verdict'] == 'differs':
            found[row] |= {'arms': decided[0][1]['arms']} | blame(decided[0][1]['arms'], row, len(decided))
    return found


def told_of(run, clock):
    """@return how often a clock stood still in this run, in words"""
    bursts, out = len(run['bursts']['moved']), run['still'][clock]
    return f'the clock `{clock}` stood still in {len(out)} of {bursts} bursts, {len(samples(run, *KINDS[0], 0, clock))} samples of a group are left, and it needs {LEAST}'


def medians(run):
    """@return the median time of each access, by both clocks, where they did not stand still: to look at, in one boot"""
    middle = lambda values: statistics.median(values) if values else None
    return {f'{op} {page}': [middle(samples(run, op, page, 0, clock) + samples(run, op, page, 1, clock)) for clock in CLOCKS] for op, page in KINDS}


def tell(found, out):
    for row, one in found.items():
        limited = one['verdict'] == 'equal' and one['notes']
        out(f'ROW {row}: {one["verdict"]}' + (', but not everything was covered or alike' if limited else ''))
        if row == 'mem_hook_latency' and one['verdict'] in ('equal', BY_TSC):
            out(f'  {MEANS}')
        for text in one['why']:
            out(f'  {text}')
        for text in one['notes']:
            out(f'  note: {text}')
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
            if run['form']:
                out(f'  of each burst, its count for a tick {[round(m / max(t, 1), 2) for m, t in zip(bursts["moved"], bursts["ticks"])]}')
                out(f'  and in front of it the ticks until the count moved {bursts["waited"]}')
            out(f'medians in `{arm}` (tsc, count), to compare inside this boot only: {medians(run)}')
    both = together(found)
    if len(rounds) > 1:
        out(f'-- {len(rounds)} rounds together')
        tell(both, out)
    missing = [f'{row} in round {n}' for n, one in enumerate(found, 1) for row in ROWS if one[row]['verdict'] == 'not decided']
    missing += [f'{row} in the rounds together' for row in ROWS if len(rounds) > 1 and both[row]['verdict'] == 'not decided']
    by_tsc = [f'{row} in round {n}' for n, one in enumerate(found, 1) for row in ROWS if one[row]['verdict'] == BY_TSC]
    out((f'HVNOTICE ROWS NOT DECIDED: {", ".join(missing)}' if missing else 'HVNOTICE ROWS each one is decided in each round')
        + (f'; {BY_TSC}: {", ".join(by_tsc)}' if by_tsc else ''))
    return 3 if any(one['verdict'] == 'not decided' for each in (*found, both) for one in each.values()) else 0


def negative(good, bad):
    """@param good, bad what the good program and a negative build of it said in the same boot. @return (name, row, how it shows there: empty if it
    does not, or if its own defect is not there); ValueError if one is not whole or not what it should be, or if they had other orders"""
    good, bad = read_run(good), read_run(bad)
    if good['negative'] != 'none' or bad['negative'] not in NEGATIVES:
        raise ValueError(f'not a good program and a negative: {good["negative"]}, {bad["negative"]}')
    if orders_of(good) != orders_of(bad):
        raise ValueError(f'{bad["negative"]} had other orders than the good program: {orders_of(bad)}, against {orders_of(good)}')
    row, part, defect = NEGATIVES[bad['negative']]
    how = [x for x in unlike(bad, good, row) if x.startswith(f'{part}: ')]
    return bad['negative'], row, how if defect(bad) else []


def negatives(good, bad, out=print):
    """@param bad a list. @return the exit code"""
    silent = []
    for n, text in enumerate(bad, 1):
        try:
            name, row, how = negative(good, text)
        except (KeyError, ValueError) as error:
            name, row, how = f'number {n}', f'any row: {error}', []
        out(f'negative {name}: ' + (f'shows in {row}: {"; ".join(how)}' if how else f'DOES NOT SHOW in {row}'))
        silent += [] if how else [name]
    out(f'HVNOTICE NEGATIVES NOT SEEN: {", ".join(silent)}' if silent else 'HVNOTICE NEGATIVES each one shows')
    return 3 if silent else 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    read = lambda path: Path(path).read_text(encoding='utf-8', errors='replace')
    if argv[:1] == ['--negatives'] and len(argv) > 2:
        return negatives(read(argv[1]), [read(path) for path in argv[2:]])
    orders = [b for a, b in zip(argv, argv[1:]) if a == '--orders']
    files = {arm: [word.partition('=')[2] for word in argv if word.startswith(f'{arm}=')] for arm in ARMS}
    if not orders or any(len(x) != len(orders) for x in files.values()) or len(argv) != len(orders) * (len(ARMS) + 2):
        print(__doc__)
        return 1
    return report([({arm: read(files[arm][n]) for arm in ARMS}, read(path)) for n, path in enumerate(orders)])


if __name__ == '__main__':
    sys.exit(main())
