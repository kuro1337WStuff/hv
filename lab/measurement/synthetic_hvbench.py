"""Deterministic, invented hvbench records for the tooling tests.

NOT a measurement and not a capture of any machine: every number below is made up, chosen
only so that the records are internally consistent the way real ones must be (units =
batches x batch_units, per-unit values follow from the tick counts, window rows sum to the
window totals, host + guest + serial + fast-path cycles tile the window, the serial dump is
newer than the guest's last window, wire receipts carry the guest's exit counts). Line formats follow
lab/guest/hvbench.c and firmware/stock_exit_profile.h; lab/tests/hvbench_wire_test.c checks
the real program against those formats.
"""
QPC_HZ = 10_000_000                       # invented: 100 ns per QPC tick in both arms
HOST_TSC_PER_TICK = 300                   # invented hypervisor TSC: 3.0 GHz
GUEST_TSC_PER_TICK = {'hv': 250, 'nohv': 300}
ARMS = {  # invented guests: one virtual CPU above the hypervisor, four without it
    'hv': dict(cpus=1, uptime_ms=200_000, cpuid1_eax=0x00020f32, hv_vendor='none'),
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


def timed(arm, batch_units, ns_per_unit):
    """Tick counts of the batches and the per-unit statistics hvbench derives from them."""
    ticks = [round(ns * batch_units * QPC_HZ / 1e9) for ns in ns_per_unit]
    ns = sorted(t * 1e9 / QPC_HZ / batch_units for t in ticks)
    cycles = sorted(t * GUEST_TSC_PER_TICK[arm] / batch_units for t in ticks)
    return sum(ticks), ns, cycles


def workload_line(arm, index, spec):
    name, unit, ratio, batch_units, hv_ns, nohv_ns, _ = spec
    per_unit = hv_ns if arm == 'hv' else nohv_ns
    ticks, ns, cycles = timed(arm, batch_units, per_unit)
    n = len(per_unit)
    return (f'HVBENCH v=1 workload={name} index={index} unit={unit} ratio={ratio} batches={n} '
            f'batch_units={batch_units} units={batch_units * n} capped=0 qpc_ticks={ticks} qpc_hz={QPC_HZ} '
            f'qpc_ns={ticks * 1e9 / QPC_HZ:.0f} tsc_cycles={ticks * GUEST_TSC_PER_TICK[arm]} '
            f'ns_per_unit_p50={ns[n // 2]:.3f} ns_per_unit_min={ns[0]:.3f} ns_per_unit_max={ns[-1]:.3f} '
            f'tsc_per_unit_p50={cycles[n // 2]:.3f} tsc_per_unit_min={cycles[0]:.3f} '
            f'tsc_per_unit_max={cycles[-1]:.3f} check=0x0\n')


def window_lines(name, kind, rows, guest, serial=0, fast=(0, 0)):
    """@rows {EXITCODE: (count, cycles)}, @fast (count, cycles) of the stub's CR8 loop; the totals
    are derived so that the window is consistent."""
    total, host = sum(c for c, _ in rows.values()), sum(c for _, c in rows.values())
    elapsed = host + guest + serial + fast[1]
    text = (f'HVBENCH_XPROF v=1 workload={name} window={kind} status=ok rows={len(rows)} total_exits={total} '
            f'sum_counts={total} sum=ok ovf_count=0 ovf_cycles=0 ovf_last=0x0 host_cycles={host} '
            f'guest_cycles={guest} serial_cycles={serial} fast_count={fast[0]} fast_cycles={fast[1]} '
            f'tsc_elapsed={elapsed} tiling=ok '
            f'ref_100ns={elapsed // HOST_TSC_PER_TICK} tsc_backward=0\n')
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


def run_lines(arm, profile, exits_start):
    a = ARMS[arm]
    return (f'HVBENCH_RUN v=1 arm={arm} wire={"accepted" if arm == "hv" else "nohv"} profile={profile} '
            f'qpc_hz={QPC_HZ} target_ms={TARGET_MS} batches={BATCHES} cpus={a["cpus"]} uptime_ms={a["uptime_ms"]} '
            f'cpu_vendor=AuthenticAMD cpuid1_eax=0x{a["cpuid1_eax"]:08x} hv_vendor={a["hv_vendor"]} '
            f'hv_exits_start={exits_start}\n')


def end_line(arm, profile, requests, exits_end):
    ticks = sum(timed(arm, s[3], s[4] if arm == 'hv' else s[5])[0] for s in WORKLOADS)
    return (f'HVBENCH_END v=1 result=PASS arm={arm} profile={profile} workloads={len(WORKLOADS)} '
            f'wire_requests={requests} hv_exits_end={exits_end} run_qpc_ns={ticks * 1e9 / QPC_HZ:.0f} '
            f'run_tsc_cycles={ticks * GUEST_TSC_PER_TICK[arm]} tsc_hz_est={GUEST_TSC_PER_TICK[arm] * QPC_HZ:.0f}\n')


def receipt(rcx, rax, r10=ACCEPTED):
    return f'HV:WIRE:RCX={rcx:016X}:R10={r10:016X}:RAX={rax:016X}:CPL=0000000000000003:CR3=0000000012345000\r\n'


def logon_receipts(count):
    """Another client's establish / exit count / retire at logon (what hvwire sends)."""
    return ('HV:STOCK:RUN\r\n' + receipt(wire_pack(12, 0, 0), ACK) + receipt(wire_pack(32, 1), count) +
            receipt(wire_pack(12, 0, 1), ACK))


def texts():
    """The five records: nohv log, profile-pass hv log + serial, timing-pass hv log + serial."""
    nohv = run_lines('nohv', 'off', 0)
    nohv += ''.join(workload_line('nohv', i, s) for i, s in enumerate(WORKLOADS))
    nohv += end_line('nohv', 'off', 1, 0)

    # profile pass
    start_total = sum(c for c, _ in AT_START.values())
    exits_start = start_total - 2            # the count request precedes the MARK probe and the first latch
    hv = run_lines('hv', 'on', exits_start)
    hv += window_lines('__at_start__', 'total', AT_START, guest=300_000_000_000, fast=FAST_AT_START)
    serial = logon_receipts(exits_start - 5_000)
    serial += receipt(wire_pack(12, 0, 0), ACK) + receipt(wire_pack(32, 1), exits_start)
    running, guest_total, requests, fast_total = AT_START, 300_000_000_000, 42, FAST_AT_START
    for index, spec in enumerate(WORKLOADS):
        ticks, _, _ = timed('hv', spec[3], spec[4])
        rows, fast = delta_rows(spec), delta_fast(spec)
        guest = ticks * HOST_TSC_PER_TICK + 60_000 - sum(c for _, c in rows.values()) - fast[1]
        assert guest > 0, spec[0]
        hv += workload_line('hv', index, spec) + window_lines(spec[0], 'delta', rows, guest, fast=fast)
        serial += f'HV:XPROF:NOTE:M={(index << 56) | spec[3] * len(spec[4]):016X}:V={ticks:016X}\r\n'
        wire = 18 + 3 * len(rows)            # MARK, LATCH, row and 14 meta READs, NOTE
        running = merged(running, rows, {0x72: (wire, wire * WIRE_COST)})
        guest_total += guest + 5_000_000
        fast_total = (fast_total[0] + fast[0], fast_total[1] + fast[1])
        requests += wire
    notes = len(WORKLOADS) * 150_000
    hv += window_lines('__at_end__', 'total', running, guest_total, serial=notes, fast=fast_total)
    reads = 15 + 3 * len(running)
    hv += (f'HVBENCH v=1 workload=wire_xprof_read index={len(WORKLOADS)} unit=request ratio=0 batches=1 '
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
    requests += reads + 4
    serial += receipt(wire_pack(32, requests - 2), total + 1) + receipt(wire_pack(12, 0, 1), ACK)
    hv += end_line('hv', 'on', requests, total + 1)

    # timing pass: another boot, no slot-33 request
    t_start = 6_010_000
    t_end = t_start + 61_000
    timing = run_lines('hv', 'off', t_start)
    timing += ''.join(workload_line('hv', i, s) for i, s in enumerate(WORKLOADS))
    timing += end_line('hv', 'off', 4, t_end)
    timing_serial = (logon_receipts(t_start - 5_000) + receipt(wire_pack(12, 0, 0), ACK) +
                     receipt(wire_pack(32, 1), t_start) + receipt(wire_pack(32, 2), t_end) +
                     receipt(wire_pack(12, 0, 1), ACK))
    banner = '# SYNTHETIC: invented by lab/measurement/synthetic_hvbench.py; not a measurement of any machine\n'
    return {name: banner + text for name, text in (
        ('nohv', nohv), ('hv', hv), ('serial', serial), ('timing_hv', timing), ('timing_serial', timing_serial))}
