"""Parse one hvbench run pair, or a cohort of runs, with the hypervisor's serial logs into checked records and CSV.

Inputs are the files a run produced, named on the command line:
  --hv-log     hvbench output from Windows above the lab hypervisor (arm=hv)
  --nohv-log   hvbench output from Windows on the same virtual hardware without it (arm=nohv)
  --serial     the hypervisor's serial log of the hv run (HV:WIRE receipts, HV:XPROF lines)
Repeating --hv-log with its --serial, and --nohv-log, makes a cohort: several boots per arm,
one run per file. A row's value is then the median of the per-run p50s, its range their
minimum and maximum, and each row is classified by a bootstrap over the runs (classify()).
Runs are pooled only if they name the same clean hvbench revision and the same options.
Every number written is copied or derived from those files; each CSV row names its source
file and that file's SHA-256. Anything the grammar below does not allow stops with a message.
Without --nohv-log and --out-dir the hv log is only validated against its serial log: the
same checks of that one run, a JSON summary on stdout, no file written and no ratio.
A refusal, an unreadable input included, prints "REFUSED: <reason>" on stderr and exits 3
(2 is a command-line usage error).

Two kinds of hv run, never mixed: a profile pass (profile=on in its HVBENCH_RUN line) carries
exit-profile windows and must include the hypervisor's end-of-benchmark dump before the
final count; a timing pass (profile=off or unavailable) carries none and sends only exit
counts, numbered without a gap. Both need a retire immediately after the final count. Another client's
establish/count/retire at logon is not a completed benchmark and is refused.
Which run a result came from: a guest log is appended to, so the hash of the whole file does
not say which of its runs was used. Every run that enters a result carries an identity
(identify(): arm, file hash, number of runs in the file, index among the runs of its arm,
line of its HVBENCH_RUN record, hash of its own bytes, and for an hv run the hash and the
HV:CFG: line of its serial log) in the manifest and in the validation summary. A serial log
must be the capture of one boot from before its run loop was entered: exactly one
HV:STOCK:RUN line, at most one HV:CFG: line and no two tables of one mark; anything else is
refused, and so is one run given through two files. What a serial log cannot show is an
earlier boot whose start was not captured at all.
--provenance FILE (one file per pair, in the order of the logs) names what
the tools cannot see, the image that was booted and the receipt that the guest was restored;
its run statements are checked against the loaded runs (check_provenance()) and a matching
file is embedded in the manifest. --require-provenance refuses a result without one.
The fast-path row: exits that a hypervisor's entry stub retires without reaching its run
loop are in no EXITCODE row and in no exit total. They are fast_count / fast_cycles of a
guest window and the HV:XPROF:FAST line of a serial dump, and every window and dump must
satisfy host + guest + serial + fast cycles == elapsed TSC (or report a TSC anomaly). An
image that leaves CR8 to the processor's virtual TPR retires none and reports zero in both.
Several vCPUs: a window or dump of such a board (profile layout 4) is the sum over its vCPUs and
also names their number, the cycles from a #VMEXIT to the board lock and the summed elapsed TSC;
host + guest + lock + serial + fast cycles must equal that sum, and a guest window's per-vCPU
lines (HVBENCH_XVCPU) must add up to it. Its row 0xf0000000 counts entries given up before
VMRUN: they are no exits and in no total. tsc_elapsed and ref_100ns stay those of one vCPU, the
one that asked.
Record grammar: lab/guest/hvbench.c (HVBENCH*) and firmware/stock_exit_profile.h (HV:XPROF).
"""
import argparse
from decimal import Decimal
from fractions import Fraction
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import sys


ORIGINS = ('observed', 'synthetic')
END_MARK = 0x48564245454E44  # HVBENCH_MARK_END in lab/guest/hvbench.c
TEXT_FIELDS = {'workload', 'unit', 'window', 'status', 'sum', 'tiling', 'arm', 'wire', 'cpu_vendor',
               'hv_vendor', 'result', 'profile', 'reason', 'rev', 'windows', 'timer', 'check_kind', 'ref_check',
               'run_ref_check', 'lfence_serializing', 'tsc_invariant', 'round_result', 'wire_by'}
# HVBENCH_RUN wire_by=: the instruction that carried the wire requests, and the EXITCODE each of them
# then ends in (CPUID 72h, VMMCALL 81h: AMD APM vol. 2, 24593 rev. 3.46, appendix C, PDF pp. 1262-1263).
# A log without the field is from a program that used CPUID.
WIRE_EXITS = {'cpuid': 0x72, 'vmmcall': 0x81}
# check_kind= of a measured workload line (lab/guest/hvbench.c): what its check value is. 'value' is
# informational (a checksum or a sum: any value is legitimate); 'failed_units' and 'clock' must be 0.
CHECK_KINDS = ('value', 'failed_units', 'clock')
SAMPLED_CLOCK_ROWS = ('qpc_read', 'rdtsc_lfence', 'rdtscp')  # one clock sampled in a loop
CLOCK_ROWS = SAMPLED_CLOCK_ROWS + ('tsc_cross_lp_monotonic',)  # check = clock faults, with or without check_kind
# The clock proof (lab/guest/hvbench.c, HVBENCH_RUN clock_proof=1). A log with the marker carries every
# field below; a log without it is read under the earlier rules and its summary says so.
CLOCK_PROOF = 1
CLOCK_FAULTS = ('clock_backward', 'clock_early', 'clock_late', 'clock_stalled')  # of a sampled clock row
# HVBENCH_END; the first four exist only in a log with the marker
CHAIN_FIELDS = ('clock_reads', 'qpc_backward', 'tsc_backward', 'run_tsc_outer', 'run_qpc_ns', 'run_tsc_cycles')
GUEST_WINDOW_FIELDS = ('guest_qpc_span', 'guest_qpc_mark', 'guest_qpc_latch', 'guest_tsc_span', 'guest_tsc_inner',
                       'tsc_per_ref', 'ref_check', 'ref_slack_ns', 'ref_slack_frac')  # a delta window with status=ok
RUN_REF_FIELDS = ('run_guest_qpc_span', 'run_guest_qpc_start', 'run_guest_qpc_end', 'run_ref_100ns', 'run_ref_check',
                  'run_ref_slack_ns', 'run_ref_slack_frac')  # __at_end__ of a profile pass: the whole-run comparison
ORDER_FIELDS = ('lfence_serializing', 'tsc_invariant')  # HVBENCH_RUN: CPUID facts the TSC comparisons rest on
ORDER_VALUES = ('0', '1', 'unknown')
# every field that only a log with the marker may carry (END's tsc_backward shares its name with a window field)
PROOF_ONLY = {'HVBENCH_RUN': ORDER_FIELDS, 'HVBENCH': CLOCK_FAULTS, 'HVBENCH_XPROF': GUEST_WINDOW_FIELDS + RUN_REF_FIELDS,
              'HVBENCH_END': CHAIN_FIELDS[:4]}
REF_CHECKS = ('ok', 'slow', 'fast')
REF_HZ = 10_000_000  # the hypervisor's reference clock counts 100 ns units (ref_100ns)
# row_states(): a clean verdict needs every row measured or unsupported
ROW_STATES = ('measured', 'unsupported', 'failed', 'missing', 'not_measured')
PROFILE_STATES = ('on', 'off', 'unavailable')
WIRE_ACCEPTED = 0x4856523341435054
COUNT_FIRST, RETIRE = 0x8000001000000000, 0x3000000000000001
REJECTED_PROBE = (0x8400002000000000, 0x4856523352454A54, 0xFFFFFFFFFFFFFE00)  # slot 33 MARK, sequence 2
PING = 'hypercall_ping'  # the row whose units are slot-32 requests: each is one more receipt on the serial log
FLOAT_FIELDS = {'qpc_ns', 'run_qpc_ns', 'tsc_hz_est', 'tsc_per_ref', 'ref_slack_ns', 'ref_slack_frac', 'run_ref_slack_ns',
                'run_ref_slack_frac'}
WORKLOAD_FIELDS = ('workload', 'index', 'unit', 'ratio', 'batches', 'batch_units', 'units', 'capped',
                   'qpc_ticks', 'qpc_hz', 'qpc_ns', 'tsc_cycles')
STAT_FIELDS = ('ns_per_unit_p50', 'ns_per_unit_min', 'ns_per_unit_max',
               'tsc_per_unit_p50', 'tsc_per_unit_min', 'tsc_per_unit_max', 'check')
WINDOW_FIELDS = ('workload', 'window', 'status', 'rows', 'total_exits', 'sum_counts', 'sum', 'ovf_count',
                 'ovf_cycles', 'ovf_last', 'host_cycles', 'guest_cycles', 'serial_cycles', 'fast_count',
                 'fast_cycles', 'tsc_elapsed', 'tiling', 'ref_100ns', 'tsc_backward')
LAYOUT, LAYOUT_SMP = 2, 4  # STOCK_XPROF_LAYOUT, STOCK_XPROF_LAYOUT_SMP in firmware/stock_exit_profile_wire.h
ABORTED = 0xF0000000  # STOCK_XPROF_KEY_ABORTED: a row of layout 4 that counts no exits
STOP_MARK = 0x53544F50  # STOCK_XPROF_MARK_STOP: the dump printed when the run loop stops
SMP_WINDOW_FIELDS = ('vcpus', 'lock_cycles', 'elapsed_sum')  # all three on a window of layout 4, none on layout 2
# a window's total and the field of its HVBENCH_XVCPU lines that adds up to it
VCPU_SUMS = (('sum_counts', 'exits'), ('host_cycles', 'host_cycles'), ('guest_cycles', 'guest_cycles'),
             ('lock_cycles', 'lock_cycles'), ('elapsed_sum', 'tsc_elapsed'), ('tsc_backward', 'tsc_backward'))
VCPU_FIELDS = tuple(field for _, field in VCPU_SUMS)
LOCK_ROW = 'lock'  # CSV exitcode column of the row for the time from #VMEXIT to the board lock
FAST_ROW = 'fast-cr8'  # CSV exitcode column of the row for CR8 exits retired in the entry stub
BUILD_FIELDS = ('rev', 'rows', 'windows', 'mem_mb', 'timer')  # added together after the first eight-row logs
# The fixed unit labels in the figures are not derived from the logs. A matching
# name alone is not sufficient to put an input number under one of those labels.
RATIO_UNITS = {
    'op': ('cpuid_leaf0', 'cpuid_leaf1', 'qpc_read', 'rdtsc_lfence', 'rdtscp', 'syscall_nt_query_process',
           'syscall_process_id', 'current_processor_number', 'yield_sleep0', 'yield_switch_thread', 'timer_arm_cancel',
           'ipi_broadcast_flush'),
    'iteration': ('compute_splitmix',), 'page': ('mem_first_touch_4k', 'mem_page_touch'),
    'access': ('mem_dense_chase_64mib', 'mem_dense_chase_256mib', 'mem_random_chase'),
    'MiB': ('file_write_unbuffered', 'file_read_unbuffered', 'mem_bandwidth_read_64mib', 'mem_bandwidth_read_256mib'),
    'wait': ('timer_wake_500us', 'timer_wake_5ms', 'timer_wait_500us'),
    'protect': ('tlb_shootdown_protect', 'tlb_remote_protect'), 'decommit': ('tlb_remote_decommit',),
    'process': ('process_spawn',), 'roundtrip': ('context_switch_same_vp', 'tsc_cross_lp_monotonic', 'ipi_wake_pingpong'),
}
ROW_CONTRACT = {name: (unit, 1) for unit, names in RATIO_UNITS.items() for name in names}
ROW_CONTRACT.update(mem_first_touch_large_page=('page', 0), idle_sleep=('ms', 0),
                    hypercall_ping=('request', 0), wire_xprof_read=('request', 0), vcpu_state_isolation=('ms', 0))
STATE_ROW = 'vcpu_state_isolation'
FIXED_ROWS = ('idle_sleep', STATE_ROW)  # one batch of a fixed length
# rows that only a guest of one processor may report unsupported (reason=one_processor)
PROCESSOR_ROWS = ('tsc_cross_lp_monotonic', 'ipi_wake_pingpong', 'ipi_broadcast_flush', 'tlb_remote_protect',
                  'tlb_remote_decommit', STATE_ROW)
WAKE_ROW = 'ipi_wake_pingpong'
WAKE_FIELDS = ('round_max_ticks', 'round_max_ns', 'round_bound_ns', 'rounds_late', 'round_result')
STATE_FAULTS = ('state_gpr', 'state_sse', 'state_x87', 'state_control', 'state_idle')  # their sum is the row's check
PROTECT_ROW = 'tlb_remote_protect'
PROTECT_FAULTS = ('protect_failed', 'protect_unseen', 'protect_late_writes', 'protect_same_processor')  # so is theirs
PROTECT_FIELDS = ('protect_takes', 'protect_helpers', 'protect_faults') + PROTECT_FAULTS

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
              0x403: 'VMGEXIT', 0x407: 'PML_FULL', ABORTED: 'ENTRY_ABORTED', 2**64 - 1: 'INVALID'}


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
        require(sep and key and value and key not in out, f'line {number}: malformed field {part!r}')
        if key in TEXT_FIELDS:
            out[key] = value
        elif key in FLOAT_FIELDS or '_per_unit_' in key:
            out[key] = float(value)
            require(math.isfinite(out[key]) and out[key] >= 0, f'line {number}: invalid {key}')
        else:
            require(re.fullmatch('0x[0-9a-f]+|[0-9]+', value), f'line {number}: {key} is not a number')
            out[key] = int(value, 0)
            require(out[key] < 1 << 64, f'line {number}: {key} exceeds 64 bits')
    require(out.pop('v', None) == 1, f'line {number}: unsupported record version')
    return parts[0], out


def need(record, names, number):
    missing = [n for n in names if n not in record]
    require(not missing, f'line {number}: missing {", ".join(missing)}')


def check_measurement(row, header, number):
    """Check the emitted batch summary before it can supply a ratio, range or saturation check."""
    name = row['workload']
    need(row, WORKLOAD_FIELDS, number)
    require(row['units'] == row['batches'] * row['batch_units'] and 0 < row['units'] < 1 << 56,
            f'line {number}: units != batches * batch_units')
    require(row['qpc_hz'] == header['qpc_hz'] and row['qpc_hz'] > 0,
            f'line {number}: QPC frequency differs from the run header')
    require(row['batches'] == (1 if name in FIXED_ROWS + ('wire_xprof_read',) else header['batches']),
            f'line {number}: {name} batch count differs from the run')
    elapsed = row['qpc_ticks'] * 1e9 / row['qpc_hz']
    require(elapsed > 0 and row['qpc_ns'] == round(elapsed), f'line {number}: {name} inconsistent QPC elapsed time')
    if name == 'wire_xprof_read':  # one interval, not a table workload and no batch statistics
        require(header['profile'] == 'on', f'line {number}: profile reader outside a profile pass')
        return
    need(row, STAT_FIELDS, number)
    if 'rev' in header:
        need(row, ('errors', 'calib_units'), number)
    lo, mid, hi = (row[f'ns_per_unit_{key}'] for key in ('min', 'p50', 'max'))
    require(0 < lo <= mid <= hi, f'line {number}: {name} needs positive ordered QPC min/p50/max')
    # The guest prints ns to three decimals and uses the upper middle batch for even counts.
    # Bound the possible mean by putting every unreported batch at its two extremes.
    n = row['batches']
    k = n // 2
    lower = (k * lo + (n - k - 1) * mid + hi) / n
    upper = (lo + k * mid + (n - k - 1) * hi) / n
    require((n != 1 or lo == mid == hi) and (n != 2 or mid == hi)
            and lower - 0.000501 <= elapsed / row['units'] <= upper + 0.000501,
            f'line {number}: {name} QPC statistics disagree with elapsed ticks')


def last_started(run):
    """For a refusal: the row a log stops in, when the program names each row before it starts."""
    return '; the last row started is {} (index {})'.format(*run['started'][-1]) if run and run['started'] else ''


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
            require(len(window['shares']) == window.get('vcpus', 0),
                    f'line {number}: window {window["workload"]} announces {window.get("vcpus", 0)} vCPU lines, '
                    f'has {len(window["shares"])}')

    for number, line in enumerate(text.splitlines(), start=1):
        if not line.startswith('HVBENCH'):
            continue
        kind, record = fields(line, number)
        marked = 'clock_proof' in record if kind == 'HVBENCH_RUN' else run is not None and 'clock_proof' in run['run']
        stray = [k for k in PROOF_ONLY.get(kind, ()) if k in record] if not marked else []
        require(not stray, f'line {number}: clock proof field(s) {", ".join(stray)} without clock_proof=1 in the run header')
        if kind == 'HVBENCH_RUN':
            require(run is None, f'line {number}: run starts inside an unfinished run{last_started(run)}')
            need(record, ('arm', 'wire', 'profile', 'qpc_hz', 'target_ms', 'batches', 'cpus', 'hv_exits_start',
                          'uptime_ms', 'cpu_vendor', 'cpuid1_eax', 'hv_vendor'), number)
            require(0 < record['batches'] <= 31 and 0 < record['target_ms'] <= 10000 and record['cpus'] > 0,
                    f'line {number}: invalid run options')
            if any(k in record for k in BUILD_FIELDS):
                need(record, BUILD_FIELDS, number)
                require(record['timer'] in ('high_resolution', 'clock_tick') and 0 < record['rows'] < 256,
                        f'line {number}: invalid timer or row count')
            require(record['profile'] in PROFILE_STATES, f'line {number}: unknown profile state')
            require(record.get('wire_by', 'cpuid') in WIRE_EXITS,
                    f'line {number}: unknown wire_by {record.get("wire_by")!r}')
            require(record.get('clock_proof', CLOCK_PROOF) == CLOCK_PROOF,
                    f'line {number}: unknown clock_proof revision {record.get("clock_proof")}')
            if 'clock_proof' in record:
                need(record, ORDER_FIELDS, number)
                require(all(record[k] in ORDER_VALUES for k in ORDER_FIELDS),
                        f'line {number}: lfence_serializing and tsc_invariant must be 0, 1 or unknown')
            run = dict(run=record, workloads=[], unsupported=[], windows=[], started=[], first_line=number)
            window = None
            continue
        require(run is not None, f'line {number}: {kind} outside a run')
        if kind == 'HVBENCH_ROW':
            close_window(number); window = None
            need(record, ('workload', 'index'), number)
            run['started'].append((record['workload'], record['index']))
        elif kind == 'HVBENCH':
            close_window(number); window = None
            need(record, ('workload', 'index', 'unit'), number)
            # each row's line follows the line that named it, from the program that prints one
            require(not run['started'] or record['workload'] == 'wire_xprof_read' or
                    run['started'][-1] == (record['workload'], record['index']) and
                    len(run['started']) == len(table_rows(run)) + 1,
                    f'line {number}: row {record["workload"]} without its own HVBENCH_ROW line')
            if record.get('status') != 'skipped':
                need(record, ('ratio',), number)
                require(ROW_CONTRACT.get(record['workload']) == (record['unit'], record['ratio']),
                        f'line {number}: unknown workload or wrong unit/ratio for {record["workload"]}')
            if record.get('status') == 'unsupported':
                # the machine cannot run this row (hvbench says why): accounted for, never a number
                need(record, ('ratio', 'reason'), number)
                require(not set(record) & set(WORKLOAD_FIELDS[4:] + STAT_FIELDS +
                                              ('errors', 'calib_units', 'check_kind')),
                        f'line {number}: unsupported workload carries measurements')
                run['unsupported'].append(record)
                continue
            require(record.get('status') in (None, 'skipped'), f'line {number}: unknown workload status')
            if record.get('status') != 'skipped':
                check_measurement(record, run['run'], number)
            if record['workload'] == STATE_ROW and 'status' not in record:
                need(record, ('check_kind', 'state_checks') + STATE_FAULTS, number)
                faults = sum(record[k] for k in STATE_FAULTS)
                require(faults == record['check'], f'line {number}: {STATE_ROW} faults add up to {faults}, check is '
                                                   f'{record["check"]}')
                require(faults or record['state_checks'] >= run['run']['cpus'],
                        f'line {number}: {STATE_ROW} made {record["state_checks"]} comparison(s) on '
                        f'{run["run"]["cpus"]} processors')
            if record['workload'] == WAKE_ROW and 'status' not in record:
                need(record, WAKE_FIELDS, number)
                longest = record['round_max_ticks']
                late = longest * 10**9 > record['round_bound_ns'] * record['qpc_hz']
                require(longest * record['units'] >= record['qpc_ticks'] - 2 * record['units'] * record['batches']
                        and longest <= record['qpc_ticks']
                        and record['round_max_ns'] == round(longest * 1e9 / record['qpc_hz'])
                        and late == (record['rounds_late'] > 0) and record['rounds_late'] <= record['units']
                        and record['round_result'] == ('late' if late else 'ok'),
                        f'line {number}: {WAKE_ROW} longest round, late rounds and result do not agree')
            # the program of trials 320 and 321 printed none of these: its row reached no other processor
            if record['workload'] == PROTECT_ROW and any(k in record for k in PROTECT_FIELDS):
                need(record, PROTECT_FIELDS, number)
                faults = sum(record[k] for k in PROTECT_FAULTS)
                require(faults == record['check'], f'line {number}: {PROTECT_ROW} faults add up to {faults}, check is '
                                                   f'{record["check"]}')
                require(faults or 2 * record['protect_takes'] == record['units'] and
                        record['protect_helpers'] == run['run']['cpus'] - 1 and
                        record['protect_faults'] == record['protect_takes'] * record['protect_helpers'],
                        f'line {number}: {PROTECT_ROW} shows {record["protect_faults"]} fault(s) of '
                        f'{record["protect_helpers"]} helper(s) for {record["protect_takes"]} taking(s) in '
                        f'{record["units"]} units on {run["run"]["cpus"]} processors')
            if 'check_kind' in record:
                require(record['check_kind'] in CHECK_KINDS,
                        f'line {number}: unknown check_kind {record["check_kind"]!r}')
                require(record['workload'] not in CLOCK_ROWS or record['check_kind'] == 'clock',
                        f'line {number}: clock row {record["workload"]} claims check_kind={record["check_kind"]}')
            if 'clock_proof' in run['run'] and 'status' not in record and record['workload'] != 'wire_xprof_read':
                sampled = record['workload'] in SAMPLED_CLOCK_ROWS
                need(record, ('check_kind',) + (CLOCK_FAULTS if sampled else ()), number)
                faults = sum(record[k] for k in CLOCK_FAULTS) if sampled else record['check']
                require(faults == record['check'],
                        f'line {number}: {record["workload"]} clock faults add up to {faults}, check is {record["check"]}')
            run['workloads'].append(record)
        elif kind == 'HVBENCH_XPROF':
            close_window(number)
            need(record, ('workload', 'window', 'status', 'rows'), number)
            require(record['window'] in ('total', 'delta'), f'line {number}: unknown window')
            if record['status'] == 'ok':
                need(record, WINDOW_FIELDS, number)
                if any(k in record for k in SMP_WINDOW_FIELDS):
                    need(record, SMP_WINDOW_FIELDS, number)
                    require(record['vcpus'] > 1, f'line {number}: a window of several vCPUs counts {record["vcpus"]}')
                if 'clock_proof' in run['run'] and run['run']['profile'] == 'on' and record['window'] == 'delta':
                    need(record, GUEST_WINDOW_FIELDS, number)
                    require(record['ref_check'] in REF_CHECKS, f'line {number}: unknown ref_check')
                if 'clock_proof' in run['run'] and run['run']['profile'] == 'on' and record['workload'] == '__at_end__':
                    need(record, RUN_REF_FIELDS, number)
                    require(record['run_ref_check'] in REF_CHECKS, f'line {number}: unknown run_ref_check')
            window = dict(record, exits=[], shares=[])
            run['windows'].append(window)
        elif kind == 'HVBENCH_XEXIT':
            need(record, ('workload', 'window', 'exitcode', 'count', 'cycles'), number)
            require(window is not None and window['workload'] == record['workload'] and
                    window['window'] == record['window'], f'line {number}: exit row without its window')
            require(record['count'] > 0, f'line {number}: zero-count row')
            require(all(e['exitcode'] < record['exitcode'] for e in window['exits']),
                    f'line {number}: exit rows not strictly ascending')
            window['exits'].append(record)
        elif kind == 'HVBENCH_XVCPU':
            need(record, ('workload', 'window', 'vcpu') + VCPU_FIELDS, number)
            require(window is not None and window['workload'] == record['workload'] and
                    window['window'] == record['window'], f'line {number}: vCPU line without its window')
            require(record['vcpu'] == len(window['shares']), f'line {number}: vCPU lines are not 0, 1, ...')
            window['shares'].append(record)
        elif kind == 'HVBENCH_END':
            close_window(number); window = None
            need(record, ('result', 'arm', 'profile', 'workloads', 'wire_requests', 'hv_exits_end', 'tsc_hz_est'), number)
            if 'clock_proof' in run['run']:
                need(record, CHAIN_FIELDS, number)
            require(record['arm'] == run['run']['arm'] and record['profile'] == run['run']['profile'],
                    f'line {number}: END arm or profile differs from RUN')
            require(len(run['started']) in (0, len(table_rows(run))),
                    f'line {number}: run ends inside a row{last_started(run)}')
            run['end'] = record
            run['last_line'] = number
            runs.append(run); run = None
        else:
            require(False, f'line {number}: unknown record {kind}')
    require(run is None, f'line {run and run["first_line"]}: run has no HVBENCH_END (truncated log){last_started(run)}')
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
                          'TSC=([0-9A-F]{16}):REF=([0-9A-F]{16}):BACK=([0-9A-F]{16})'
                          '(?::VCPUS=([0-9A-F]{16}):LOCK=([0-9A-F]{16}):ELAPSED=([0-9A-F]{16}))?')
SERIAL_KIND = re.compile('HV:XPROF:K=([0-9A-F]{16}):N=([0-9A-F]{16}):C=([0-9A-F]{16})')
SERIAL_OVF = re.compile('HV:XPROF:OVF:N=([0-9A-F]{16}):C=([0-9A-F]{16}):LAST=([0-9A-F]{16})')
SERIAL_FAST = re.compile('HV:XPROF:FAST:N=([0-9A-F]{16}):C=([0-9A-F]{16})')
SERIAL_VCPU = re.compile('HV:XPROF:VCPU:ID=([0-9A-F]{16}):EXITS=([0-9A-F]{16}):HOST=([0-9A-F]{16}):'
                         'GUEST=([0-9A-F]{16}):LOCK=([0-9A-F]{16}):TSC=([0-9A-F]{16}):BACK=([0-9A-F]{16})')
SERIAL_END = re.compile('HV:XPROF:END:ROWS=([0-9A-F]{16})')
SERIAL_NOTE = re.compile('HV:XPROF:NOTE:M=([0-9A-F]{16}):V=([0-9A-F]{16})')
SERIAL_WIRE = re.compile('HV:WIRE:RCX=([0-9A-F]{16}):R10=([0-9A-F]{16}):RAX=([0-9A-F]{16}):')
# The end of a run: a stop, or the machine's reset or power-off that the guest asked for (FIRMWARE is the line before it).
STOP_MARKERS = re.compile('HV:(STOCK:(STOP|FAIL|FIRMWARE|RESET|POWEROFF)|SMP:STOP|IP:(STOP|RESET)=|NPF|UNH|LIMIT|IOFAIL|'
                          'REPEXE)')
# A disk command the drive failed. No stop, but the guest may have reported a failed flush as done.
DISK_ERRORS = re.compile('HV:NVME:(ERROR|FLUSHERROR):')
SERIAL_BOOT = re.compile(r'HV:STOCK:RUN(?![\w:])')  # printed once per boot, when the run loop is entered
SERIAL_CONFIG = 'HV:CFG:'                           # an image's configuration, its first serial line
SERIAL_IN_PLACE = 'HV:IP:'                          # every line of the in-place image's own, and none of the board's
SERIAL_SIZE = re.compile('HV:IP:START:.*:BYTES=([0-9A-F]{16})')  # the image's size, on its loader's first line
SERIAL_HIDE = 'HV:IP:HIDE:DEVICES='                 # printed only if the guest does not find some PCI device
SERIAL_JOIN = re.compile('HV:IP:JOIN:CPU=([0-9A-F]{16}):')  # a further processor enters the guest, at each of its starts
CONFIG_LINE = re.compile('HV:CFG(:[A-Z][A-Z0-9_]*=[0-9A-F]{16})+')  # as printed: every value 16 hexadecimal digits


def parse_serial(text):
    """HV:XPROF records of a serial log: complete dumps, NOTE receipts, stop markers and the
    HV:WIRE receipts as (RCX, R10, RAX) in order. A dump that is truncated, whose ROWS differs
    from its K lines, or whose SUM differs from TOTAL is an error: the table would not account
    for every exit. So is a dump without its FAST line, or one whose HOST + GUEST + SERIAL +
    FAST cycles differ from TSC while BACK is zero: it would not account for every tick. A dump
    of several vCPUs (layout 4) has VCPUS, LOCK and ELAPSED on its first line; there the LOCK
    cycles are part of the sum, ELAPSED takes the place of TSC and row F0000000 counts no
    exits. Its stop dump has one VCPU line per vCPU and is printed while other processors may
    still run, so its numbers need not agree and are not compared.
    One file is the capture of one boot from before its run loop was entered, because every
    later check would take the first receipt or table that fits without saying which boot it
    came from. Refused:
    more than one HV:STOCK:RUN line; more than one HV:CFG: line (a boot can print its
    configuration and stop before HV:STOCK:RUN, so that line alone does not count boots); no
    HV:STOCK:RUN line (the capture began after the run loop was entered); and a table whose
    MARK any earlier table of the log has. Both lines are found anywhere in a line, like
    the receipts, so a capture that puts something before each line is still one boot. What
    the log cannot show, and this check cannot refuse: an earlier boot whose start was not
    captured at all. config_lines holds the text of the HV:CFG: line, from HV:CFG: to the
    end of the line: one entry, or none for an older image, or for a capture that began after
    that line. in_place: the hypervisor took the running machine over and Windows keeps its
    devices; otherwise Windows runs on the emulated board. Any line of the in-place image
    shows it, so a capture that lost the loader's first lines is not taken for the board.
    joined: the processors that entered the guest in place, without the first. image_bytes:
    the size that the in-place image gives for itself, None without that line. hidden: it
    keeps PCI devices from the guest."""
    dumps, notes, note_positions, dump, stops, wire, config, boots = [], [], [], None, [], [], [], 0
    disk_errors, in_place, joined, image_bytes, hidden = [], False, set(), None, False
    for number, line in enumerate(text.splitlines(), start=1):
        if STOP_MARKERS.search(line):
            stops.append(line.strip())
        if DISK_ERRORS.search(line):
            disk_errors.append(line.strip())
        if SERIAL_BOOT.search(line):
            boots += 1
        if (at := line.find(SERIAL_CONFIG)) >= 0:
            config.append(line[at:].strip())
        if SERIAL_IN_PLACE in line:
            in_place = True
            hidden = hidden or SERIAL_HIDE in line
            if (m := SERIAL_SIZE.search(line)):
                image_bytes = int(m[1], 16)
            if (m := SERIAL_JOIN.search(line)):
                joined.add(int(m[1], 16))
        if (m := SERIAL_WIRE.search(line)):
            wire.append(tuple(int(g, 16) for g in m.groups()))
        at = line.find('HV:XPROF:')
        if at < 0:
            continue
        line = line[at:].strip()
        if (m := SERIAL_NOTE.fullmatch(line)):
            notes.append((int(m[1], 16), int(m[2], 16)))
            note_positions.append(len(wire))
        elif (m := SERIAL_BEGIN.fullmatch(line)):
            require(dump is None, f'serial line {number}: dump starts inside a dump')
            names = ('layout', 'mark', 'total', 'sum', 'host', 'guest', 'serial', 'tsc', 'ref', 'back', 'vcpus',
                     'lock', 'elapsed')
            dump = dict(((n, int(g, 16)) for n, g in zip(names, m.groups()) if g), kinds=[], shares=0, line=number)
            require(dump['layout'] == (LAYOUT_SMP if 'vcpus' in dump else LAYOUT),
                    f'serial line {number}: unsupported layout')
            require(dump.get('vcpus', 2) > 1, f'serial line {number}: a dump of several vCPUs counts {dump.get("vcpus")}')
            require(all(d['mark'] != dump['mark'] for d in dumps),
                    f'serial line {number}: second table with MARK={dump["mark"]:016X} in one serial log')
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
        elif (m := SERIAL_VCPU.fullmatch(line)):
            require(dump is not None and 'fast' in dump and 'vcpus' in dump and dump['mark'] == STOP_MARK
                    and int(m[1], 16) == dump['shares'], f'serial line {number}: VCPU line outside its place')
            dump['shares'] += 1
        elif (m := SERIAL_END.fullmatch(line)):
            require(dump is not None and 'ovf' in dump, f'serial line {number}: END without BEGIN/OVF')
            require('fast' in dump, f'serial line {number}: dump has no FAST line (fast-path row dropped)')
            require(int(m[1], 16) == len(dump['kinds']), f'serial line {number}: ROWS differs from K lines')
            stop = 'vcpus' in dump and dump['mark'] == STOP_MARK
            require(dump['shares'] == (dump['vcpus'] if stop else 0),
                    f'serial line {number}: {dump["shares"]} VCPU lines in a dump of {dump.get("vcpus", 1)} vCPU(s)')
            require('vcpus' in dump or all(k['exitcode'] != ABORTED for k in dump['kinds']),
                    f'serial line {number}: aborted entries on a board with one vCPU')
            counted = sum(k['count'] for k in dump['kinds'] if k['exitcode'] != ABORTED) + dump['ovf']['count']
            require(stop or counted == dump['sum'] == dump['total'],
                    f'serial line {number}: K counts {counted}, SUM {dump["sum"]}, TOTAL {dump["total"]} differ')
            cycles = sum(k['cycles'] for k in dump['kinds']) + dump['ovf']['cycles']
            require(stop or cycles == dump['host'] or dump['back'],
                    f'serial line {number}: the cycles of the K rows and OVF add up to {cycles}, HOST is {dump["host"]} '
                    f'and BACK is zero')
            require(dump['fast']['count'] or not dump['fast']['cycles'],
                    f'serial line {number}: FAST cycles without a FAST count')
            tiled = (dump['host'] + dump['guest'] + dump['serial'] + dump['fast']['cycles'] + dump.get('lock', 0)
                     == dump.get('elapsed', dump['tsc']))
            require(stop or tiled or dump['back'],
                    f'serial line {number}: HOST + GUEST + SERIAL + FAST cycles differ from TSC and BACK is zero'
                    if 'vcpus' not in dump else
                    f'serial line {number}: HOST + GUEST + LOCK + SERIAL + FAST cycles differ from ELAPSED and BACK is zero')
            dump['wire_count'] = len(wire)  # index of the first receipt after END
            dumps.append(dump); dump = None
        else:
            require(False, f'serial line {number}: malformed HV:XPROF record')
    require(dump is None, f'serial line {dump and dump["line"]}: truncated dump')
    require(len(config) <= 1, f'serial log holds {len(config)} HV:CFG: lines: more than one boot in one file')
    require(boots, 'serial log holds no HV:STOCK:RUN line: the start of the boot is missing')
    require(boots == 1, f'serial log holds {boots} HV:STOCK:RUN lines: more than one boot in one file')
    return dict(dumps=dumps, notes=notes, note_positions=note_positions, stop_markers=stops, disk_errors=disk_errors, wire=wire,
                config_lines=config, boots=boots, in_place=in_place, joined=joined, image_bytes=image_bytes, hidden=hidden)


def check_window(w):
    """Recompute what the guest printed: the rows account for every exit and the intervals tile."""
    require(w['status'] == 'ok', f'window {w["workload"]}: status {w["status"]}')
    several = 'vcpus' in w
    require(several or all(e['exitcode'] != ABORTED for e in w['exits']),
            f'window {w["workload"]}: aborted entries on a board with one vCPU')
    counted = sum(e['count'] for e in w['exits'] if e['exitcode'] != ABORTED) + w['ovf_count']
    require(counted == w['sum_counts'] == w['total_exits'] and w['sum'] == 'ok',
            f'window {w["workload"]}: rows {counted}, sum {w["sum_counts"]}, total {w["total_exits"]} differ')
    cycles = sum(e['cycles'] for e in w['exits']) + w['ovf_cycles']
    require(cycles == w['host_cycles'], f'window {w["workload"]}: row cycles differ from host_cycles')
    require(w['fast_count'] or not w['fast_cycles'], f'window {w["workload"]}: fast_cycles without a fast_count')
    for total, field in VCPU_SUMS if several else ():
        added = sum(share[field] for share in w['shares'])
        require(added == w[total], f'window {w["workload"]}: the vCPU lines add up to {field} {added}, '
                                   f'the window has {total} {w[total]}')
    for share in w['shares']:
        booked = share['host_cycles'] + share['guest_cycles'] + share['lock_cycles']
        require(booked <= share['tsc_elapsed'] or share['tsc_backward'],
                f'window {w["workload"]}: vCPU {share["vcpu"]} books {booked} cycles in {share["tsc_elapsed"]}')
    tiled = (w['host_cycles'] + w['guest_cycles'] + w['serial_cycles'] + w['fast_cycles'] + w.get('lock_cycles', 0)
             == w.get('elapsed_sum', w['tsc_elapsed']))
    require(tiled == (w['tiling'] == 'ok'), f'window {w["workload"]}: tiling flag contradicts its numbers')
    require(tiled or w['tsc_backward'], f'window {w["workload"]}: intervals do not tile and no TSC anomaly')


def wire_sequence(rcx):
    """Sequence number of a packed wire header (stock_wire_pack: two 11-bit halves)."""
    return ((rcx >> 47) & 0x7ff) << 11 | (rcx >> 36) & 0x7ff


def ping_requests(hv):
    """Slot-32 requests the hypercall_ping row sent: its timed units plus its calibration.
    0 when the run has no such row: a log older than the row, or a log without rows= in its header
    made with --only another row (with rows=, such a log is refused: row_states not_measured)."""
    row = next((w for w in hv['workloads'] if w['workload'] == PING), None)
    if row is None:
        return 0
    require('calib_units' in row, f'{PING} row missing calib_units')
    return row['units'] + row['calib_units']


def check_counts(hv, serial):
    """Return the wire indices of the guest's first and final accepted slot-32 replies. Both
    modes send RETIRE immediately after the final count; a later client's retire cannot stand
    in for it. Between the two lie exactly the requests of the hypercall_ping row, each with
    a larger exit count than the one before; a timing pass sends nothing else, so its counts
    carry the sequence numbers 1, 2, ... without a gap. In place an answer is the count of the
    processor that was asked, and the program can move to another one: the counts need not rise,
    and an earlier answer can equal the final one, which is told by the retire behind it."""
    wire = serial['wire']
    start, end = hv['run']['hv_exits_start'], hv['end']['hv_exits_end']
    first = next((i for i, reply in enumerate(wire) if reply == (COUNT_FIRST, WIRE_ACCEPTED, start)), None)
    require(first is not None, 'serial log has no receipt of the hv log\'s first exit count')
    retired = (RETIRE, WIRE_ACCEPTED, 0x32535348)
    last = next((i for i in range(first + 1, len(wire))
                 if wire[i][0] >> 58 == 32 and wire[i][1] == WIRE_ACCEPTED and wire[i][2] == end
                 and (not serial['in_place'] or wire[i + 1:i + 2] == [retired])), None)
    require(last is not None,
            'serial log has no receipt of the hv log\'s final exit count: benchmark not complete on serial')
    profile = hv['run']['profile'] == 'on'
    require(serial['in_place'] or end > start, 'exit count did not advance during benchmark')
    indices = [i for i in range(first, last + 1) if wire[i][0] >> 58 == 32 and wire[i][1] == WIRE_ACCEPTED]
    counts = [wire[i] for i in indices]
    require(all(not (c[0] & ((1 << 36) - 1)) for c in counts), 'exit-count request has nonzero data')
    require(all(wire_sequence(c[0]) for c in counts), 'exit-count request has sequence zero')
    pings = ping_requests(hv)
    require(len(counts) == pings + 2,
            f'serial log has {len(counts) - 2} exit-count receipts between the benchmark\'s first and final count, '
            f'the hv log\'s {PING} row accounts for {pings}')
    require(serial['in_place'] or all(a[2] < b[2] for a, b in zip(counts, counts[1:])),
            'exit-count receipts do not increase')
    if not profile:
        # A compiled-out slot rejects MARK without consuming sequence 2. An accepted
        # BAD_VERSION probe consumes it and is not a profile-off timing pass.
        probe = hv['run']['profile'] == 'unavailable'
        require(not probe or wire[first + 1] == REJECTED_PROBE, 'timing pass: no rejected profile probe')
        require(last - first == pings + 1 + probe and hv['end']['wire_requests'] == 4 + pings + probe and
                all(wire_sequence(c[0]) == seq for seq, c in enumerate(counts, 1)),
                'timing pass: no end receipt (unexpected request or count sequence)')
    require(last + 1 < len(wire) and wire[last + 1] == retired,
            ('profile' if profile else 'timing') + ' pass: no end receipt (final count then retire) on the serial log')
    return first, last, indices[1:-1]


def check_kind(row):
    """What the check value of a measured line is: its check_kind field when the line has one. A line
    printed before that field existed: 'clock' for the three CLOCK_ROWS (their check has always counted
    samples lower than their predecessor), None for every other row, whose errors field alone tells."""
    return row.get('check_kind') or ('clock' if row['workload'] in CLOCK_ROWS else None)


def table_rows(run):
    """The lines of @run that are rows of the workload table (not the profile reader's wire_xprof_read)."""
    return [w for w in run['workloads'] + run['unsupported'] if w['workload'] != 'wire_xprof_read']


def row_states(run, other=None):
    """Classify every row of a parsed run, in index order, as dict(index, workload, state, detail):
      measured      a line with numbers, no error and, for a clock row, no clock fault;
      unsupported   status=unsupported; detail is the reason the program printed;
      failed        status=skipped, errors > 0, or a clock or failed_units row (check_kind()) whose
                    check is not 0;
      missing       absent from this log although the run header counts it (rows=), the run's END
                    line counts more rows than the log holds, or @other (the other arm's run) holds it;
      not_measured  absent because the run did not attempt it: a run made with --only goes through
                    one row (END workloads <= 1 and equal to the rows its log holds). Such a log is
                    refused. A log without rows= in its header (the first eight-row format) names no
                    absent row unless its END line counts more rows than it holds or the other arm's
                    log holds them, so an --only log of that format validates on its own (single-log
                    validation), not in a pair with a full other arm.
    workload is None for an absent row whose name no log gives (only its index is known)."""
    lines = table_rows(run)
    present = {w['index']: w for w in lines}
    names = {w['workload'] for w in lines}
    done = sum(w.get('status') != 'skipped' for w in lines)  # hvbench counts every row but a skipped one
    ended, rows = run['end']['workloads'], run['run'].get('rows')
    states = []
    for w in lines:
        if w.get('status') == 'unsupported':
            state, detail = 'unsupported', w['reason']
        elif w.get('status') == 'skipped':
            state, detail = 'failed', ('status=skipped (setup, a prepare or a batch failed; no numbers)' +
                                       (f', reason={w["reason"]}' if 'reason' in w else ''))
        else:
            faults, kind = [], check_kind(w)
            if kind == 'clock' and w['check']:
                faults.append(f'{w["check"]} clock fault(s) in its timed batches (check=0x{w["check"]:x})' +
                              (' [' + ', '.join(f'{k[6:]} {w[k]}' for k in CLOCK_FAULTS) + ']'
                               if CLOCK_FAULTS[0] in w else ''))
            if kind == 'failed_units' and w['check']:
                faults.append(f'{w["check"]} failed unit(s) in its timed batches (check=0x{w["check"]:x})' +
                              (' [' + ', '.join(f'{k[6:]} {w[k]}' for k in STATE_FAULTS) + ']'
                               if STATE_FAULTS[0] in w else
                               ' [' + ', '.join(f'{k[8:].replace("_", " ")} {w[k]}' for k in PROTECT_FAULTS) + ']'
                               if PROTECT_FAULTS[0] in w else ''))
            if w.get('errors'):
                what = {'clock': 'clock faults', 'failed_units': 'failed units'}.get(kind)
                faults.append(f'errors={w["errors"]}' + (f' ({what}, calibration included)' if what else ''))
            state, detail = ('failed', '; '.join(faults)) if faults else ('measured', '')
        states.append(dict(index=w['index'], workload=w['workload'], state=state, detail=detail))
    absent = {}  # index -> [workload or None, reasons]
    if rows is not None:
        for i in range(rows):
            if i not in present:
                absent[i] = [None, [f'the run header counts {rows} rows']]
    elif ended > done > 0:  # an older log without rows=: a run of the whole table numbers its rows 0, 1, ...
        for i in range(ended + len(lines) - done):
            if i not in present:
                absent[i] = [None, []]
    for w in table_rows(other) if other else ():
        if w['workload'] not in names and w['index'] not in present:
            absent.setdefault(w['index'], [None, []])[0] = w['workload']
            absent[w['index']][1].append('the other arm holds it')
    only = ended == done <= 1  # --only: the program went through the one row it was given
    for index, (name, reasons) in absent.items():
        if only:
            state = 'not_measured'
            detail = f'not attempted: the run went through {done} row(s), as a run made with --only does'
        else:
            state = 'missing'
            if ended > done:
                reasons.append(f'the run ended after {ended} workloads, its log holds {done}')
            detail = '; '.join(reasons)
        states.append(dict(index=index, workload=name, state=state, detail=detail))
    return sorted(states, key=lambda s: s['index'])


def check_states(run, arm, other=None):
    """Refuse the run unless every row is measured or unsupported (row_states). The refusal names the
    first offending row in index order and its state."""
    for s in row_states(run, other):
        if s['state'] not in ROW_STATES[:2]:  # measured, unsupported
            label = f'{s["workload"]} (index {s["index"]})' if s['workload'] else f'index {s["index"]}'
            require(False, f'{arm} run: row {label} {s["state"]}: {s["detail"]}')


def reference_verdict(span, opening, closing, ref, qpc_hz):
    """('ok' | 'slow' | 'fast', slack_ns): the guest's QPC against the hypervisor's reference clock over an
    interval whose ends are wire requests, the rule of lab/guest/hvbench.c reference_bound() in exact
    integers. @ref (100 ns units) runs from the reference sample at the opening request's #VMEXIT to the
    one at the closing request's; both lie inside the guest's brackets of those requests (@opening and
    @closing QPC ticks), and @span runs from the guest read before the opening request to the one after
    the closing request, so for clocks that run at the same rate
      span >= ref - (1 QPC tick + 1 reference unit)                                        (else slow)
      span <= ref + opening + closing + 3 QPC ticks + 1 reference unit                     (else fast).
    slack_ns is the excess the second bound allows, in ns."""
    slack_ns = (opening + closing + 3) * 1e9 / qpc_hz + 100.0
    if span * REF_HZ + REF_HZ + qpc_hz < ref * qpc_hz:
        return 'slow', slack_ns
    if span * REF_HZ > (ref + 1) * qpc_hz + (opening + closing + 3) * REF_HZ:
        return 'fast', slack_ns
    return 'ok', slack_ns


def check_reference(name, printed, span, opening, closing, ref, qpc_hz, slack_ns, slack_frac):
    """Refuse one reference comparison (a profile window, or the whole run between the two LATCH_TOTAL
    requests) whose printed verdict or slack its numbers contradict, or whose guest QPC ran slower or
    faster than the reference by more than reference_verdict() allows. Returns (slack_ns, slack_frac)."""
    verdict, slack = reference_verdict(span, opening, closing, ref, qpc_hz)
    require(printed == verdict, f'{name}: ref_check={printed} contradicts its numbers ({verdict})')
    require(verdict != 'slow',
            f'{name}: guest QPC span of {span} ticks is shorter than the hypervisor reference span of {ref} x 100 ns '
            f'by more than one QPC tick and one reference unit: the guest clock ran slower than the reference')
    require(verdict != 'fast',
            f'{name}: guest QPC span of {span} ticks is longer than the hypervisor reference span of {ref} x 100 ns '
            f'by more than its two request brackets ({opening} + {closing} ticks), three QPC ticks and one '
            f'reference unit')
    require(ref > 0 and abs(slack_ns - slack) <= 0.5 and abs(slack_frac - slack / (ref * 100)) <= 1e-6 * slack_frac,
            f'{name}: ref_slack_ns={slack_ns:.0f} or ref_slack_frac={slack_frac} is not the slack its brackets allow '
            f'({slack:.0f} ns, {slack / (ref * 100) if ref else 0:.6e} of the reference span)')
    return slack, slack / (ref * 100)


def check_row_spans(run, arm):
    """Refuse a measured row whose QPC span is shorter than its TSC span allows (README "Clock checks", 5).
    A batch reads QPC, TSC, the work, TSC, QPC, each TSC read fenced by LFENCE on both sides, so its TSC
    interval lies inside its QPC interval; the run reads TSC, QPC, ..., QPC, TSC, so its QPC interval
    lies inside its outer TSC interval (run_tsc_outer). A difference of two reads is within one tick of
    the true span. With r = QPC ticks per TSC tick, constant over the run:
      run:  r > (P - 1) / (S + 1) = r_low, P the run's QPC ticks, S = run_tsc_outer;
      batch: q_i > r * (t_i - 1) - 1, so over the row's n timed batches qpc_ticks > r * (tsc_cycles - n) - n.
    The row is refused when qpc_ticks <= r_low * (tsc_cycles - n) - n (exact integer arithmetic). P is
    recovered from run_qpc_ns (printed rounded to 1 ns) as the smallest tick count it allows. Returns
    (rows compared, the row with the least margin and that margin in QPC ticks)."""
    end, hz = run['end'], run['run']['qpc_hz']
    outer = end['run_tsc_outer']
    require(outer >= end['run_tsc_cycles'],
            f'{arm} run: run_tsc_outer={outer} is below run_tsc_cycles={end["run_tsc_cycles"]}: the outer TSC '
            f'reads do not contain the inner ones')
    run_qpc = -(-(round(end['run_qpc_ns']) - 1) * hz // 10**9)  # ceil: the fewest ticks run_qpc_ns can stand for
    compared, tightest = 0, None
    for w in table_rows(run):
        if 'status' in w:
            continue
        n, q, t = w['batches'], w['qpc_ticks'], w['tsc_cycles']
        least = Fraction((run_qpc - 1) * (t - n), outer + 1) - n  # qpc_ticks must exceed this
        require(q > least,
                f'{arm} run: row {w["workload"]} (index {w["index"]}): its QPC span is shorter than its TSC span '
                f'allows (qpc_ticks={q} over {n} timed batch(es) must exceed {float(least):.1f} = r_low x '
                f'(tsc_cycles {t} - {n}) - {n}, r_low = (run QPC ticks {run_qpc} - 1) / (run_tsc_outer {outer} + 1))')
        compared += 1
        if tightest is None or q - least < tightest[1]:
            tightest = (w['workload'], q - least)
    return compared, tightest


def check_clock_proof(run, arm):
    """The clock proof of a run whose HVBENCH_RUN carries clock_proof=1; None for an earlier log, which
    has none. Refused: a harness read of QPC or TSC below the previous harness read of the same clock
    (qpc_backward, tsc_backward); a run over which a clock did not advance; fewer harness reads than
    the run's batches (four each), windows (eight each, and four around each LATCH_TOTAL) and the run
    itself imply. In a profile pass, per delta window and for the whole run between the LATCH_TOTAL
    requests of __at_start__ and __at_end__: check_reference(); and, across the windows, a guest TSC
    rate that is not constant: each window bounds the guest TSC ticks per reference unit to
      [(guest_tsc_inner - 1) / (ref + 1), (guest_tsc_span + 1) / (ref - 1)]
    (the inner bracket lies within the reference span, the outer one contains it), and the run is
    refused when no one rate lies in every window's interval. Then every measured row's QPC span
    against its TSC span (check_row_spans). lfence_serializing and tsc_invariant are carried into the
    summary and not judged. Returns the summary facts."""
    header, end = run['run'], run['end']
    if 'clock_proof' not in header:
        return None
    require(not end['qpc_backward'] and not end['tsc_backward'],
            f'{arm} run: harness clock chain: {end["qpc_backward"]} QPC and {end["tsc_backward"]} TSC read(s) below '
            f'the previous harness read of the same clock among {end["clock_reads"]} harness clock reads')
    require(end['run_qpc_ns'] > 0 and end['run_tsc_cycles'] > 0,
            f'{arm} run: a clock did not advance across the run (run_qpc_ns={end["run_qpc_ns"]:.0f}, '
            f'run_tsc_cycles={end["run_tsc_cycles"]})')
    profile = header['profile'] == 'on'  # only a profile pass has windows to compare (check_hv refuses others)
    deltas = [w for w in run['windows'] if profile and w['window'] == 'delta' and w['status'] == 'ok']
    implied = 6 + 4 * sum(w['batches'] for w in table_rows(run) if 'batches' in w)  # the run: three at each end
    if profile:
        implied += 4 + 8 * len(deltas) + 8  # the profile reader's interval; two brackets per window; two LATCH_TOTAL
    require(end['clock_reads'] >= implied,
            f'{arm} run: clock_reads={end["clock_reads"]} is below the {implied} harness reads its batches and '
            f'windows imply')
    qpc_hz, widest = header['qpc_hz'], None
    low = high = None
    for w in deltas:
        name, ref = w['workload'], w['ref_100ns']
        slack = check_reference(f'window {name}', w['ref_check'], w['guest_qpc_span'], w['guest_qpc_mark'],
                                w['guest_qpc_latch'], ref, qpc_hz, w['ref_slack_ns'], w['ref_slack_frac'])
        if widest is None or slack[1] > widest[1]:
            widest = (name,) + slack
        require(ref >= 2, f'window {name}: reference span of {ref} x 100 ns is too short to bound a TSC rate')
        require(abs(w['tsc_per_ref'] - w['guest_tsc_span'] / ref) <= 1e-6,  # printed with six decimals
                f'window {name}: tsc_per_ref={w["tsc_per_ref"]} is not guest_tsc_span / ref_100ns')
        lo, hi = Fraction(max(w['guest_tsc_inner'] - 1, 0), ref + 1), Fraction(w['guest_tsc_span'] + 1, ref - 1)
        if low is None or lo > low[0]:
            low = (lo, name)
        if high is None or hi < high[0]:
            high = (hi, name)
    require(low is None or low[0] <= high[0],
            f'{arm} run: guest TSC ticks per reference unit are not constant across the profile windows: window '
            f'{low and low[1]} needs at least {float(low[0]) if low else 0:.6f}, window {high and high[1]} at most '
            f'{float(high[0]) if high else 0:.6f}')
    whole = None
    totals = {w['workload']: w for w in run['windows'] if w['window'] == 'total' and w['status'] == 'ok'}
    if profile and '__at_start__' in totals and '__at_end__' in totals:
        start, end_window = totals['__at_start__'], totals['__at_end__']
        require(end_window['run_ref_100ns'] == end_window['ref_100ns'] - start['ref_100ns'],
                f'{arm} run: run_ref_100ns={end_window["run_ref_100ns"]} is not the reference span between the '
                f'two total windows ({end_window["ref_100ns"]} - {start["ref_100ns"]})')
        slack = check_reference('whole run', end_window['run_ref_check'], end_window['run_guest_qpc_span'],
                                end_window['run_guest_qpc_start'], end_window['run_guest_qpc_end'],
                                end_window['run_ref_100ns'], qpc_hz, end_window['run_ref_slack_ns'],
                                end_window['run_ref_slack_frac'])
        whole = dict(ref_100ns=end_window['run_ref_100ns'], slack_ns=round(slack[0]), slack_frac=slack[1])
    spans, tightest = check_row_spans(run, arm)  # after the windows: a window names a slow QPC more precisely
    return dict(recorded=True, harness_clock_reads=end['clock_reads'], windows_compared=len(deltas),
                tsc_per_ref=[float(low[0]), float(high[0])] if low else None,
                widest_window_slack=dict(window=widest[0], slack_ns=round(widest[1]), slack_frac=widest[2])
                if widest else None,
                whole_run=whole, rows_qpc_against_tsc=dict(
                    rows=spans, tightest=tightest and tightest[0],
                    margin_qpc_ticks=tightest and round(float(tightest[1]), 1)),
                **{k: header[k] for k in ORDER_FIELDS})


def check_run(run, arm):
    """One arm's log is what it claims, every row of it is measured or unsupported (check_states:
    the first row that failed, is missing or was not measured is named), its clock proof holds where
    it carries one (check_clock_proof), and it passed."""
    wire = 'accepted' if arm == 'hv' else 'nohv'
    require(run['run']['arm'] == arm and run['run']['wire'] == wire,
            'hv log is not an accepted hv arm' if arm == 'hv' else 'nohv log is not a nohv arm')
    names = [w['workload'] for w in run['workloads'] + run['unsupported']]
    require(len(set(names)) == len(names), 'duplicate workload')
    header = run['run']
    rows = table_rows(run)
    indices = [w['index'] for w in rows]
    require(len(set(indices)) == len(rows) and all(i < header.get('rows', 256) for i in indices),
            f'{arm} run has duplicate or out-of-range row indices')
    for w in rows:
        if w['workload'] == PING:
            require((arm == 'hv') == ('status' not in w), 'hypercall_ping requires the hypervisor')
        if w.get('status') == 'unsupported':
            require(w['workload'] in ('rdtscp', 'mem_first_touch_large_page', PING) + PROCESSOR_ROWS,
                    f'{arm} cannot report {w["workload"]} unsupported')
            if w['workload'] in PROCESSOR_ROWS:  # the gate: only a guest of one processor may skip them
                require(w['reason'] == 'one_processor' and header['cpus'] == 1,
                        f'{arm} run: {w["workload"]} unsupported (reason={w["reason"]}) on a run with '
                        f'{header["cpus"]} processors')
    check_states(run, arm)
    # row accounting: every row the run says it went through is a line, measured or unsupported
    # (a log that lost a line has its row named missing above; this is the case no row can be named for)
    require(run['end']['workloads'] == len(rows),
            f'{arm} run ended after {run["end"]["workloads"]} workloads, its log holds {len(rows)}')
    if arm == 'nohv':
        require(header['profile'] == 'off' and not run['windows'] and not header['hv_exits_start']
                and not run['end']['hv_exits_end'] and run['end']['wire_requests'] == 1,
                'nohv run carries hypervisor evidence')
    check_clock_proof(run, arm)
    require(run['end']['result'] == 'PASS', f'{arm} run did not PASS')


def row_key(w):
    """Calibration can change the timed unit count except for the rows of a fixed length."""
    return w['index'], w['workload'], w['unit'], w['ratio'], w.get('units') if w['workload'] in FIXED_ROWS else None


def check_pair(hv, nohv, serial):
    """Cross-checks that make the three files one experiment. Returns the facts used downstream."""
    facts = check_hv(hv, serial)
    check_run(nohv, 'nohv')
    check_same_rows(hv, nohv, several_vcpus(serial))
    return facts


def several_vcpus(serial):
    """The image runs every processor of the machine. In place it always does; its SMP= is about the board."""
    return serial['in_place'] or (image_config(serial) or {}).get('SMP') == 2


def check_same_rows(hv, nohv, several=False):
    """The two arms went through the same ratio rows. A row one arm could not run (status
    unsupported) is accounted for and simply has no ratio; a row missing from one log is not. @several: the
    image was built for several vCPUs, so a guest that shows one processor is no board of one vCPU."""
    def table(run):
        return {row_key(w)[:4] for w in run['workloads'] + run['unsupported'] if w['workload'] != 'wire_xprof_read'}

    check_states(hv, 'hv', nohv)
    check_states(nohv, 'nohv', hv)
    timed = lambda run: {w['workload'] for w in run['workloads'] if w['ratio']}
    # a row of a fixed length that one arm could not run has no length to compare
    lengths = [{w['workload']: w['units'] for w in run['workloads'] if w['workload'] in FIXED_ROWS} for run in (hv, nohv)]
    require(table(hv) == table(nohv) and timed(hv) & timed(nohv) and
            all(lengths[0][name] == lengths[1][name] for name in lengths[0].keys() & lengths[1].keys()),
            'arms do not hold the same ratio workloads or table')
    for fact in BOTH_ARMS:
        require(hv['run'].get(fact) == nohv['run'].get(fact),
                f'arms differ in {fact}: hv {hv["run"].get(fact)!r}, nohv {nohv["run"].get(fact)!r}')
    require(('clock_proof' in hv['run']) == ('clock_proof' in nohv['run']),
            'one arm has a clock proof, the other has none: they are not runs of one program')
    # What a row costs that makes one processor wait for the others depends on their number. A board of
    # one vCPU is compared with a larger control as before; arm_mismatch() reports it.
    require(hv['run']['cpus'] == nohv['run']['cpus'] or hv['run']['cpus'] == 1 and not several,
            f'the hv run has {hv["run"]["cpus"]} processors, its control {nohv["run"]["cpus"]}: '
            + ('an image built for several vCPUs' if hv['run']['cpus'] == 1 else 'a guest with several vCPUs')
            + ' needs a control with as many')


def arm_mismatch(hv, nohv):
    """The processors and the memory of the two arms where they differ, as {fact: [hv, nohv]}. The
    hypervisor and the firmware keep a few MiB of the guest's memory: up to 1/64 is no difference."""
    shape = {fact: [hv['run'].get(fact), nohv['run'].get(fact)] for fact in ('cpus', 'mem_mb')}
    close = lambda a, b: a is not None and b is not None and abs(a - b) * 64 <= max(a, b)
    return {fact: arms for fact, arms in shape.items()
            if not (close(*arms) if fact == 'mem_mb' else arms[0] == arms[1])}


def image_config(serial):
    """The fields of a serial log's HV:CFG: line as {name: number}, or None for a log without one."""
    lines = serial['config_lines']
    return {k: int(v, 16) for k, v in re.findall(r':([A-Z][A-Z0-9_]*)=([0-9A-F]{16})', lines[0])} if lines else None


PROFILE_BIT = 1 << 7  # HvCfgProfile in firmware/hv_config.h, a bit of the HV:CFG: line's MASK


def check_images(first, other, passes):
    """The images of two boots that are compared or pooled had the same configuration. Those of a profile
    and a timing pass (@passes) may differ in the exit profile, bit 7 of MASK, and in nothing else. Two builds
    can have the same configuration: only those in place of different size are told apart here."""
    require(first['in_place'] == other['in_place'], 'one image runs in place, the other on the emulated board')
    sizes = [serial['image_bytes'] for serial in (first, other)]
    require(sizes[0] == sizes[1], 'images differ in BYTES of the HV:IP:START: line: '
                                  + ' and '.join('absent' if v is None else f'{v:#x}' for v in sizes))
    a, b = image_config(first), image_config(other)
    require((a is None) == (b is None), 'one serial log has an HV:CFG: line, the other has none')
    for field in sorted(a.keys() | b.keys()) if a else ():
        x, y = a.get(field), b.get(field)
        if passes and field == 'MASK' and None not in (x, y):
            x, y = x & ~PROFILE_BIT, y & ~PROFILE_BIT
        require(x == y, f'images differ in {field} of the HV:CFG: line: '
                        + ' and '.join('absent' if v is None else f'{v:#x}' for v in (a.get(field), b.get(field))))


# Without a forced exit a guest that only computes gets no clock interrupt until it exits by itself, and
# Windows' performance counter went backward after such batches of 2.6 s (journal trial 306).
MAX_BATCH_MS = 1000
MAX_TARGET_MS = MAX_BATCH_MS // 2  # calibration doubles the work: a batch can last twice the target
FORCED_EXIT = 1 << 8  # HvCfgForcedExit in firmware/hv_config.h, a bit of the HV:CFG: line's MASK
EXITING_ROWS = FIXED_ROWS  # one long batch by design, in which the processors do exit


def check_batch_length(hv, serial):
    """Refuse a run of the hypervisor arm with batches longer than MAX_BATCH_MS, unless its image has
    the forced exit. A log without an HV:CFG: line does not show that. A batch is as long
    as the longer of its two clocks says: the counter this rule is about can have lost time."""
    if (image_config(serial) or {}).get('MASK', 0) & FORCED_EXIT:
        return
    target, rate = hv['run']['target_ms'], hv['end']['tsc_hz_est']
    require(target <= MAX_TARGET_MS,
            f'hv run: --target-ms {target} is above {MAX_TARGET_MS} on an image without the forced exit: a batch can '
            f'then last longer than {MAX_BATCH_MS} ms without a clock interrupt')
    for w in table_rows(hv):
        if 'status' in w or w['workload'] in EXITING_ROWS:
            continue
        longest = max(w['ns_per_unit_max'] / 1e6, w['tsc_per_unit_max'] * 1e3 / rate) * w['batch_units']
        require(longest <= MAX_BATCH_MS,
                f'hv run: row {w["workload"]} (index {w["index"]}): a batch lasted {longest:.0f} ms, above '
                f'{MAX_BATCH_MS} ms on an image without the forced exit')


def check_hv(hv, serial):
    """Cross-checks that make one hv guest log and one serial log the same completed run:
    the guest's exit counts are receipts on the serial log, the run ended there with its
    final count and retire, and for a profile pass every window accounts for its exits and
    ticks and the end-of-benchmark dump is this run's. Returns the facts used downstream."""
    check_run(hv, 'hv')
    require(not serial['stop_markers'], f'serial log has stop markers: {serial["stop_markers"][:3]}')
    require(not serial['disk_errors'], f'serial log has disk commands that the drive failed: {serial["disk_errors"][:3]}')
    check_batch_length(hv, serial)
    built, entered = (image_config(serial) or {}).get('SMP'), len(serial['joined']) + 1
    if serial['in_place']:
        require(hv['run']['cpus'] == entered,
                f'the run header counts {hv["run"]["cpus"]} processors, {entered} entered the guest in place')
    else:
        require(built is None or built == 2 or hv['run']['cpus'] == 1,
                f'the run header counts {hv["run"]["cpus"]} processors, the image was built for one vCPU (SMP={built})')
    timed = {w['workload']: w for w in hv['workloads']}
    first_count, last_count, ping_indices = check_counts(hv, serial)
    if hv['run']['profile'] != 'on':
        require(not hv['windows'] and not serial['notes'] and not serial['dumps'],
                'timing pass carries exit-profile windows')
        return dict(profile=hv['run']['profile'], windows={}, final_dump=None, tsc_hz=None)
    windows = {}
    for w in hv['windows']:
        check_window(w)
        require((w['workload'], w['window']) not in windows, f'window {w["workload"]} repeated')
        windows[(w['workload'], w['window'])] = w
    require(('__at_start__', 'total') in windows and ('__at_end__', 'total') in windows,
            'hv run lacks its start/end total windows')
    expected = {(name, 'delta') for name in timed if name != 'wire_xprof_read'}
    require(windows.keys() == expected | {('__at_start__', 'total'), ('__at_end__', 'total')},
            'profile windows differ from measured rows')
    previous = first_count + 1
    note = 0
    for name, w in timed.items():
        if name == 'wire_xprof_read':
            continue
        # the hypervisor's serial receipt of this guest line: M = index:8 | units:56, V = QPC ticks
        receipt = ((w['index'] << 56) | w['units'], w['qpc_ticks'])
        require(note < len(serial['notes']) and serial['notes'][note] == receipt,
                f'serial log has no NOTE receipt for hv workload {name} in order')
        position = serial['note_positions'][note]
        require(first_count < position <= last_count, 'NOTE outside benchmark counts')
        if name == PING:
            require(all(previous <= i < position for i in ping_indices),
                    'hypercall_ping receipt outside its workload')
        previous = position
        note += 1
    require(note == len(serial['notes']), 'unexpected extra NOTE receipt')
    if PING in timed:  # each request is an exit of its carrier inside that row's window
        carrier = hv['run'].get('wire_by', 'cpuid')
        exits = next((e['count'] for e in windows[(PING, 'delta')]['exits'] if e['exitcode'] == WIRE_EXITS[carrier]), 0)
        require(exits >= timed[PING]['units'], f'{PING} window holds fewer {carrier.upper()} exits than requests')
    finals = [d for d in serial['dumps'] if d['mark'] == END_MARK]
    require(len(finals) == 1, f'serial log has {len(finals)} end-of-benchmark dumps, expected 1')
    final, at_end = finals[0], windows[('__at_end__', 'total')]
    require(first_count < final['wire_count'] == last_count and final['total'] < hv['end']['hv_exits_end'],
            'serial end dump is not between the benchmark exit counts')
    serial_counts = {k['exitcode']: k['count'] for k in final['kinds']}
    require(final['total'] >= at_end['total_exits'] and final['fast']['count'] >= at_end['fast_count'] and
            all(serial_counts.get(e['exitcode'], 0) >= e['count'] for e in at_end['exits']),
            'serial end dump is older than the guest end window: files are from different runs')
    require(final['ref'] > 0 and final['tsc'] > 0, 'serial end dump has no clock span')
    for name, count in [(f'window {name}', w.get('vcpus', 1)) for (name, _), w in windows.items()] + [
            ('the serial end dump', final.get('vcpus', 1))]:
        require(count == hv['run']['cpus'],
                f'{name} is of {count} vCPU(s), the run header counts {hv["run"]["cpus"]} processor(s)')
    return dict(profile='on', windows=windows, final_dump=final,
                tsc_hz=final['tsc'] * 10_000_000 / final['ref'])  # REF counts 100 ns ticks


def wake_rounds(run):
    """The late wake-ups of one run, for its summary: WAKE_FIELDS and units, or None without that row."""
    row = next((w for w in run['workloads'] if w['workload'] == WAKE_ROW), None)
    return {k: row[k] for k in WAKE_FIELDS + ('units',)} if row else None


def wake_totals(rounds):
    """The wake_rounds() of an arm's runs as one: rounds and late ones added up, the longest of all. None
    when no run has the fields."""
    rounds = [r for r in rounds if r]
    return dict(units=sum(r['units'] for r in rounds), rounds_late=sum(r['rounds_late'] for r in rounds),
                round_bound_ns=rounds[0]['round_bound_ns'],
                round_max_ns=max(r['round_max_ns'] for r in rounds)) if rounds else None


def print_wake_rounds(pass_kind, arms):
    """One line per arm on stderr, because stdout is one JSON object; none when no arm has the fields.
    @arms: arm -> its runs' wake_rounds()."""
    totals = {arm: wake_totals(rounds) for arm, rounds in arms.items()}
    for arm, total in totals.items() if any(totals.values()) else ():
        print(f'LATE ROUNDS {pass_kind} {arm}: ' + (
            f'{total["rounds_late"]} of {total["units"]} rounds of {WAKE_ROW} above {total["round_bound_ns"]} ns, '
            f'longest {total["round_max_ns"]} ns' if total else 'not recorded'), file=sys.stderr)


def smp_dump(final):
    """What a summary adds for a dump of several vCPUs."""
    return dict(vcpus=final['vcpus'], lock_cycles=final['lock'], elapsed_sum=final['elapsed'],
                aborted_entries=sum(k['count'] for k in final['kinds'] if k['exitcode'] == ABORTED)
                ) if 'vcpus' in final else {}


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def decoded(raw):
    """The text the parsers read from an input's bytes: UTF-8 with U+FFFD for an invalid
    byte, CR LF and a lone CR as LF."""
    return raw.decode('utf-8', errors='replace').replace('\r\n', '\n').replace('\r', '\n')


def read_source(role, path, origin):
    """(bytes, text) of one input, read once: every hash is of the bytes that were parsed.
    A simulator or fixture banner vetoes 'observed' even if a wrapper prepended lines.
    Absence of a banner does not prove provenance."""
    require(origin in ORIGINS, 'unknown data origin')
    raw = Path(path).read_bytes()
    text = decoded(raw)
    if origin == 'observed':
        require('# SYNTHETIC:' not in text, f'{role} log marked synthetic cannot be reported as observed')
    return raw, text


def run_bytes(raw, run):
    """The bytes of @run in its guest log @raw: every line from its HVBENCH_RUN line through
    its HVBENCH_END line, each with its line terminator as stored, the END line's included
    when the file has one. Lines of a wrapper between the two are part of it. The lines are
    cut exactly where parse_log() cut the text of the same bytes, so first_line and last_line
    index them; a byte that is not UTF-8 is hashed as it is, not as its replacement."""
    lines = raw.decode('utf-8', errors='surrogateescape').splitlines(keepends=True)
    return ''.join(lines[run['first_line'] - 1:run['last_line']]).encode('utf-8', errors='surrogateescape')


def identify(raw, runs, run):
    """What names @run, one of @runs = parse_log() of the guest log bytes @raw:
      arm              'hv' or 'nohv'
      guest_log_sha256 SHA-256 of the whole file
      runs_in_log      complete runs of any arm in that file
      run_index        0-based position of the run among the runs of its arm (what --hv-index
                       and --nohv-index count)
      first_line       1-based line of its HVBENCH_RUN record
      run_sha256       SHA-256 of run_bytes(): the run alone, whatever was appended later
      rev              hvbench revision, only when the run prints one
    The file hash names a file that grows with every run; index, line and run hash name the
    run. No path and no host name is part of it."""
    arm = run['run']['arm']
    same_arm = [r for r in runs if r['run']['arm'] == arm]
    identity = dict(arm=arm, guest_log_sha256=hashlib.sha256(raw).hexdigest(), runs_in_log=len(runs),
                    run_index=next(i for i, r in enumerate(same_arm) if r is run), first_line=run['first_line'],
                    run_sha256=hashlib.sha256(run_bytes(raw, run)).hexdigest())
    if 'rev' in run['run']:
        identity['rev'] = run['run']['rev']
    return identity


def run_identity(guest_log, arm, index=None):
    """For the bench driver: the identity (identify()) of the run of @arm ('hv' or 'nohv') that
    the tools select from the file @guest_log, as they select it: the only run of that arm, or
    the @index-th (0-based) of several. Its guest_log_sha256, run_index, first_line and
    run_sha256 are the fields of the same names of a RUN in a provenance file. Raises
    ValueError with the tools' own refusal for a log they would not parse, for no run or
    several runs of the arm without an index, and for an index out of range; OSError for an
    unreadable file. The origin is not examined: a marked fixture has an identity too."""
    raw = Path(guest_log).read_bytes()
    runs = parse_log(decoded(raw))
    return identify(raw, runs, select_run(runs, arm, index))


def serial_identity(serial_log):
    """For the bench driver: serial_sha256 (the whole file) and config_lines (the text of the
    HV:CFG: line as parse_serial() cuts it: one entry or none) of the serial log of one boot.
    A provenance RUN quotes the hash as serial_sha256 and the line, or null when the log holds
    none, as config. Raises ValueError for a serial log the tools refuse to parse."""
    raw = Path(serial_log).read_bytes()
    return dict(serial_sha256=hashlib.sha256(raw).hexdigest(), config_lines=parse_serial(decoded(raw))['config_lines'])


ARM_FACTS = ('profile', 'qpc_hz', 'target_ms', 'batches', 'cpus', 'cpu_vendor', 'cpuid1_eax', 'hv_vendor', 'rev',
             'rows', 'windows', 'mem_mb', 'timer', 'clock_proof',
             'wire_by')  # HVBENCH_RUN fields that must agree within one arm
BOTH_ARMS = ('target_ms', 'batches', 'rev', 'rows', 'windows', 'timer', 'wire_by')  # ... and between the arms
CLEAN_REV = re.compile('[0-9a-f]{12,40}')            # git rev-parse --short=12 may extend a colliding prefix


def check_arm(arm, runs, cohort):
    """Runs pooled as one arm are the same experiment repeated: same hvbench build and
    options, same guest shape, same rows measured and the same rows unsupported."""
    first = runs[0]
    for run in runs[1:]:
        for fact in ARM_FACTS:
            require(run['run'].get(fact) == first['run'].get(fact),
                    f'{arm} runs differ in {fact}: {first["run"].get(fact)!r} and {run["run"].get(fact)!r}')
        for kind in ('workloads', 'unsupported'):
            require([(row_key(w), w.get('reason')) for w in run[kind]] ==
                    [(row_key(w), w.get('reason')) for w in first[kind]],
                    f'{arm} runs do not hold the same {"measured" if kind == "workloads" else "unsupported"} rows')
    if cohort:
        for run in runs:
            require(CLEAN_REV.fullmatch(str(run['run'].get('rev', ''))),
                    f'{arm} run of a cohort does not name a clean hvbench revision (rev={run["run"].get("rev")!r})')
            require(run['run']['mem_mb'] > 0 and run['run']['windows'] != 'unknown',
                    f'{arm} cohort lacks memory or Windows version')


def check_passes(profile, timing):
    """Separate passes must use the very same controls and the same guest configuration and row plan."""
    require(profile['profile'] == 'on' and timing['profile'] != 'on' and profile['origin'] == timing['origin'],
            'the timing pass must be a profile=off/unavailable run of the same origin as the profile pass')
    require(timing['cohort'] == profile['cohort'], 'the timing pass and the profile pass must both be run pairs or both be cohorts')
    def controls(data):
        return [(r['sources']['nohv']['sha256'], r['nohv']['first_line']) for r in data['nohv_runs']]
    require(controls(profile) == controls(timing), 'profile and timing use different controls')
    check_images(profile['serial'], timing['serial'], passes=True)
    for fact in ARM_FACTS:
        if fact != 'profile':
            require(profile['hv']['run'].get(fact) == timing['hv']['run'].get(fact),
                    f'profile and timing differ in {fact}')
    for kind in ('workloads', 'unsupported'):
        def rows(data):
            return [(row_key(w), w.get('reason')) for w in data['hv'][kind] if w['workload'] != 'wire_xprof_read']
        require(rows(profile) == rows(timing), f'profile and timing differ in {kind}')


def load_cohort(hv_pairs, nohv_logs, origin, hv_index=None, nohv_index=None):
    """Read and cross-check the runs of one comparison: @hv_pairs is a list of (hv guest log,
    serial log of the same boot), @nohv_logs a list of no-hv guest logs. One of each is a run
    pair; more is a cohort and needs at least two per arm. Every hv log is checked against
    its own serial log (check_hv). Refused: the same file given twice; the same run given
    twice through two files whose run bytes are identical (run_sha256), whatever else the
    files hold; inputs that mix synthetic and observed records; runs of different hvbench
    revisions or options; a run with a row that is not measured or unsupported (check_run,
    check_same_rows); and, in a cohort, a run that names no clean revision.
    The result carries the per-run records (hv_runs, nohv_runs), each with the identity of its
    run (identify(), an hv run's with serial_sha256 and config_lines of its serial log), and,
    under the single-run keys (hv, nohv, serial, sources, windows, final_dump, tsc_hz), those of
    each arm's first run. provenance is None until record_provenance() has checked a file."""
    hv_pairs, nohv_logs = [tuple(p) for p in hv_pairs], list(nohv_logs)
    require(hv_pairs and nohv_logs, 'a comparison needs at least one run in each arm')
    cohort = len(hv_pairs) > 1 or len(nohv_logs) > 1
    if cohort:
        require(len(hv_pairs) > 1 and len(nohv_logs) > 1,
                'a cohort needs at least two runs in each arm (one run in each arm is a run pair)')
        require(hv_index is None and nohv_index is None, 'a cohort takes one run per log file: no run index')
    inputs = ([('hv', hv_log) for hv_log, _ in hv_pairs] + [('nohv', path) for path in nohv_logs] +
              [('serial', serial_log) for _, serial_log in hv_pairs])
    read = {(role, str(path)): read_source(role, path, origin) for role, path in inputs}
    marked = ['# SYNTHETIC:' in text for _, text in read.values()]
    require(all(marked) or not any(marked), 'inputs mix synthetic and observed records')
    source = {key: dict(path=key[1], sha256=hashlib.sha256(raw).hexdigest()) for key, (raw, _) in read.items()}
    for role in ('hv', 'serial', 'nohv'):  # by path and by content
        given = [str(path) for r, path in inputs if r == role]
        digests = {source[(role, path)]['sha256'] for path in given}
        require(len(digests) == len(given), f'the same {role} log is given twice')
    hv_runs, nohv_runs, selected = [], [], set()

    def select(arm, path, index):
        """The run of @arm in that log and its identity. Two files that differ only outside
        the run (a wrapper's lines, another run appended) still hold the same run."""
        raw, text = read[(arm, str(path))]
        runs = parse_log(text)
        run = select_run(runs, arm, index)
        identity = identify(raw, runs, run)
        require(identity['run_sha256'] not in selected,
                f'the same {arm} run is given twice: two logs hold identical run bytes')
        selected.add(identity['run_sha256'])
        return run, identity

    for hv_log, serial_log in hv_pairs:
        hv, identity = select('hv', hv_log, hv_index)
        serial = parse_serial(read[('serial', str(serial_log))][1])
        sources = dict(hv=source[('hv', str(hv_log))], serial=source[('serial', str(serial_log))])
        identity.update(serial_sha256=sources['serial']['sha256'], config_lines=serial['config_lines'])
        hv_runs.append(dict(hv=hv, serial=serial, identity=identity, **check_hv(hv, serial), sources=sources))
    for nohv_log in nohv_logs:
        nohv, identity = select('nohv', nohv_log, nohv_index)
        check_run(nohv, 'nohv')
        nohv_runs.append(dict(nohv=nohv, identity=identity, sources=dict(nohv=source[('nohv', str(nohv_log))])))
    check_arm('hv', [r['hv'] for r in hv_runs], cohort)
    check_arm('nohv', [r['nohv'] for r in nohv_runs], cohort)
    hv, nohv = hv_runs[0], nohv_runs[0]
    for run in hv_runs[1:]:
        check_images(hv['serial'], run['serial'], passes=False)
    check_same_rows(hv['hv'], nohv['nohv'], several_vcpus(hv['serial']))
    return dict(origin=origin, cohort=cohort, hv_runs=hv_runs, nohv_runs=nohv_runs, hv=hv['hv'], nohv=nohv['nohv'],
                serial=hv['serial'], sources=dict(hv['sources'], nohv=nohv['sources']['nohv']), profile=hv['profile'],
                windows=hv['windows'], final_dump=hv['final_dump'], tsc_hz=hv['tsc_hz'], provenance=None)


def load(hv_log, nohv_log, serial_log, origin, hv_index=None, nohv_index=None):
    """Read and cross-check the three files of a run pair."""
    return load_cohort([(hv_log, serial_log)], [nohv_log], origin, hv_index, nohv_index)


def validate(hv_log, serial_log, origin, hv_index=None, provenance=(), require_provenance=False):
    """Read one hv guest log and the serial log of the same boot and apply check_hv().
    Returns the facts plus a summary for a run record; raises ValueError naming the first
    refusal. No nohv log is involved, so nothing here is a ratio or an overhead.
    The summary names the run (identity: identify() plus serial_sha256 and config_lines of
    the serial log). @provenance: at most one provenance file; its statement of this pass
    (PASS_ROLE of the run's profile state) is checked by check_provenance() and the summary
    then holds the checked file, otherwise the text 'not recorded'. The file exists only
    once the guest is restored, so a validation directly after a pass has none.
    @require_provenance refuses a run without one."""
    raw, text = read_source('hv', hv_log, origin)
    runs = parse_log(text)
    hv = select_run(runs, 'hv', hv_index)
    serial_raw, serial_text = read_source('serial', serial_log, origin)
    serial = parse_serial(serial_text)
    facts = check_hv(hv, serial)
    identity = dict(identify(raw, runs, hv), serial_sha256=hashlib.sha256(serial_raw).hexdigest(),
                    config_lines=serial['config_lines'])
    recorded = check_provenance(provenance, {PASS_ROLE.get(facts['profile']): [identity]}, require_provenance)
    final = facts['final_dump']
    summary = dict(
        result='VALID', origin=origin, pass_kind='profile-pass' if facts['profile'] == 'on' else 'timing-pass',
        hv_profile=facts['profile'], hv_log_sha256=identity['guest_log_sha256'],
        serial_sha256=identity['serial_sha256'], identity=identity,
        workloads=len(hv['workloads']),
        measured_rows=sum(s['state'] == 'measured' for s in row_states(hv)),
        unsupported={w['workload']: w['reason'] for w in hv['unsupported']},
        clock_proof=check_clock_proof(hv, 'hv') or 'not recorded',
        windows=len(facts['windows']),
        **({'wake_rounds': rounds} if (rounds := wake_rounds(hv)) else {}),
        hv_exits_start=hv['run']['hv_exits_start'], hv_exits_end=hv['end']['hv_exits_end'],
        serial_wire_lines=len(serial['wire']),
        end_dump=dict(total_exits=final['total'], fast_count=final['fast']['count'],
                      fast_cycles=final['fast']['cycles'], host_cycles=final['host'], guest_cycles=final['guest'],
                      serial_cycles=final['serial'], tsc=final['tsc'], tsc_backward=final['back'],
                      **smp_dump(final)) if final else None,
        provenance=recorded or 'not recorded')
    return dict(origin=origin, hv=hv, serial=serial, identity=identity, provenance=recorded, summary=summary, **facts)


RESTORE_ACK = 'ARMED receipt-original.cmd'  # the guest's acknowledgement that its original logon script is back
PROVENANCE_ARMS = {'timing': 'hv', 'profile': 'hv', 'control': 'nohv'}  # role of a run in a pair -> its arm
PASS_ROLE = {'off': 'timing', 'on': 'profile'}  # profile state of an hv pass -> its role; 'unavailable' is neither
PROVENANCE_RUN = ('arm', 'guest_log_sha256', 'run_index', 'first_line', 'run_sha256', 'serial_sha256',
                  'image_sha256', 'config', 'boot_receipt_sha256', 'outcome')
PROVENANCE_RESTORE = ('acknowledged', 'command_exit', 'shutdown_confirmed', 'receipt_sha256')
SHA256_HEX = re.compile('[0-9a-f]{64}')
PROVENANCE_TEXT = re.compile(r'[ -.0-\[\]-~]{1,120}')  # printable ASCII without / and \


def parse_provenance(raw, where):
    """The object of one provenance file (version 1), or a refusal that starts with @where.
    The file states what the logs cannot: which image each hypervisor boot used, the
    runner's receipt of each boot, how each ended and that the guest was restored.

      {"v": 1, "record": TEXT, "runs": {"timing": RUN, "profile": RUN, "control": RUN},
       "restore": {"acknowledged": TEXT, "command_exit": INT, "shutdown_confirmed": BOOL,
                   "receipt_sha256": HEX}}
      RUN = null, for a role that was not run, or
            {"arm", "guest_log_sha256", "run_index", "first_line", "run_sha256",
             "serial_sha256", "image_sha256", "config", "boot_receipt_sha256", "outcome"}

    Checked here, whatever was loaded: exactly these keys, none twice; v is 1; at least one
    role is not null; HEX is 64 lowercase hexadecimal digits; TEXT is 1..120 printable ASCII
    characters without / and \\; timing and profile have arm hv, hexadecimal serial_sha256
    and image_sha256 and as config null or a text of the form CONFIG_LINE: the prefix HV:CFG
    followed, for each field, by :NAME= and 16 hexadecimal digits, with any field names (for
    a loaded role check_provenance() also requires it to equal the line of the serial log);
    control has arm nohv and null in those three; run_index >= 0 and first_line >= 1 are
    integers; the restore, which the file
    always states because it is written after it, is acknowledged with exactly RESTORE_ACK,
    its command exit is the integer 0 and shutdown_confirmed is true. Not checked and not
    checkable here: that image_sha256, boot_receipt_sha256, outcome and the restore
    statements are true, and that record and outcome name no machine, user or directory.
    Those are the driver's statements, and keeping names and paths out of them is the
    driver's duty; the tools only refuse the two path separators."""
    def unique(pairs):
        keys = [key for key, _ in pairs]
        require(len(set(keys)) == len(keys), f'{where}: a key is given twice')
        return dict(pairs)

    def exactly(value, names, what):
        require(isinstance(value, dict) and set(value) == set(names),
                f'{where}: {what} must hold exactly the keys {", ".join(names)}')

    def digest(value, what):
        require(isinstance(value, str) and SHA256_HEX.fullmatch(value),
                f'{where}: {what} is not a SHA-256 (64 lowercase hexadecimal digits)')

    def plain(value, what):
        require(isinstance(value, str) and PROVENANCE_TEXT.fullmatch(value),
                f'{where}: {what} must be 1..120 printable ASCII characters without / or \\')

    try:
        record = json.loads(raw.decode('utf-8'), object_pairs_hook=unique)
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f'{where}: not a UTF-8 JSON file ({error})') from None
    exactly(record, ('v', 'record', 'runs', 'restore'), 'the file')
    require(type(record['v']) is int and record['v'] == 1, f'{where}: unsupported provenance version')
    plain(record['record'], 'record')
    exactly(record['runs'], tuple(PROVENANCE_ARMS), 'runs')
    require(any(run is not None for run in record['runs'].values()),
            f'{where}: runs states no run: timing, profile and control are all null')
    for role, arm in PROVENANCE_ARMS.items():
        run = record['runs'][role]
        if run is None:  # that role was not run
            continue
        exactly(run, PROVENANCE_RUN, f'runs.{role}')
        require(run['arm'] == arm, f'{where}: {role} arm is {run["arm"]!r}, a {role} run has arm {arm!r}')
        for key in ('guest_log_sha256', 'run_sha256', 'boot_receipt_sha256'):
            digest(run[key], f'{role} {key}')
        require(type(run['run_index']) is int and run['run_index'] >= 0 and
                type(run['first_line']) is int and run['first_line'] >= 1,
                f'{where}: {role} run_index or first_line is not a line or run number')
        if arm == 'hv':
            digest(run['serial_sha256'], f'{role} serial_sha256')
            digest(run['image_sha256'], f'{role} image_sha256')
            require(run['config'] is None or isinstance(run['config'], str) and
                    CONFIG_LINE.fullmatch(run['config']), f'{where}: {role} config is neither an HV:CFG: line nor null')
        else:
            require(run['serial_sha256'] is None and run['image_sha256'] is None and run['config'] is None,
                    f'{where}: {role} names a serial log, an image or a configuration: it ran without the hypervisor')
        plain(run['outcome'], f'{role} outcome')
    restore = record['restore']
    exactly(restore, PROVENANCE_RESTORE, 'restore')
    require(restore['acknowledged'] == RESTORE_ACK,
            f'{where}: restore is not acknowledged with exactly {RESTORE_ACK!r}')
    require(type(restore['command_exit']) is int and restore['command_exit'] == 0,
            f'{where}: restore command exit is not 0')
    require(restore['shutdown_confirmed'] is True, f'{where}: shutdown after the restore is not confirmed')
    digest(restore['receipt_sha256'], 'restore receipt_sha256')
    return record


def check_provenance(paths, loaded, required=False):
    """Check the provenance files @paths against the runs that were loaded and return what a
    manifest embeds, or None when no file is given (refused when @required).
    @loaded: {'timing' | 'profile' | 'control': [identity, ...]} of the runs of this result
    in the order of their logs; the hv pass under PASS_ROLE of its profile state. A pass
    with profile=unavailable has no role (key None) and is refused once a file is given.
    There is one file per pair and the n-th file states the n-th run of every loaded role;
    any other number of files is refused, and so is null for a loaded role. For each loaded
    role the file's guest_log_sha256, run_index, first_line and run_sha256 must equal those
    of the loaded run, and for an hv run its serial_sha256 the loaded serial log's and its
    config the HV:CFG: line of that log (null when the log holds none). The first
    difference is refused by the name of its field. A role that this call did not load is
    checked for form only (parse_provenance()).
    Returns [dict(sha256, checked, not_loaded, file)] per file: the SHA-256 of the file, the
    roles compared with loaded runs, the roles that were not, and the file's object. No path
    is kept."""
    paths = list(paths or ())
    if not paths:
        require(not required, 'provenance is required (--require-provenance) and no --provenance file is given')
        return None
    require(None not in loaded,
            'provenance 1: the loaded pass has profile=unavailable and is neither a timing nor a profile run')
    for role, runs in loaded.items():
        require(len(paths) == len(runs), f'{len(paths)} provenance files for {len(runs)} {role} runs: '
                                         'one file per pair, in the order of the logs')
    recorded = []
    for number, path in enumerate(paths, start=1):
        where = f'provenance {number}'
        raw = Path(path).read_bytes()
        record = parse_provenance(raw, where)
        for role, runs in loaded.items():
            have, stated = runs[number - 1], record['runs'][role]
            require(stated is not None, f'{where}: {role} is null but a {role} run is loaded')
            for field in ('guest_log_sha256', 'run_index', 'first_line', 'run_sha256', 'serial_sha256'):
                require(stated[field] == have.get(field),
                        f'{where}: {role} {field} differs from the loaded run '
                        f'(file {str(stated[field])[:12]}, loaded {str(have.get(field))[:12]})')
            if role != 'control':
                lines = have['config_lines']
                require(stated['config'] == (lines[0] if lines else None),
                        f'{where}: {role} config differs from the HV:CFG: line of the serial log')
        recorded.append(dict(sha256=hashlib.sha256(raw).hexdigest(), checked=[r for r in PROVENANCE_ARMS if r in loaded],
                             not_loaded=[r for r in PROVENANCE_ARMS if r not in loaded], file=record))
    return recorded


def record_provenance(paths, required, *passes):
    """check_provenance() of the files @paths against every loaded pass, and its result under
    'provenance' in each. @passes: load_cohort() results of one benchmark, either one pass
    or a profile pass and the timing pass that check_passes() accepted with it (they share
    the controls). A pass with profile=on is the files' "profile" run, one with profile=off
    their "timing" run (PASS_ROLE), the no-hv runs their "control"; a pass with
    profile=unavailable is neither and is refused when a file is given."""
    loaded = {}
    for data in passes:
        loaded[PASS_ROLE.get(data['profile'])] = [run['identity'] for run in data['hv_runs']]
        loaded['control'] = [run['identity'] for run in data['nohv_runs']]
    recorded = check_provenance(paths, loaded, required)
    for data in passes:
        data['provenance'] = recorded
    return recorded


# ---- cohort statistics (Figure 8's card: "Resolved = 95% bootstrap CI of the median difference
#      excludes 0 and |delta| > run spread; 10000 run resamples; no multiplicity correction") ----
BOOTSTRAP_RESAMPLES = 10_000
BOOTSTRAP_SEED = 0x6876626E63683031  # fixed: the same inputs classify the same way on every machine
BOOTSTRAP_LOW, BOOTSTRAP_HIGH = 250, 9_749  # 0-based ranks of the 2.5 % and 97.5 % points among 10000 sorted values


def median(values):
    """Middle value; the mean of the two middle values for an even count."""
    ordered = sorted(values)
    half = len(ordered) // 2
    return ordered[half] if len(ordered) % 2 else (ordered[half - 1] + ordered[half]) / 2


def run_spread(hv, nohv):
    """The card does not define "run spread". Used here: the larger of the two arms' ranges
    (max - min) of the per-run p50s, in the row's time unit."""
    return max(max(hv) - min(hv), max(nohv) - min(nohv))


def bootstrap_differences(hv, nohv, name):
    """BOOTSTRAP_RESAMPLES values of median(hv*) - median(nohv*), sorted, where hv* and nohv*
    are the per-run p50s of each arm resampled with replacement, the arms independently. The
    generator is splitmix64 seeded from BOOTSTRAP_SEED and the row name, so the list depends
    on the inputs only: not on the Python version, the platform or the time."""
    state = BOOTSTRAP_SEED ^ int.from_bytes(hashlib.sha256(name.encode('utf-8')).digest()[:8], 'big')
    mask = 2**64 - 1

    def draw(values):
        nonlocal state
        picked = []
        for _ in values:
            state = (state + 0x9E3779B97F4A7C15) & mask
            z = state
            z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & mask
            z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & mask
            z ^= z >> 31
            picked.append(values[(z * len(values)) >> 64])
        return picked

    return sorted(median(draw(hv)) - median(draw(nohv)) for _ in range(BOOTSTRAP_RESAMPLES))


def classify(hv, nohv, name):
    """Figure 8's rule for one row, from the per-run p50s of the two arms: 'slower' or
    'faster' when the 95 % percentile interval of the bootstrap differences excludes 0 and
    |median(hv) - median(nohv)| exceeds the run spread; otherwise 'unresolved', which is not
    a statement of equivalence. No multiplicity correction over the rows."""
    # The guest prints decimal ns. Keep comparisons exact through even-sized resamples:
    # in binary64, 1.100 - 0.900 > 1.200 - 1.000 would falsely resolve an equality.
    hv = [Decimal(str(value)) for value in hv]
    nohv = [Decimal(str(value)) for value in nohv]
    delta, spread = median(hv) - median(nohv), run_spread(hv, nohv)
    differences = bootstrap_differences(hv, nohv, name)
    low, high = differences[BOOTSTRAP_LOW], differences[BOOTSTRAP_HIGH]
    resolved = (low > 0 or high < 0) and abs(delta) > spread
    return dict(classification=('slower' if delta > 0 else 'faster') if resolved else 'unresolved',
                delta_ci_low_ns=float(low), delta_ci_high_ns=float(high), run_spread_ns=float(spread),
                excess_ns=float(delta))


def ratio_rows(data):
    """One row per ratio workload both arms measured: per-unit times of both arms and the
    exits behind the hv time.
    Run pair: the times are the one process's batch p50 with the batch minimum and maximum.
    Cohort: each run contributes its batch p50 (the per-run p50); the row's value is the
    median of those, its minimum and maximum are the smallest and largest per-run p50, and the
    row is classified by classify(). ratio = hv value / nohv value, excess = their difference."""
    if '_ratio_rows' in data:
        return data['_ratio_rows']
    cohort = data['cohort']
    other = [{w['workload']: w for w in run['nohv']['workloads']} for run in data['nohv_runs']]
    rows = []
    for position, w in enumerate(data['hv']['workloads']):
        if not w['ratio'] or w['workload'] not in other[0]:
            continue
        name = w['workload']
        hv = [run['hv']['workloads'][position] for run in data['hv_runs']]
        nohv = [run[name] for run in other]
        hv_p50s, nohv_p50s = [x['ns_per_unit_p50'] for x in hv], [x['ns_per_unit_p50'] for x in nohv]
        hv_p50, nohv_p50 = median(hv_p50s), median(nohv_p50s)
        profiled = [(run['windows'][(name, 'delta')], x['units'], run['tsc_hz'])
                    for run, x in zip(data['hv_runs'], hv) if (name, 'delta') in run['windows']]
        row = dict(
            hv_profile=data['profile'],
            workload=name, unit=w['unit'],
            hv_ns_p50=hv_p50, hv_ns_min=min(hv_p50s) if cohort else w['ns_per_unit_min'],
            hv_ns_max=max(hv_p50s) if cohort else w['ns_per_unit_max'],
            nohv_ns_p50=nohv_p50, nohv_ns_min=min(nohv_p50s) if cohort else nohv[0]['ns_per_unit_min'],
            nohv_ns_max=max(nohv_p50s) if cohort else nohv[0]['ns_per_unit_max'],
            ratio=hv_p50 / nohv_p50,
            hv_units=sum(x['units'] for x in hv), nohv_units=sum(x['units'] for x in nohv),
            # profile facts, present only when these very runs were profile passes (median over the runs)
            exits_per_unit=median([p[0]['total_exits'] / p[1] for p in profiled]) if profiled else '',
            host_ns_per_unit=median([p[0]['host_cycles'] / p[1] * 1e9 / p[2] for p in profiled]) if profiled else '',
            range_of='per-run p50s' if cohort else 'batches of one process',
            hv_runs=len(hv), nohv_runs=len(nohv), hv_run_p50s=hv_p50s, nohv_run_p50s=nohv_p50s)
        row.update(classify(hv_p50s, nohv_p50s, name) if cohort else
                   dict(classification='', delta_ci_low_ns='', delta_ci_high_ns='', run_spread_ns='',
                        excess_ns=hv_p50 - nohv_p50))
        rows.append(row)
    data['_ratio_rows'] = rows
    return rows


def saturation(data):
    """Report the SplitMix range without guessing a saturation threshold or dropping any run."""
    row = next((r for r in ratio_rows(data) if r['workload'] == 'compute_splitmix'), None)
    if not data['cohort'] or row is None:
        return None
    return {arm: row[f'{arm}_ns_max'] / row[f'{arm}_ns_min'] for arm in ('hv', 'nohv')}


def other_rows(data):
    """What the logs say about every row that has no ratio: [dict(workload, unit, arm,
    state, reason, ns_p50, ns_min, ns_max, runs)], hv arm first. state is 'measured' (the
    numbers follow ratio_rows' rule for a pair or a cohort) or 'unsupported' (reason says why)."""
    ratio = {r['workload'] for r in ratio_rows(data)}
    rows = []
    for arm, runs in (('hv', data['hv_runs']), ('nohv', data['nohv_runs'])):
        first = runs[0][arm]
        for position, w in enumerate(first['workloads']):
            if w['workload'] in ratio or w['workload'] == 'wire_xprof_read':
                continue
            p50s = [run[arm]['workloads'][position]['ns_per_unit_p50'] for run in runs]
            rows.append(dict(workload=w['workload'], unit=w['unit'], arm=arm, state='measured', reason='',
                             ns_p50=median(p50s), ns_min=min(p50s) if data['cohort'] else w['ns_per_unit_min'],
                             ns_max=max(p50s) if data['cohort'] else w['ns_per_unit_max'], runs=len(runs)))
        for w in first['unsupported']:
            rows.append(dict(workload=w['workload'], unit=w['unit'], arm=arm, state='unsupported',
                             reason=w['reason'], ns_p50='', ns_min='', ns_max='', runs=len(runs)))
    return rows


def profile_rows(data):
    """One row per (run, window, EXITCODE): guest-read windows first, then the serial dumps,
    run by run (@run is the 0-based position of the hv log on the command line). A window or
    dump in which the entry stub retired CR8 exits has one more row, exitcode FAST_ROW: those
    exits are not part of any EXITCODE row or exit total above it. A window or dump of several
    vCPUs has one more, exitcode LOCK_ROW: the cycles its processors waited for the board lock,
    over its exits and aborted entries. Those cycles are in no EXITCODE row."""
    names = {FAST_ROW: 'CR8 retired in entry stub', LOCK_ROW: '#VMEXIT to board lock'}
    rows = []
    for index, run in enumerate(data['hv_runs']):
        hz = run['tsc_hz']
        units = {w['workload']: w['units'] for w in run['hv']['workloads']}

        def add(source, window, name, code, count, cycles, per_unit_of):
            rows.append(dict(
                run=index, source=source, source_sha256=run['sources'][source]['sha256'], window=window,
                workload=name, exitcode=code if code in names else f'0x{code:x}',
                exit_name=names.get(code) or exit_name(code), count=count, cycles=cycles,
                cycles_per_exit=cycles / count, us_per_exit=cycles / count * 1e6 / hz,
                exits_per_unit=count / units[per_unit_of] if per_unit_of in units else ''))

        for w in run['hv']['windows']:
            per_unit_of = w['workload'] if w['window'] == 'delta' else None
            for e in w['exits']:
                add('hv', w['window'], w['workload'], e['exitcode'], e['count'], e['cycles'], per_unit_of)
            if w['fast_count']:
                add('hv', w['window'], w['workload'], FAST_ROW, w['fast_count'], w['fast_cycles'], per_unit_of)
            taken = sum(e['count'] for e in w['exits']) + w['ovf_count']
            if 'vcpus' in w and taken:
                add('hv', w['window'], w['workload'], LOCK_ROW, taken, w['lock_cycles'], per_unit_of)
            if w['ovf_count']:
                rows.append(dict(run=index, source='hv', source_sha256=run['sources']['hv']['sha256'],
                                 window=w['window'], workload=w['workload'], exitcode='overflow',
                                 exit_name=f'last=0x{w["ovf_last"]:x}', count=w['ovf_count'],
                                 cycles=w['ovf_cycles'], cycles_per_exit=w['ovf_cycles'] / w['ovf_count'],
                                 us_per_exit=w['ovf_cycles'] / w['ovf_count'] * 1e6 / hz, exits_per_unit=''))
        for d in run['serial']['dumps']:
            for k in d['kinds']:
                add('serial', 'serial-dump', f'mark=0x{d["mark"]:x}', k['exitcode'], k['count'], k['cycles'], None)
            if d['fast']['count']:
                add('serial', 'serial-dump', f'mark=0x{d["mark"]:x}', FAST_ROW, d['fast']['count'],
                    d['fast']['cycles'], None)
            taken = sum(k['count'] for k in d['kinds']) + d['ovf']['count']
            if 'vcpus' in d and taken:
                add('serial', 'serial-dump', f'mark=0x{d["mark"]:x}', LOCK_ROW, taken, d['lock'], None)
    return rows


def vcpu_rows(data):
    """One row per (run, window, vCPU) of the guest-read windows; none for a board with one vCPU."""
    return [dict(run=index, source_sha256=run['sources']['hv']['sha256'], window=w['window'], workload=w['workload'],
                 vcpu=share['vcpu'], **{field: share[field] for field in VCPU_FIELDS})
            for index, run in enumerate(data['hv_runs']) for w in run['hv']['windows'] for share in w['shares']]


def write_csv(path, rows, origin):
    """@rows as CSV with an origin column; a list value (per-run numbers) is joined with ';'."""
    names = ['origin'] + list(rows[0])
    with open(path, 'w', newline='', encoding='utf-8') as f:
        writer = csv.DictWriter(f, fieldnames=names)
        writer.writeheader()
        for row in rows:
            writer.writerow({k: ';'.join(repr(x) for x in v) if isinstance(v, list) else v
                             for k, v in dict(row, origin=origin).items()})


def workload_rows(data):
    """Every workload line of every run, measured or unsupported, with its run and source. state is the
    row's row_states() state; wire_xprof_read, not a row of the table, has none. The four columns of the late
    wake-ups are there when a run has them, and empty in every line but WAKE_ROW's; so are the three that
    prove PROTECT_ROW."""
    rows = []
    arms = (('hv', data['hv_runs']), ('nohv', data['nohv_runs']))
    recorded = any(wake_rounds(run[arm]) for arm, runs in arms for run in runs)
    proven = any('protect_takes' in w for arm, runs in arms for run in runs for w in run[arm]['workloads'])
    for arm, runs in arms:
        for index, run in enumerate(runs):
            states = {s['index']: s['state'] for s in row_states(run[arm])}
            lines = sorted(run[arm]['workloads'] + run[arm]['unsupported'], key=lambda w: w['index'])
            for w in lines:
                rows.append(dict(arm=arm, run=index, source_sha256=run['sources'][arm]['sha256'],
                                 status=w.get('status', 'ok'),
                                 state='' if w['workload'] == 'wire_xprof_read' else states[w['index']],
                                 reason=w.get('reason', ''),
                                 **{k: w.get(k, '') for k in WORKLOAD_FIELDS + STAT_FIELDS + ('errors', 'calib_units')},
                                 **(dict(rounds=w['units'] if 'rounds_late' in w else '',
                                         **{k: w.get(k, '') for k in ('rounds_late', 'round_bound_ns', 'round_max_ns')})
                                    if recorded else {}),
                                 **({k: w.get(k, '') for k in PROTECT_FIELDS[:3]} if proven else {})))
    return rows


def run_facts(run):
    """The HVBENCH_RUN facts a manifest and the figures' arm cards quote."""
    return {k: run['run'][k] for k in ('qpc_hz', 'cpus', 'target_ms', 'batches', 'cpu_vendor', 'hv_vendor',
                                       'uptime_ms', 'rev', 'rows', 'windows', 'mem_mb', 'timer') if k in run['run']}


def write_outputs(data, out_dir):
    """hvbench-workloads.csv, hvbench-ratios.csv, manifest.json and, for a profile pass,
    hvbench-exit-profile.csv and, for a board with several vCPUs, hvbench-vcpus.csv. File names
    carry @data's pass kind so the two are never merged.
    The manifest names every run by its identity (runs.<arm>[n].identity) and holds under
    provenance what record_provenance() checked, or null when no provenance file was given."""
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    kind = 'profile-pass' if data['profile'] == 'on' else 'timing-pass'
    write_csv(out / f'hvbench-workloads.{kind}.csv', workload_rows(data), data['origin'])
    write_csv(out / f'hvbench-ratios.{kind}.csv', ratio_rows(data), data['origin'])
    final = data['final_dump']
    if final:
        write_csv(out / 'hvbench-exit-profile.csv', profile_rows(data), data['origin'])
        if (shares := vcpu_rows(data)):
            write_csv(out / 'hvbench-vcpus.csv', shares, data['origin'])

    def end_dump(final):
        return dict(total_exits=final['total'], tsc=final['tsc'], ref_100ns=final['ref'],
                    host_cycles=final['host'], guest_cycles=final['guest'], serial_cycles=final['serial'],
                    fast_count=final['fast']['count'], fast_cycles=final['fast']['cycles'],
                    tsc_backward=final['back'], **smp_dump(final)) if final else None

    manifest = dict(
        origin=data['origin'], sources=data['sources'], pass_kind=kind, hv_profile=data['profile'],
        bench='VMware Workstation nested bench; not bare metal',
        tsc_hz=data['tsc_hz'],
        tsc_hz_derivation='end-of-benchmark serial dump: TSC ticks * 1e7 / REF (100 ns reference-clock ticks)'
                          if final else None,
        end_dump=end_dump(final),
        hv_exits_start=data['hv']['run']['hv_exits_start'], hv_exits_end=data['hv']['end']['hv_exits_end'],
        serial_wire_lines=len(data['serial']['wire']),
        arms={arm: run_facts(data[arm]) for arm in ('hv', 'nohv')},
        arm_mismatch=arm_mismatch(data['hv'], data['nohv']),
        run_counts=dict(hv=len(data['hv_runs']), nohv=len(data['nohv_runs'])),
        provenance=data['provenance'],
        runs=dict(hv=[dict(sources=run['sources'], identity=run['identity'],
                           uptime_ms=run['hv']['run'].get('uptime_ms'),
                           hv_exits_start=run['hv']['run']['hv_exits_start'],
                           hv_exits_end=run['hv']['end']['hv_exits_end'], tsc_hz=run['tsc_hz'],
                           end_dump=end_dump(run['final_dump']),
                           clock_proof=check_clock_proof(run['hv'], 'hv') or 'not recorded') for run in data['hv_runs']],
                  nohv=[dict(sources=run['sources'], identity=run['identity'],
                             uptime_ms=run['nohv']['run'].get('uptime_ms'),
                             clock_proof=check_clock_proof(run['nohv'], 'nohv') or 'not recorded')
                        for run in data['nohv_runs']]),
        wake_rounds={arm: [wake_rounds(run[arm]) for run in data[f'{arm}_runs']] for arm in ('hv', 'nohv')},
        rows_without_ratio=other_rows(data),
        saturation=dict(compute_splitmix_max_over_min=saturation(data), threshold=None, excluded_by_tool=0),
        statistics=dict(
            value='median of the per-run p50s', range='minimum and maximum of the per-run p50s',
            classification='slower/faster: the 95 % percentile interval of the bootstrap differences excludes 0 '
                           'and |median hv - median nohv| > run spread; otherwise unresolved (not equivalence)',
            run_spread='larger of the two arms\' (max - min) of the per-run p50s',
            bootstrap=dict(resamples=BOOTSTRAP_RESAMPLES, seed=f'0x{BOOTSTRAP_SEED:016X} xor SHA-256(row name)[:8]',
                           generator='splitmix64', interval_ranks=[BOOTSTRAP_LOW, BOOTSTRAP_HIGH],
                           resampled='runs, with replacement, each arm independently'),
            multiplicity_correction=None) if data['cohort'] else dict(
            value='batch p50 of one process per arm', range='minimum and maximum over the batches',
            classification=None))
    (out / f'manifest.{kind}.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--hv-log', required=True, action='append',
                        help='repeat with --serial for a cohort: the n-th --hv-log goes with the n-th --serial')
    parser.add_argument('--nohv-log', action='append',
                        help='with --out-dir: check the pair (or, repeated, the cohort) and write CSV and manifest')
    parser.add_argument('--serial', required=True, action='append')
    parser.add_argument('--origin', required=True, choices=ORIGINS)
    parser.add_argument('--hv-index', type=int)
    parser.add_argument('--nohv-index', type=int)
    parser.add_argument('--out-dir')
    parser.add_argument('--provenance', action='append',
                        help='provenance file of a pair (README, "Provenance file"); repeat for a cohort: the n-th '
                             'file goes with the n-th --hv-log and the n-th --nohv-log')
    parser.add_argument('--require-provenance', action='store_true', help='refuse a result without --provenance')
    args = parser.parse_args()
    if bool(args.nohv_log) != bool(args.out_dir):
        parser.error('--nohv-log and --out-dir go together; give neither to validate one hv log with its serial log')
    if args.nohv_index is not None and not args.nohv_log:
        parser.error('--nohv-index needs --nohv-log')
    if len(args.hv_log) != len(args.serial):
        parser.error('every --hv-log needs its own --serial')
    if not args.nohv_log and len(args.hv_log) != 1:
        parser.error('validation takes one --hv-log and its --serial')
    try:
        if not args.nohv_log:
            summary = validate(args.hv_log[0], args.serial[0], args.origin, args.hv_index, args.provenance,
                               args.require_provenance)['summary']
            print(json.dumps(summary, indent=2))
            print_wake_rounds(summary['pass_kind'], {'hv': [summary.get('wake_rounds')]})
            return
        data = load_cohort(zip(args.hv_log, args.serial), args.nohv_log, args.origin, args.hv_index, args.nohv_index)
        record_provenance(args.provenance, args.require_provenance, data)
        manifest = write_outputs(data, args.out_dir)
    except ValueError as refusal:
        print(f'REFUSED: {refusal}', file=sys.stderr)
        sys.exit(3)
    except OSError as unreadable:
        print(f'REFUSED: cannot read an input or write an output: {unreadable}', file=sys.stderr)
        sys.exit(3)
    recorded = manifest['provenance']
    print(json.dumps(dict(out_dir=args.out_dir, pass_kind=manifest['pass_kind'], rev=data['hv']['run'].get('rev'),
                          tsc_hz=manifest['tsc_hz'],
                          hv_exits_start=manifest['hv_exits_start'], run_counts=manifest['run_counts'],
                          arm_mismatch=manifest['arm_mismatch'], wake_rounds=manifest['wake_rounds'],
                          clock_proof={arm: [run['clock_proof'] for run in manifest['runs'][arm]]
                                       for arm in ('hv', 'nohv')},
                          provenance=f'{len(recorded)} file(s) checked against the loaded runs' if recorded
                          else 'not recorded'), indent=2))
    print_wake_rounds(manifest['pass_kind'], manifest['wake_rounds'])


if __name__ == '__main__':
    main()
