# Supervised Hyper-V regression queue

From the project root on the Windows lab host (Python 3.11+, PowerShell 5.1, Hyper-V), run:

```powershell
python lab/hv_queue.py run
```

The default order is `l2`, `cpuid`, `npt-write`, `npt-remap`, `npt-cross`. To rebuild and run just two profiles: `python lab/hv_queue.py run --rebuild npt-write npt-remap`. Without `--rebuild`, the runner uses the already-built ISOs in `build/`. It freezes the ordered profiles and SHA-256 digests for this batch before asking Windows to launch the visible Hyper-V worker. Building and staging use the caller's existing privileges. No change to UAC, no service and no per-test approval. An operator must still authorize elevation when Windows requires it.

### One launch for a supervised session

From the checkout, run **once** and approve the Windows elevation prompt:

```powershell
powershell.exe -NoProfile -File .\lab\Start-HvLabSession.ps1
```

Leave the visible **LAB SESSION READY** window open. The ordinary build terminal can now submit any number of finite batches without another UAC prompt or a pasted worker command:

```powershell
python lab/hv_queue.py run --session --rebuild vcpu-mxcsr
```

For all five standalone profiles in dependency order, use `python lab/hv_queue.py run --session --suite standalone --rebuild`. The batch runs handoff (including its COM1 capture), L2 entry, CPUID resume, write protection and backing-frame remap. It stops at the first missing or unexpected result. Use the printed run ID with `watch` or `stop`. Omit `--rebuild` to use existing images. Explicit profiles and `--suite` are alternatives; the default queue is unchanged.

`--session` never falls back to elevation. The foreground process accepts a run ID and bounded JSON data on loopback, not commands or scripts. Anyone running as your account can submit lab batches while it is open. It pins the `HV-SVM-L1` VM ID; the existing media digest, offline-network, checkpoint and console checks still apply. Guest images and the declarative `hv-profiles.json` can change between batches. Review new screenshots before adding PASS digests. The privileged worker, console reader and fixed COM1 collector are hash-checked and copied at launch; changes to that code require a fresh session. Build tools, the repo and the submitting terminal get no administrator token.

**Revoke:** press **Q** in the session window or close it. An active batch can also be stopped using the run-specific `stop` command. A cooperative STOP ends the session; it does not undo an issued Hyper-V operation. Closing the session installs no task, service, or logon trigger. Per-batch events and PNGs arrive in `build/runs/<id>/`; the protected worker copies and recovery artifacts are under the checkout-specific `HvLabSession-*` directory in native Program Files. Do not share its session descriptor.

For a manual handoff instead, `run --stage-only` builds/stages without starting a worker and prints a command for an existing administrator console. Staging is not a guest PASS.

### Firmware build modes

Use `firmware\build.cmd <profile> [debug|release]` from the repository root. These commands build only; they do not stage or boot a VM.

```powershell
firmware\build.cmd l1-package           # build/hv-l1-package.iso
firmware\build.cmd l1-package debug     # build/debug/hv-l1-package.iso
firmware\build.cmd l1-package release   # build/release/hv-l1-package.iso
firmware\build.cmd npt-cross release    # build/release/hv-npt-cross.iso
```

| Mode | Native x64 EFI (MSVC/MASM) | Cross ELF (`npt-cross`, `npt-broadcast`) |
|---|---|---|
| Omitted | Original `/O1`, full evidence screen | Original `-O2`, full evidence screen |
| `debug` | `/Od`, C and assembly symbols; PDB beside the EFI; optional exit trace on | `-Og`, DWARF and frame pointers |
| `release` | `/O2`; optional exit collection and formatting compiled out | `-O3`; required per-CPU exit samples and flush evidence retained |

`probe` names the read-only boot probe (`firmware\build.cmd` with no arguments still builds it). Explicit modes separate objects, payloads, symbols and ISOs under `build/<mode>/`; only dependencies in `build/tools/` are shared. The output ISO keeps its profile's existing **filename**. Unknown profiles or modes and extra arguments fail before fetching tools. Missing tools, compilation, link or packaging failures return a nonzero exit status; an existing ISO is not evidence that the new build succeeded.

Release removes optional evidence such as per-exit register dumps, not bounds checks, feature gates, stop reasons, NPT protections or guest-state validation. The package still checks the captured guest UART marker; `forensic-write` still reports and validates the fault it exists to diagnose. Neither mode assumes an instruction set beyond the existing target and fixture feature checks. The queue above still uses the omitted mode and its reviewed screen digests; do not substitute a release image for an evidence run.

A successful build is not a guest pass or a speed measurement. Compare times only for matched workloads on the same host with independent runs. In particular the W04 Windows investigation's single-step receipts are required evidence: compiling an optimized image does not turn that investigation into a production run.

### Test profiles

`l1-handoff` tests L1 without an L2 guest. Run `python lab/hv_queue.py run --session --rebuild l1-handoff`. Use a fresh session that supports serial capture, or omit `--session` to use a one-batch worker. The VM must already expose COM1 at `\\.\pipe\HV-SVM-L1-COM1`; close any serial viewer first. The worker requests evidence after boot and saves `l1-handoff.serial` in the run directory. Acceptance requires the ordered handoff, memory ownership, expected allocation failure and halt markers **and** the matching framebuffer terminal. A screenshot alone is not a serial test.

`l1-l2` launches one fixed 16-bit guest **after** `ExitBootServices`, from the standalone L1's private stack. Run `python lab/hv_queue.py run --session --rebuild l1-l2`. Only the guest code page is NPT-mapped; it executes `MOV AX,0x4C32; HLT`. The framebuffer must report the observed HLT exit (`0x78`), RIP (`0x1003`) and RAX (`0x4C32`). Unlike `l1-handoff`, this profile does not require a COM1 handshake. Unlike the original `l2` profile, it cannot allocate pages or print using UEFI boot services after handoff.

`l1-cpuid` tests a second entry into the same L2 after `ExitBootServices`. Run `python lab/hv_queue.py run --session --rebuild l1-cpuid`. L1 handles only the fixture's synthetic CPUID request (`EAX=0x400000FE`, `ECX=7`). L2 compares all four response registers after resume and branches to different halts for success and failure. The framebuffer must show the CPUID exit (`0x72`), the resume address, two entries, and the success HLT (`0x78`) with `RAX=0x50415353`.

`l1-npt-write` tests the same L2 store twice after `ExitBootServices`. Run `python lab/hv_queue.py run --session --rebuild l1-npt-write`. With GPA `0x2000` writable, the store must change the backing byte from `0x5A` to `0xA5` and reach `HLT`. L1 then resets the byte, clears the leaf write bit and requests a local TLB flush on re-entry. The second store must exit at the store instruction with a final-write protection fault for GPA `0x2000`, leaving `0x5A` intact. The profile stops at the fault; it does not emulate the store.

`l1-npt-remap` tests a backing-frame change after `ExitBootServices`. Run `python lab/hv_queue.py run --session --rebuild l1-npt-remap`. On the same vCPU, the same load from GPA `0x2000` must return `0xA11A` from frame A, then `0xB22B` from frame B after remapping and requesting a full local translation flush. Both entries must reach the same `HLT`; both backing words must remain intact. The mapping stays read-only throughout.

`l1-package` runs four dependent checks after firmware handoff in one boot. Use `python lab/hv_queue.py run --session --rebuild l1-package`. A fresh VMCB and guest mappings separate each fixture; the first mismatch prevents the next fixture from running. Require all four, not just the title:

1. A 64-bit guest changes its integer and legacy FP state at `VMMCALL`. After resume, guest SSE and x87 calculations must return 1 and 12; L1's independent register bank must survive both exits. No AVX/XSAVE claim.
2. An unsupported CPUID request must stop at the CPUID instruction on the first entry. A separate `UD2` guest must take one injected fault, return past `UD2`, and reach a success HLT.
3. An L2 store at `0x2FFF` must succeed; the next at `0x3000` must fault without modifying the adjacent private backing. L1 checks the entire four-level NPT against the allowed frame list before and after entry.
4. Check deferred and priority-masked interrupts, virtual timer expiry following HLT, and byte-at-a-time output from L2 to a virtual UART. The captured guest marker must accompany the independent post-wake guest halt; there is no host port passthrough. This fixture's interrupt acknowledgement is not a PC interrupt-controller implementation.

`npt-cross` uses its own two-processor L1 payload. Rebuild with `firmware\build.cmd npt-cross`, then run `python lab/hv_queue.py run npt-cross`. The builder caches hash-pinned Limine v8 UEFI loader/header and Zig 0.13 tools under `build/tools`; first build needs network access. Other profiles remain UEFI applications. The cross test is read-only with respect to guest disks: it exits boot services via Limine, measures both local APIC IDs, runs four fixed L2 loads and halts on its evidence screen. Do not install this lab image as a host bootloader.

`npt-broadcast` is opt-in. It uses the two-processor L1 harness to request one synchronous Hyper-V flush of nested GPA translations for the selected NPT root across all processors. This is not a native `INVLPGB` test. Run `python lab/hv_queue.py run --rebuild npt-broadcast` to build and boot it. Only the [reviewed PASS screen](../journal/images/npt-broadcast-017.png) is accepted; the worker stops for inspection on any other display.

`forensic-write` is opt-in: `python lab/hv_queue.py run --rebuild forensic-write`. The same 16-bit store runs against a writable mapping and then a read-only mapping. The report uses the VMCB fault fields, decodes the destination and immediate byte from the fixed guest code at the saved RIP, and samples the owned backing byte before and after the protected attempt. It does not resume or emulate the faulting store.

`vcpu-gpr` is opt-in: `python lab/hv_queue.py run --rebuild vcpu-gpr`. A fixed 64-bit L2 guest checks its integer registers after each of two CPUID intercepts. Expected path: CPUID, CPUID, success HLT. This test does not cover interrupt delivery, extended state, or vCPU migration.

`vcpu-xmm` is opt-in: from the repository root, run `python lab/hv_queue.py run --rebuild vcpu-xmm` to build and run `build/hv-vcpu-xmm.iso`. To build without starting a VM, run `firmware\build.cmd vcpu-xmm`. The profile checks 128-bit XMM register contents across nested guest exits and resumes. It does not test MXCSR, x87/MMX, AVX upper lanes, or general XSAVE state.

`vcpu-mxcsr` is opt-in. From the repository root, run `python lab/hv_queue.py run --rebuild vcpu-mxcsr` to build and run `build/hv-vcpu-mxcsr.iso`, or `firmware\build.cmd vcpu-mxcsr` to build it without starting a VM. This profile checks whether the L2 guest retains its SSE control/status register (MXCSR) across nested exits and resumes. It does not test XMM register contents, floating-point arithmetic correctness, or full XSAVE state.

`vcpu-fpstate` combines the integer-register and legacy floating-point switch in one 64-bit guest. Run `python lab/hv_queue.py run --session --rebuild vcpu-fpstate` in the foreground lab session. The same guest changes its x87 stack and rounding controls, integer registers and XMM values before a VMMCALL, then uses the restored state after resume. The host checks its own state after each exit. This is a legacy FXSAVE/FXRSTOR path, not AVX/XSAVE or vCPU migration.

`irq-wake` is opt-in: `python lab/hv_queue.py run --rebuild irq-wake`. L1 intercepts the fixed guest's HLT and queues one maskable virtual interrupt. The handler records its return RIP and count; the resumed guest separately records forward progress. This exercises virtual HLT emulation without a host timer, device IRQ, or physical sleep.

`irq-shadow` is opt-in: `python lab/hv_queue.py run --rebuild irq-shadow`. The guest makes a checkpoint while interrupts are disabled. L1 verifies the original virtual IRQ is still pending there and resumes without queuing it again. The handler records which instruction had just completed and its return address; both must match the end of the `STI` shadow.

`irq-priority` is opt-in: `python lab/hv_queue.py run --rebuild irq-priority`. Before guest entry, L1 queues vector `0x41` once at virtual IRQ priority 4 with `V_TPR=4`. With interrupts enabled, no interrupt shadow, and `V_IGN_TPR=0`, equal priority must block delivery: at the guest's `VMMCALL` checkpoint the IRQ must still be pending and the handler count must be zero. L1 then lowers only `V_TPR` to 3 and resumes. The same IRQ must be delivered exactly once, without being queued again.

`exception-ud` is opt-in: `python lab/hv_queue.py run --rebuild exception-ud` builds and boots `build/hv-exception-ud.iso`. The fixed 64-bit L2 guest executes `UD2`, which raises the invalid-opcode fault (`#UD`, vector 6). Unlike a trap, this fault identifies the `UD2` instruction itself, not the instruction after it. Inspect the guest evidence screen; an unreviewed screen does not advance the queue.

**Watch:** leave the launcher open for live transitions, or use `python lab/hv_queue.py watch RUN_ID` in another terminal. The launcher prints the actual ID and commands at startup. Before every boot, `NEXT` names the profile and gives you five seconds to veto it; no response means continue. VMConnect can also display `HV-SVM-L1`; view only while the queue owns it.

**Stop:** press **Q** in the worker window, **Ctrl+C** in the launcher, or run `python lab/hv_queue.py stop RUN_ID` from another terminal. Stop is cooperative: an already-issued build or Hyper-V operation may finish. The runner does not undo that operation, restore snapshots automatically or power off the VM merely because you stopped watching. Interrupting a separate `watch` window detaches the observer; use `stop` to stop the queue. Start a fresh batch after inspection; a stopped run is not resumed implicitly.

**Results:** `build/runs/RUN_ID/` contains the frozen queue (`queue.json`), timestamped events (`events.jsonl`) and captured console evidence. An exact match to a reviewed guest success screen is required to advance. A reviewed skip is not a pass; an unrecognized screen times out for operator review. A booted VM, an exit code from the launcher, or text printed by a build is not guest evidence. New guest output requires independent review before changing the expected result. Exit codes: `0` complete, `2` stopped, `3` attention, `1` runner error.

Only known firmware profiles in the isolated project VM are eligible. Each batch preserves the starting state with a checkpoint; inspect checkpoint storage as it accumulates. No host boot changes, networking changes, background source edits, automatic commits, or retries of failures. Review evidence before adding it to the [journal](../journal/README.md). Raw batch artifacts stay local.
