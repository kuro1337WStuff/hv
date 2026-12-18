"""Parse one hvbench run pair and the hypervisor's serial log into checked records and CSV.

Inputs are the files a run produced, named on the command line:
  --hv-log     hvbench output from Windows above the lab hypervisor (arm=hv)
  --nohv-log   hvbench output from Windows on the same virtual hardware without it (arm=nohv)
  --serial     the hypervisor's serial log of the hv run (HV:WIRE receipts, HV:XPROF lines)
Every number written is copied or derived from those files; each CSV row names its source
file and that file's SHA-256. Anything the grammar below does not allow stops with a message.
Without --nohv-log and --out-dir the hv log is only validated against its serial log: the
same checks of that one run, a JSON summary on stdout, no file written and no ratio.
A refusal, an unreadable input included, prints "REFUSED: <reason>" on stderr and exits 3
(2 is a command-line usage error).

Two kinds of hv run, never mixed: a profile pass (profile=on in its HVBENCH_RUN line) carries
exit-profile windows and must include the hypervisor's end-of-benchmark dump before the
final count; a timing pass (profile=off or unavailable) carries none and takes its final
count at sequence 2. Both need a retire immediately after that count. Another client's
establish/count/retire at logon is not a completed benchmark and is refused.
The fast-path row: exits that a hypervisor's entry stub retires without reaching its run
loop are in no EXITCODE row and in no exit total. They are fast_count / fast_cycles of a
guest window and the HV:XPROF:FAST line of a serial dump, and every window and dump must
satisfy host + guest + serial + fast cycles == elapsed TSC (or report a TSC anomaly). An
image that leaves CR8 to the processor's virtual TPR retires none and reports zero in both.
Record grammar: lab/guest/hvbench.c (HVBENCH*) and firmware/stock_exit_profile.h (HV:XPROF).
"""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import sys


ORIGINS = ('observed', 'synthetic')
END_MARK = 0x48564245454E44  # HVBENCH_MARK_END in lab/guest/hvbench.c
TEXT_FIELDS = {'workload', 'unit', 'window', 'status', 'sum', 'tiling', 'arm', 'wire', 'cpu_vendor',
               'hv_vendor', 'result', 'profile'}
PROFILE_STATES = ('on', 'off', 'unavailable')
WIRE_ACCEPTED = 0x4856523341435054
COUNT_FIRST, COUNT_SECOND, RETIRE = 0x8000001000000000, 0x8000002000000000, 0x3000000000000001
FLOAT_FIELDS = {'qpc_ns', 'run_qpc_ns', 'tsc_hz_est'}
WORKLOAD_FIELDS = ('workload', 'index', 'unit', 'ratio', 'batches', 'batch_units', 'units', 'capped',
                   'qpc_ticks', 'qpc_hz', 'qpc_ns', 'tsc_cycles')
STAT_FIELDS = ('ns_per_unit_p50', 'ns_per_unit_min', 'ns_per_unit_max',
               'tsc_per_unit_p50', 'tsc_per_unit_min', 'tsc_per_unit_max', 'check')
WINDOW_FIELDS = ('workload', 'window', 'status', 'rows', 'total_exits', 'sum_counts', 'sum', 'ovf_count',
                 'ovf_cycles', 'ovf_last', 'host_cycles', 'guest_cycles', 'serial_cycles', 'fast_count',
                 'fast_cycles', 'tsc_elapsed', 'tiling', 'ref_100ns', 'tsc_backward')
LAYOUT = 2  # STOCK_XPROF_LAYOUT in firmware/stock_exit_profile_wire.h
FAST_ROW = 'fast-cr8'  # CSV exitcode column of the row for CR8 exits retired in the entry stub

# AMD64 APM vol. 2 Appendix C, Table C-1 (24593 r3.46). Ranges are generated, the rest is the table.
EXIT_NAMES = {0x60: 'INTR', 0x61: 'NMI', 0x62: 'SMI', 0x63: 'INIT', 0x64: 'VINTR', 0x65: 'CR0_SEL_WRITE',
              0x66: 'IDTR_READ', 0x67: 'GDTR_READ', 0x68: 'LDTR_READ', 0x69: 'TR_READ', 0x6a: 'IDTR_WRITE',
              0x6b: 'GDTR_WRITE', 0x6c: 'LDTR_WRITE', 0x6d: 'TR_WRITE', 0x6e: 'RDTSC', 0x6f: 'RDPMC',
              0x70: 'PUSHF', 0x71: 'POPF', 0x72: 'CPUID', 0x73: 'RSM', 0x74: 'IRET', 0x75: 'SWINT',
              0x76: 'INVD', 0x77: 'PAUSE', 0x78: 'HLT', 0x79: 'INVLPG', 0x7a: 'INVLPGA', 0x7b: 'IOIO',
              0x7c: 'MSR', 0x7d: 'TASK_SWITCH', 0x7e: 'FERR_FREEZE', 0x7f: 'SHUTDOWN', 0x80: 'VMRUN',
              0x81: 'VMMCALL', 0x82: 'VMLOAD', 0x83: 'VMSAVE', 0x84: 'STGI', 0x85: 'CLGI', 0x86: 'SKINIT',
              0x87: 'RDTSCP', 0x88: 'ICEBP', 0x89: 'WBINVD', 0x8a: 'MONITOR', 0x8b: 'MWAIT',
              0x8c: 'MWAIT_CONDITIONAL', 0x8d: 'XSETBV', 0x8e: 'RDPRU', 0x8f: 'EFER_WRITE_TRAP',
              0x90: 'CR0_WRITE_TRAP', 0x93: 'CR3_WRITE_TRAP', 0x94: 'CR4_WRITE_TRAP', 0xa0: 'INVLPGB',
              0xa1: 'INVLPGB_ILLEGAL', 0xa2: 'INVPCID', 0xa3: 'MCOMMIT', 0xa4: 'TLBSYNC', 0xa5: 'BUSLOCK',
              0xa6: 'IDLE_HLT', 0x400: 'NPF', 0x401: 'AVIC_INCOMPLETE_IPI', 0x402: 'AVIC_NOACCEL',
              0x403: 'VMGEXIT', 0x407: 'PML_FULL', 2**64 - 1: 'INVALID'}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def exit_name(code):
    """Table C-1 name of an EXITCODE, or EXITCODE_<hex> for a value the table does not define."""
    if code in EXIT_NAMES:
        return EXIT_NAMES[code]
    for base, label in ((0x00, 'CR{}_READ'), (0x10, 'CR{}_WRITE'), (0x20, 'DR{}_READ'),
                        (0x30, 'DR{}_WRITE')):
        if base <= code < base + 16:
            return label.format(code - base)
    if 0x40 <= code < 0x60:
        return f'EXCP{code - 0x40}'
    return f'EXITCODE_{code:X}'


def fields(line, number):
    """Split 'PREFIX k=v k=v' into (prefix, dict); numbers become int or float."""
    parts = line.split()
    out = {}
    for part in parts[1:]:
        key, sep, value = part.partition('=')
        require(sep and key and key not in out, f'line {number}: malformed field {part!r}')
        if key in TEXT_FIELDS:
            out[key] = value
        elif key in FLOAT_FIELDS or '_per_unit_' in key:
            out[key] = float(value)
        else:
            require(re.fullmatch('0x[0-9a-f]+|[0-9]+', value), f'line {number}: {key} is not a number')
            out[key] = int(value, 0)
    require(out.pop('v', 1) == 1, f'line {number}: unsupported record version')
    return parts[0], out


def need(record, names, number):
    missing = [n for n in names if n not in record]
    require(not missing, f'line {number}: missing {", ".join(missing)}')


def parse_log(text):
    """All complete runs in an hvbench log. Lines that do not start with HVBENCH are ignored
    (a wrapper script may add its own); an unknown HVBENCH record, a record outside a run, a
    window whose rows do not match its XEXIT lines, or a run without HVBENCH_END is an error."""
    runs, run, window = [], None, None

    def close_window(number):
        if window is not None and window['status'] == 'ok':
            require(len(window['exits']) == window['rows'],
                    f'line {number}: window {window["workload"]} announces {window["rows"]} rows, '
                    f'has {len(window["exits"])}')

    for number, line in enumerate(text.splitlines(), start=1):
        if not line.startswith('HVBENCH'):
            continue
        kind, record = fields(line, number)
        if kind == 'HVBENCH_RUN':
            require(run is None, f'line {number}: run starts inside an unfinished run')
            need(record, ('arm', 'wire', 'profile', 'qpc_hz', 'target_ms', 'batches', 'cpus', 'hv_exits_start'),
                 number)
            require(record['profile'] in PROFILE_STATES, f'line {number}: unknown profile state')
            run = dict(run=record, workloads=[], windows=[], first_line=number)
            window = None
            continue
        require(run is not None, f'line {number}: {kind} outside a run')
        if kind == 'HVBENCH':
            close_window(number); window = None
            need(record, ('workload', 'index', 'unit'), number)
            if record.get('status') != 'skipped':
                need(record, WORKLOAD_FIELDS, number)
                require(record['units'] == record['batches'] * record['batch_units'] and record['units'] > 0,
                        f'line {number}: units != batches * batch_units')
                require(record['qpc_hz'] == run['run']['qpc_hz'] and record['qpc_hz'] > 0,
                        f'line {number}: QPC frequency differs from the run header')
            run['workloads'].append(record)
        elif kind == 'HVBENCH_XPROF':
            close_window(number)
            need(record, ('workload', 'window', 'status', 'rows'), number)
            require(record['window'] in ('total', 'delta'), f'line {number}: unknown window')
            if record['status'] == 'ok':
                need(record, WINDOW_FIELDS, number)
            window = dict(record, exits=[])
            run['windows'].append(window)
        elif kind == 'HVBENCH_XEXIT':
            need(record, ('workload', 'window', 'exitcode', 'count', 'cycles'), number)
            require(window is not None and window['workload'] == record['workload'] and
                    window['window'] == record['window'], f'line {number}: exit row without its window')
            require(record['count'] > 0, f'line {number}: zero-count row')
            require(all(e['exitcode'] < record['exitcode'] for e in window['exits']),
                    f'line {number}: exit rows not strictly ascending')
            window['exits'].append(record)
        elif kind == 'HVBENCH_END':
            close_window(number); window = None
            need(record, ('result', 'arm', 'profile', 'workloads', 'wire_requests', 'hv_exits_end'), number)
            require(record['arm'] == run['run']['arm'] and record['profile'] == run['run']['profile'],
                    f'line {number}: END arm or profile differs from RUN')
            run['end'] = record
            runs.append(run); run = None
        else:
            require(False, f'line {number}: unknown record {kind}')
    require(run is None, f'line {run and run["first_line"]}: run has no HVBENCH_END (truncated log)')
    return runs


def select_run(runs, arm, index=None):
    """The one run of @arm. Several runs in one log need an explicit 0-based index among them."""
    matching = [r for r in runs if r['run']['arm'] == arm]
    require(matching, f'no arm={arm} run in the log')
    if index is None:
        require(len(matching) == 1, f'{len(matching)} runs of arm={arm}: choose one with an index')
        index = 0
    require(0 <= index < len(matching), f'arm={arm} run index {index} out of range')
    return matching[index]


SERIAL_BEGIN = re.compile('HV:XPROF:BEGIN:V=([0-9A-F]{16}):MARK=([0-9A-F]{16}):TOTAL=([0-9A-F]{16}):'
                          'SUM=([0-9A-F]{16}):HOST=([0-9A-F]{16}):GUEST=([0-9A-F]{16}):SERIAL=([0-9A-F]{16}):'
                          'TSC=([0-9A-F]{16}):REF=([0-9A-F]{16}):BACK=([0-9A-F]{16})')
SERIAL_KIND = re.compile('HV:XPROF:K=([0-9A-F]{16}):N=([0-9A-F]{16}):C=([0-9A-F]{16})')
SERIAL_OVF = re.compile('HV:XPROF:OVF:N=([0-9A-F]{16}):C=([0-9A-F]{16}):LAST=([0-9A-F]{16})')
SERIAL_FAST = re.compile('HV:XPROF:FAST:N=([0-9A-F]{16}):C=([0-9A-F]{16})')
SERIAL_END = re.compile('HV:XPROF:END:ROWS=([0-9A-F]{16})')
SERIAL_NOTE = re.compile('HV:XPROF:NOTE:M=([0-9A-F]{16}):V=([0-9A-F]{16})')
SERIAL_WIRE = re.compile('HV:WIRE:RCX=([0-9A-F]{16}):R10=([0-9A-F]{16}):RAX=([0-9A-F]{16}):')
STOP_MARKERS = re.compile('HV:(STOCK:STOP|NPF|UNH|LIMIT|IOFAIL|REPEXE)')


def parse_serial(text):
    """HV:XPROF records of a serial log: complete dumps, NOTE receipts, stop markers and the
    HV:WIRE receipts as (RCX, R10, RAX) in order. A dump that is truncated, whose ROWS differs
    from its K lines, or whose SUM differs from TOTAL is an error: the table would not account
    for every exit. So is a dump without its FAST line, or one whose HOST + GUEST + SERIAL +
    FAST cycles differ from TSC while BACK is zero: it would not account for every tick."""
    dumps, notes, dump, stops, wire = [], [], None, [], []
    for number, line in enumerate(text.splitlines(), start=1):
        if STOP_MARKERS.search(line):
            stops.append(line.strip())
        if (m := SERIAL_WIRE.search(line)):
            wire.append(tuple(int(g, 16) for g in m.groups()))
        at = line.find('HV:XPROF:')
        if at < 0:
            continue
        line = line[at:].strip()
        if (m := SERIAL_NOTE.fullmatch(line)):
            notes.append((int(m[1], 16), int(m[2], 16)))
        elif (m := SERIAL_BEGIN.fullmatch(line)):
            require(dump is None, f'serial line {number}: dump starts inside a dump')
            names = ('layout', 'mark', 'total', 'sum', 'host', 'guest', 'serial', 'tsc', 'ref', 'back')
            dump = dict(zip(names, (int(g, 16) for g in m.groups())), kinds=[], line=number)
            require(dump['layout'] == LAYOUT, f'serial line {number}: unsupported layout')
        elif (m := SERIAL_KIND.fullmatch(line)):
            require(dump is not None and 'ovf' not in dump, f'serial line {number}: K row outside a dump')
            row = dict(exitcode=int(m[1], 16), count=int(m[2], 16), cycles=int(m[3], 16))
            require(row['count'] > 0 and all(k['exitcode'] < row['exitcode'] for k in dump['kinds']),
                    f'serial line {number}: K rows must be nonzero and ascending')
            dump['kinds'].append(row)
        elif (m := SERIAL_OVF.fullmatch(line)):
            require(dump is not None and 'ovf' not in dump, f'serial line {number}: OVF outside a dump')
            dump['ovf'] = dict(count=int(m[1], 16), cycles=int(m[2], 16), last=int(m[3], 16))
        elif (m := SERIAL_FAST.fullmatch(line)):
            require(dump is not None and 'ovf' in dump and 'fast' not in dump,
                    f'serial line {number}: FAST outside a dump or before OVF')
            dump['fast'] = dict(count=int(m[1], 16), cycles=int(m[2], 16))
        elif (m := SERIAL_END.fullmatch(line)):
            require(dump is not None and 'ovf' in dump, f'serial line {number}: END without BEGIN/OVF')
            require('fast' in dump, f'serial line {number}: dump has no FAST line (fast-path row dropped)')
            require(int(m[1], 16) == len(dump['kinds']), f'serial line {number}: ROWS differs from K lines')
            counted = sum(k['count'] for k in dump['kinds']) + dump['ovf']['count']
            require(counted == dump['sum'] == dump['total'],
                    f'serial line {number}: K counts {counted}, SUM {dump["sum"]}, TOTAL {dump["total"]} differ')
            require(dump['fast']['count'] or not dump['fast']['cycles'],
                    f'serial line {number}: FAST cycles without a FAST count')
            tiled = dump['host'] + dump['guest'] + dump['serial'] + dump['fast']['cycles'] == dump['tsc']
            require(tiled or dump['back'],
                    f'serial line {number}: HOST + GUEST + SERIAL + FAST cycles differ from TSC and BACK is zero')
            dump['wire_count'] = len(wire)  # index of the first receipt after END
            dumps.append(dump); dump = None
        else:
            require(False, f'serial line {number}: malformed HV:XPROF record')
    require(dump is None, f'serial line {dump and dump["line"]}: truncated dump')
    return dict(dumps=dumps, notes=notes, stop_markers=stops, wire=wire)


def check_window(w):
    """Recompute what the guest printed: the rows account for every exit and the intervals tile."""
    require(w['status'] == 'ok', f'window {w["workload"]}: status {w["status"]}')
    counted = sum(e['count'] for e in w['exits']) + w['ovf_count']
    require(counted == w['sum_counts'] == w['total_exits'] and w['sum'] == 'ok',
            f'window {w["workload"]}: rows {counted}, sum {w["sum_counts"]}, total {w["total_exits"]} differ')
    cycles = sum(e['cycles'] for e in w['exits']) + w['ovf_cycles']
    require(cycles == w['host_cycles'], f'window {w["workload"]}: row cycles differ from host_cycles')
    require(w['fast_count'] or not w['fast_cycles'], f'window {w["workload"]}: fast_cycles without a fast_count')
    tiled = w['host_cycles'] + w['guest_cycles'] + w['serial_cycles'] + w['fast_cycles'] == w['tsc_elapsed']
    require(tiled == (w['tiling'] == 'ok'), f'window {w["workload"]}: tiling flag contradicts its numbers')
    require(tiled or w['tsc_backward'], f'window {w["workload"]}: intervals do not tile and no TSC anomaly')


def check_counts(hv, serial):
    """Return the wire indices of the guest's accepted slot-32 replies. Both modes send
    RETIRE immediately after the final count; a later client's retire cannot stand in for it."""
    wire = serial['wire']
    start, end = hv['run']['hv_exits_start'], hv['end']['hv_exits_end']
    first = next((i for i, reply in enumerate(wire) if reply == (COUNT_FIRST, WIRE_ACCEPTED, start)), None)
    require(first is not None, 'serial log has no receipt of the hv log\'s first exit count')
    last = next((i for i in range(first + 1, len(wire))
                 if wire[i][0] >> 58 == 32 and wire[i][1] == WIRE_ACCEPTED and wire[i][2] == end), None)
    require(last is not None,
            'serial log has no receipt of the hv log\'s final exit count: benchmark not complete on serial')
    profile = hv['run']['profile'] == 'on'
    require(end > start, 'exit count did not advance during benchmark')
    require((profile or wire[last][0] == COUNT_SECOND) and last + 1 < len(wire)
            and wire[last + 1] == (RETIRE, WIRE_ACCEPTED, 0x32535348),
            ('profile' if profile else 'timing') + ' pass: no end receipt (final count then retire) on the serial log')
    return first, last


def check_run(run, arm):
    """One arm's log is what it claims, passed, and skipped nothing."""
    wire = 'accepted' if arm == 'hv' else 'nohv'
    require(run['run']['arm'] == arm and run['run']['wire'] == wire,
            'hv log is not an accepted hv arm' if arm == 'hv' else 'nohv log is not a nohv arm')
    require(run['end']['result'] == 'PASS', f'{arm} run did not PASS')
    require(all(w.get('status') != 'skipped' for w in run['workloads']), f'{arm} run skipped a workload')
    names = [w['workload'] for w in run['workloads']]
    require(len(set(names)) == len(names), 'duplicate workload')


def check_pair(hv, nohv, serial):
    """Cross-checks that make the three files one experiment. Returns the facts used downstream."""
    facts = check_hv(hv, serial)
    check_run(nohv, 'nohv')
    require(not nohv['windows'], 'nohv run carries exit-profile windows')
    timed = {w['workload']: w for w in hv['workloads']}
    other = {w['workload']: w for w in nohv['workloads']}
    comparable = [n for n, w in timed.items() if w['ratio']]
    require(comparable and all(n in other and other[n]['ratio'] and other[n]['unit'] == timed[n]['unit']
                               for n in comparable), 'arms do not hold the same ratio workloads')
    return facts


def check_hv(hv, serial):
    """Cross-checks that make one hv guest log and one serial log the same completed run:
    the guest's exit counts are receipts on the serial log, the run ended there with its
    final count and retire, and for a profile pass every window accounts for its exits and
    ticks and the end-of-benchmark dump is this run's. Returns the facts used downstream."""
    check_run(hv, 'hv')
    require(not serial['stop_markers'], f'serial log has stop markers: {serial["stop_markers"][:3]}')
    timed = {w['workload']: w for w in hv['workloads']}
    first_count, last_count = check_counts(hv, serial)
    if hv['run']['profile'] != 'on':
        require(not hv['windows'], 'timing pass carries exit-profile windows')
        return dict(profile=hv['run']['profile'], windows={}, final_dump=None, tsc_hz=None)
    windows = {}
    for w in hv['windows']:
        check_window(w)
        require((w['workload'], w['window']) not in windows, f'window {w["workload"]} repeated')
        windows[(w['workload'], w['window'])] = w
    require(('__at_start__', 'total') in windows and ('__at_end__', 'total') in windows,
            'hv run lacks its start/end total windows')
    for name, w in timed.items():
        if name == 'wire_xprof_read':
            continue
        require((name, 'delta') in windows, f'hv workload {name} has no profile window')
        # the hypervisor's serial receipt of this guest line: M = index:8 | units:56, V = QPC ticks
        receipt = ((w['index'] << 56) | w['units'], w['qpc_ticks'])
        require(receipt in serial['notes'], f'serial log has no NOTE receipt for hv workload {name}')
    finals = [d for d in serial['dumps'] if d['mark'] == END_MARK]
    require(len(finals) == 1, f'serial log has {len(finals)} end-of-benchmark dumps, expected 1')
    final, at_end = finals[0], windows[('__at_end__', 'total')]
    require(first_count < final['wire_count'] <= last_count and final['total'] < hv['end']['hv_exits_end'],
            'serial end dump is not between the benchmark exit counts')
    serial_counts = {k['exitcode']: k['count'] for k in final['kinds']}
    require(final['total'] >= at_end['total_exits'] and final['fast']['count'] >= at_end['fast_count'] and
            all(serial_counts.get(e['exitcode'], 0) >= e['count'] for e in at_end['exits']),
            'serial end dump is older than the guest end window: files are from different runs')
    require(final['ref'] > 0 and final['tsc'] > 0, 'serial end dump has no clock span')
    return dict(profile='on', windows=windows, final_dump=final,
                tsc_hz=final['tsc'] * 10_000_000 / final['ref'])  # REF counts 100 ns ticks


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read_input(role, path, origin):
    """A simulator or fixture banner vetoes 'observed' even if a wrapper prepended lines.
    Absence of a banner does not prove provenance."""
    require(origin in ORIGINS, 'unknown data origin')
    text = Path(path).read_text(encoding='utf-8', errors='replace')
    if origin == 'observed':
        require('# SYNTHETIC:' not in text, f'{role} log marked synthetic cannot be reported as observed')
    return text


def load(hv_log, nohv_log, serial_log, origin, hv_index=None, nohv_index=None):
    """Read and cross-check the three files of a run pair."""
    hv = select_run(parse_log(read_input('hv', hv_log, origin)), 'hv', hv_index)
    nohv = select_run(parse_log(read_input('nohv', nohv_log, origin)), 'nohv', nohv_index)
    serial = parse_serial(read_input('serial', serial_log, origin))
    facts = check_pair(hv, nohv, serial)
    sources = {name: dict(path=str(path), sha256=sha256(path))
               for name, path in (('hv', hv_log), ('nohv', nohv_log), ('serial', serial_log))}
    return dict(origin=origin, hv=hv, nohv=nohv, serial=serial, sources=sources, **facts)


def validate(hv_log, serial_log, origin, hv_index=None):
    """Read one hv guest log and the serial log of the same boot and apply check_hv().
    Returns the facts plus a summary for a run record; raises ValueError naming the first
    refusal. No nohv log is involved, so nothing here is a ratio or an overhead."""
    hv = select_run(parse_log(read_input('hv', hv_log, origin)), 'hv', hv_index)
    serial = parse_serial(read_input('serial', serial_log, origin))
    facts = check_hv(hv, serial)
    final = facts['final_dump']
    summary = dict(
        result='VALID', origin=origin, pass_kind='profile-pass' if facts['profile'] == 'on' else 'timing-pass',
        hv_profile=facts['profile'], hv_log_sha256=sha256(hv_log), serial_sha256=sha256(serial_log),
        workloads=len(hv['workloads']), windows=len(facts['windows']),
        hv_exits_start=hv['run']['hv_exits_start'], hv_exits_end=hv['end']['hv_exits_end'],
        serial_wire_lines=len(serial['wire']),
        end_dump=dict(total_exits=final['total'], fast_count=final['fast']['count'],
                      fast_cycles=final['fast']['cycles'], host_cycles=final['host'], guest_cycles=final['guest'],
                      serial_cycles=final['serial'], tsc=final['tsc'], tsc_backward=final['back']) if final else None)
    return dict(origin=origin, hv=hv, serial=serial, summary=summary, **facts)


def ratio_rows(data):
    """One row per ratio workload: per-unit times of both arms and the exits behind the hv time."""
    other = {w['workload']: w for w in data['nohv']['workloads']}
    rows = []
    for w in data['hv']['workloads']:
        if not w['ratio']:
            continue
        n, window = other[w['workload']], data['windows'].get((w['workload'], 'delta'))
        rows.append(dict(
            hv_profile=data['profile'],
            workload=w['workload'], unit=w['unit'],
            hv_ns_p50=w['ns_per_unit_p50'], hv_ns_min=w['ns_per_unit_min'], hv_ns_max=w['ns_per_unit_max'],
            nohv_ns_p50=n['ns_per_unit_p50'], nohv_ns_min=n['ns_per_unit_min'], nohv_ns_max=n['ns_per_unit_max'],
            ratio=w['ns_per_unit_p50'] / n['ns_per_unit_p50'] if n['ns_per_unit_p50'] > 0 else None,
            excess_ns=w['ns_per_unit_p50'] - n['ns_per_unit_p50'],
            hv_units=w['units'], nohv_units=n['units'],
            # profile facts, present only when this very run was a profile pass
            exits_per_unit=window['total_exits'] / w['units'] if window else '',
            host_ns_per_unit=window['host_cycles'] / w['units'] * 1e9 / data['tsc_hz'] if window else ''))
    return rows


def profile_rows(data):
    """One row per (window, EXITCODE): guest-read windows first, then the serial dumps. A
    window or dump in which the entry stub retired CR8 exits has one more row, exitcode
    FAST_ROW: those exits are not part of any EXITCODE row or exit total above it."""
    hz, rows = data['tsc_hz'], []
    units = {w['workload']: w['units'] for w in data['hv']['workloads']}

    def add(source, window, name, code, count, cycles, per_unit_of):
        fast = code == FAST_ROW
        rows.append(dict(
            source=source, source_sha256=data['sources'][source]['sha256'], window=window, workload=name,
            exitcode=code if fast else f'0x{code:x}',
            exit_name='CR8 retired in entry stub' if fast else exit_name(code), count=count, cycles=cycles,
            cycles_per_exit=cycles / count, us_per_exit=cycles / count * 1e6 / hz,
            exits_per_unit=count / units[per_unit_of] if per_unit_of in units else ''))

    for w in data['hv']['windows']:
        per_unit_of = w['workload'] if w['window'] == 'delta' else None
        for e in w['exits']:
            add('hv', w['window'], w['workload'], e['exitcode'], e['count'], e['cycles'], per_unit_of)
        if w['fast_count']:
            add('hv', w['window'], w['workload'], FAST_ROW, w['fast_count'], w['fast_cycles'], per_unit_of)
        if w['ovf_count']:
            rows.append(dict(source='hv', source_sha256=data['sources']['hv']['sha256'], window=w['window'],
                             workload=w['workload'], exitcode='overflow',
                             exit_name=f'last=0x{w["ovf_last"]:x}', count=w['ovf_count'],
                             cycles=w['ovf_cycles'], cycles_per_exit=w['ovf_cycles'] / w['ovf_count'],
                             us_per_exit=w['ovf_cycles'] / w['ovf_count'] * 1e6 / hz, exits_per_unit=''))
    for d in data['serial']['dumps']:
        for k in d['kinds']:
            add('serial', 'serial-dump', f'mark=0x{d["mark"]:x}', k['exitcode'], k['count'], k['cycles'], None)
        if d['fast']['count']:
            add('serial', 'serial-dump', f'mark=0x{d["mark"]:x}', FAST_ROW, d['fast']['count'],
                d['fast']['cycles'], None)
    return rows


def write_csv(path, rows, origin):
    names = ['origin'] + list(rows[0])
    with open(path, 'w', newline='', encoding='utf-8') as f:
        writer = csv.DictWriter(f, fieldnames=names)
        writer.writeheader()
        for row in rows:
            writer.writerow(dict(row, origin=origin))


def workload_rows(data):
    rows = []
    for arm in ('hv', 'nohv'):
        for w in data[arm]['workloads']:
            rows.append(dict(arm=arm, source_sha256=data['sources'][arm]['sha256'],
                             **{k: w.get(k, '') for k in WORKLOAD_FIELDS + STAT_FIELDS}))
    return rows


def write_outputs(data, out_dir):
    """hvbench-workloads.csv, hvbench-ratios.csv, manifest.json and, for a profile pass,
    hvbench-exit-profile.csv. File names carry @data's pass kind so the two are never merged."""
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    kind = 'profile-pass' if data['profile'] == 'on' else 'timing-pass'
    write_csv(out / f'hvbench-workloads.{kind}.csv', workload_rows(data), data['origin'])
    write_csv(out / f'hvbench-ratios.{kind}.csv', ratio_rows(data), data['origin'])
    final = data['final_dump']
    if final:
        write_csv(out / 'hvbench-exit-profile.csv', profile_rows(data), data['origin'])
    manifest = dict(
        origin=data['origin'], sources=data['sources'], pass_kind=kind, hv_profile=data['profile'],
        bench='VMware Workstation nested bench; not bare metal',
        tsc_hz=data['tsc_hz'],
        tsc_hz_derivation='end-of-benchmark serial dump: TSC ticks * 1e7 / REF (100 ns reference-clock ticks)'
                          if final else None,
        end_dump=dict(total_exits=final['total'], tsc=final['tsc'], ref_100ns=final['ref'],
                      host_cycles=final['host'], guest_cycles=final['guest'], serial_cycles=final['serial'],
                      fast_count=final['fast']['count'], fast_cycles=final['fast']['cycles'],
                      tsc_backward=final['back']) if final else None,
        hv_exits_start=data['hv']['run']['hv_exits_start'], hv_exits_end=data['hv']['end']['hv_exits_end'],
        serial_wire_lines=len(data['serial']['wire']),
        arms={arm: {k: data[arm]['run'][k] for k in ('qpc_hz', 'cpus', 'target_ms', 'batches', 'cpu_vendor',
                                                      'hv_vendor', 'uptime_ms') if k in data[arm]['run']}
              for arm in ('hv', 'nohv')})
    (out / f'manifest.{kind}.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--hv-log', required=True)
    parser.add_argument('--nohv-log', help='with --out-dir: check the pair and write CSV and manifest')
    parser.add_argument('--serial', required=True)
    parser.add_argument('--origin', required=True, choices=ORIGINS)
    parser.add_argument('--hv-index', type=int)
    parser.add_argument('--nohv-index', type=int)
    parser.add_argument('--out-dir')
    args = parser.parse_args()
    if bool(args.nohv_log) != bool(args.out_dir):
        parser.error('--nohv-log and --out-dir go together; give neither to validate one hv log with its serial log')
    if args.nohv_index is not None and not args.nohv_log:
        parser.error('--nohv-index needs --nohv-log')
    try:
        if not args.nohv_log:
            print(json.dumps(validate(args.hv_log, args.serial, args.origin, args.hv_index)['summary'], indent=2))
            return
        data = load(args.hv_log, args.nohv_log, args.serial, args.origin, args.hv_index, args.nohv_index)
    except ValueError as refusal:
        print(f'REFUSED: {refusal}', file=sys.stderr)
        sys.exit(3)
    except OSError as unreadable:
        print(f'REFUSED: cannot read an input: {unreadable}', file=sys.stderr)
        sys.exit(3)
    manifest = write_outputs(data, args.out_dir)
    print(json.dumps(dict(out_dir=args.out_dir, pass_kind=manifest['pass_kind'], tsc_hz=manifest['tsc_hz'],
                          hv_exits_start=manifest['hv_exits_start']), indent=2))


if __name__ == '__main__':
    main()
