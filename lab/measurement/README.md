# Journal dashboard

This directory also holds the tools for an `hvbench` measurement pair of the stock hypervisor; see [hvbench measurement pair](#hvbench-measurement-pair) below.

Render a checked-in report as a static SVG with Python 3.9+ (standard library only). From the repository root:

```sh
python lab/measurement/journal_dashboard.py journal/reports/feature-phase.json --output journal/reports/feature-phase.svg
python -m unittest discover -s lab/measurement -p "test_*.py"
```

The output directory must exist. The renderer reads the report and any explicitly named local cohort files. It does not collect timings, boot a VM, inspect the host, fetch sources or read trial notes. The same inputs give the same SVG bytes. The image contains a title, description and visible outcome labels; when embedding it, provide alt text and link the source report so readers can inspect the records without the image.

## History and benchmarking

From the repository root, run `python -B lab/measurement/journal_analytics.py journal/reports/analytics.json --output-dir journal/reports`. This regenerates `functional-outcomes.svg` and `benchmark-ledger.svg` together from local inputs. Keep the manifest, referenced records and SVGs in version control. Review the images and cite the trial; a plot is not a substitute for the underlying receipt.

`reports` lists up to 128 single-trial report files relative to the manifest, with up to 512 distinct outcome cells across them. This keeps earlier builds in view as a boot campaign adds trials. Both limits reject oversized input rather than dropping history. The matrix groups by execution scope, labels each build by revision and cites the trial for every recorded cell. `NOT RECORDED` means no claim at that build; `NOT-RUN` is an explicit journal result. Neither is a pass.

Scopes and checks from the latest cited trial appear first. Within each scope the newest evidence is on the left, up to four builds per panel. The trial in each build header is its newest citation; “latest” means the greatest **numeric** trial ID in the archive, not the last report in the manifest. A build can contain evidence from several trials: only cells marked `· latest` cite the latest trial. The source index retains each original trial ID, full revision and path.

`benchmarks` lists up to 16 objects with `label`, `kind`, `baseline`, and `candidate`. Each arm uses the same `{id, commit, file}` cohort format described below. Use `build` for two distinct runtime builds in the same mode, or `native` for a native baseline versus a physical guest on the same machine. Do not compare a nested guest to native, cross machines, or reuse boot receipts. Each row reports elapsed **candidate minus baseline** in ns (negative = faster), independent boot counts, boot-median ranges, and source identities. These are descriptive comparisons, not statistical significance. An empty array renders `UNMEASURED`. Keep non-completing runs in the functional journal, never in a successful timing cohort.

For **disabled versus enabled** on the same guest binary, use `kind: "feature"` and a `gate` object with `feature` (ASCII identifier) and `common_controls_sha256` (digest of all other controls). Baseline is off; candidate is on. At capture, after confirming the requested state, record `controls_sha256 = SHA256(ASCII("hv-feature-v1\n" + common_controls_sha256 + "\n" + feature + "\n" + state + "\n"))` in each boot condition, with lowercase `off` or `on` and literal LF separators. Retain the control file and state confirmation with the boot receipt. A label alone cannot qualify the comparison. Same mode, source revision, runtime bytes, workload and independent boots are required. To measure **compiled out versus built but disabled**, use the distinct-build comparison instead.

## Evidence records

The UTF-8 JSON object has exactly `title` (display text), `records` (1–64 rows, in reading order) and `comparisons` (0–16 pairs). Use **`"comparisons": []`** until matched, observed timings exist. Missing or rejected timing inputs do not produce a chart of zeros. Every evidence row has exactly these fields:

| Field | Meaning |
| --- | --- |
| `label` | Name the specific check, not a whole milestone. Unique within its scope, ignoring case. |
| `scope` | `host`, `nested` or `physical`: the environment to which the claim applies. A host test is not a guest boot. |
| `status` | `passed`, `failed`, `partial`, `held`, `not-run`, `skipped` or `unmeasured`. A hold is a decision not to advance; not-run means the check was not executed; skipped records an explicit skip. None count as a pass. |
| `trial` | Journal trial identifier as a string of 3–6 digits; retain its leading zeros. |
| `commit` | 7–40 lowercase hexadecimal digits. Identifies the reviewed source revision **or** immutable evidence record the publisher cites, not necessarily the current `main` tip. |
| `source` | Repository-relative source path, e.g. `journal/trials/099.md`. The publisher checks that the cited file/revision supports the row. |

Title and labels accept 1–48 printable ASCII characters, without `<`, `>` or leading/trailing spaces. Paths use `/`, at most 80 characters, and portable components starting with a letter or digit followed by letters, digits, `.`, `_` or `-`. No URLs, traversal, absolute paths or Windows device names. Duplicate JSON keys, unknown keys and incomplete records are rejected rather than silently ignored.

## Adding a matched build comparison

Each `comparisons` entry has a unique `label` and two arms, `baseline` and `candidate`. The shape below illustrates **metadata only**, not an existing measurement:

```json
{
  "label": "Fixed workload elapsed time",
  "baseline": {"id": "before", "commit": "aaaaaaa", "file": "cohorts/before.json"},
  "candidate": {"id": "after", "commit": "bbbbbbb", "file": "cohorts/after.json"}
}
```

Use a stable cohort `id` (1–32 letters, digits, `.`, `_` or `-`, beginning with a letter or digit). `commit` here identifies the **actual build**. Give enough hex digits to distinguish the two revisions. `file` names a `.json` file beneath the **report directory**, not the repository root. Reusing an arm across comparisons is fine if its ID, build and file are consistent.

Each file uses the existing [`cohort.py`](cohort.py) input contract: a JSON array with one record per independent cold boot. To inspect one on its own, run `python lab/measurement/cohort.py path/to/cohort.json`.

- Each boot supplies `condition`, `boot_id`, `receipt_sha256`, `start: "cold"`, `outcome: "complete"`, and arrays `warmup` and `measured`. Boot IDs and receipt hashes must be unique both within and between the two arms.
- `condition` declares `origin` (only `observed` is publishable), `mode` (`nested`, `physical-guest`, or `native`), and the SHA-256 hashes `platform_sha256`, `workload_sha256`, `clock_sha256`, `controls_sha256`, `runtime_sha256`. Each hash is 64 lowercase hex digits identifying retained bytes. Record the predeclared integer plan: `boots` (at least 5), `warmups` (at least 1 per boot), `repeats` (at least 2 measured per boot), and `work_units` (at least 1 per trial).
- Each trial has `elapsed_ns`, `completed_units`, `entries`, `reasons`, `tx_bytes` and `busy_reads`. The loader verifies completed work, phase sizes, mode-appropriate balanced exit counters and drained UART accounting in both phases. Do not omit slow boots, substitute resumed boots, relabel synthetic rows as observed, or provide aggregate-only results. The publisher retains and verifies the cited receipts; the renderer validates records, not the provenance behind them.
- Baseline and candidate must have the same mode, platform, workload, clock, controls and entire plan. Their runtime hashes must differ. This dashboard does **not** compare guest to native or nested to physical. The standalone `cohort.compare` ratio has a different purpose and is not a build-to-build change.

The SVG shows cohort IDs, build commits, number of independent boots per arm, the median measured elapsed time **within each boot** (in input order, excluding warmups), and each arm’s median of those boot medians (nanoseconds). Improvement is `100 × (baseline − candidate) / baseline` using the arm medians: positive is faster; negative is slower. It is a descriptive comparison, not a confidence interval or proof of a causal speedup. Outcome labels never supply timing data.

# hvbench measurement pair

How to build, stage, run and validate one benchmark pair of the stock hypervisor
(`l1-stock-uefi`) with the Windows guest program `hvbench.exe`, and how to repeat it into a cohort of
several boots per arm ([Cohorts](#cohorts)). No `hvbench` measurement is stored in
this directory: its fixtures are invented records, marked `# SYNTHETIC`, and the tools refuse to report
them as observed.

## What is run

| Pass | Hypervisor image | Guest command | Claim it supports |
|---|---|---|---|
| timing | `release`: profile off | `hvbench.exe --no-profile <log>` | workload times above the hypervisor, with no profile code in the run loop or the entry stub |
| profile | `bench`: profile on | `hvbench.exe <log>` | exits and cycles observed during each workload window, including background activity; its times include the profile hooks |
| control | none (same Windows image booted directly) | `hvbench.exe <log>` | `arm=nohv` times for the ratios |

The two hypervisor passes are separate boots and separate claims. Times come from the timing pass, exit
counts and cycles from the profile pass. One boot per arm supports counts only. The displayed times
are descriptive samples, not evidence of a timing difference.

## Rows

`hvbench.exe` goes through 36 rows in a fixed order. The names and units of 35 are those of the three figure
templates (38 ratio rows and 3 rows without a ratio); a template row that is not in the program is
listed below with the reason. `vcpu_state_isolation` is in no template. `--only NAME` runs one row; such a log cannot be validated (its other rows
are `not_measured`). The one exception is a log without `rows=` in its `HVBENCH_RUN` header (the first
eight-row format), which names no absent row unless the other arm's log holds them, and so validates
on its own with the one row it holds.

Except for the two rows of a fixed length (`idle_sleep`, `vcpu_state_isolation`), each row runs with a doubling unit count until one batch takes
`--target-ms` (40 ms) or reaches the row's cap; that count is then timed for `--batches` (7) batches.
A batch is timed from one `QueryPerformanceCounter` and RDTSC read immediately before the work to one
immediately after it. The row's value is the median batch time divided by the units of a batch
(`ns_per_unit_p50`, upper middle for even batch counts); its range in one process is the fastest and
the slowest batch. Setup and teardown are outside the timed batches and profile window. The first-touch
rows allocate and release memory per batch, outside the timing but inside the window. `calib_units=` is
the work done during calibration.

Every measured line of the table says what its `check=` value is with `check_kind=` (the profile
reader's own `wire_xprof_read` line has neither field):

| `check_kind` | Rows | `check` is | Must be 0 |
|---|---|---|---|
| `value` | the compute, CPUID, memory, processor-number and yield rows, `idle_sleep` | a checksum, a sum or a count of successes | no: any value is legitimate |
| `failed_units` | the syscall, context-switch, timer, protect, spawn, file, `hypercall_ping`, `mem_random_chase` and [processor](#rows-that-need-a-second-processor) rows except the clock row | units that failed: the call failed, or the row's check of the work did | yes |
| `clock` | `qpc_read`, `rdtsc_lfence`, `rdtscp`, `tsc_cross_lp_monotonic` | clock faults ([Clock checks](#clock-checks)); for the three sampling rows, samples lower than their predecessor within one call of the sampling loop (the predecessor restarts in every call, so a step between two batches is not counted by this row; equal samples count as forward) plus the edge and stall faults | yes |

For `failed_units` and `clock` rows `errors=` is the sum of the check values of every batch, calibration
included, and a nonzero value fails the run (`result=FAIL`); for `value` rows it is 0. `check=` covers
the timed batches only. Logs printed before `check_kind` existed have no such field: the result tools
treat the three clock rows as `clock` by name and every other row by its `errors=` alone, so a clock row
with a nonzero `check` is refused in those logs too, even where they say `result=PASS`. In those logs a
clock row's `check` covers its timed batches only and its `errors=` is 0 or absent (the first format
prints none) by construction, so a clock fault during calibration is not visible there.

Rows with a ratio (hv time ÷ no-hv time), in the order the program runs them. "Exits" is what the
profile pass is expected to show above this hypervisor, stated from its intercepts; it is not a
measurement.

| Row | Unit | One unit is | Exits expected |
|---|---|---|---|
| `compute_splitmix` | iteration | one splitmix64 step in registers | none |
| `cpuid_leaf0`, `cpuid_leaf1` | op | `CPUID` leaf 0 / leaf 1 (assembly loop) | CPUID 72h, one per op |
| `mem_first_touch_4k` | page | first write to a 4 KiB page of a fresh `VirtualAlloc` region (allocation and release are outside the timed part, inside the profile window) | NPF 400h where the guest-physical page has no nested mapping yet |
| `syscall_nt_query_process` | op | `NtQueryInformationProcess(ProcessBasicInformation)` on the own process | none from the call itself |
| `qpc_read` | op | `QueryPerformanceCounter` | IOIO 7Bh, one per op, while Windows reads the ACPI PM timer |
| `rdtsc_lfence` | op | `LFENCE; RDTSC` (assembly loop) | RDTSC 6Eh, one per op |
| `rdtscp` | op | `RDTSCP` (assembly loop), only where CPUID Fn8000_0001_EDX[27] is set | unsupported above this hypervisor: its virtual CPU does not offer RDTSCP |
| `syscall_process_id` | op | `GetProcessId` on a real handle to the own process | none from the call itself |
| `current_processor_number` | op | `GetCurrentProcessorNumber` | none |
| `yield_sleep0` | op | `Sleep(0)` | none from the call itself |
| `yield_switch_thread` | op | `SwitchToThread` | none from the call itself |
| `context_switch_same_vp` | roundtrip | this thread and a helper bound to the same processor hand over with `SignalObjectAndWait` on two events and back: two thread switches | none from the switch itself |
| `timer_arm_cancel` | op | `SetWaitableTimer` (due in 10 s) then `CancelWaitableTimer` | timer reprogramming, if Windows touches the timer device |
| `timer_wake_500us`, `timer_wake_5ms` | wait | `SetWaitableTimer` (due in 500 µs / 5 ms) then `WaitForSingleObject` on it | HLT 78h while idle, timer device access, possibly VINTR 64h for an interrupt window (not the timer interrupt itself) |
| `tlb_shootdown_protect` | protect | `VirtualProtect` of one present page, alternately read-only and read-write, with one read after each call | none expected with one processor: there is no other processor to interrupt. With several, no other thread of the program runs, so whether another one is interrupted is up to Windows; `tlb_remote_protect` is the row that makes sure |
| `mem_page_touch` | page | one byte written in the next 4 KiB page of a 64 MiB buffer that is already present | none |
| `mem_bandwidth_read_64mib`, `_256mib` | MiB | every 64-bit word of the next 1 MiB of the buffer read in address order | none |
| `mem_dense_chase_64mib`, `_256mib` | access | one load of the next node's index; the nodes are every 64-byte line of the buffer, linked into one cycle in random order (fixed seed) | none |
| `process_spawn` | process | `CreateProcess` of `hvbench.exe --spawn-child` (returns at once), wait for its exit, read the exit code, close the handles | whatever process creation costs: page faults, disk reads of the image |
| `file_write_unbuffered`, `file_read_unbuffered` | MiB | one 1 MiB `WriteFile` / `ReadFile` at the next offset of an 8 MiB file opened with `FILE_FLAG_NO_BUFFERING` | NPF 400h on the AHCI registers, the disk interrupt |
| `tsc_cross_lp_monotonic` | roundtrip | this thread, bound to the first processor of the process affinity mask, and a helper that moves to each other processor of the mask in turn hand a token through one shared word (busy wait); each reads RDTSC and QPC after `LFENCE` on receiving it and compares them with the values the other published before handing over: A → B → A, the helper's processor change included. `status=unsupported reason=one_processor` with one processor | RDTSC 6Eh and the QPC read's exit per handover, above a hypervisor that intercepts them |
| `mem_random_chase` | access | one load of the next node's address; one node in each of 65,535 pages of a 256 MiB buffer (64-byte line `page mod 64` of the page), linked into one cycle in random order (fixed seed). All loads of a batch count as failed when the batch does not end on the node its load count leads to | none from the loads |
| `timer_wait_500us` | wait | `NtDelayExecution` with a relative timeout of 500 µs, no timer object, with a timer resolution of 1 ms requested (`timeBeginPeriod(1)`, `winmm.dll` loaded by the row, not linked) for the length of the row. A batch holds at least 8 waits. All waits of a batch count as failed when the batch took less than its waits × 500 µs, less 1 ms | HLT 78h while idle, timer device access |

### Rows that need a second processor

`tsc_cross_lp_monotonic` above and the five rows below. On one processor each is
`status=unsupported reason=one_processor`; the tools accept that only from a run whose header counts one
processor. They run last, after all the rows of earlier revisions.

| Row | Unit | One unit of work | Other processors meanwhile |
|---|---|---|---|
| `ipi_wake_pingpong` | roundtrip | the handover of `context_switch_same_vp`, but the helper is bound to the second processor of the process affinity mask and this thread to the first: each waits while the other runs, so a roundtrip is two wake-ups of another processor | idle, unless Windows has other work for them |
| `ipi_broadcast_flush` | op | `FlushProcessWriteBuffers` | each has a helper thread that reads one byte of a page without pause |
| `tlb_remote_protect` | protect | `VirtualProtect` of one page, alternately read-only and read-write. After the first call the row waits until every helper has faulted, after the second until every helper writes again; both waits are part of the unit | each has a helper thread that writes a cache line of its own in the page without pause |
| `tlb_remote_decommit` | decommit | commit one page of a reserved region, write it, decommit it. The unit holds all three, so it is not the cost of the decommit alone | the helpers of `ipi_broadcast_flush`; they do not touch this page, only the same address space |
| `vcpu_state_isolation` | ms, no ratio | see below; one batch of 3,000 ms (300 ms with `--quick`) | |

**How long a run takes.** In 208 kept passes and controls with up to 29 measured rows, the whole program took 3.5 to 16.4 s
(median 12 to 15 s). The rows for several processors add about 7 s by the rule above: seven batches of 40 to 80 ms plus
the calibration per row, and 3 s for `vcpu_state_isolation`. A slower board lengthens a row only where the row's
smallest batch then takes longer than 40 ms. Estimates from the kept rows, not measurements:

| Every unit costs | Rows of the kept passes | Rows for several processors | Together |
|---|---|---|---|
| as now | 22 s at most | 7 s | 29 s |
| 10 times as much | 34 s | 36 s, if every wake-up and every request waits 15.6 ms for a clock interrupt | 70 s |
| 100 times as much | 190 s | 36 s | 226 s |

Windows needed 27 to 32 s to the program's start in most kept boots and 213 s in the slowest. The slowest boot, the
last line and 15 s of holding make 454 s, so a runner limit of 600 s fits a board with two vCPUs. In that last case
batches are longer than 1 s and the tools refuse the run anyway ([Batch length](#clock-checks)). A helper that never
answers ends the run after two waits of `g_timeout_ms` (5 s each) and does not use up the limit.

**Late wake-ups.** A few late wake-ups do not show in a batch time, so `ipi_wake_pingpong` times every round with
one `QueryPerformanceCounter` read, which is part of the unit. Its line ends with `round_max_ticks=`,
`round_max_ns=` (the longest round of the timed batches), `round_bound_ns=1000000`, `rounds_late=` (rounds above
the bound) and `round_result=ok` or `late`. The bound of 1 ms lies between two times: a round of
`context_switch_same_vp`, on one processor above the hypervisor, took 41 µs (median of 48 kept timing passes), and a
thread whose wake-up got lost and that waits for the next clock interrupt of Windows waits up to about 15 ms. What a round
between two processors takes above the hypervisor has not been measured; if most rounds are late, the board is slow and
the bound says nothing about single ones. A late round does not fail the run, because the host can also have taken
the processor away: compare the count with the control's. The count alone does not find a lost wake-up: on a busy host
without the hypervisor, three runs of the row had 14, 194 and 76 late rounds, and a run in which one round in 20,000
was made 15 ms late had 22. The clock read weighs more above the hypervisor: in trial 299 one `qpc_read` took 2.98 µs
there and 15 ns in the control.

The tools show the late rounds of both arms in four places, and show nothing new for logs without the fields:

- `hvbench-workloads.*.csv` has the columns `rounds`, `rounds_late`, `round_bound_ns` and `round_max_ns`. They are empty in
  every other row and for an arm without the fields.
- Figures 7 and 8 put `*` behind the time of an arm with late rounds, and the note below the table gives the counts. If the
  counts do not fit, it names the CSV.
- `hvbench_results.py` and `hvbench_figures.py` print one line per arm on stderr, for example
  `LATE ROUNDS timing-pass hv: 2 of 3000 rounds of ipi_wake_pingpong above 1000000 ns, longest 1200000 ns`. Validation of a single
  hv log has the hv line only.
- The printed JSON and the manifest have the fields of every run under `wake_rounds`.

For a cohort the figures and the lines add up the runs of an arm and give the longest round of all; the CSV has one line per run.

`check` of `ipi_broadcast_flush` and `tlb_remote_decommit` is the number of failed calls, plus one for each helper that
read nothing during the batch. A helper reads and counts only, so it makes no exit of its own.

**`tlb_remote_protect` proves every taking.** A helper can go on only while the page may be written. When the main
thread takes the right away, each helper must run into an access violation of its own; the row counts them. A violation
proves that the helper met the new right on its own processor, not that it was interrupted: a helper that is suspended
during every taking gives the same counts. Only the exit rows of a profile pass show the interrupt. The row's line ends
with

| Field | Meaning |
|---|---|
| `protect_takes`, `protect_helpers`, `protect_faults` | takings, helpers and access violations; the tools require takings × helpers violations, half as many takings as units, and one helper for each other processor |
| `protect_failed` | `VirtualProtect` calls that failed |
| `protect_unseen` | helpers that did not fault, or did not write again, within 5 s |
| `protect_late_writes` | helper lines that still changed after the taking call had returned |
| `protect_same_processor` | violations that happened on the main thread's processor |

`check` is the sum of the last four and must be 0. After a `protect_unseen` the row stops with
`status=skipped reason=helper_not_reached` and the run fails. `hvbench-workloads.*.csv` has the first three fields as columns.
The time per unit is half of one round: take, wait for the faults, give, wait for the writes. It is not the cost of
`VirtualProtect` or of the message alone, and Windows' handling of the access violation is in it.

Up to revision `3b68f54` the row measured something else: the helpers only read, and Windows did not interrupt them. The
hypervisor's exit table of trial 320 showed it. Small runs on a workstation without the hypervisor (Windows 10.0.26200, one
helper bound to another processor, 200,000 units, repeated) found:

| Who writes the page after the right is given back | Interruptions of the helper per unit |
|---|---|
| nobody; the helper reads it | 0.000 |
| the main thread; the helper reads it | 0.50 |
| the main thread; the helper never touches it | 0.50 |

So the helper ran on its own processor and used the page, and every call changed the right, but Windows sent no message
unless the page had been written since. An inference that fits: the processor marks a page as dirty when it is written, and
"If PTE[D] is cleared to 0, software can rely on the fact that the page has not been written" (APM vol. 2, 24593 rev. 3.46,
section 5.4.2, physical page 621). Windows can then know that no processor holds a translation that allows writing. Times of
the row from before and after that revision are not comparable; the tools still read the old logs, whose lines have none of
these fields. `tlb_shootdown_protect` only reads as well and is a local call.

The rows do not show **how** Windows reaches the other processors. That it sends an interrupt is an inference:
the hypervisor offers no hypercall for it, and its CPUID leaf 8000_0008h answers EBX = 0, so the guest is not
offered the broadcast instruction INVLPGB (bit 3; APM vol. 3, 24594 rev. 3.39, physical pages 1725 and 1985). The
control's CPUID was not looked at.

**Was the other processor interrupted?** The exit rows of a profile pass answer this, and nothing in the control's log does.
An interrupt between two vCPUs leaves these exits, read from the firmware:

| Exit | On | Why |
|---|---|---|
| `0x400` (NPF) | the sender | its writes to the interrupt command register, which is emulated memory |
| `0x61` (NMI) | the receiver | the hypervisor makes a vCPU that is running guest code leave it (`firmware/stock_kick.h`) |
| `0x400` (NPF) | the receiver | its write to the end-of-interrupt register |

Look at `exits_per_unit` of `0x61` in `hvbench-exit-profile.csv`, and at the exits of the other vCPUs in `hvbench-vcpus.csv`.
Expected are one per unit and helper for `ipi_broadcast_flush` and `tlb_remote_decommit`, and one per two units and helper for
`tlb_remote_protect`, whose taking needs a message and whose giving need not have one. The architecture allows that: an entry
from which a restriction is removed needs no invalidation, because "current AMD64 processors" walk the tables again before
they report a page fault. After any other change it is unpredictable whether the old or the new entry is used until an
invalidation is performed (APM vol. 2, 24593 rev. 3.46, §5.5.3, physical pages 624 and 625). The helpers' access violations
add no exit of their own: a fault from the guest's page tables goes to the guest unless the hypervisor intercepts #PF
(15.25.7, physical page 1038), and this one does not (`firmware/stock_exit_policy.h`).

Seen, `0x61` per unit in the profile pass:

| Row | Trial 320 or 329, two processors | Trial 321, four processors |
|---|---|---|
| `ipi_broadcast_flush` | 0.83 (11,912 in 14,336 units) | 3.08 (22,113 in 7,168) |
| `tlb_remote_decommit` | 1.05 (15,083 in 14,336) | 3.06 (21,968 in 7,168) |
| `tlb_remote_protect` as it was, helpers that read | 0 in 1,835,008; vCPU 1 made no exit at all | 0.00001 (20 in 1,835,008) |
| `tlb_remote_protect` as it is, trial 329 | 0.53 (7,557 in 14,336); vCPU 1 made 44,309 exits | not measured |

A few `0x61` belong to no row: clock interrupts for another processor cause them too. A receiver that is already in the
hypervisor, or halted, is told without a `0x61`, so the count is a lower bound. That vCPU 1 is a helper's processor follows
from the order in which the firmware lists the processors and is an inference.

**State isolation.** `vcpu_state_isolation` binds one thread to each processor. Each thread loads the 15
general registers other than RSP, XMM0-XMM15, ST(0)-ST(7), MXCSR and the x87 control word with values no other
thread has, turns them in place for 32 blocks of 16,384 rounds, compares every register with what was
loaded and starts again with other values (`lab/guest/hvbench_state.asm`). Each block ends with one RDTSC or
CPUID. Meanwhile the main thread, bound nowhere, executes CPUID and RDTSC, touches fresh pages, changes a
page's rights and yields. The line ends with

| Field | Meaning |
|---|---|
| `state_checks` | loops compared, all threads together; the tools require at least one per processor |
| `state_gpr`, `state_sse`, `state_x87` | registers that came back wrong |
| `state_control` | MXCSR or x87 control words that came back wrong |
| `state_idle` | processors whose thread compared nothing or could not be started |

`check` is the sum of the last five and must be 0. The row is there because VMRUN and `#VMEXIT` exchange only
part of a processor's state: the lists of what they load and write back name RAX, RSP and RIP but no other
general register and no x87 or SSE register (APM vol. 2, 24593 rev. 3.46, sections 15.5.1 and 15.6, physical
pages 986, 987 and 991 of the combined PDF), and neither does the list of VMSAVE and VMLOAD (15.5.2, page 990).
The exception is a guest with SEV-ES, for which the processor switches them itself (15.35.8 and 15.35.9,
pages 1087 and 1088). It is enabled by bit 2 of VMCB offset 90h (15.35.2, page 1082; Table B-1, page 1245), and this
hypervisor writes 1 there, which is nested paging alone. The rest is the hypervisor's work, for each vCPU.
*Does not prove:* anything about YMM or upper vector state, debug registers, segment bases or other state
that is not listed here; which side lost a value, because Windows also saves and restores these registers
when it switches threads; and a clean result does not show that a mix-up would be found on this board. The host
test shows that the loop reports one changed bit of each of the four kinds. At the loop's own RDTSC and CPUID exits
RAX, RBX, RCX and RDX are not covered: CPUID writes all four and RDTSC writes EDX:EAX (APM vol. 3, 24594 rev. 3.39,
physical pages 1498 and 1769), so the loop keeps their values on the stack across both. A mix-up of RBX or RCX at an
RDTSC exit is therefore not seen there. At an exit during the rounds the four hold values that are compared.

`mem_random_chase` and `timer_wait_500us` run after all the rows that were there before them, whose names,
indices and order are unchanged, so their results stay comparable, with two qualifications. `process_spawn` starts `hvbench.exe` itself, and the program grew with the two rows. Built with `cl` 19.50.35729 it is 1,024 bytes larger on disk than at revision 87511b0 (virtual sizes: `.text` +1,056 bytes, `.rdata` +128, `.data` +160, `.pdata` +48, `.reloc` +24), with the same image size in memory and the same imports, so a `process_spawn` difference across this revision is between two slightly different child programs. The assembly loops of `cpuid_leaf0`, `cpuid_leaf1`, `rdtsc_lfence` and `rdtscp` moved by the same 1,056 bytes and now start at another offset within a 64-byte line; whether that changes their times was not measured. The five processor rows made the program larger again; by how much, and what it changes, was not measured. The whole-run totals of a profile
pass (the serial end table) include every added row and are not comparable with the totals of earlier
revisions.

`timer_wait_500us` requests the 1 ms resolution and does not check what it gets: waits that each end on
a slower tick, about 15 ms, are a clean result. Read its time per wait without the hypervisor before
using its ratio.

Bounds of the two rows: `mem_random_chase` holds one 256 MiB buffer and a
256 KiB table of its visiting order, both allocated for the row and released after it; no two large
buffers of the program exist at once, so the largest amount one row holds is 256 MiB and 256 KiB.
Calibration doubles the unit count until a batch takes `--target-ms`, up to 2^28 loads or 256 waits
per batch, and `--batches` such batches follow. With the default options a calibrated batch is
therefore 40 to about 80 ms and the seven batches of a row take under a second, unless single loads or
waits are far slower than that calibration assumes. The buffer's setup (one write to each of 65,535
pages) comes on top, outside the profile window.

The file rows exclusively create `hvbench-file.tmp` beside `hvbench.exe`. An existing file makes
setup fail; it is never replaced. Setup writes and flushes all eight blocks. The two rows share
the handle, flushing before reads; each read checks the block index. Closing the handle after the
read row or at program exit deletes the scratch file. `FILE_FLAG_WRITE_THROUGH` is not set.
A failed child launch, wait, exit status or thread handoff stops that row and fails the run.

**Waits between threads.** Every wait for a helper thread or a killed child ends after 5 s. A row can need two of them,
one for an answer and one for the helper's end, and then fails after about 10 s. A helper that has
not ended 5 s after it was told to is stuck, for example because its wake-up got lost. Its row is then
`status=skipped reason=helper_stuck`, no further row starts, and the run ends with `result=FAIL`, its end markers
included. The program writes `HVBENCH_ROW v=1 workload=<name> index=<N>` and flushes it to disk before each row's
setup. If the machine is stopped in the middle of a row, the last such line names it, and the refusal of the
truncated log quotes it. Logs from before this line have none and are read as before.

Rows without a ratio:

| Template row | Program row | What it is |
|---|---|---|
| `mem_first_touch_large_page` | same name, unit page | like `mem_first_touch_4k` with `MEM_LARGE_PAGES`; needs `SeLockMemoryPrivilege`. Without it the row is `status=unsupported reason=large_pages_error_1300`. 1300 is `ERROR_NOT_ALL_ASSIGNED` from `AdjustTokenPrivileges`: the token of the account that runs the benchmark does not hold the privilege. An account gets it from the guest's "Lock pages in memory" user right; enabling a privilege cannot add one the token lacks, and granting that right would change the guest's security policy, which the benchmark does not do, so the row stays unsupported. Windows zeroes large pages when it allocates them, so the timed write takes no demand-zero fault |
| `hypercall_ping` | same name, unit request | one diagnostic-wire exit-count request (slot 32): a CPUID exit (VMMCALL exit with `--vmmcall`) plus one serial receipt line. `status=unsupported reason=no_hypervisor` in the control |
| `idle_exit_profile` | `idle_sleep`, unit ms | one `Sleep(1000)` (`Sleep(100)` with `--quick`); Figure 7 shows exits/s when a profile window is available |

An unsupported row is reported with its reason and does not fail the run. The tools account for it and
give it no number. A large-page allocation can also fail during calibration or timing, even after
one page succeeded. The row then reports the allocation error without partial measurements.

Template rows the program does not have:

| Rows | Why |
|---|---|
| `mem_seq_read` | it would repeat `mem_bandwidth_read_64mib` (next table) |
| `file_read_unbuffered_v2`, `file_write_unbuffered_v2`, `mem_random_chase_v2`, `mem_dense_chase_64mib_v2`, `mem_dense_chase_256mib_v2` | nothing says what the second version changes (next table) |

The templates give each row of the next table a name and a unit and nothing else, and the journal only
lists these rows as not implemented ([trial 240](../../journal/trials/240.md)). The definitions below
are therefore ours.

| Row | Unit | Looks like | What it would measure, and the difference | In the program |
|---|---|---|---|---|
| `mem_seq_read` | page | `mem_bandwidth_read_64mib` | every 64-bit word of the next page read in address order: the same loop as `mem_bandwidth_read_64mib` with another divisor | no: duplicate |
| `mem_random_chase` | access | `mem_dense_chase_*` | a dependent load from another page each time, while only one 64-byte line of each page is used (about 4 MiB of lines in 256 MiB). The dense rows use every line | yes |
| `mem_random_chase_v2` | access | `mem_random_chase` | nothing says what the second version changes | no |
| `mem_dense_chase_64mib_v2` | access | `mem_dense_chase_64mib` | nothing says what the second version changes | no |
| `mem_dense_chase_256mib_v2` | access | `mem_dense_chase_256mib` | nothing says what the second version changes | no |
| `file_read_unbuffered_v2` | MiB | `file_read_unbuffered` | nothing says what the second version changes | no |
| `file_write_unbuffered_v2` | MiB | `file_write_unbuffered` | nothing says what the second version changes | no |
| `timer_wait_500us` | wait | `timer_wake_500us` | `timer_wake_500us` arms a waitable timer (high-resolution where Windows offers one) and waits on the object. This row blocks the thread with a timeout and no timer object, at a 1 ms timer resolution | yes |

## Clock checks

Every time in this benchmark is a difference of two clock reads. A clock that steps back, stops or
runs at the wrong rate gives a wrong time without any call failing. The program checks its clocks and
fails the run (`result=FAIL`) on the faults of checks 1, 2 and 4 and on the reference bounds of check 3;
the rule that the guest TSC runs at one rate in every profile window (check 3) is applied by
`hvbench_results.py` only. The tool refuses the log naming each fault. A program that makes these checks
says so with `clock_proof=1` in `HVBENCH_RUN`; such a log must carry every field below or it is refused,
and a log without the marker that carries one of them is refused as well. A log without the marker
(earlier revisions) is read under the earlier rules, and its accepted summary says
`"clock_proof": "not recorded"`; the pair and cohort manifests and their printed JSON state the clock
proof of every run of every arm (`runs.<arm>[n].clock_proof`).

**Ordering.** `HVBENCH_RUN` records `lfence_serializing` (CPUID Fn8000_0021_EAX[2]) and `tsc_invariant`
(CPUID Fn8000_0007_EDX[8]) as `1`, `0` or `unknown`; a leaf is read only when CPUID Fn8000_0000_EAX
lists it. Under the lab hypervisor `tsc_invariant` is always 0, because its virtual CPU answers a zero
Fn8000_0007 EDX, and `lfence_serializing` is the flag of the processor below. Logs of images whose
virtual CPU still ended at leaf 8000_0008h read `lfence_serializing=unknown` there. Neither
field limits that arm: every RDTSC there is an intercept, and the guest TSC is 25 times the
hypervisor's reference by construction. In the other arm both must be 1 for the TSC comparisons below
to hold. The tool carries both into the summary and does not judge them. What
orders each comparison (AMD APM vol. 3, 24594 rev. 3.39: LFENCE p. 221, RDTSC p. 443, RDTSCP p. 445):

| Comparison | Earlier read | Later read |
|---|---|---|
| `rdtsc_lfence` sample against its predecessor | `LFENCE; RDTSC` | `LFENCE; RDTSC` |
| `rdtscp` sample against its predecessor | `RDTSCP` | `RDTSCP`, which waits for all earlier instructions to execute |
| harness TSC chain, first sample against the read before the loop | `LFENCE; RDTSC; LFENCE` (harness) | `LFENCE; RDTSC` (harness or loop), or `RDTSCP` |
| last sample against the read after the loop | the loop's last read | `LFENCE; RDTSC; LFENCE` (harness) |
| harness QPC read against a harness TSC read next to it (batch, run, window) | the earlier of the two | the later; the harness TSC read is fenced on both sides, so a QPC read before it samples first and one after it samples after |
| QPC chain, QPC samples and edges | `QueryPerformanceCounter` | `QueryPerformanceCounter` (above the lab hypervisor an I/O intercept of the ACPI PM timer) |
| cross-processor handover | publisher: `RDTSC`, then stores and a locked exchange | receiver: the load that sees the token, `LFENCE`, `RDTSC` |

Above the lab hypervisor every RDTSC is an intercept whose value the hypervisor computes from its
reference sample at that exit, so there the TSC comparisons test that computation. In the other arm
they rely on LFENCE being dispatch serializing, which the run header records.

1. **Within a batch (clock rows).** `qpc_read`, `rdtsc_lfence` and `rdtscp` sample one clock in a loop.
   Each batch counts, and the line prints summed over the timed batches: `clock_backward` (a sample
   below its predecessor), `clock_early` (the first sample below the harness read just before the
   loop), `clock_late` (the last sample above the harness read just after it) and `clock_stalled` (the
   last sample not above the first although the batch lasted at least two ticks of that clock). The
   length of the batch is taken from the other clock's harness reads around it, and the sampled
   clock's rate from a lower bound over the harness reads since the run began. That assumes the ratio
   of the two clocks' rates is the same over the run as during the batch (a constant-rate TSC; see
   **Ordering** for what `tsc_invariant` says in each arm). Until the sampled clock has advanced by
   more than one tick since the run began, the rule makes no claim; a clock that never advances over
   the whole run is caught by
   the chain's run spans (`run_qpc_ns`, `run_tsc_cycles` above 0), one that stops after advancing is
   caught here. Two ticks, not one: the samples cover less than the batch (above the hypervisor they
   miss the two harness exits around the loop, which is several ticks). A QPC tick is
   1/`qpc_hz` s; equal neighbouring samples are not a fault. `check` is the sum. *Proves:* inside each
   batch the clock never went back, and it advanced across a batch that lasted two of its ticks.
   *Does not prove:* anything between batches or about the rate.
2. **Chain (harness reads).** Every QPC and RDTSC read the harness makes must be at least the previous
   harness read of the same clock, across batch and row boundaries: four around each batch,
   calibration included; eight per profile window (QPC and RDTSC before and after each of its two
   requests); four around each of the two `LATCH_TOTAL` requests; three at each end of the run (outer
   TSC, QPC, TSC, and the reverse); and four
   around the profile reader. `HVBENCH_END` prints `clock_reads`, `qpc_backward` and `tsc_backward`;
   both counts must be 0, `run_qpc_ns` and `run_tsc_cycles` must be above 0, and `clock_reads` must
   reach what the batches and windows imply. *Proves:* the two clocks never went back between any two
   reads of the harness. *Does not prove:* their rate; a clock that stands still during one batch
   only, outside a clock row, passes the chain.
3. **Reference (profile pass of the hypervisor arm only).** For each row's window the hypervisor
   reports `ref_100ns`: its reference clock (the outer partition reference counter, 100 ns units)
   sampled at the `#VMEXIT` of the MARK request and at the `#VMEXIT` of the LATCH_DELTA request that
   close the window. The guest reads QPC then RDTSC just before each of those requests and RDTSC then
   QPC just after it, and prints `guest_qpc_span` (QPC before the MARK to QPC after the LATCH_DELTA),
   `guest_qpc_mark` and `guest_qpc_latch` (QPC across each request), `guest_tsc_span` (the same outer
   bracket in RDTSC), `guest_tsc_inner` (RDTSC after the MARK to RDTSC before the LATCH_DELTA),
   `tsc_per_ref` = `guest_tsc_span` / `ref_100ns`, `ref_check`, and the slack the upper bound allowed
   in that window (`ref_slack_ns`, and `ref_slack_frac` as a fraction of the reference span). The
   `__at_end__` line carries the same comparison over the whole run, from the guest read before the
   `LATCH_TOTAL` of `__at_start__` to the one after the `LATCH_TOTAL` of `__at_end__` against the
   reference span between their two exits (`run_guest_qpc_span`, `run_guest_qpc_start`,
   `run_guest_qpc_end`, `run_ref_100ns`, `run_ref_check`, `run_ref_slack_ns`, `run_ref_slack_frac`).
   The summary carries the widest window slack and the whole-run slack.

   *What the reference is.* In the hypervisor arm the guest's TSC is 25 times the same reference
   sample (`firmware/stock_cpu_exit.h`, `stock_tsc_base`) and the guest's QPC is the ACPI PM timer
   computed from it (`firmware/stock_pei_ports.h`). So this check tests the hypervisor's clock
   arithmetic and the guest's read path against the reference, not the reference against another
   clock. The TSC-rate rule can fail only on that arithmetic or on a guest write to the TSC.
   *Proves:* over every window and over the whole run the guest's QPC followed the reference within
   the bounds below, and the windows' intervals for the guest's TSC ticks per reference unit share a
   common rate (on the bench, trial 268: 24.9639 to 25.0371). *Does not prove:* anything in
   the timing pass or the no-hv arm (no reference there), or the reference clock itself, which is the
   outer hypervisor's.
   - **Lower bound.** Both hypervisor samples lie inside the outer bracket, so
     `guest_qpc_span` ≥ `ref_100ns` − (one QPC tick + one reference unit), the two read quantizations.
     A shorter span (`ref_check=slow`) means the guest's QPC ran slower than the reference.
   - **Upper bound.** The span exceeds the reference span by the time from the first guest read to the
     MARK's sample plus the time from the LATCH_DELTA's sample to the last guest read. Each of these
     lies inside the guest's own QPC bracket of that request, so
     `guest_qpc_span` ≤ `ref_100ns` + `guest_qpc_mark` + `guest_qpc_latch` + 3 QPC ticks + one reference
     unit (one quantization for the outer span and one for each bracket). What a QPC bracket holds: the
     tail of the QPC read before the request, two RDTSC reads of the guest (above this hypervisor two
     RDTSC exits, 6Eh), the head of the QPC read after it (the ACPI PM timer read's I/O exit, 7Bh), and
     one wire request, which is one CPUID exit whose dispatch copies the profile table (MARK) or builds
     the window's row table (LATCH) and then writes one `HV:WIRE` receipt line (five 16-digit fields,
     114 characters) to the serial port, after the reference sample. Neither request asks for NOTE or
     DUMP output. An interrupt inside a bracket, or the thread being descheduled there, widens the
     bracket and with it the bound; the bound is measured per window, not assumed. A longer span
     (`ref_check=fast`) means the guest's QPC ran faster than the reference.
   - **Tolerance in words.** A correct guest's span already exceeds the reference span by the time
     from the first guest read to the MARK's sample and from the LATCH's sample to the last guest read,
     about one wire request each, so a guest QPC that runs slow by less than that is not seen by the
     lower bound either. An error in either direction is caught only beyond the slack the line prints
     (`ref_slack_ns`, `ref_slack_frac`; `run_ref_slack_ns`, `run_ref_slack_frac` for the whole run). On
     the bench (trial 268) that slack was 3.00 to 3.17 ms per window and 3.06 ms over the whole run
     (0.022 % of 13.98 s): a 1 % error is caught over the whole run. Per window the slack is about
     1.1 % of a 280 ms window (a default row: 7 batches of at least 40 ms), so a 1 % error is caught
     only in windows of about 320 ms or longer. The windows of trial 268 last 71 ms to 1.01 s; in the
     shortest, the capped `mem_first_touch_4k` row, about 4 % is the limit. A 40 ms or `--quick`
     window catches less.
   - **TSC rate.** Each window bounds the guest's TSC ticks per reference unit to
     [(`guest_tsc_inner` − 1) / (`ref_100ns` + 1), (`guest_tsc_span` + 1) / (`ref_100ns` − 1)]: the inner
     bracket lies within the reference span, the outer one contains it. The tolerance is that interval,
     taken from the window's own brackets; no rate is assumed. The tool refuses the run when no one rate
     lies in every window's interval; the program does not apply this rule. The accepted summary prints
     the common range as `tsc_per_ref`.
4. **Cross-processor (`tsc_cross_lp_monotonic`).** This thread, bound to the first processor of the
   process affinity mask, and a helper thread hand a token back and forth through one shared word; the
   helper binds itself to each other processor of the mask in turn, one per roundtrip. Each value read
   on receiving the token (RDTSC after `LFENCE`, then QPC) must not be lower than the value the other
   thread published before the handover. `check` (kind `clock`) counts the violations of both
   threads and both clocks. A handover that does not come back within 5 s adds one fault and stops the
   row (`status=skipped`), and the run fails. *Proves:* RDTSC and QPC are monotonic between the first
   processor and each other processor of the mask, at handover granularity. *Does not prove:* pairs
   of processors that do not include the first one; a lag of a later processor smaller than the time
   the helper takes to rebind to it, because the handover to that processor includes the rebinding
   (with two processors the limit is one handover); processors outside the process affinity mask or
   outside the first processor group (a 64-bit mask); differences smaller than one handover, or
   between reads not ordered by a handover; anything on a guest with one processor, where the row is
   `status=unsupported reason=one_processor` (the tool accepts that only from a run whose header
   counts one processor).
5. **Each row's QPC span against its TSC span.** The reported times come from QPC, so the fault that
   matters is a QPC that stands still or runs slow during a batch while the TSC runs. A batch reads
   QPC, TSC, the work, TSC, QPC, so its TSC interval lies inside its QPC interval. The run reads TSC,
   QPC, TSC, the rows, TSC, QPC, TSC; `HVBENCH_END` prints the outer TSC span as `run_tsc_outer`, and
   the run's QPC interval lies inside it. Without the hypervisor a difference of two reads is within
   one tick of the true span. Above the lab hypervisor both clocks are computed from the reference
   sample taken at each read's exit (the TSC in steps of 25), so there the containment holds exactly
   by the order of the reads and the TSC's one-tick terms only add room; the QPC is still a floor of
   the reference, so its one tick per batch and the minus one on the run's QPC count are needed there
   too. With r the QPC ticks per TSC tick,
   assumed constant over the run (a constant-rate TSC; see **Ordering** for `tsc_invariant`):
   - run: r > r_low = (P − 1) / (`run_tsc_outer` + 1), P the run's QPC ticks, taken as the fewest that
     `run_qpc_ns` (printed to the nearest ns) can stand for;
   - row of n timed batches: `qpc_ticks` > r × (`tsc_cycles` − n) − n.

   `hvbench_results.py` refuses every measured row of a marked log, both arms and both passes, whose
   `qpc_ticks` ≤ r_low × (`tsc_cycles` − n) − n, in exact integer arithmetic. The tolerance has three
   terms: n × (1 + r) QPC ticks of quantization; the row's share of the time between the run's outer
   and inner reads (r_low is lower than r by that share); and, usually the largest, the time between each
   batch's QPC reads and its TSC reads, which lies inside the row's QPC span and not in its TSC span.
   A QPC that loses less than the sum is not caught. Quantization and end gaps are small: without the
   hypervisor (10 MHz QPC) one to two ticks for a 40 ms batch and for a 1 s row; above the lab
   hypervisor (3.58 MHz QPC) about 3 ticks for one 40 ms batch and about 44 ticks for a 1 s row, taking
   the end gaps as up to 1.2e-5 of the run as in the earlier logs; a thread descheduled between the
   outer and inner reads adds up to that time's share of the run. The gaps inside each batch are not
   bounded by the program: in the logs of trial 266, under the hypervisor, they were 5 to 53 µs per
   batch in rows with exits and 0.2 to 0.8 ms per batch in rows without exits (cause not established),
   so a loss smaller than that is not caught in those rows. The summary's `margin_qpc_ticks`
   (`rows_qpc_against_tsc`) shows the room left in the tightest row (trial 268: 31.6 ticks under the
   hypervisor, 16.2 in the control). The program does not apply this rule.

   *Still not checked:* a TSC that stands still while QPC runs (the row's TSC span is then shorter,
   which this one-sided bound allows); both clocks standing still together; and logs without the
   marker, which have no outer reads. Over the earlier logs of this bench (no marker, so no rule runs
   on them), using the run's inner TSC span in place of the outer one, rows of the no-hypervisor arm
   stay within that tolerance, and the `idle_sleep` row of the hypervisor arm exceeds it by up to
   44 ticks (12 µs) — the end gaps the inner span leaves out.

**Gate.** No timing claim for more than one processor until `tsc_cross_lp_monotonic` passes under the
hypervisor on a guest with several processors. The row is unsupported on a guest with one processor. It
counted no fault above the hypervisor in [trial 320](../../journal/trials/320.md) on two and in
[trial 321](../../journal/trials/321.md) on four; a run needs its own. The control's result says nothing
about the hypervisor. The image that must make the row fail is `clock-fault-cross`: programs on its second
virtual processor read a TSC that is 1 ms late.

The host simulator (`lab/tests/hvbench_wire_test.c`) replaces the assembly loops and counts backward
samples itself (for `rdtscp` only without the simulated hypervisor, where the row is measured; no case
feeds it a backward sample). The compares in `hvbench.asm` execute in every real run; their backward
branch is exercised only by a boot of the firmware's `clock-fault` image (`firmware/stock_clock_fault.h`,
build word `clock-fault`), and only in the `rdtsc_lfence` loop: that image alters RDTSC values, and
RDTSCP is not offered under the hypervisor. No test or image feeds a backward sample to the `rdtscp`
loop. The QPC faults of the simulator go through `work_qpc`, whose compare is the program's own C code.

**Batch length.** Keep a batch at or below **1 s**, which means `--target-ms` at or below 500: calibration
doubles the work, so a batch can last up to about twice the target. The default of 40 ms is far below
that. The board gives a guest its clock interrupt when the guest exits. A program that only computes does
not exit, so on an image without the forced exit Windows gets no clock interrupt for the whole batch. In
[trial 306](../../journal/trials/306.md) batches of 2.6 s made its performance counter go backward twice in
one run; with the forced exit it did not. The longest batch of the pairs of [trial 299](../../journal/trials/299.md),
0.37 s, did no harm. Lengths between the two have not been tried. The limit has a reason but no
measurement behind it: Windows reads a 24-bit timer there that wraps after 4.69 s, and 1 s is less than a
quarter of that.

`hvbench_results.py` refuses a longer target, or a row with a longer batch by either clock, from an image
whose `HV:CFG:` line does not show the forced exit (bit 8 of `MASK`). A log without that line is treated as an
image without it. The control is not limited, and neither are `idle_sleep`, which sleeps, and
`vcpu_state_isolation`, whose threads exit after every 16,384 rounds. `release` and `bench` have the
forced exit on one vCPU and on several, unless they were built with `-forced-exit`.

Choices the templates leave open, made here and recorded in the log where they can differ: buffer sizes
of 64 MiB where the row name gives none, the 8 MiB file, the 10 s due time of `timer_arm_cancel`, the
256 MiB and one node per page of `mem_random_chase`, the 1 ms resolution of `timer_wait_500us`, and
the timer kind. `timer_arm_cancel` and the `timer_wake_*` rows use a high-resolution waitable timer where Windows offers one, otherwise
one that expires on the clock tick; `HVBENCH_RUN` says which (`timer=high_resolution` or
`timer=clock_tick`).

## 1. Build

From the repository root on a Windows host with the x64 MSVC build tools and the staged stock inputs
that every `l1-stock-uefi` build needs (`build\w01\`, `build\w01_pin.h`, `build\tools\`):

```bat
firmware\build.cmd l1-stock-uefi release
firmware\build.cmd l1-stock-uefi bench
lab\guest\build_hvbench.cmd
```

| Command | Output | Pass | Contents |
|---|---|---|---|
| `... release` | `build\hv-l1-stock-uefi-release.iso` | timing | `/O2`, all optional diagnostics off, including `boot` and the exit profile |
| `... bench` | `build\hv-l1-stock-uefi-bench.iso` | profile | `release` with the C exit profile (`HV_WITH_EXIT_PROFILE=1` for `cl`; the assembly stub is unchanged) |
| `build_hvbench.cmd` | `build\hvbench.exe` | | guest program, static CRT, no driver, no installer |

Both images run one vCPU for each processor of the virtual machine, and their `HV:CFG:` line says `SMP=2`:
the control needs as many processors. For a pair on one vCPU of a larger machine add the build word `-smp` to
both (`firmware\build.cmd l1-stock-uefi release -smp`, `... bench -smp`). The images are then
`build\hv-l1-stock-uefi-release-smp0.iso` and `build\hv-l1-stock-uefi-bench-smp0.iso` and say `SMP=0`.
`hvbench.exe` is the same program.

The presets, the per-component switches and the image names are described in
[`lab/README.md`](../README.md#stock-board-build-configuration). Every image prints its configuration
as its first serial line, `HV:CFG:...`; quote that line in the record of a run. The pairs of earlier
records used `debug profile-off` (timing) and `debug` (profile). Both `/O1` images still build
under the same names, with every diagnostic component other than the profile enabled in both.
`release` and `bench` both keep `HV:CFG`, wire receipts and terminal errors. Both have the forced
exit by default, so `MASK` and `DEF` have bit 100h in both. `MASK` of the profiling pass has bit 80h,
the exit profile, as well; the lines of the two passes differ in nothing else. Neither
prints the optional NPT plan or SMP roster.

Both outputs are reproducible: given the same sources, staged inputs and toolchain,
`build\L1STOCKUEFI-<tag>.EFI` and `build\hv-l1-stock-uefi-<tag>.iso` have the same bytes from any
checkout directory and at any time, so each is identified by the SHA-256 of the whole file.
`firmware\build.cmd` links with `/Brepro`, and `firmware\pack_iso.py` writes one
fixed time into every FAT and ISO 9660 time field and takes the FAT volume serial from the EFI's
SHA-256. The link map is `build\L1STOCKUEFI-<tag>.map`. To check after a change to the build or the
packer, with `build\tools`, `build\w01` and `build\w01_pin.h` staged:

```bat
python lab\tests\reproducible_image_test.py
```

It builds the stock images in two scratch directories at least two seconds apart, requires equal EFI
and ISO hashes and prints them, and requires the comparison to differ once `/Brepro` is taken out of
the build and once the fixed time is taken out of the packer.

Equal hashes hold for one toolchain version. Another compiler, linker or assembler version gives
other bytes from the same sources: on one host, `cl` 19.50.35729 and 19.51.36246 give two different
sets of images, each of which repeats. `build.cmd` requires no version. It uses the newest installed
toolset, or the one already on `PATH` when it is run from a developer prompt, and prints what ran.
Every build writes that beside the ISO as `build\hv-l1-stock-uefi-<tag>.iso.build.txt`: the command, the
version line of `cl`, `link` and `ml64`, the packer's Python, pycdlib and pyfatfs versions, and the
SHA-256 and size of `W01CODE.FD`, `W01VARS.FD`, `w01_pin.h`, the EFI and the ISO. Keep it with the ISO
hash; a hash without it cannot be traced to a toolchain. Nothing of it is written into an image.

Record the SHA-256 of each ISO with the serial log of the boot that used it: a `--no-profile` guest log
cannot tell which image it ran above.

The profile-off image carries no profile code. The entry stub (`firmware/stock_switch.asm`) has none in
either build: both assemble it without a profile switch, and all accounting is C code around the call.
To compare the image, or any image, with another build, compare whole files or whole
sections. Since the build links with `/Brepro`, the PE link time stamp, the stamps and the 32-byte
record of the debug directory, and with them the PE checksum, no longer hold the time of the build: the
linker computes them from what it links, so they are equal in two builds of the same thing and differ
as soon as any other byte does. The comparison "every byte outside the time stamps and the checksum"
applies only to images built before that.

Build both images and `hvbench.exe` and run the result tools from one clean revision. The program names its own in
the field `rev=` of every `HVBENCH_RUN` line: the first 12 or more hex digits of the commit, `-dirty` behind them when
the program's sources differed from it, or `unknown` when it was built outside a checkout. The tools print it as `rev`
and refuse arms that differ, but they cannot know which commit was meant: compare it with the checkout. Before a boot,
check the image hashes against the build records and compare the tool and staged input versions.
Keep the revision and all three SHA-256 hashes. Match each runner receipt and serial configuration
to the intended pass. Stop on a swapped image or an unexpected mask, even if the guest log validates.

## 2. Stage the guest

Staging is done while the guest Windows image is booted without the hypervisor.

| Item | Value |
|---|---|
| File | `build\hvbench.exe` |
| Destination | `%USERPROFILE%\hvbench\hvbench.exe` of the guest's auto-logon user |
| Timing pass command | `"%USERPROFILE%\hvbench\hvbench.exe" --no-profile "%USERPROFILE%\hvbench\hvbench-timing.log"` |
| Profile pass command | `"%USERPROFILE%\hvbench\hvbench.exe" "%USERPROFILE%\hvbench\hvbench-profile.log"` |
| Control command | `"%USERPROFILE%\hvbench\hvbench.exe" "%USERPROFILE%\hvbench\hvbench-nohv.log"` |
| Logs | the path given on the command line; one file per pass, in `%USERPROFILE%\hvbench\` |

**Carrier of the wire.** A request is a `CPUID` unless `hvwire.exe` or `hvbench.exe` is given `--vmmcall`
(`hvwire.exe [--vmmcall] [log-path]`), for a hypervisor that `CPUID` does not reach. Without a hypervisor
`VMMCALL` raises `#UD`, which both programs report as they report no hypervisor; so is a VMM that consumes
the instruction and leaves the request's sentinel in R10. `HVBENCH_RUN` records the choice as
`wire_by=cpuid|vmmcall`. Give the control command and both pass commands the same: the tools refuse arms or
passes that differ, and in a profile pass they look for the `hypercall_ping` requests under that
instruction's EXITCODE. A log without the field was written by a program that used `CPUID`.

**The in-place image** (`firmware\build.cmd inplace`) takes the running machine over: Windows starts from its
own disk and keeps the machine's devices. Give all commands `--vmmcall`. That image has no exit profile, so
there is a timing pass and a control and no profile pass. The tools know the form by any line `HV:IP:...` on
the serial log, for the emulated board prints none, and then judge by these rules:

- The number of processors is that of the `HV:IP:JOIN:` lines plus one. The `SMP=0` of its `HV:CFG:` line is
  about the emulated board.
- An answer to an exit-count request is the count of the processor that was asked. The program is not bound to
  one, so the counts need not rise. That the receipts are those of this run, all of them and in order, is
  shown by their number and their sequence numbers, by the first and the last count, which both logs hold,
  and by the retire behind the last. The values between the first and the last are not checked.
- `HV:IP:STOP=` and `HV:IP:RESET=` end the run.
- The runs of an arm have the same `BYTES=`, the size of the image, on the line `HV:IP:START:`. Two builds of
  one size and one configuration are not told apart: compare the SHA-256 of the image.
- Figure 7 says that the arms have the same devices but for the port of the hypervisor's log, which is a model,
  or, with a line `HV:IP:HIDE:DEVICES=`, that PCI devices are hidden from Windows.
- Figures 7 and 8 say that CPUID, RDTSC and maskable interrupts are not intercepted, and that there is no
  Figure 9.

In place, `hv_exits_start` and `hv_exits_end` are no measure of the exits of a run: the two answers can come
from two processors. Without a profile pass, give `hvbench_figures.py` the timing logs as `--hv-log` and
`--serial`. It then writes Figures 7 and 8 and two CSV files.

Use the bench runner for the whole pair. Give the control the same vCPU count and memory as the
guest above the hypervisor, or record the mismatch. For a guest with several vCPUs the tools refuse a
control with another number of processors. A guest with one vCPU is accepted with a larger control, as
in the kept pairs, if its image was built with `-smp` or `+smp`. With `SMP=2` it is refused: Windows did not find the
other processors, or the virtual machine has one and the control needs one too. The manifest and the printed JSON name every difference of processors or memory under
`arm_mismatch`, as `[hv, nohv]`; up to 1/64 of the memory, which the hypervisor and the firmware keep, is none.

1. On the installation boot, check the original logon script byte for byte, stage the executable and
   run `--quick` as a smoke test only. Arm the control command at the end of the logon script.
2. Boot without the hypervisor again for the control. Run all three commands at the same point in
   logon, after `hvwire.exe` exits. A concurrent client can replace the session and invalidate the run
   (`status=session_replaced`). Wait for `hvbench.exe` to exit before collecting the control log.
3. Arm timing, boot `release` and capture serial through the benchmark's own end marker (section 3)
   and the post-receipt hold. On the next direct boot, wait for the armed command to exit, collect
   the timing log and arm profiling. Repeat with `bench` and a separate serial log.
4. Restore the original script on the final direct boot, including after a failed pass. Require a
   byte comparison (`fc /b`), exactly one `ARMED receipt-original.cmd` acknowledgement, guest command
   exit 0 and a confirmed shutdown without a hard stop. A successful host command alone does not
   establish restoration. If the state is uncertain, reconcile the receipts before another boot.

`hvbench.exe` appends to its log. The run of the armed line in the boot without the hypervisor appends
an `arm=nohv` run to the pass log. Do not use that run as the control. The tools select the `arm=hv`
run from the pass log and take the control from `hvbench-nohv.log`. A log copied while a run is
still going ends in a run without `HVBENCH_END` and is refused as truncated. A pass that is repeated
into the same file needs `--hv-index N` (0-based among the `arm=hv` runs), so delete the pass log before
repeating a pass. A log that cannot be opened makes `hvbench.exe` exit 1 before it sends anything to the
hypervisor. Because the log grows, the hash of the file does not name a run; see
[Run identity and provenance](#run-identity-and-provenance).

## 3. Serial markers

Every diagnostic-wire request prints one receipt line on the hypervisor's serial port:

```
HV:WIRE:RCX=<request>:R10=<disposition>:RAX=<reply>:CPL=...:CR3=...
```

A board with several vCPUs ends the line with `:V=<vCPU>`, the one that made the request. The program is
not bound to a processor, so the receipts of one run can name different vCPUs; the tools read them all.

`R10=4856523341435054` is ACCEPTED. A pass is complete when its last two receipts are out, in this
order, with nothing but other serial text between them:

| Pass | Lines that end it |
|---|---|
| timing | an accepted exit count `HV:WIRE:RCX=80...:R10=4856523341435054:RAX=<exit count>`, then `HV:WIRE:RCX=3000000000000001:R10=4856523341435054:RAX=0000000032535348` (retire). The sequence number in that count's `RCX` is 2 plus the requests of the `hypercall_ping` row, so it differs between runs |
| profile | `HV:XPROF:BEGIN:V=0000000000000002:MARK=0048564245454E44:...` (`V=0000000000000004` on a board with several vCPUs) through `HV:XPROF:END:ROWS=...` (the end-of-benchmark table, with its `HV:XPROF:FAST:N=...:C=...` line), then an accepted exit count `HV:WIRE:RCX=80...:R10=4856523341435054:...`, then the retire line above |

The retire is sent only after the guest log, `HVBENCH_END` line included, has been flushed to disk, so
start the post-receipt hold at that retire. A watcher must not take any of these for the end:

- `hvwire.exe` at logon prints establish, a first exit count (`RCX=8000001000000000`) and the same
  retire line. A retire that does not directly follow the pass's own final count is not the end. With
  one `hvwire.exe` run at logon, the pass's retire is the second accepted retire line of the boot.
- The `hypercall_ping` row prints accepted exit counts in mid-run. None of them is followed by a retire.
- The profile table alone is not the end: the final count and the retire follow it.
- A hypervisor stop is not the end. Any line matching `HV:(STOCK:STOP|SMP:STOP|IP:STOP=|NPF|UNH|LIMIT|IOFAIL|REPEXE)`
  means the run loop stopped; keep the log as a failed run. `HV:LIMIT` is in logs of older images
  only, whose loop ended after 2^26 entries. A profile-on image then also prints its whole-run table
  with `MARK=0000000053544F50`.

A line `HV:NVME:ERROR:` or `HV:NVME:FLUSHERROR:` is neither a stop nor the end: the drive failed a command
and the run goes on. The guest may have told its programs that a failed flush was done, so the run does not
count, and `hvbench_results.py` refuses its log. Let the run finish and judge the retained log; a watcher
that ends the machine on the line would cut off a guest that is writing.

No time bound for a pass under a nested hypervisor has been measured. Use the markers with a generous
timeout and record a timeout as such.

## 4. Validate

One guest log with the serial log of the same boot, as soon as the pass is done:

```bat
python lab\measurement\hvbench_results.py --hv-log hvbench-profile.log --serial serial-profile.log --origin observed
python lab\measurement\hvbench_results.py --hv-log hvbench-timing.log --serial serial-timing.log --origin observed
```

Exit 0 prints a JSON summary with `"result": "VALID"`, the pass kind, `measured_rows` (the number of rows
measured), `unsupported` (each unsupported row with its reason), `clock_proof` (harness clock reads,
windows compared with the reference, the common guest TSC rate range, the widest window slack, the
whole-run comparison and the ordering facts, or `"not recorded"` for a log without the marker) and the
identity of the run ([Run identity and provenance](#run-identity-and-provenance)); nothing is written.
Exit 3 prints `REFUSED: <reason>` on stderr; exit 2 is a usage error.

Every row of a run is in one of five states, and only the first two give a clean verdict:

| State | Meaning |
|---|---|
| `measured` | a line with numbers, `errors=0`, and for a `clock` or `failed_units` row `check=0x0` |
| `unsupported` | `status=unsupported` with its reason (the machine cannot run the row) |
| `failed` | `status=skipped`, `errors` > 0, or a `clock` or `failed_units` row whose `check` is not 0 |
| `missing` | absent from the log although the run header counts it (`rows=`), the `HVBENCH_END` line counts more rows than the log holds, or the other arm's log holds it. A log without `rows=` (the first eight-row format) is checked against its END count and the other arm only |
| `not_measured` | absent because the run did not attempt it: a run made with `--only` goes through one row. Refused; a log without `rows=` names no such row, unless the other arm's log holds it (then it is `missing`) |

A refusal names the first row (in table order) that is `failed`, `missing` or `not_measured`, with its
state; the workloads CSV carries each row's state in its `state` column. The other checks: the guest's first and final
exit counts are receipts on that serial log, the final count is followed by the retire, no stop marker
is present, and for a profile pass every window's rows sum to its exit total, host + guest + serial +
fast-path cycles equal its elapsed TSC, each workload line has its `HV:XPROF:NOTE` receipt, and the
end-of-benchmark table lies between the two counts and is not older than the guest's last window.

This validation, done directly after a pass, runs without `--provenance`: the provenance file is
written only after the guest has been restored, at the end of the pair. Give the file to the pair,
cohort and figure commands below, or to a validation that is repeated once the pair is complete.

For a measured pair require `timing-pass` with `hv_profile=off` and `profile-pass` with
`hv_profile=on`. A rejected probe can validate as `unavailable` for analysis of an older log
([Refusals](#refusals)). It cannot replace either requested pass, and it is refused with a
provenance file, which has no role for it.

The pair, once the control log exists (writes CSV files and a manifest into `--out-dir`):

```bat
python lab\measurement\hvbench_results.py --hv-log hvbench-timing.log --nohv-log hvbench-nohv.log --serial serial-timing.log --origin observed --out-dir out\timing
python lab\measurement\hvbench_results.py --hv-log hvbench-profile.log --nohv-log hvbench-nohv.log --serial serial-profile.log --origin observed --out-dir out\profile
```

To fill all three figures, set `HV_AMD_FIGURES` to the directory of the three pinned SVG templates.
Use the profile logs for exit counts, separate timing logs for times and the same control for both.
Replace the labels with the record number, arm and revision. Keep the templates read-only.

```bat
python lab\measurement\hvbench_figures.py --origin observed --template-dir "%HV_AMD_FIGURES%" --out-dir out\figures ^
  --hv-log hvbench-profile.log --serial serial-profile.log --hv-label profile ^
  --timing-hv-log hvbench-timing.log --timing-serial serial-timing.log --timing-label timing ^
  --nohv-log hvbench-nohv.log --nohv-label control
```

Publish the three SVGs and five CSVs under `journal/reports/hvbench/NNN/`. Keep the manifests
private: they include local paths. Record coverage out of 38 ratio rows and why each missing row
did not run. Add the run to [the benchmark ledger](../../journal/benchmarks.md). Keep a stopped
run as its own record, not a successful pair.

### Run identity and provenance

`hvbench.exe` appends to its log, so one file can hold several runs and its SHA-256 changes with every
run added. The tools therefore name each run that enters a result, hypervisor timing, hypervisor
profile or control, by an identity of its own:

| Field | Meaning |
|---|---|
| `arm` | `hv` or `nohv` |
| `guest_log_sha256` | SHA-256 of the whole guest log as it was read |
| `runs_in_log` | complete runs of either arm in that file |
| `run_index` | 0-based position of the run among the runs of its arm in the file: the number `--hv-index` and `--nohv-index` take |
| `first_line` | 1-based line of its `HVBENCH_RUN` record: the number `run_identity` returns, counted the way Python's `str.splitlines` cuts the decoded log (a form feed and a few other characters end a line there, as CR, LF and CR LF do) |
| `run_sha256` | SHA-256 of the run's own bytes: every line from its `HVBENCH_RUN` line through its `HVBENCH_END` line as stored, line ends included; lines a wrapper wrote in between belong to it |
| `rev` | the `hvbench` revision, when the run prints one |
| `serial_sha256`, `config_lines` | hypervisor runs only: SHA-256 of the serial log of that boot and a list with the text of its `HV:CFG:` line, empty when the log holds none |

`run_sha256` stays the same when a later run is appended or a wrapper adds lines before or after the
run. It changes with any byte of the run, so a copy with other line ends is another byte sequence
with another hash. The identity is in the summary of a validation (`identity`) and in the manifest
(`runs.hv[n].identity`, `runs.nohv[n].identity`). It holds no path. The CSV files and the figure
comments carry the file hashes they carried before.

A selection that could mean two things is refused:

| Case | Refusal |
|---|---|
| several runs of the arm in the log and no index | `N runs of arm=<arm>: choose one with an index` |
| an index that names no run of the arm (with one run of the arm in the log, only index 0 is accepted) | `arm=<arm> run index N out of range` |
| a serial log with more than one `HV:STOCK:RUN` line: two boots in one file | `serial log holds N HV:STOCK:RUN lines: more than one boot in one file` |
| a serial log with more than one `HV:CFG:` line: a boot can print its configuration and stop before `HV:STOCK:RUN` | `serial log holds N HV:CFG: lines: more than one boot in one file` |
| a serial log without an `HV:STOCK:RUN` line: the capture began after the run loop was entered | `serial log holds no HV:STOCK:RUN line: the start of the boot is missing` |
| a serial log with a table whose `MARK` an earlier table of the log has, wherever it stands | `serial line N: second table with MARK=<mark> in one serial log` |
| one run given through two files (another file hash, identical run bytes) | `the same <arm> run is given twice: two logs hold identical run bytes` |
| a guest log with the serial log of another boot | `serial log has no receipt of the hv log's first exit count` (the exit counts differ), `serial log has no NOTE receipt for hv workload <name> in order` or `serial end dump is older than the guest end window ...` for a profile pass |

A serial log is therefore the capture of one boot from before its run loop was entered: exactly one
`HV:STOCK:RUN` line and at most one `HV:CFG:` line (none for an older image, or for a capture that
began after that line). Both are found anywhere in a
line, like the receipts. What a serial log cannot show, and no check refuses, is an earlier boot
whose start was not captured at all: its later lines in front of the capture of the next boot look
like lines of that boot.

A timing pass is tied to its serial log by its exit counts and the receipts of the `hypercall_ping`
row only. Two boots with the same first and final exit count and the same ping counts could not be
told apart from the logs.

#### Provenance file

The logs do not say which image was booted, what the runner's receipt of the boot was or whether the
guest was restored afterwards. The bench driver states that in one JSON file per pair, written after
the restore. Machine names, user names and paths do not belong in it. The tools refuse `/` and `\`
in its two texts and nothing else of that kind: keeping names and paths out of `record` and
`outcome` is the driver's duty.

```json
{"v": 1, "record": "<text>",
 "runs": {"timing": RUN, "profile": RUN, "control": RUN},
 "restore": {"acknowledged": "ARMED receipt-original.cmd", "command_exit": 0,
             "shutdown_confirmed": true, "receipt_sha256": "<hex>"}}
```

```json
{"arm": "hv", "guest_log_sha256": "<hex>", "run_index": 0, "first_line": 1, "run_sha256": "<hex>",
 "serial_sha256": "<hex>", "image_sha256": "<hex>", "config": "HV:CFG:...", "boot_receipt_sha256": "<hex>",
 "outcome": "<text>"}
```

`RUN` is `null` for a role that was not run, and otherwise has exactly these ten keys. At least one
role is not `null`. `restore` is always there: the file is written after the restore, whichever
roles ran. `timing` and `profile` have `arm` `hv`; `control` has `arm` `nohv` and `null` for
`serial_sha256`, `image_sha256` and `config`. `config` is the whole `HV:CFG:` line of the serial log
as the image printed it (`HV:CFG` followed by `:NAME=` and 16 hexadecimal digits for each value), and
`null` whenever the serial log holds no such line. A hash is 64 lowercase hexadecimal digits. A text
is 1 to 120 printable ASCII characters without `/` and `\`.

The driver does not compute these hashes itself. Two functions of `hvbench_results.py` return what
the tools will compare:

```python
import hvbench_results
run = hvbench_results.run_identity('hvbench-timing.log', 'hv')        # or ('hvbench-nohv.log', 'nohv', index)
serial = hvbench_results.serial_identity('serial-timing.log')
```

`run_identity(guest_log, arm, index=None)` returns the identity above for the run the tools select
from that file: the only run of the arm, or the `index`-th of several. It refuses what the tools
refuse (a log they cannot parse, several runs without an index, an index out of range).
`serial_identity(serial_log)` returns `serial_sha256` and `config_lines`, a list with the one
configuration line or with nothing. A `RUN` takes `guest_log_sha256`, `run_index`, `first_line` and
`run_sha256` from the first, and `serial_sha256` and the configuration line, or `null` for an empty
list, from the second.

Give the file to either tool with `--provenance FILE`, once the pair is complete and the guest is
restored: to the pair, cohort and figure commands, or to a validation of one pass that is repeated
then. A validation directly after a pass has no file yet. For a cohort repeat the option: there is one
file per pair, and the n-th file goes with the n-th `--hv-log` (and `--timing-hv-log`) and the n-th
`--nohv-log`. The number of files must equal the number of runs of every arm that is loaded, so a
cohort with unequal arms cannot carry provenance: it is refused with `--provenance` and, with
`--require-provenance`, without it. `--require-provenance` refuses a result without a file.

```bat
python lab\measurement\hvbench_results.py --hv-log hvbench-timing.log --nohv-log hvbench-nohv.log --serial serial-timing.log --origin observed --out-dir out\timing --provenance provenance.json --require-provenance
```

What the tools check, and refuse by name:

| Check | Refusal |
|---|---|
| a file is given when one is required | `provenance is required (--require-provenance) and no --provenance file is given` |
| one file per pair | `N provenance files for M <role> runs: one file per pair, in the order of the logs` |
| the file is UTF-8 JSON, no key twice | `provenance N: not a UTF-8 JSON file (...)`, `provenance N: a key is given twice` |
| exactly the keys of the schema, version 1 | `provenance N: <part> must hold exactly the keys ...`, `provenance N: unsupported provenance version` |
| a pass with `profile=unavailable` is neither a timing nor a profile run | `provenance 1: the loaded pass has profile=unavailable and is neither a timing nor a profile run` |
| at least one role was run | `provenance N: runs states no run: timing, profile and control are all null` |
| a role this command loads is stated | `provenance N: <role> is null but a <role> run is loaded` |
| hashes, texts and numbers have their form | `provenance N: <field> is not a SHA-256 (64 lowercase hexadecimal digits)`, `... must be 1..120 printable ASCII characters without / or \`, `... run_index or first_line is not a line or run number` |
| the arm of each role | `provenance N: <role> arm is '<arm>', a <role> run has arm '<arm>'` |
| a control names no hypervisor | `provenance N: control names a serial log, an image or a configuration: it ran without the hypervisor` |
| `config` of `timing` and `profile`, loaded or not, is a whole configuration line of the printed form or `null` | `provenance N: <role> config is neither an HV:CFG: line nor null` |
| guest log hash, run index, first line, run hash and serial log hash equal those of the loaded run | `provenance N: <role> <field> differs from the loaded run (file ..., loaded ...)` |
| `config` equals the `HV:CFG:` line of the loaded serial log, `null` when it holds none | `provenance N: <role> config differs from the HV:CFG: line of the serial log` |
| the restore was acknowledged with exactly `ARMED receipt-original.cmd` | `provenance N: restore is not acknowledged with exactly 'ARMED receipt-original.cmd'` |
| the restoring command exited 0 | `provenance N: restore command exit is not 0` |
| the shutdown was confirmed | `provenance N: shutdown after the restore is not confirmed` |

Only the runs a command loads are compared: `hvbench_results.py` loads one pass and, for a pair or a
cohort, the controls; `hvbench_figures.py` with a timing pass loads all three. The other statements of
the file are checked for form. A file that passes is embedded in the manifest under `provenance`,
one entry per file with the file's SHA-256 (`sha256`), the roles compared (`checked`), the roles this
command did not load, stated or `null` (`not_loaded`), and the file's content (`file`). Without a file the manifest says
`"provenance": null` and the printed summary says `not recorded`. One line of the hv card of
Figure 8 ends in `provenance recorded` or `provenance not recorded`. Figures 7 and 9 have no line
for it.

What the tools cannot know: whether `image_sha256` is the image that was booted, whether
`boot_receipt_sha256` and `receipt_sha256` are hashes of real receipts, what `outcome` and `record`
mean, whether those two texts name a machine, a user or a directory, and whether the guest was in
fact restored and shut down. Those are the driver's statements;
the tools check their form and the three restore values, and embed them. Nor can they tell that the
`HV:CFG:` line is the configuration of the image named: they compare the line with the serial log,
and the mask with nothing. Arms of different sizes cannot be stated pair by pair, so such a cohort
cannot carry provenance files.

### Cohorts

A cohort is the pair repeated: N control boots, N timing boots and N profile boots, each its own boot
with its own guest log and, for the hypervisor passes, its own serial log. Keep one run per log file:
give every boot its own log name or copy the log away and delete it before the next boot. At least two
boots per arm are needed; one boot per arm is a run pair and stays one. Alternate the arms on a
quiet host and record boot order, image hashes, guest configuration and any stops. These conditions
cannot be verified from the logs alone. Unequal arm sizes are supported; each arm is resampled at
its own size. The tools report a vCPU or memory mismatch; such a comparison does not isolate the
effect of the hypervisor.

```bat
python lab\measurement\hvbench_results.py --origin observed --out-dir out\timing ^
  --hv-log timing-1\hvbench-timing.log --serial timing-1\serial.log ^
  --hv-log timing-2\hvbench-timing.log --serial timing-2\serial.log ^
  --hv-log timing-3\hvbench-timing.log --serial timing-3\serial.log ^
  --nohv-log control-1\hvbench-nohv.log --nohv-log control-2\hvbench-nohv.log --nohv-log control-3\hvbench-nohv.log
```

The n-th `--hv-log` belongs to the n-th `--serial`. The profile cohort is the same command with the
profile logs and another `--out-dir`. In the combined figure command above, repeat `--hv-log` and
`--serial` for profile boots, `--timing-hv-log` and `--timing-serial` for timing boots, and
`--nohv-log` for controls. Give each arm one label for the whole cohort.

What the tools compute, per row:

- per-run p50: each run's `ns_per_unit_p50`, the middle batch (upper middle for even counts);
- value: the median of the per-run p50s (the mean of the two middle ones for an even count);
- range: the smallest and the largest per-run p50;
- ratio: hv value ÷ no-hv value; excess: their difference;
- class (Figure 8 and the ratios CSV): `slower` or `faster` when the 95 % percentile interval of a
  bootstrap of the difference of the medians excludes 0 and the absolute difference exceeds the run spread,
  otherwise `unresolved`. The bootstrap resamples the runs with replacement, each arm independently,
  10000 times, from a fixed seed, so the same logs always give the same classes. Run spread is the
  larger of the two arms' ranges. The rows are not corrected for multiplicity, and `unresolved` is not
  a statement that the arms are equal.

The source figures do not define run spread or a portable saturation threshold. Figure 8 and the
manifest report each arm's `compute_splitmix` maximum divided by its minimum across per-run p50s.
No run is excluded. The interval uses sorted differences at zero-based ranks 250 and 9749; the
manifest records the generator and seed. Timing comparisons require the timing pass; any times
and classes generated from profile logs alone describe the instrumented pass only.

Figure 9 reports medians only over runs in which the exit occurred. The QPC row uses the EXITCODE
with the largest count across all QPC windows (lowest code on ties). Exit counts in a window include
background work; an EXITCODE alone does not identify a call site. A dash in a ratio row means there
is no comparison, even when the control measured the row. See the workload CSV for each arm's status.

One run per arm keeps the earlier meaning: the value is the batch p50, the range is the batch minimum
and maximum, and nothing is classified.

The arm cards of the figures are filled from the `HVBENCH_RUN` lines: processors, memory, QPC rate,
Windows version (`RtlGetVersion`), profile state, the `hvbench` revision and the run count. A fact that
no log holds stays "not recorded". Older eight-row logs without build fields work as single pairs,
not cohorts. A modern header must carry all five build fields together. Cohorts need the same clean
program revision, row table, batch options, fixed sleep interval, Windows version and timer kind.
Within an arm, the guest configuration and unsupported reasons must agree too. Combined figures
require the same control logs, configuration and row plan in both comparisons. The program revision
does not identify the hypervisor image.

### Refusals

| Reason printed | Meaning |
|---|---|
| `<arm> run: row <name> (index N) failed: ...` | the row was skipped, counted failed units (`errors=`; `K failed unit(s) in its timed batches` for a nonzero `check`), or, for a clock row, counted clock faults (`K clock fault(s) in its timed batches`) |
| `... run has no HVBENCH_END (truncated log); the last row started is <name> (index N)` | the program or the machine stopped in that row |
| `line N: row <name> without its own HVBENCH_ROW line`, `line N: run ends inside a row; ...` | a line of the log is lost or edited |
| `line N: ipi_wake_pingpong longest round, late rounds and result do not agree` | the five `round` fields of the line contradict each other or its times |
| `<arm> run: row <name or index N> missing: ...` | a row the run header counts, the END line counts or the other arm holds has no line in this log |
| `<arm> run: row <name or index N> not_measured: ...` | a run made with `--only`: it did not attempt the other rows |
| `line N: clock row <name> claims check_kind=<kind>` | `qpc_read`, `rdtsc_lfence`, `rdtscp` and `tsc_cross_lp_monotonic` are always `clock` rows |
| `line N: missing <field>` on a log with `clock_proof=1` | a field of the clock checks is absent |
| `line N: clock proof field(s) <fields> without clock_proof=1 in the run header` | a log without the marker carries a field of the clock checks |
| `line N: lfence_serializing and tsc_invariant must be 0, 1 or unknown` | an ordering fact the program cannot print |
| `<arm> run: <row> unsupported (reason=...) on a run with N processors` | a row that needs a second processor was skipped although the run header counts more than one |
| `line N: vcpu_state_isolation faults add up to N, check is M` | the five counts of the row do not make its `check` |
| `line N: tlb_remote_protect faults add up to N, check is M` | the four counts of the row do not make its `check` |
| `line N: tlb_remote_protect shows N fault(s) of M helper(s) for K taking(s) in ...` | a taking without an access violation of every helper, or fewer takings or helpers than the units and processors need |
| `hv run: row tlb_remote_protect ... failed: status=skipped ... reason=helper_not_reached` | a helper went on writing after the right was taken away, or did not write again after it was given back |
| `line N: vcpu_state_isolation made N comparison(s) on M processors` | a clean result with fewer comparisons than processors |
| `whole run: guest QPC span ... shorter/longer than the hypervisor reference span ...`, `whole run: ref_check=... contradicts its numbers` | the guest's QPC against the reference between the two `LATCH_TOTAL` requests |
| `<arm> run: run_ref_100ns=N is not the reference span between the two total windows ...` | the whole-run reference span does not follow from the two total windows |
| `<window or whole run>: ref_slack_ns=... or ref_slack_frac=... is not the slack its brackets allow ...` | a printed tolerance its brackets do not give |
| `line N: <row> clock faults add up to N, check is M` | the four fault counts of a clock row do not make its `check` |
| `<arm> run: harness clock chain: N QPC and M TSC read(s) below the previous harness read ...` | a clock went back between two harness reads |
| `<arm> run: a clock did not advance across the run ...` | `run_qpc_ns` or `run_tsc_cycles` is 0 |
| `<arm> run: row <name> (index N): its QPC span is shorter than its TSC span allows (...)` | the row's QPC ran short of its TSC by more than the quantization and the run's end gaps allow ([Clock checks](#clock-checks), 5) |
| `<arm> run: run_tsc_outer=N is below run_tsc_cycles=M: ...` | the outer TSC reads of the run do not contain its inner ones |
| `<arm> run: clock_reads=N is below the M harness reads its batches and windows imply` | the chain did not count every harness read |
| `window <name>: guest QPC span ... shorter than the hypervisor reference span ...` | the guest's QPC ran slower than the reference over that window |
| `window <name>: guest QPC span ... longer than the hypervisor reference span ...` | the guest's QPC ran faster than the reference, beyond the two request brackets |
| `window <name>: ref_check=... contradicts its numbers ...`, `... tsc_per_ref=... is not ...` | a printed verdict or ratio that its own numbers do not give |
| `<arm> run: guest TSC ticks per reference unit are not constant across the profile windows ...` | the guest TSC ran at different rates in two windows |
| `<arm> run ended after N workloads, its log holds M` | the END line and the log disagree on the number of rows and no absent row can be named |
| `... needs positive ordered QPC min/p50/max` | the row cannot supply a timing comparison; zero or nonfinite times are not silently omitted |
| `... QPC statistics disagree with elapsed ticks` | the printed range and p50 cannot produce the measured average |
| `... unknown workload or wrong unit/ratio` | the row does not match the program and figure units |
| `hypercall_ping receipt outside its workload` | a slot-32 count was moved outside its row's NOTE interval |
| `serial log has N exit-count receipts between the benchmark's first and final count, ...` | the receipts of the `hypercall_ping` requests do not match the guest log: lost serial lines, or logs of different boots |
| `exit-count receipts do not increase` | the same. Not asked of the in-place image, whose processors count for themselves |
| `the same <role> log is given twice` | one file, or two files with the same bytes, in a cohort |
| `inputs mix synthetic and observed records` | some inputs carry the `# SYNTHETIC` banner and some do not |
| `<arm> runs differ in <fact>`, `arms differ in <fact>` | runs of different `hvbench` builds or options, or guests of different shape, are not pooled |
| `<arm> run of a cohort does not name a clean hvbench revision` | `hvbench.exe` was built outside a checkout or from modified sources (`rev=unknown`, `rev=...-dirty`) |
| `<arm> runs do not hold the same measured rows` | the runs of one arm did not go through the same rows |
| `the hv run has N processors, its control M: ...` | a guest with several vCPUs, or an image built for several, and a control of another size |
| `the run header counts N processors, the image was built for one vCPU (SMP=...)` | the serial log is not that of the guest log's boot |
| `the run header counts N processors, M entered the guest in place` | the same, or a processor of the machine runs without the hypervisor |
| `one image runs in place, the other on the emulated board` | the runs of an arm, or the two passes, come from the two forms |
| `images differ in BYTES of the HV:IP:START: line: ...` | the runs of an arm in place come from two images |
| `images differ in <field> of the HV:CFG: line: ...`, `one serial log has an HV:CFG: line, the other has none` | the runs of an arm come from images of different configuration, or a profile and a timing pass from images that differ in more than the exit profile (bit 7 of `MASK`): one has the forced exit or debug components, the other has not |
| `one arm has a clock proof, the other has none: ...` | the arms are not runs of one program |
| `serial line N: the cycles of the K rows and OVF add up to M, HOST is K and BACK is zero` | the serial table's cycles per exit code are not its total |
| `hv run: --target-ms N is above 500 ...`, `hv run: row <name> (index N): a batch lasted N ms, above 1000 ms ...` | batches too long for an image without the forced exit ([Batch length](#clock-checks)) |
| `window <name> is of N vCPU(s), the run header counts M processor(s)`, `the serial end dump is of ...` | the profile and Windows disagree on the number of processors |
| `window <name>: the vCPU lines add up to <field> N, the window has <total> M`, `window <name>: vCPU K books N cycles in M` | the vCPU lines are not the shares of their window |
| `... announces N vCPU lines, has M`, `vCPU lines are not 0, 1, ...`, `VCPU line outside its place` | a vCPU line is missing or misplaced |
| `... aborted entries on a board with one vCPU` | row `F0000000` in a log of layout 2 |
| `... HOST + GUEST + LOCK + SERIAL + FAST cycles differ from ELAPSED and BACK is zero` | a table of layout 4 that does not account for every tick |
| `a cohort needs at least two runs in each arm` | one arm has several runs, the other one |
| `serial log has no receipt of the hv log's first exit count` | the serial log is from another boot, or the benchmark never started |
| `... final exit count: benchmark not complete on serial` | the capture stopped before the final count; in place also before the retire behind it |
| `timing pass: no end receipt ...` / `profile pass: no end receipt ...` | no retire directly after the final count, or a timing pass whose exit counts do not carry the sequence numbers 1, 2, ... without a gap |
| `serial log has N end-of-benchmark dumps, expected 1` | the end-of-benchmark table is missing |
| `serial line N: second table with MARK=<mark> in one serial log` | a table was printed twice, the end-of-benchmark table included: nothing says which one belongs to the run |
| `serial log holds N HV:STOCK:RUN lines: more than one boot in one file`, `serial log holds N HV:CFG: lines: more than one boot in one file` | the capture holds two boots; keep one serial log per boot |
| `serial log holds no HV:STOCK:RUN line: the start of the boot is missing` | the capture began after the hypervisor entered its run loop |
| `the same <arm> run is given twice: two logs hold identical run bytes` | two files that differ only outside the run |
| `provenance ...` | [Provenance file](#provenance-file) |
| `serial end dump is not between the benchmark exit counts` | the end-of-benchmark table is not where this run printed it |
| `serial end dump is older than the guest end window ...` | guest log and serial log are from different runs |
| `serial log has stop markers: ...` | the hypervisor stopped, or the guest reset the machine or turned it off (`HV:STOCK:FIRMWARE`, `HV:STOCK:RESET`, `HV:STOCK:POWEROFF`, `HV:STOCK:FAIL`; in place `HV:IP:STOP=`, `HV:IP:RESET=`) |
| `hv run did not PASS`, `window <name>: status <status>` | the guest reported a failure (`rejected`, `protocol`, `short`, `bad_version`, `no_mark`, `mark_failed`, `session_replaced`) |
| `window <name>: rows ..., sum ..., total ... differ` | an exit the run loop counted has no EXITCODE row |
| `window <name>: tiling flag contradicts its numbers`, `... intervals do not tile and no TSC anomaly` | host + guest + serial + fast-path cycles differ from the elapsed TSC |
| `... fast_cycles without a fast_count`, `... FAST cycles without a FAST count` | fast-path cycles that no row would carry |
| `cannot read an input or write an output: ...` | an input or output path is inaccessible |
| `line N: missing fast_count, fast_cycles`, `dump has no FAST line (fast-path row dropped)` | a log from a program or image without the fast-path row |
| `serial line N: unsupported layout` | serial table of another layout version, or one whose fields are not those of its version |
| `run has no HVBENCH_END (truncated log)` | the guest log is incomplete |
| `N runs of arm=hv: choose one with an index` | pass `--hv-index` |
| `arm=<arm> run index N out of range` | the log holds no such run of the arm |
| `<role> log marked synthetic cannot be reported as observed` | a fixture or simulator output was given with `--origin observed` |

A guest log that says `profile=unavailable` is not a profile pass: slot 33 was refused. Above a
profile-off image the run validates as a timing pass. When `hvbench.exe` and a profile-on image disagree
on the layout version, the refused probe has consumed a sequence number and validation stops with
`timing pass: no rejected profile probe`; rebuild both from one revision. A real rejection of MARK
leaves the sequence unchanged. `profile=off` allows no such probe.

## The fast-path row

Layout 2 of the profile has a row for exits that an entry stub retires without returning to the C run
loop, which therefore have no EXITCODE row and are in no exit total:

- guest log: `fast_count` and `fast_cycles` of every `HVBENCH_XPROF` line;
- serial table: `HV:XPROF:FAST:N=<count>:C=<cycles>`;
- CSV: rows with `exitcode` `fast-cr8` in `hvbench-exit-profile.csv`.

The row was written for a stub that retired CR8 exits. The stock board no longer intercepts CR8 while
the xAPIC task priority has no sub-class: the guest reads and writes the processor's virtual TPR
(AMD64 APM Vol. 2 §15.21.2; design in [`stock_event.h`](../../firmware/stock_event.h), "Task priority
without CR8 exits"), and its stub retires nothing. An image of this revision therefore reports zero in
both fields, and a CR8 write that does exit (EXITCODE 18h, only while the guest has set a TPR sub-class
through the xAPIC page) is an ordinary row. The fields, the serial line and the identity
`host + guest + serial + fast = elapsed TSC` stay as they are, so logs of earlier images, whose fast-path
row is not zero, remain valid input.

## The profile of several vCPUs

A board with more than one vCPU speaks layout 4 of the profile
([`stock_exit_profile_wire.h`](../../firmware/stock_exit_profile_wire.h)); the program asks for layout 2 first and
takes the layout the board names. Both kinds of log are read by the same commands. What differs:

| Where | One vCPU | Several vCPUs |
|---|---|---|
| Counts and cycles of a window or table | of the vCPU | sums over the vCPUs |
| `tsc_elapsed`, `ref_100ns` / `TSC`, `REF` | of the vCPU | of the vCPU that asked, so that their quotient is one processor's rate |
| Added to `HVBENCH_XPROF` and to the table's first line | – | `vcpus` / `VCPUS`, `lock_cycles` / `LOCK` (from a `#VMEXIT` until its processor held the board lock), `elapsed_sum` / `ELAPSED` |
| Identity the tools check | host + guest + serial + fast = elapsed TSC | host + guest + lock + serial + fast = `elapsed_sum` |
| `HVBENCH_XVCPU`, one line per vCPU and window | – | its exits, host, guest, lock and elapsed cycles; the tools require that they add up to the window |
| Row `0xf0000000` | refused | entries given up before `VMRUN` because another processor had posted a request. They are no exits and in no exit total |
| CSV | | `hvbench-exit-profile.csv` has a row `lock` per window; `hvbench-vcpus.csv` has the vCPU lines |

A window counts what **every** vCPU did while it was open: the idle exits of a second processor are in it. Do not
compare exits per operation of a board with two vCPUs with those of a board with one.

The two whole-run windows are both asked for on the first processor, because the reference span of such a window
begins at the first guest entry of the vCPU that asks. The rows themselves run unbound, as on one vCPU.

## Host tests

From the repository root in an x64 MSVC developer prompt:

```bat
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_profile_test.c /Fobuild\stock_exit_profile_test.obj /Febuild\stock_exit_profile_test.exe && build\stock_exit_profile_test.exe
cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_WITH_EXIT_PROFILE=0 lab\tests\stock_exit_profile_test.c /Fobuild\stock_exit_profile_off_test.obj /Febuild\stock_exit_profile_off_test.exe && build\stock_exit_profile_off_test.exe
ml64 /nologo /c /Fobuild\hvbench_state.obj lab\guest\hvbench_state.asm
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\hvbench_wire_test.c /Fobuild\hvbench_wire_test.obj /Febuild\hvbench_wire_test.exe /link build\hvbench_state.obj && build\hvbench_wire_test.exe build\sim
```

`build\sim` must exist before `hvbench_wire_test.exe` is given it. Then, from `lab\measurement`:

```bat
set HVBENCH_SIM_DIR=..\..\build\sim
python -B -m unittest test_hvbench_results test_hvbench_figures test_cohort
```

- `stock_exit_profile_test`: the accounting on a simulated run loop, including the identity above with
  an empty fast-path row.
- `hvbench_wire_test`: the real `hvbench.c` against the real wire dispatcher and hooks, with simulated
  exits. Its optional argument is a directory for its logs, which carry the `# SYNTHETIC` banner and
  the workstation's clocks; keep them out of the repository.
- The Python tests use only `synthetic_hvbench.py` (invented numbers) and, when `HVBENCH_SIM_DIR` is
  set, the simulator logs. `test_hvbench_figures` needs the figure templates named in that file.
- The tests that read the real program's output run only where the simulator has been built and
  `HVBENCH_SIM_DIR` names its log directory; elsewhere (the Linux CI job) they are skipped, naming
  `HVBENCH_SIM_DIR`.

## Limits

- Cycles are RDTSC ticks read by the hypervisor. Under an outer hypervisor that is the outer
  hypervisor's virtual TSC, and an outer hypervisor that intercepts RDTSC makes every sample cost one of
  its own exits.
- RDTSC is not fenced, in C or in the stub.
- HLT time is idle wait, and every wire request prints a serial line; neither is handling cost.
- The run loop bounds neither entries nor time. The unit cap bounds work per batch, not elapsed time
  or exit count. `--target-ms` is a calibration target, not a deadline. Enforce a separate outer
  timeout.

## What a nested bench can and cannot say

Both arms of this bench are VMware Workstation guests. The hv arm runs Windows above the lab hypervisor
above VMware; the control runs the same Windows image directly on VMware.

It can say:

- that a row runs to completion above the hypervisor and what it returns;
- how many exits of each kind occurred per unit in a row's profile window. Background work can
  contribute exits, so the window alone does not identify their cause;
- how the rows rank by added time on this bench, and whether a change to the hypervisor moves a row
  between two cohorts taken on this bench.

It cannot say:

- what a row costs on bare metal. Every exit of the lab hypervisor is itself emulated by VMware
  (VMRUN, #VMEXIT and each intercepted instruction in the host path), so neither the exit costs nor
  the ratios here are those of hardware;
- anything about absolute time: on the emulated board the guest's TSC is the hypervisor's synthesized clock, and
  `QueryPerformanceCounter` reads the emulated ACPI PM timer, one exit per read. In place both are the virtual
  machine's own;
- that the arms differ only by the hypervisor, when it is the emulated board. The two guests do not have the
  same shape: processors, memory, timer source and device models differ, and the figures' cards print each
  arm's values. In place Windows has the same processors, clocks and devices in both arms, less the memory
  that the hypervisor keeps and with a model for its log port;
- anything about time on more than one processor until `tsc_cross_lp_monotonic` passes under the
  hypervisor on a guest with several processors ([Clock checks](#clock-checks));
- equivalence. An unresolved row is a row this cohort could not separate, and no multiplicity correction
  is applied across rows;
- that one pair establishes a timing change. The two hypervisor boots of
  [trial 231](../../journal/trials/231.md) used distinct profile-off and profile-on images.
  A quiet host, matched start uptime and balanced order require separate records.
