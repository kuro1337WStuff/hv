# hvbench measurement pair

How to build, stage, run and validate one benchmark pair of the stock single-vCPU hypervisor
(`l1-stock-uefi`) with the Windows guest program `hvbench.exe`. Nothing in this directory is a
measurement: the committed fixtures are invented records, marked `# SYNTHETIC`, and the tools refuse to
report them as observed.

## What is run

| Pass | Hypervisor image | Guest command | Claim it supports |
|---|---|---|---|
| timing | profile off | `hvbench.exe --no-profile <log>` | workload times above the hypervisor, with no profile code in the run loop or the entry stub |
| profile | profile on | `hvbench.exe <log>` | which exits each workload causes and what they cost the hypervisor; its times include the profile hooks |
| control | none (same Windows image booted directly) | `hvbench.exe <log>` | `arm=nohv` times for the ratios |

The two hypervisor passes are separate boots and separate claims. Times come from the timing pass, exit
counts and cycles from the profile pass; the tools never merge them.

## 1. Build

From the repository root on a Windows host with the x64 MSVC build tools and the staged stock inputs
that every `l1-stock-uefi` build needs (`build\w01\`, `build\w01_pin.h`, `build\tools\`):

```bat
firmware\build.cmd l1-stock-uefi debug
firmware\build.cmd l1-stock-uefi debug profile-off
lab\guest\build_hvbench.cmd
```

| Command | Output | Contents |
|---|---|---|
| `... debug` | `build\hv-l1-stock-uefi-debug.iso` | profile on: `HV_WITH_EXIT_PROFILE` defaults to 1 in C and in `stock_switch.asm` |
| `... debug profile-off` | `build\hv-l1-stock-uefi-debug-profile-off.iso` | `/DHV_WITH_EXIT_PROFILE=0` for `cl` and `ml64`; objects in `build\stock-uefi-debug-profile-off\` |
| `build_hvbench.cmd` | `build\hvbench.exe` | guest program, static CRT, no driver, no installer |

`release` takes the same optional third argument. Record the SHA-256 of each ISO with the serial log of
the boot that used it: a `--no-profile` guest log cannot tell which image it ran above.

The profile-off image carries no profile code. Its entry stub assembles to the same object code as the
stub without the hooks, and the linked EFI differs from a build of the base revision only in the PE link
timestamp (two copies) and the PE checksum. The two builds export different stub entry names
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
