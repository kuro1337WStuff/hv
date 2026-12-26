"""Deterministic, invented hvbench records for the tooling tests.

NOT a measurement and not a capture of any machine: every number below is made up, chosen
only so that the records are internally consistent the way real ones must be (units =
batches x batch_units, per-unit values follow from the tick counts, window rows sum to the
window totals, host + guest + serial + fast-path cycles tile the window, the serial dump is
newer than the guest's last window, wire receipts carry the guest's exit counts). Line formats follow
lab/guest/hvbench.c and firmware/stock_exit_profile.h; lab/tests/hvbench_wire_test.c checks
the real program against those formats.
"""
import itertools
import re

QPC_HZ = 10_000_000                       # invented: 100 ns per QPC tick in both arms
HOST_TSC_PER_TICK = 300                   # invented hypervisor TSC: 3.0 GHz
GUEST_TSC_PER_TICK = {'hv': 250, 'nohv': 300}
ARMS = {  # invented guests: one virtual CPU above the hypervisor, four without it
    'hv': dict(cpus=1, uptime_ms=200_000, cpuid1_eax=0x00a00f00, hv_vendor='none'),
    'nohv': dict(cpus=4, uptime_ms=90_000, cpuid1_eax=0x00a00f00, hv_vendor='InventedHvId'),
}
BATCHES, TARGET_MS = 3, 40
ACCEPTED, ACK = 0x4856523341435054, 0x32535348
END_MARK = 0x48564245454E44

# name, unit, ratio, batch_units, ns/unit per batch (hv), (nohv), hv exits per unit {EXITCODE: (count, cycles each)}
WORKLOADS = (
    ('compute_splitmix', 'iteration', 1, 1_000_000, (1.30, 1.32, 1.31), (1.25, 1.26, 1.27), {}),
    ('cpuid_leaf0', 'op', 1, 2_000, (31_000, 30_500, 32_000), (1_900, 1_880, 1_950), {0x72: (1, 9_000)}),
    ('cpuid_leaf1', 'op', 1, 2_000, (33_000, 32_400, 33_900), (2_100, 2_080, 2_150), {0x72: (1, 9_600)}),
    ('mem_first_touch_4k', 'page', 1, 4_096, (2_400, 2_500, 2_600), (310, 300, 330),
     {0x18: (0.25, 600), 0x400: (0.0625, 20_000)}),
    ('syscall_nt_query_process', 'op', 1, 50_000, (260, 262, 258), (240, 239, 243), {}),
    ('qpc_read', 'op', 1, 4_000, (41_000, 40_000, 42_000), (28, 27, 29), {0x7b: (1, 21_000)}),
    ('rdtsc_lfence', 'op', 1, 4_000, (30_000, 29_500, 30_800), (12.0, 12.1, 11.9), {0x6e: (1, 7_500)}),
    ('idle_sleep', 'ms', 0, 1_000, (1_000_400,), (1_000_100,), {0x60: (0.064, 12_000), 0x78: (0.064, 46_000_000)}),
)
# The records of texts() above have the fields hvbench printed before it had the rows below;
# cohort_texts() prints today's fields and this longer table (idle_sleep stays last). None in
# place of an arm's times: hvbench reports the row unsupported there, for the reason in UNSUPPORTED.
COHORT_WORKLOADS = WORKLOADS[:-1] + (
    ('rdtscp', 'op', 1, 4_000, None, (13.0, 13.1, 12.9), {}),
    ('yield_sleep0', 'op', 1, 20_000, (90, 91, 89), (130, 131, 129), {}),
    ('timer_wake_500us', 'wait', 1, 16, (15_600_000, 15_500_000, 15_700_000), (1_010_000, 1_000_000, 1_020_000),
     {0x60: (1, 12_000), 0x78: (1, 40_000_000)}),
    ('mem_first_touch_large_page', 'page', 0, 8, None, None, {}),
    ('hypercall_ping', 'request', 0, 8, (5_000_000, 4_900_000, 5_100_000), None, {0x72: (1, 14_000_000)}),
) + WORKLOADS[-1:]
UNSUPPORTED = {('hv', 'rdtscp'): 'cpuid_80000001_edx27_clear', ('nohv', 'hypercall_ping'): 'no_hypervisor',
               ('hv', 'mem_first_touch_large_page'): 'large_pages_error_1300',
               ('nohv', 'mem_first_touch_large_page'): 'large_pages_error_1300'}
# check_kind of today's records, as hvbench's table gives it; every other row is 'value'
CHECK_KIND = {'syscall_nt_query_process': 'failed_units', 'timer_wake_500us': 'failed_units',
              'hypercall_ping': 'failed_units', 'qpc_read': 'clock', 'rdtsc_lfence': 'clock', 'rdtscp': 'clock'}
SAMPLED_CLOCK_ROWS = ('qpc_read', 'rdtsc_lfence', 'rdtscp')  # they print the four clock-fault counts
# today's records carry the clock proof (clock_proof=1): an invented bracket of 2000 QPC ticks around each
# of a window's two requests, the hypervisor's reference sample in the middle of each, and an invented
# number of harness clock reads, more than the batches and windows imply
BRACKET, CLOCK_READS = 2_000, 10_000
ORDER = {'hv': ('unknown', '0'), 'nohv': ('1', '1')}  # lfence_serializing, tsc_invariant as each arm's CPUID says
REV = '0123456789ab'                      # invented hvbench revision of the cohort records
CONFIG_MASK = {'on': 0x80, 'off': 0}      # invented component masks of the cohort records' images, by profile state
NEW_RUN = dict(windows='10.0.19045', mem_mb={'hv': 2047, 'nohv': 4095}, timer='high_resolution')
# exits since first guest entry when the profile pass starts: {EXITCODE: (count, cycles)}
AT_START = {0x18: (150_000, 90_000_000), 0x60: (20_000, 240_000_000), 0x6e: (400_000, 3_200_000_000),
            0x72: (60_000, 700_000_000), 0x78: (40_000, 250_000_000_000), 0x7b: (3_800_000, 80_000_000_000),
            0x7c: (90_000, 1_500_000_000), 0x400: (1_430_000, 60_000_000_000)}
WIRE_COST = 400_000  # invented host cycles of one wire request (it prints a serial receipt)
# invented CR8 exits retired in the entry stub: per unit (count, cycles each); they are in no EXITCODE row
FAST_PER_UNIT = {'mem_first_touch_4k': (6, 450), 'syscall_nt_query_process': (0.5, 450)}
FAST_AT_START = (2_400_000, 1_080_000_000)  # (count, cycles) since first guest entry


def wire_pack(slot, seq, data=0):
    return (slot << 58) | (((seq >> 11) & 0x7ff) << 47) | ((seq & 0x7ff) << 36) | data


def timed(arm, batch_units, ns_per_unit, scale=1.0):
    """Tick counts of the batches and the per-unit statistics hvbench derives from them.
    @scale multiplies the invented times: one factor per run makes the runs of a cohort differ
    (not the one-batch row: a fixed Sleep takes its time in every run)."""
    if len(ns_per_unit) == 1:
        scale = 1.0
    ticks = [round(ns * scale * batch_units * QPC_HZ / 1e9) for ns in ns_per_unit]
    ns = sorted(t * 1e9 / QPC_HZ / batch_units for t in ticks)
    cycles = sorted(t * GUEST_TSC_PER_TICK[arm] / batch_units for t in ticks)
    return sum(ticks), ns, cycles


def calibration(spec):
    """Invented calibration work of a row: doubling from one unit up to the batch size."""
    return 2 * spec[3] - 1


def workload_line(arm, index, spec, scale=1.0, new=False):
    """@new: today's record (errors, calib_units, check_kind, unsupported rows) instead of the first format."""
    name, unit, ratio, batch_units, hv_ns, nohv_ns, _ = spec
    per_unit = hv_ns if arm == 'hv' else nohv_ns
    if per_unit is None:
        return (f'HVBENCH v=1 workload={name} index={index} unit={unit} ratio={ratio} status=unsupported '
                f'reason={UNSUPPORTED[(arm, name)]}\n')
    ticks, ns, cycles = timed(arm, batch_units, per_unit, scale)
    n = len(per_unit)
    tail = f' errors=0 calib_units={calibration(spec)} check_kind={CHECK_KIND.get(name, "value")}' if new else ''
    if new and name in SAMPLED_CLOCK_ROWS:
        tail += ' clock_backward=0 clock_early=0 clock_late=0 clock_stalled=0'
    return (f'HVBENCH v=1 workload={name} index={index} unit={unit} ratio={ratio} batches={n} '
            f'batch_units={batch_units} units={batch_units * n} capped=0 qpc_ticks={ticks} qpc_hz={QPC_HZ} '
            f'qpc_ns={ticks * 1e9 / QPC_HZ:.0f} tsc_cycles={ticks * GUEST_TSC_PER_TICK[arm]} '
            f'ns_per_unit_p50={ns[n // 2]:.3f} ns_per_unit_min={ns[0]:.3f} ns_per_unit_max={ns[-1]:.3f} '
            f'tsc_per_unit_p50={cycles[n // 2]:.3f} tsc_per_unit_min={cycles[0]:.3f} '
            f'tsc_per_unit_max={cycles[-1]:.3f} check=0x0{tail}\n')


def window_ref(rows, guest, serial=0, fast=(0, 0)):
    """ref_100ns of a window built by window_lines() from the same arguments."""
    return (sum(c for _, c in rows.values()) + guest + serial + fast[1]) // HOST_TSC_PER_TICK


def slack(ref):
    """(ns, fraction of the reference span) that the reference bound allows with two BRACKET brackets."""
    ns = (2 * BRACKET + 3) * 1e9 / QPC_HZ + 100
    return ns, ns / (ref * 100)


def window_lines(name, kind, rows, guest, serial=0, fast=(0, 0), clocks=False, run_from=None):
    """@rows {EXITCODE: (count, cycles)}, @fast (count, cycles) of the fast-path row; the totals
    are derived so that the window is consistent. @clocks: a delta window of today's records also
    carries the guest's clocks around its two requests (BRACKET each, the reference sample in the
    middle of each bracket; QPC_HZ ticks are 100 ns, the reference unit). @run_from: the ref_100ns of
    __at_start__; the __at_end__ window of today's records then carries the whole-run comparison, its
    LATCH_TOTAL brackets BRACKET each."""
    total, host = sum(c for c, _ in rows.values()), sum(c for _, c in rows.values())
    elapsed = host + guest + serial + fast[1]
    ref = elapsed // HOST_TSC_PER_TICK
    guest_clocks = ''
    if clocks and kind == 'delta':
        span, per_tick = ref + BRACKET, GUEST_TSC_PER_TICK['hv']
        guest_clocks = (f' guest_qpc_span={span} guest_qpc_mark={BRACKET} guest_qpc_latch={BRACKET} '
                        f'guest_tsc_span={span * per_tick} guest_tsc_inner={(ref - BRACKET) * per_tick} '
                        f'tsc_per_ref={span * per_tick / ref:.6f} ref_check=ok ref_slack_ns={slack(ref)[0]:.0f} '
                        f'ref_slack_frac={slack(ref)[1]:.6e}')
    if run_from is not None:
        run = ref - run_from
        guest_clocks = (f' run_guest_qpc_span={run + BRACKET} run_guest_qpc_start={BRACKET} '
                        f'run_guest_qpc_end={BRACKET} run_ref_100ns={run} run_ref_check=ok '
                        f'run_ref_slack_ns={slack(run)[0]:.0f} run_ref_slack_frac={slack(run)[1]:.6e}')
    text = (f'HVBENCH_XPROF v=1 workload={name} window={kind} status=ok rows={len(rows)} total_exits={total} '
            f'sum_counts={total} sum=ok ovf_count=0 ovf_cycles=0 ovf_last=0x0 host_cycles={host} '
            f'guest_cycles={guest} serial_cycles={serial} fast_count={fast[0]} fast_cycles={fast[1]} '
            f'tsc_elapsed={elapsed} tiling=ok '
            f'ref_100ns={ref} tsc_backward=0{guest_clocks}\n')
    for code in sorted(rows):
        text += (f'HVBENCH_XEXIT v=1 workload={name} window={kind} exitcode=0x{code:x} count={rows[code][0]} '
                 f'cycles={rows[code][1]}\n')
    return text


def delta_rows(spec):
    units = spec[3] * len(spec[4])
    return {code: (round(per_unit * units), round(per_unit * units) * each) for code, (per_unit, each) in spec[6].items()}


def delta_fast(spec):
    """(count, cycles) the entry stub retired during this workload's window."""
    per_unit, each = FAST_PER_UNIT.get(spec[0], (0, 0))
    count = round(per_unit * spec[3] * len(spec[4]))
    return count, count * each


def merged(*tables):
    out = {}
    for table in tables:
        for code, (count, cycles) in table.items():
            have = out.get(code, (0, 0))
            out[code] = (have[0] + count, have[1] + cycles)
    return out


def run_lines(arm, profile, exits_start, table=WORKLOADS, boot=None):
    """@boot None: the first record format; otherwise today's fields, for the @boot-th run of an arm."""
    a = ARMS[arm]
    tail = '' if boot is None else (f' rev={REV} rows={len(table)} windows={NEW_RUN["windows"]} '
                                    f'mem_mb={NEW_RUN["mem_mb"][arm]} timer={NEW_RUN["timer"]} clock_proof=1 '
                                    f'lfence_serializing={ORDER[arm][0]} tsc_invariant={ORDER[arm][1]}')
    return (f'HVBENCH_RUN v=1 arm={arm} wire={"accepted" if arm == "hv" else "nohv"} profile={profile} '
            f'qpc_hz={QPC_HZ} target_ms={TARGET_MS} batches={BATCHES} cpus={a["cpus"]} '
            f'uptime_ms={a["uptime_ms"] + 1_500 * (boot or 0)} '
            f'cpu_vendor=AuthenticAMD cpuid1_eax=0x{a["cpuid1_eax"]:08x} hv_vendor={a["hv_vendor"]} '
            f'hv_exits_start={exits_start}{tail}\n')


def measured(arm, table):
    """The rows of @table the arm measures, as (index, spec)."""
    return [(i, s) for i, s in enumerate(table) if (s[4] if arm == 'hv' else s[5]) is not None]


def end_line(arm, profile, requests, exits_end, table=WORKLOADS, scale=1.0, new=False):
    """@new: today's record, with the harness clock chain and the outer TSC span around the run's QPC
    span (invented: one QPC tick's worth of TSC on each side)."""
    ticks = sum(timed(arm, s[3], s[4] if arm == 'hv' else s[5], scale)[0] for _, s in measured(arm, table))
    chain = (f' run_tsc_outer={(ticks + 2) * GUEST_TSC_PER_TICK[arm]} clock_reads={CLOCK_READS} qpc_backward=0 '
             f'tsc_backward=0' if new else '')
    return (f'HVBENCH_END v=1 result=PASS arm={arm} profile={profile} workloads={len(table)} '
            f'wire_requests={requests} hv_exits_end={exits_end} run_qpc_ns={ticks * 1e9 / QPC_HZ:.0f} '
            f'run_tsc_cycles={ticks * GUEST_TSC_PER_TICK[arm]} tsc_hz_est={GUEST_TSC_PER_TICK[arm] * QPC_HZ:.0f}'
            f'{chain}\n')


def receipt(rcx, rax, r10=ACCEPTED):
    return f'HV:WIRE:RCX={rcx:016X}:R10={r10:016X}:RAX={rax:016X}:CPL=0000000000000003:CR3=0000000012345000\r\n'


def config_line(profile):
    """An invented configuration line in the layout an image prints as its first serial line
    (HV:CFG, firmware/l1_handoff.c) for an image with the exit profile @profile ('on' or 'off')."""
    values = (('V', 1), ('DEBUG', 0), ('MASK', CONFIG_MASK[profile]), ('DEF', 0), ('OPT', 2), ('FIX', 0), ('SMP', 0))
    return 'HV:CFG' + ''.join(f':{key}={value:016X}' for key, value in values) + '\r\n'


def logon_receipts(count):
    """Another client's establish / exit count / retire at logon (what hvwire sends)."""
    return ('HV:STOCK:RUN\r\n' + receipt(wire_pack(12, 0, 0), ACK) + receipt(wire_pack(32, 1), count) +
            receipt(wire_pack(12, 0, 1), ACK))


ABORTED = 0xF0000000                      # layout 4's row of entries given up before VMRUN
ABORTS = (3, 2_100)                       # invented: (count, host cycles) of that row in every window and the dump
LOCK_CYCLES = (900, 700)                  # invented: #VMEXIT to board lock, per vCPU


def two_shares(total, host, serial, elapsed):
    """The two vCPUs' shares of a window whose asker, vCPU 0, saw @elapsed: (exits, host, guest, lock, elapsed)
    each. vCPU 1 has a quarter of the exits and of the host cycles and the same span."""
    parts = []
    for vcpu, lock in enumerate(LOCK_CYCLES):
        share = lambda n: n - n // 4 if vcpu == 0 else n // 4
        used = share(host) + lock + (serial if vcpu == 0 else 0)
        parts.append((share(total), share(host), elapsed - used, lock, elapsed))
    return parts


def two_vcpus(guest_log, serial_log):
    """A profile or timing pass of today's format as a board with two vCPUs would have written it: every
    window and the serial dump in layout 4, the program moving between the vCPUs from one wire request to
    the next. The entry stub retires nothing on such a board: its cycles become guest time."""
    def window(match):
        text = match[0]
        value = lambda key: int(re.search(rf' {key}=(\d+)', text)[1])
        host, serial, total = value('host_cycles') + ABORTS[1], value('serial_cycles'), value('total_exits')
        shares = two_shares(total, host, serial, value('tsc_elapsed'))
        edits = dict(rows=value('rows') + 1, host_cycles=host, guest_cycles=sum(s[2] for s in shares), fast_count=0,
                     fast_cycles=0)
        head, *rows = text.splitlines()
        for key, new in edits.items():
            head = re.sub(rf' {key}=\d+', f' {key}={new}', head, count=1)
        head = re.sub(r'( tsc_backward=\d+)', rf'\1 vcpus=2 lock_cycles={sum(LOCK_CYCLES)} '
                                              rf'elapsed_sum={sum(s[4] for s in shares)}', head, count=1)
        named = re.search(r' workload=\S+ window=\S+', head)[0]
        rows.append(f'HVBENCH_XEXIT v=1{named} exitcode=0x{ABORTED:x} count={ABORTS[0]} cycles={ABORTS[1]}')
        rows += [f'HVBENCH_XVCPU v=1{named} vcpu={n} exits={s[0]} host_cycles={s[1]} guest_cycles={s[2]} '
                 f'lock_cycles={s[3]} tsc_elapsed={s[4]} tsc_backward=0' for n, s in enumerate(shares)]
        return '\n'.join([head] + rows) + '\n'

    def dump(match):
        text = match[0]
        value = lambda key: int(re.search(rf':{key}=([0-9A-F]+)', text)[1], 16)
        host, serial = value('HOST') + ABORTS[1], value('SERIAL')
        shares = two_shares(value('TOTAL'), host, serial, value('TSC'))
        text = text.replace(':V=0000000000000002:', ':V=0000000000000004:')
        for key, new in (('HOST', host), ('GUEST', sum(s[2] for s in shares))):
            text = re.sub(rf':{key}=[0-9A-F]+', f':{key}={new:016X}', text, count=1)
        text = re.sub(r'(:BACK=[0-9A-F]+)', rf'\1:VCPUS={2:016X}:LOCK={sum(LOCK_CYCLES):016X}:'
                                            rf'ELAPSED={sum(s[4] for s in shares):016X}', text, count=1)
        text = text.replace('HV:XPROF:OVF:', f'HV:XPROF:K={ABORTED:016X}:N={ABORTS[0]:016X}:C={ABORTS[1]:016X}\r\n'
                                             'HV:XPROF:OVF:')
        text = re.sub('FAST:N=[0-9A-F]+:C=[0-9A-F]+', f'FAST:N={0:016X}:C={0:016X}', text)
        return re.sub('END:ROWS=([0-9A-F]+)', lambda m: f'END:ROWS={int(m[1], 16) + 1:016X}', text)

    serial_log = re.sub(r'(HV:CFG:.*):SMP=[0-9A-F]+', rf'\1:SMP={2:016X}', serial_log)
    vcpu = itertools.cycle((0, 1, 1))
    guest = re.sub(r'HVBENCH_XPROF .*\n(?:HVBENCH_XEXIT .*\n)*', window, guest_log.replace(' cpus=1 ', ' cpus=2 '))
    serial = re.sub(r'HV:XPROF:BEGIN(?s:.*?)END:ROWS=[0-9A-F]+', dump, serial_log)
    return guest, re.sub(r'(HV:WIRE:\S+)', lambda m: f'{m[1]}:V={next(vcpu):016X}', serial)


def smp_texts():
    """The pair of today's format on two processors: nohv, hv, serial, timing_hv and timing_serial."""
    out = records(COHORT_WORKLOADS, boot=0)
    out['nohv'] = out['nohv'].replace(' cpus=4 ', ' cpus=2 ')
    for hv, serial in (('hv', 'serial'), ('timing_hv', 'timing_serial')):
        out[hv], out[serial] = two_vcpus(out[hv], out[serial])
    return out


def in_place_texts():
    """A timing pair of today's format as the in-place image would have written it, on four processors: nohv,
    hv and serial. Its answers are the count of whichever processor was asked: they jump, the last one lies
    below the one before, and a request in mid-run was already answered with it."""
    out = records(COHORT_WORKLOADS, boot=0)
    guest = out['timing_hv'].replace(' cpus=1 ', ' cpus=4 ')
    logon, own = out['timing_serial'].split(receipt(wire_pack(12, 0, 1), ACK), 1)
    count = re.compile(r'(HV:WIRE:RCX=8\w{15}:R10=\w{16}:RAX=)\w{16}')
    requests = len(count.findall(own))
    moved = requests // 2                    # from here on another processor is asked
    answers = [1_100] + [20_000 + n for n in range(1, moved)] + [1_130 + n for n in range(requests - moved - 1)] + [1_131]
    given = iter(answers)
    own = count.sub(lambda m: f'{m[1]}{next(given):016X}', own)
    guest = re.sub(r'hv_exits_start=\d+', f'hv_exits_start={answers[0]}', guest)
    guest = re.sub(r'hv_exits_end=\d+', f'hv_exits_end={answers[-1]}', guest)
    logon = re.sub(r':OPT=\w+:FIX=\w+', f':OPT={1:016X}:FIX={0xD0:016X}', logon)
    start = f'HV:IP:START:IMAGE={0x180000000:016X}:BYTES={0x28000:016X}\r\n'
    joins = ''.join(f'HV:IP:JOIN:CPU={n:016X}:ID={n:016X}:VECTOR={2:016X}:START={1:016X}:X2APIC={0:016X}\r\n'
                    for n in (1, 2, 3))
    logon = logon.replace('HV:STOCK:RUN\r\n', start + 'HV:STOCK:RUN\r\n' + joins)
    vmmcall = lambda text: text.replace(' clock_proof=1', ' wire_by=vmmcall clock_proof=1')
    return dict(nohv=vmmcall(out['nohv']), hv=vmmcall(guest), serial=logon + receipt(wire_pack(12, 0, 1), ACK) + own)


def texts():
    """The five records: nohv log, profile-pass hv log + serial, timing-pass hv log + serial."""
    return records()


def cohort_texts(hv_scales=(1.0, 1.04, 0.97), nohv_scales=(1.0, 1.02)):
    """Records of a cohort in today's format: one no-hv log per @nohv_scales entry (nohv_0, ...)
    and, per @hv_scales entry, a profile-pass log with its serial log (hv_0, serial_0, ...) and a
    timing-pass log with its serial log (timing_hv_0, timing_serial_0, ...). Each run's invented
    times are the table's times multiplied by its scale, so the per-run p50s differ by exactly
    those factors. Each serial log begins with its image's config_line()."""
    out = {}
    for boot, scale in enumerate(nohv_scales):
        out[f'nohv_{boot}'] = records(COHORT_WORKLOADS, nohv_scale=scale, boot=boot)['nohv']
    for boot, scale in enumerate(hv_scales):
        run = records(COHORT_WORKLOADS, hv_scale=scale, boot=boot)
        out.update({f'{name}_{boot}': run[name] for name in ('hv', 'serial', 'timing_hv', 'timing_serial')})
    return out


def records(table=WORKLOADS, hv_scale=1.0, nohv_scale=1.0, boot=None):
    """One nohv log, one profile-pass hv log + serial and one timing-pass hv log + serial over
    @table. @boot None: the first record format, from images older than the HV:CFG line;
    otherwise today's, as the @boot-th run, each serial log with its config_line()."""
    new = boot is not None
    nohv = run_lines('nohv', 'off', 0, table, boot)
    nohv += ''.join(workload_line('nohv', i, s, nohv_scale, new) for i, s in enumerate(table))
    nohv += end_line('nohv', 'off', 1, 0, table, nohv_scale, new)

    # profile pass
    start_total = sum(c for c, _ in AT_START.values())
    exits_start = start_total - 2            # the count request precedes the MARK probe and the first latch
    hv = run_lines('hv', 'on', exits_start, table, boot)
    hv += window_lines('__at_start__', 'total', AT_START, guest=300_000_000_000, fast=FAST_AT_START)
    serial = (config_line('on') if new else '') + logon_receipts(exits_start - 5_000)
    serial += receipt(wire_pack(12, 0, 0), ACK) + receipt(wire_pack(32, 1), exits_start)
    running, guest_total, requests, fast_total = AT_START, 300_000_000_000, 42, FAST_AT_START
    for index, spec in enumerate(table):
        if spec[4] is None:                  # unsupported above the hypervisor: a line, no window, no NOTE
            hv += workload_line('hv', index, spec, hv_scale, new)
            continue
        ticks, _, _ = timed('hv', spec[3], spec[4], hv_scale)
        rows, fast = delta_rows(spec), delta_fast(spec)
        guest = ticks * HOST_TSC_PER_TICK + 60_000 - sum(c for _, c in rows.values()) - fast[1]
        assert guest > 0, spec[0]
        hv += workload_line('hv', index, spec, hv_scale, new) + window_lines(spec[0], 'delta', rows, guest, fast=fast,
                                                                             clocks=new)
        wire = 17 + 3 * len(rows)            # MARK, LATCH, row and 14 meta READs, NOTE
        if spec[0] == 'hypercall_ping':      # its units and its calibration are slot-32 requests with receipts
            calib, timed_pings = calibration(spec), spec[3] * len(spec[4])
            seen = sum(c for c, _ in running.values())
            for j in range(calib + timed_pings):
                offset = j + (j >= calib)   # MARK separates calibration from timed requests
                serial += receipt(wire_pack(32, requests + offset), seen + 1 + offset)
            requests += timed_pings
            wire += calib                   # timed pings already occur in the delta rows
        serial += f'HV:XPROF:NOTE:M={(index << 56) | spec[3] * len(spec[4]):016X}:V={ticks:016X}\r\n'
        running = merged(running, rows, {0x72: (wire, wire * WIRE_COST)})
        guest_total += guest + 5_000_000
        fast_total = (fast_total[0] + fast[0], fast_total[1] + fast[1])
        requests += wire
    notes = len(measured('hv', table)) * 150_000
    hv += window_lines('__at_end__', 'total', running, guest_total, serial=notes, fast=fast_total,
                       run_from=window_ref(AT_START, 300_000_000_000, fast=FAST_AT_START) if new else None)
    reads = 15 + 3 * len(running)
    hv += (f'HVBENCH v=1 workload=wire_xprof_read index={len(table)} unit=request ratio=0 batches=1 '
           f'batch_units={reads} units={reads} capped=0 qpc_ticks={reads * 1_500} qpc_hz={QPC_HZ} '
           f'qpc_ns={reads * 1_500 * 1e9 / QPC_HZ:.0f} tsc_cycles={reads * 1_500 * GUEST_TSC_PER_TICK["hv"]}\n')
    final = merged(running, {0x72: (reads + 1, reads * WIRE_COST)})   # the reads, then the DUMP request itself
    total, host = sum(c for c, _ in final.values()), sum(c for _, c in final.values())
    elapsed = host + guest_total + notes + 2_000_000 + fast_total[1]
    serial += (f'HV:XPROF:BEGIN:V={2:016X}:MARK={END_MARK:016X}:TOTAL={total:016X}:SUM={total:016X}:HOST={host:016X}:'
               f'GUEST={guest_total + 2_000_000:016X}:SERIAL={notes:016X}:TSC={elapsed:016X}:'
               f'REF={elapsed // HOST_TSC_PER_TICK:016X}:BACK={0:016X}\r\n')
    for code in sorted(final):
        serial += f'HV:XPROF:K={code:016X}:N={final[code][0]:016X}:C={final[code][1]:016X}\r\n'
    serial += (f'HV:XPROF:OVF:N={0:016X}:C={0:016X}:LAST={0:016X}\r\n'
               f'HV:XPROF:FAST:N={fast_total[0]:016X}:C={fast_total[1]:016X}\r\n'
               f'HV:XPROF:END:ROWS={len(final):016X}\r\n')
    requests += reads + 3                   # DUMP, final count, retire
    serial += receipt(wire_pack(32, requests - 2), total + 1) + receipt(wire_pack(12, 0, 1), ACK)
    hv += end_line('hv', 'on', requests, total + 1, table, hv_scale, new)

    # timing pass: another boot, no slot-33 request; the only requests between its two counts are the pings
    t_start = 6_010_000 + 7_000 * (boot or 0)
    t_end = t_start + 61_000
    pings = sum(calibration(s) + s[3] * len(s[4]) for s in table if s[0] == 'hypercall_ping')
    timing = run_lines('hv', 'off', t_start, table, boot)
    timing += ''.join(workload_line('hv', i, s, hv_scale, new) for i, s in enumerate(table))
    timing += end_line('hv', 'off', 4 + pings, t_end, table, hv_scale, new)
    timing_serial = ((config_line('off') if new else '') + logon_receipts(t_start - 5_000) +
                     receipt(wire_pack(12, 0, 0), ACK) +
                     receipt(wire_pack(32, 1), t_start) +
                     ''.join(receipt(wire_pack(32, 1 + j), t_start + 40 * j) for j in range(1, pings + 1)) +
                     receipt(wire_pack(32, 2 + pings), t_end) + receipt(wire_pack(12, 0, 1), ACK))
    banner = '# SYNTHETIC: invented by lab/measurement/synthetic_hvbench.py; not a measurement of any machine\n'
    return {name: banner + text for name, text in (
        ('nohv', nohv), ('hv', hv), ('serial', serial), ('timing_hv', timing), ('timing_serial', timing_serial))}
