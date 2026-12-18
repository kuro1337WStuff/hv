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

How to build, stage, run and validate one benchmark pair of the stock single-vCPU hypervisor
(`l1-stock-uefi`) with the Windows guest program `hvbench.exe`. No `hvbench` measurement is stored in
this directory: its fixtures are invented records, marked `# SYNTHETIC`, and the tools refuse to report
them as observed.

## What is run

| Pass | Hypervisor image | Guest command | Claim it supports |
|---|---|---|---|
| timing | `release`: profile off | `hvbench.exe --no-profile <log>` | workload times above the hypervisor, with no profile code in the run loop or the entry stub |
| profile | `bench`: profile on | `hvbench.exe <log>` | which exits each workload causes and what they cost the hypervisor; its times include the profile hooks |
| control | none (same Windows image booted directly) | `hvbench.exe <log>` | `arm=nohv` times for the ratios |

The two hypervisor passes are separate boots and separate claims. Times come from the timing pass, exit
counts and cycles from the profile pass; the tools never merge them.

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
| `... bench` | `build\hv-l1-stock-uefi-bench.iso` | profile | `release` with the exit profile (`HV_WITH_EXIT_PROFILE=1` for `cl` and `ml64`) |
| `build_hvbench.cmd` | `build\hvbench.exe` | | guest program, static CRT, no driver, no installer |

The presets, the per-component switches and the image names are described in
[`lab/README.md`](../README.md#stock-board-build-configuration). Every image prints its configuration
as its first serial line, `HV:CFG:...`; quote that line in the record of a run. The pairs of earlier
records used `debug profile-off` (timing) and `debug` (profile). Both `/O1` images still build
under the same names, with every diagnostic component other than the profile enabled in both.
`release` and `bench` both keep `HV:CFG`, wire receipts and terminal errors. Expect
`MASK=0000000000000000` for timing, `MASK=0000000000000080` for profiling and
`DEF=0000000000000000` for both. Neither prints the optional NPT plan or SMP roster.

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

The profile-off image carries no profile code. Its entry stub assembles to the same object code as the
stub without the hooks. To compare it, or any image, with another build, compare whole files or whole
sections. Since the build links with `/Brepro`, the PE link time stamp, the stamps and the 32-byte
record of the debug directory, and with them the PE checksum, no longer hold the time of the build: the
linker computes them from what it links, so they are equal in two builds of the same thing and differ
as soon as any other byte does. The comparison "every byte outside the time stamps and the checksum"
applies only to images built before that. The two builds export different stub entry names
(`StockSwitch`, `StockSwitchProfiled`), so C and assembly objects built with different values do not
link. `hvbench.exe` and the profile-on image must come from the same revision: the wire layout version
is checked at run time, and a mismatch shows as `profile=unavailable`.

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

Steps:

1. Boot the guest image without the hypervisor. Create `%USERPROFILE%\hvbench\` and copy `hvbench.exe`
   into it.
2. Run the control command in that boot and copy `hvbench-nohv.log` to the host.
3. Arm one pass: make the pass command the last line of the logon script that already runs at
   auto-logon (the script that runs `hvwire.exe`, if the image has one), or put a one-line `.cmd` with
   it into the user's Startup folder. It must run after `hvwire.exe` has finished, never beside it: the
   hypervisor keeps one diagnostic session, and a window during which another client took it is
   reported as `status=session_replaced` and fails the run.
4. Shut the guest down, boot the matching ISO with the serial port captured to a file, and wait for the
   end marker of section 3. Stop the machine and boot without the hypervisor. The armed line runs in
   this boot too: wait until that `hvbench.exe` has exited, then copy the pass log to the host.
5. Replace the armed line with the other pass command and repeat step 4 with the other ISO. Remove the
   line when both passes are done.

`hvbench.exe` appends to its log. The run of the armed line in the boot without the hypervisor appends
an `arm=nohv` run to the pass log; the tools select the `arm=hv` run. A log copied while that run is
still going ends in a run without `HVBENCH_END` and is refused as truncated. A pass that is repeated
into the same file needs `--hv-index N` (0-based among the `arm=hv` runs), so delete the pass log before
repeating a pass. A log that cannot be opened makes `hvbench.exe` exit 1 before it sends anything to the
hypervisor.

## 3. Serial markers

Every diagnostic-wire request prints one receipt line on the hypervisor's serial port:

```
HV:WIRE:RCX=<request>:R10=<disposition>:RAX=<reply>:CPL=...:CR3=...
```

`R10=4856523341435054` is ACCEPTED. A pass is complete when its last two receipts are out, in this
order, with nothing but other serial text between them:

| Pass | Lines that end it |
|---|---|
| timing | `HV:WIRE:RCX=8000002000000000:R10=4856523341435054:RAX=<exit count>` (second exit count, sequence 2), then `HV:WIRE:RCX=3000000000000001:R10=4856523341435054:RAX=0000000032535348` (retire) |
| profile | `HV:XPROF:BEGIN:V=0000000000000002:MARK=0048564245454E44:...` through `HV:XPROF:END:ROWS=...` (the end-of-benchmark table, with its `HV:XPROF:FAST:N=...:C=...` line), then an accepted exit count `HV:WIRE:RCX=80...:R10=4856523341435054:...`, then the retire line above |

The retire is sent only after the guest log, `HVBENCH_END` line included, has been flushed to disk, so
the machine may be stopped once it is seen. Three things a watcher must not take for the end:

- `hvwire.exe` at logon prints establish, a first exit count (`RCX=8000001000000000`) and the same
  retire line. A retire that does not directly follow the pass's own final count is not the end.
- The profile table alone is not the end: the final count and the retire follow it.
- A hypervisor stop is not the end. Any line matching `HV:(STOCK:STOP|NPF|UNH|LIMIT|IOFAIL|REPEXE)`
  means the run loop stopped; keep the log as a failed run. A profile-on image then also prints its
  whole-run table with `MARK=0000000053544F50`.

No time bound for a pass under a nested hypervisor has been measured. Use the markers with a generous
timeout and record a timeout as such.

## 4. Validate

One guest log with the serial log of the same boot, as soon as the pass is done:

```bat
python lab\measurement\hvbench_results.py --hv-log hvbench-profile.log --serial serial-profile.log --origin observed
python lab\measurement\hvbench_results.py --hv-log hvbench-timing.log --serial serial-timing.log --origin observed
```

Exit 0 prints a JSON summary with `"result": "VALID"` and the pass kind; nothing is written. Exit 3
prints `REFUSED: <reason>` on stderr; exit 2 is a usage error. The checks: the guest's first and final
exit counts are receipts on that serial log, the final count is followed by the retire, no stop marker
is present, and for a profile pass every window's rows sum to its exit total, host + guest + serial +
fast-path cycles equal its elapsed TSC, each workload line has its `HV:XPROF:NOTE` receipt, and the
end-of-benchmark table lies between the two counts and is not older than the guest's last window.

The pair, once the control log exists (writes CSV files and a manifest into `--out-dir`):

```bat
python lab\measurement\hvbench_results.py --hv-log hvbench-timing.log --nohv-log hvbench-nohv.log --serial serial-timing.log --origin observed --out-dir out\timing
python lab\measurement\hvbench_results.py --hv-log hvbench-profile.log --nohv-log hvbench-nohv.log --serial serial-profile.log --origin observed --out-dir out\profile
```

### Refusals

| Reason printed | Meaning |
|---|---|
| `serial log has no receipt of the hv log's first exit count` | the serial log is from another boot, or the benchmark never started |
| `... final exit count: benchmark not complete on serial` | the capture stopped before the final count |
| `timing pass: no end receipt ...` / `profile pass: no end receipt ...` | no retire directly after the final count, or a timing pass whose final count is not sequence 2 |
| `serial log has N end-of-benchmark dumps, expected 1` | the end-of-benchmark table is missing, or there are several |
| `serial end dump is not between the benchmark exit counts` | the end-of-benchmark table is not where this run printed it |
| `serial end dump is older than the guest end window ...` | guest log and serial log are from different runs |
| `serial log has stop markers: ...` | the hypervisor stopped |
| `hv run did not PASS`, `window <name>: status <status>` | the guest reported a failure (`rejected`, `protocol`, `short`, `bad_version`, `no_mark`, `mark_failed`, `session_replaced`) |
| `window <name>: rows ..., sum ..., total ... differ` | an exit the run loop counted has no EXITCODE row |
| `window <name>: tiling flag contradicts its numbers`, `... intervals do not tile and no TSC anomaly` | host + guest + serial + fast-path cycles differ from the elapsed TSC |
| `... fast_cycles without a fast_count`, `... FAST cycles without a FAST count` | fast-path cycles that no row would carry |
| `cannot read an input: ...` | a named file is missing or unreadable |
| `line N: missing fast_count, fast_cycles`, `dump has no FAST line (fast-path row dropped)` | a log from a program or image without the fast-path row |
| `serial line N: unsupported layout` | serial table of another layout version |
| `run has no HVBENCH_END (truncated log)` | the guest log is incomplete |
| `N runs of arm=hv: choose one with an index` | pass `--hv-index` |
| `<role> log marked synthetic cannot be reported as observed` | a fixture or simulator output was given with `--origin observed` |

A guest log that says `profile=unavailable` is not a profile pass: slot 33 was refused. Above a
profile-off image the run validates as a timing pass. When `hvbench.exe` and a profile-on image disagree
on the layout version, the refused probe has consumed a sequence number and validation stops with
`timing pass: no end receipt`; rebuild both from one revision.

## The fast-path row

Windows writes CR8 often. The entry stub (`firmware/stock_switch.asm`) retires up to 1,023 consecutive
CR8 exits per entry without returning to the C run loop, so those exits have no EXITCODE row and are in
no exit total. The profile-on stub counts them and times each one with a pair of TSC samples. They are
reported apart:

- guest log: `fast_count` and `fast_cycles` of every `HVBENCH_XPROF` line;
- serial table: `HV:XPROF:FAST:N=<count>:C=<cycles>`;
- CSV: rows with `exitcode` `fast-cr8` in `hvbench-exit-profile.csv`.

Their cycles are taken out of guest time, so `host + guest + serial + fast = elapsed TSC` for every
window. `total_exits` and the EXITCODE rows count only exits that reached C, as before. A pair runs from
its first sample to its second, so it holds about one RDTSC latency; the stub's three tests that
recognise the exit come before the pair and stay in guest time.

## Host tests

From the repository root in an x64 MSVC developer prompt:

```bat
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_profile_test.c /Fobuild\stock_exit_profile_test.obj /Febuild\stock_exit_profile_test.exe && build\stock_exit_profile_test.exe
cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_WITH_EXIT_PROFILE=0 lab\tests\stock_exit_profile_test.c /Fobuild\stock_exit_profile_off_test.obj /Febuild\stock_exit_profile_off_test.exe && build\stock_exit_profile_off_test.exe
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\hvbench_wire_test.c /Fobuild\hvbench_wire_test.obj /Febuild\hvbench_wire_test.exe && build\hvbench_wire_test.exe build\sim
ml64 /nologo /c /Ifirmware /DHV_WITH_EXIT_PROFILE=0 /Fobuild\stock_switch_off.obj firmware\stock_switch.asm
ml64 /nologo /c /Ifirmware /DHV_WITH_EXIT_PROFILE=1 /Fobuild\stock_switch_on.obj firmware\stock_switch.asm
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_switch_fast_test.c /Fobuild\stock_switch_fast_test.obj /Febuild\stock_switch_fast_test.exe /link build\stock_switch_off.obj build\stock_switch_on.obj && build\stock_switch_fast_test.exe
```

`build\sim` must exist before `hvbench_wire_test.exe` is given it. Then, from `lab\measurement`:

```bat
set HVBENCH_SIM_DIR=..\..\build\sim
python -B -m unittest test_hvbench_results test_hvbench_figures test_cohort
```

- `stock_exit_profile_test`: the accounting on a simulated run loop, including the identity above and
  the failure when the fast-path row is left out.
- `hvbench_wire_test`: the real `hvbench.c` against the real wire dispatcher and hooks, with simulated
  exits. Its optional argument is a directory for its logs, which carry the `# SYNTHETIC` banner and
  the workstation's clocks; keep them out of the repository.
- `stock_switch_fast_test`: the real stub, both builds, against a C stand-in for the guest. It
  executes no VMRUN.
- The Python tests use only `synthetic_hvbench.py` (invented numbers) and, when `HVBENCH_SIM_DIR` is
  set, the simulator logs. `test_hvbench_figures` needs the figure templates named in that file.

## Limits

- Cycles are RDTSC ticks read by the hypervisor. Under an outer hypervisor that is the outer
  hypervisor's virtual TSC, and an outer hypervisor that intercepts RDTSC makes every sample cost one of
  its own exits.
- RDTSC is not fenced, in C or in the stub.
- HLT time is idle wait, and every wire request prints a serial line; neither is handling cost.
- The run loop stops after 2^26 entries (`HV:LIMIT`). Boot to logon plus one pass must stay below it.
