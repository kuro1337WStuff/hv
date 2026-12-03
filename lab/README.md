# Supervised Hyper-V regression queue

From the project root on the Windows lab host (Python 3.11+, PowerShell 5.1, Hyper-V), run:

```powershell
python lab/hv_queue.py run
```

The default order is `l2`, `cpuid`, `npt-write`, `npt-remap`, `npt-cross`. To rebuild and run just two profiles: `python lab/hv_queue.py run --rebuild npt-write npt-remap`. Without `--rebuild`, the runner uses the already-built ISOs in `build/`. It freezes the ordered profiles and SHA-256 digests for this batch before asking Windows to launch the visible Hyper-V worker. Building and staging use the caller's existing privileges. No change to UAC, no service and no per-test approval. An operator must still authorize elevation when Windows requires it.

### Bench A runner: W04 return witness

In [trial 148](https://github.com/kuro1337WStuff/hv/blob/main/journal/trials/148.md#checkpoint-readback), `Checkpoint-VM` returned the correct child before Hyper-V exposed it in the checkpoint inventory. The original 19 checkpoints were still visible, and the VM still reported the old live parent. The receiver stopped before mount. A later locked read found the exact twentieth checkpoint. **148 is spent**; these host controls do not release that tree or reserve another boot.

The [149 reservation](https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-7284387194) uses those 20 retained IDs. Its starting live parent is 148's Off child, above 147's Off child and 146's Saved checkpoint. The W04 receiver must verify all three and their prior DVDs; only its own returned child can become checkpoint 21. Both earlier intents remain spent, even if an old run ID arrives with an ordinary worklist. Neither the reservation nor a host qualification opens the execution queue.

The W04 worker calls `Checkpoint-VM` once. Under the A lock, it accepts the returned child only when the VM's live parent, full ID set, owner, checkpoint lineage and prior DVD all agree. If the *entire* released state is still visible, it checks the vetoes and samples again after 250 ms, with a 30-second monotonic deadline. Mixed old/new observations, changed evidence, provider errors or a late result stop before mount. Only reads repeat; no receipt is reconstructed from a later inspection.

The 30 seconds bound **acceptance**, not how long a synchronous Hyper-V call can block. If the provider hangs, the worker keeps the A lock and cannot mount; a late reply is refused. Do not terminate it to free the lane or start a second worker on timeout.
 
For a one-shot submission, `hv_queue.send_session_documents` takes the already checked queue, manifest and descriptor bytes. Replacing those files after qualification cannot redirect this send. The transport still checks the connected loopback peer's PID. It does not grant admission: the caller verifies authorization and creates the exclusive reservation before sending. A missing acknowledgment is uncertain, not permission to retry.

The reservation alone does not admit a boot or authorize changing the listener. Use the detached `release/bench-a-runner` checkout only after a distinct owner decision binds the A-only cutover and single boot to the reviewed worker, companion, policy and original campaign STOP. Retire the identified idle broker and verify its listener and exclusive handle are gone before starting its replacement. From the ordinary sender, `lab\Get-HvStageIdentity.ps1 -LaneRoot <absolute hv-lane-a path>` must identify the new live stage. Neither that check nor a successful host test is guest evidence. Capture the same-call `HandleProtocol` return (Windows RVA `0x31245`, restored RSP, full `EFI_STATUS`) or the first bounded stop. Neither is a W04 kernel PASS.

### Unattended shutdown for a newly launched A session

Use `-RunOnce` when an already-authorized A session should retire without anyone pressing Q. Start it only after the previous session has been released, from the reviewed `hv-lane-a` checkout in an **already elevated** native Windows PowerShell. `$reservedRun` is the exact 32-character lowercase hexadecimal run ID from the approved work order.

Only a one-shot broker publishes `runOnce` and `stage` in the protected descriptor. For trial 149 both must match the reserved ID and the independently observed live stage. An interactive broker, an earlier descriptor, or a matching worker file without the live lease is not sufficient.

```powershell
powershell.exe -NoProfile -NonInteractive -File .\lab\Start-HvLabSession.ps1 -RunOnce $reservedRun -AdmissionSeconds 900
```

This command runs the listener in the foreground; run it as a separate process from the ordinary sender. It does not submit a guest. The sender still needs its own admission, frozen inputs and receiver checks. A wrong ID cannot start a batch. The deadline (1–3600 seconds; default 900) bounds **admission**: traffic cannot renew it, and it does not interrupt an admitted batch. After one matching attempt, including an uncertain failure, the listener runs its normal cleanup and exits. With no match it expires without starting a worker.

The launch process returns `4` for admission expiry; `0`/`1`/`2`/`3` mean complete/error or uncertain/stopped/attention respectively, **not** guest PASS. Preserve the sender and protected receipts; never infer safe replay from process exit. A subsequent cutover still needs independent evidence that the listener, publication and lease are gone.

This mode cannot be enabled on a process already running. In particular, it is not a retirement command for the 147 listener or a substitute for the frozen [148 release](https://github.com/kuro1337WStuff/hv/commit/dd98481a6c565885752b2212f0a3dc0ace69fbe6).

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

`--session` never falls back to elevation. The foreground process accepts a run ID and bounded JSON data on loopback, not commands or scripts. Anyone running as your account can submit lab batches while it is open. In ordinary checkouts it pins the `HV-SVM-L1` VM ID; the existing media digest, offline-network, checkpoint and console checks still apply. Guest images and the declarative `hv-profiles.json` can change between batches. Review new screenshots before adding PASS digests. The privileged worker, console reader and fixed COM1 collector are hash-checked and copied at launch; changes to that code require a fresh session. Build tools, the repo and the submitting terminal get no administrator token.

**Revoke:** press **Q** in the session window or close it. An active batch can also be stopped using the run-specific `stop` command. A cooperative STOP ends the session; it does not undo an issued Hyper-V operation. Closing the session installs no task, service, or logon trigger. Per-batch events and PNGs arrive in `build/runs/<id>/`; the protected worker copies and recovery artifacts are under the checkout-specific `HvLabSession-*` directory in native Program Files. Do not share its session descriptor.

For a manual handoff instead, `run --stage-only` builds/stages without starting a worker and prints a command for an existing administrator console. Staging is not a guest PASS.

### Two dedicated DVD-only lanes

The checkout containing the **reviewed runner** determines its VM. There is no lane argument, environment override, VM-name parameter or pool that assigns an available VM:

| Dedicated runner checkout directory name | Only target |
| --- | --- |
| `hv-lane-a` | `HV-SVM-L1-A` |
| `hv-lane-b` | `HV-SVM-L1-B` |

The original lab flow elsewhere still targets `HV-SVM-L1`; never use the original VM provisioner to create lanes. Do not point either lane at the primary VM, its disk, COM pipe, or checkpoints.

1. **Deploy trusted host code first**, as an ordinary user. Make the two sibling dedicated worktrees from the **same reviewed runner commit** (for example, `git worktree add --detach ..\hv-lane-a REVIEWED_COMMIT`, then repeat for `hv-lane-b` with the same commit). Check both revisions and host scripts before elevation. Use real local directories, not junctions, links, or aliases. Keep the runner scripts under operator control; never check a topic branch out in a runner or run feature-branch host scripts elevated. Create `build\runs` and `lab\media` in each runner as the ordinary user before starting its session.
2. **Provision once per lane.** In a 64-bit Windows PowerShell 5.1 administrator console, enter the trusted `hv-lane-a` worktree and run `& "$PSHOME\powershell.exe" -NoProfile -File .\lab\New-HvLane.ps1`; repeat from `hv-lane-b`. The provisioner accepts no arguments and requires at least 8 GiB available physical memory and 16 GiB free on the storage volume. Its VM store is `HvLabMachine-<VM name>` under native Program Files, not in either checkout. It refuses an existing VM or store. Each new Generation 2 VM stays Off with fixed 2 GiB RAM, two nested vCPUs, one empty boot DVD, no VHD, no NIC or COM connection, Secure Boot off, standard (not automatic) checkpoints, and no automatic start. A provisioning error can leave partial state for manual inspection.
3. **Build in the feature worktree**, without elevation (e.g. `firmware\build.cmd PROFILE`). Copy **only** its selected firmware ISO(s) to the chosen runner's `build\` and the reviewed, data-only `lab\hv-profiles.json` to that runner's `lab\`. Keep the manifest's ISO stems intact; compare SHA-256 on both sides of the transfer. Do not copy host scripts, Python, executables, modules, build tools, directories of artifacts, or links. Do not accept a topic-provided PASS hash as proof: leave new screens unapproved until independently reviewed.
4. **Run in that runner**, not the feature tree. Launch `powershell.exe -NoProfile -File .\lab\Start-HvLabSession.ps1`, approve UAC, and check the visible VM name and ID. Submit `python lab/hv_queue.py run --session PROFILE` in the same checkout, **without `--rebuild`**. Use explicit DVD firmware profiles; these VMs have no host COM connection for `l1-handoff`. For parallel work, open a separate supervised session and ordinary terminal in the other dedicated checkout. Do not update inputs while a batch using them is active.
5. **Watch or stop the exact lane and run.** In another ordinary terminal in the submitting runner's root, use `python lab/hv_queue.py watch RUN_ID` or `python lab/hv_queue.py stop RUN_ID` with the ID printed by that launcher. Q in the matching session window revokes that lane; detaching a `watch` does not stop the run. Keep the lane name, VM ID and run ID with its ISO digest, events and screenshots; the other checkout has its own `build\runs\`. STOP is cooperative, not a revert. Never automatically remove or restore VMs, stores, checkpoints, or run evidence after success, failure or STOP. Inspect them before taking any manual recovery action.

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

`l1-linux-admission` stages the pinned Linux payload and checks the first attempted kernel **instruction fetch**, not a boot. Prepare `build/linux-inputs/` once with `python lab/linux/prepare.py` (requires the checksum-pinned local Alpine 3.24.4 virt ISO used by lab provisioning). The packer rechecks the three input hashes. Run `python lab/hv_queue.py run --session --rebuild l1-linux-admission`. Reloading or seating Linux directly in Hyper-V would bypass the code under test.

Before `ExitBootServices`, L1 reads the fixed guest files from its own boot volume into private staging. After handoff it builds the Linux 2.15 `boot_params`, e820, GDT and identity map in owned RAM. L1's separate NPT must map that RAM and no private pages, leave the reserved hole absent, and deny execution. The only acceptable guest exit is a present final instruction-fetch NPF at kernel entry `0x1000200`, with `RSI=0x10000`. Do not lift NX to turn this admission check into an OS runner.

The admission image first measures fault-address precision using three fresh VMCBs and nonidentity guest mappings. Two instruction offsets share a page, then the first offset is used on a different page. L1 independently walks the guest tables; raw `EXITINFO2` must consistently be either the exact walked byte GPA or exactly its 4 KiB page base in all three arms. A different offset on the right page is not accepted. The Linux arm must match the independently established mode, retain its exact entry RIP and satisfy the original fault-cause, register, full-NPT and guard checks. This is a nested configuration measurement, not a universal AMD reporting rule.

`l1-linux-inputs` tests the post-handoff integrity gate with the same pinned media. Run `python lab/hv_queue.py run --session --rebuild l1-linux-inputs`. L1 flips one bit in its private staging buffer for the kernel, initramfs and command line in turn, restoring that byte before touching the next input. Each trial calls the real SHA-256 admission path and must identify the modified file (IDs 1, 2, 3) without issuing `VMRUN`. The restored set (ID 0) must reach the three control fetches and the Linux-entry fetch, all NX, for exactly four attempts. Neither the ISO nor any host file is modified by L1. This checks staged data against pins compiled into this firmware; it does not attest the firmware itself.

For a host-only layout check, use an x64 Visual Studio Developer Command Prompt at the repository root:

```cmd
cl /nologo /std:c11 /O2 /W4 /WX lab\tests\linux_layout_test.c /Fobuild\linux_layout_test.obj /Febuild\linux_layout_test.exe
build\linux_layout_test.exe build\linux-inputs\vmlinuz-virt build\linux-inputs\initramfs.cpio build\linux-inputs\cmdline.bin
```

`npt-cross` uses its own two-processor L1 payload. Rebuild with `firmware\build.cmd npt-cross`, then run `python lab/hv_queue.py run npt-cross`. The builder caches hash-pinned Limine v8 UEFI loader/header and Zig 0.13 tools under `build/tools`; first build needs network access. Other profiles remain UEFI applications. The cross test is read-only with respect to guest disks: it exits boot services via Limine, measures both local APIC IDs, runs four fixed L2 loads and halts on its evidence screen. Do not install this lab image as a host bootloader.

`npt-broadcast` is opt-in. It uses the two-processor L1 harness to request one synchronous Hyper-V flush of nested GPA translations for the selected NPT root across all processors. This is not a native `INVLPGB` test. Run `python lab/hv_queue.py run --rebuild npt-broadcast` to build and boot it. Only the [reviewed PASS screen](../journal/images/npt-broadcast-017.png) is accepted; the worker stops for inspection on any other display.

`forensic-write` is opt-in: `python lab/hv_queue.py run --rebuild forensic-write`. The same 16-bit store runs against a writable mapping and then a read-only mapping. The report uses the VMCB fault fields, decodes the destination and immediate byte from the fixed guest code at the saved RIP, and samples the owned backing byte before and after the protected attempt. It does not resume or emulate the faulting store.

`l1-cpu-contract`: run `python lab/hv_queue.py run --session --rebuild l1-cpu-contract` for the standalone, single-vCPU CPUID and state-switch fixture. L2 must see an explicitly virtual processor, use SSE2 across a CPUID exit, and finish at a denied MSR read. L1 checks its own state independently and must not resume the denied operation. The ISO contains the fixed guest only; it neither boots Linux nor changes run 045's NX policy.

`l1-serial-8250`: run `python lab/hv_queue.py run --session --rebuild l1-serial-8250`. A fixed L2 initializes a non-FIFO COM1, polls its line status, transmits `L2:8250` followed by LF, and halts. L1 checks the captured bytes separately from guest memory, then refuses one COM2 write. All port I/O terminates in the VM; no host serial device, Linux image, or serial IRQ is involved.

The opt-in standalone device contracts use `python lab/hv_queue.py run --session --rebuild PROFILE`. `l1-pit-irq0` checks two PIT channel-0 expirations on a controlled virtual timeline, actual L2 IRQ0 entry/return, a HLT wake and a master PIC specific EOI; it does not calibrate the TSC. `l1-console-tx` checks two phases of serial output, including CR/LF, and stops at overflow rather than truncating. `l1-power-s5` distinguishes a fixed guest's virtual power request from printed text and HLT; it never powers off the Windows machine. These are interface fixtures, not Linux boot results.

`l1-entry-guard` changes actual entry RSI and CR3 in separate arms and refuses each before VMRUN. Restored pinned media remains non-executable: one denied fetch, not a Linux boot. `l1-cpu-floor` tests virtual CPUID answers, CX8, CMOV and legacy SSE2 around repeated exits; the final MSR read is refused. `l1-page-pair` distinguishes a guest-linear fetch fault from a nested GPA fault using nonidentity mappings and unchanged private guards. Each is an opt-in standalone profile with the same build and queue commands above.

`l1-cr4-guard` arms the hardware CR4 write intercept before either fixed guest enters. A read must reach HLT. An attempt to set OSXSAVE must stop on MOV CR4 with the original CR4 and untouched progress byte; it is not forwarded or resumed. This is a dedicated denial fixture, not a general control-register emulator.

Offline admission checks do not boot the VM. With an archived `l1-entry-guard` ISO, use `build\tools\packenv\Scripts\python.exe lab\linux\verify_media.py PATH_TO_FROZEN_ISO SHA256_FROM_MOUNT_EVENT` to read its EFI boot catalog and independently hash the three FAT members. `python lab/linux/inspect_exec_layout.py build/linux-inputs/vmlinuz-virt` shows why the pinned ELF load flags alone are insufficient for executable mappings. The host `exit_budget_test.c` covers bounded return handling; this is not a watchdog able to interrupt a guest that never exits.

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

### Bounded Windows 10 L2 campaign (bench A, **after** trial 149)

Use this mode for a short, pre-reviewed sequence of **cold** Windows boots through standalone AMD L1. It does not replace the trial 149 runner or consume that approval. Bench B, the Windows reference VM, host boot settings and Intel hardware are out of scope. The cap is **four distinct images / 15 hours**, not a promise of four successful boots. No service, scheduled task, elevation prompt or retry loop.

**Prepare offline.** `python lab/prepare_windows_campaign.py SPEC.json ..\hv-operations\windows_l2.json NEW_DIRECTORY` creates the three runner scripts, a raw-byte SHA-256 manifest, hash-named `media/`, `campaign.plan` and a **proposed** board. It never changes the active board. Supply these JSON fields from the *released* post-149 baseline and reviewed feature commits:

| Input | Meaning |
| --- | --- |
| `campaign`, `expires` | New 32-character lowercase hexadecimal ID; UTC `YYYY-MM-DDTHH:MM:SSZ`. Expiration must be after the owner decision and within 15 hours of it. |
| `baseline.parent`, `baseline.ids` | Actual cold parent GUID and complete checkpoint GUID list. The adapter checks the live A tree before spending; do not copy the pre-149 baseline. |
| `baseline.dvdProfile`, `baseline.dvd` | Exact retained first-row DVD: `loader` with `d4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98`, or `return` with `d4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e`. A stop before mount leaves the loader in place; select the observed, reconciled baseline, not the intended target. |
| `rows[]` | One to four objects: `trial` (increasing integer above 149), `run` (new 32-hex ID), `gate` (`W04` then optionally `W05`), `iso` (file relative to the spec, or absolute), `sha256` (independently frozen hash). A changed feature or image needs a new plan; identical media cannot be retried. |

The v2 plan commits to exactly one `dvd=<profile> <lowercase SHA-256>` record. Only `C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-<profile>-<UPPERCASE SHA-256>.iso` is eligible for that baseline. The runner checks both the mounted name and the file's bytes before intent; it never searches for a matching DVD. Later rows require the previous row's `media\<lowercase SHA-256>.iso` under the protected campaign root. A digest cannot be reused from the baseline or any previous row. Digest-only v1 plans and their owner text are not accepted.

From an **ordinary** Windows PowerShell: `.\lab\Invoke-WindowsBootCampaign.ps1 -ReviewPlan NEW_DIRECTORY\campaign.plan | Format-List`. Review the filenames, media, source, proposed board, expiration, checkpoint inventory and goal for each row before using the displayed `OwnerText`. Review alone cannot arm anything. The real owner decision is one exact, separate, unedited comment on [#13](https://github.com/kuro1337WStuff/hv/issues/13) for the whole plan. Do not use 149's comment, change its board or clear its STOP to start a campaign.

#### Bench A release review (host only, #272)

**Who decides.** Before opening a timed grant window, the custodian of [ledger #13](https://github.com/kuro1337WStuff/hv/issues/13) records the independent operator's name, scope and explicit acknowledgment. For the next A-only #219/W04 row (first observation: #224 `HandleProtocol` return), the custodian may assign a named delegated release-review worker. The worker must accept that same scope and must neither propose nor execute the row. Acceptance establishes availability, **not release**; an issue assignment, repository privilege or owner grant does not establish acceptance. Without an available, acknowledged operator, record **HOLD — operator unavailable** once; do not allocate a trial, seek a grant or start a countdown. This delegation does not cover B, a reference VM, another row or guest-evidence review.

**What to compare.** Use the frozen `campaign.plan`, its independently retained SHA-256, the cold-baseline receipt, the package review, and the actual ledger entries. Work from copies for a rehearsal; no installation or board edit. Record the source of each observation:

1. **Identity and inputs:** match the A VM name and GUID, Off state, current parent GUID and complete checkpoint ID set, not just its length. Compare the IDs themselves to `plan.ids`. To reproduce the ledger digest, sort the lowercase `D`-format GUID strings in ordinal order and hash one ASCII GUID per line with an LF **including after the last GUID**; do not hash the comma-separated plan field. Match the *retained* DVD profile, path and bytes, not the intended target ISO. Match the campaign/run, target ISO, runner manifest and policy digests, row's issue/gate, falsifiable observation and UTC expiry. State what the stage cannot prove.
2. **Independent decision:** obtain the named operator's own explicit RELEASE or HOLD for the exact stage reviewed. Bind the decision to one row (A, issue/gate, campaign/trial/run, plan SHA-256), its baseline and evidence references, decision time and UTC cutoff no later than the plan expiry. A reservation, proposal or installed file is not a decision. Without an attributable matching disposition, **HOLD**, even if the owner grant and every byte match.
3. **Separate vetoes:** confirm a current owner decision for the exact plan, the active (not proposed) board eligibility, no STOP/revocation, no prior spend, and an independent disposition still valid for the same baseline. At the cutoff the grant is expired, not nearly valid. An intent without a completion requires reconciliation, never replay. Never change these inputs in order to pass the review.
4. **Handoff:** the operator records the decision on #13, or the custodian relays it there verbatim on the worker's behalf. Label the custodian as publisher, not decider; cite the assignment and acknowledgment, and retain the worker's original decision receipt with a stable reference and its SHA-256 in the ledger entry. A distinct GitHub login is not required. Do not infer RELEASE, rewrite a HOLD or hand off conflicting or unreadable evidence. Revocation of the assignment or release, changed bound inputs, or expiry ends eligibility; there is no automatic re-review, renewal or carry-forward.

**Execution boundary.** A paper RELEASE admits only the specified row to independent live preflight. It is not an owner grant, board admission, authority to clear STOP, or proof of execution. Only the separate authorized executor uses the protected installed runner; its checks of pins, grant, board, vetoes, cold baseline and locks still apply. Record actual execution from runner receipts, not the review. A rehearsal never invokes `-Execute`.

**Closed-case exercise.** Use [trial 150's journal and ledger closeout](https://github.com/kuro1337WStuff/hv/blob/7a29bf9f8df20ad88b673b1747982720fde445cf/journal/trials/150.md) and the retained `evidence/150/{released-cold-baseline.host.json,one-row-review.host.json,package/campaign.plan}`. Reconstruct #219/W04's diagnostic row without using the proposed board as proof of release. The correct disposition is **no boot**: owner decision verified; no operational release; STOP and closed board retained; grant expired at 12:15 UTC on December 1. No installed runner or run intent was observed. No later decision can make this row current again.

**Reproducible controls.** From the topic root in ordinary Windows PowerShell 5.1 run these in separate processes. They use disposable files and provider fixtures, not live GitHub, Hyper-V, or a protected campaign installation:

```powershell
powershell.exe -NoProfile -NonInteractive -File .\lab\tests\windows_campaign_test.ps1
powershell.exe -NoProfile -NonInteractive -File .\lab\tests\windows_campaign_runner_test.ps1
```

Require exit 0 **and** the terminal fixture pass record from each process. Check both sides: the valid fixture can reach the expected decision/effect order; a closed board, missing grant, reasserted STOP, expiry, spent intent or changed cold baseline cannot initiate another attempt. The fixture's simulated effects are not VM effects. The native tests check the board and runner, not who accepted the review duty or issued the disposition; those require separate ledger evidence.

**STOP writer interlock.** The publisher keeps `stop-writer.lock` permanently in the operations root. The runner does not create, delete, rename or write it. When present, the runner must identify the exact regular, single-link, zero-length file and acquire byte zero without waiting before inspecting the directory. An active writer, an unrecognizable object, any other matching STOP/REVOKED entry, or a lock namesake in a campaign, media or evidence directory still blocks. Never delete the lock to make a run eligible. A successful sample says only that no veto was observed at that boundary; the board, grant, baseline, expiry and later live checks still apply.

**Release and start.** Only after the previous run is reconciled and the bench is released through its normal process: stage reviewed scripts, manifest, plan and `media/` in a fresh `%ProgramFiles%\HvWindowsBootCampaign-A`. The root requires a protected DACL with inheritable full control for Administrators and SYSTEM, owner Administrators or SYSTEM; no other writer on the tree. Give the VM/service any needed **read-only** media access. Install `grant.id` as the bare ASCII decimal comment ID (no newline) and use the exact reviewed proposal bytes as the released `windows_l2.json`. Never replace an existing bound campaign or remove a veto with this procedure. The read-only default is `-Status`. In one already-elevated native Windows PowerShell console:

```powershell
$runner = "$env:ProgramFiles\HvWindowsBootCampaign-A\Invoke-WindowsBootCampaign.ps1"
& $runner -Execute -PlanSha256 $reviewedDigest -Verbose
```

**Interpretation.** The runner takes the A broker lock and mutex, spends a create-only intent, checkpoints once, mounts its exact ISO, selects firmware and starts A. `started.json` means the host actually saw A running; the boot receipt binds three console samples. Neither is a guest pass. A separate reviewer correlates actual guest evidence to the run and publishes `<run>.guest` first and `<run>.review` last in the protected root (canonical LF formats in `Read-WindowsCampaignReview`, `WindowsBootCampaign.ps1`). Retain raw traces and identify the reviewer; do not manufacture evidence from the intended result. W04 needs a build-identified L2 kernel event **after** the loader. Progress to another boot also needs an orderly Off and the unchanged parent. W05 needs a process from the **installed L2 Windows system volume** with build and volume GUID. Neither the reference VM, WinPE, Setup, nor an EFI screen qualifies. Campaign A attaches no VHD; installed content must actually be served to L2 by the reviewed L1 media/device.

`Wait` means evidence is missing; no next boot. `Done` means reviewed W05. `Exhausted` means no rows remain, **not** Windows success. A veto, expiry, unexpected VM state, failed or partial attempt stops progression; preserve artifacts and reconcile before planning anything else. **Ctrl+C** ends the foreground controller; a `STOP` file in the operations or campaign root vetoes further actions. An issued Hyper-V operation can finish. Never delete a receipt or force A off to make the controller advance.

### Trial 154: custody of the running A terminal, not another boot

[#219/W04](https://github.com/kuro1337WStuff/hv/issues/219) needs an independently verified cold baseline before anyone can propose a row for [caller #307](https://github.com/kuro1337WStuff/hv/pull/307). That caller is **host-qualified only**: commit `dab3a4afcda04973ad8085a3eefbae31da9eec2f`, ISO `06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6`, [catalog and controls](https://github.com/kuro1337WStuff/hv/issues/305#issuecomment-7393521264). It compares the second call at `0x31288` and full return status at `0x3128a` with an earlier stop. Do not mount it here. Nothing in this procedure books a trial, authorizes a boot, proves kernel progress, or releases B.

**What is frozen.** This entry accepts only the terminal already produced by the spent trial 154 run `51b3e55f22a74d97bb48af428e1ca000`, on AMD `HV-SVM-L1-A` (`af1b9ae6-ff90-4d62-9aab-43cb3794bf97`). Source receipts live in `C:\Program Files\HvWindowsBootCampaign-A-Post153`; the original campaign at `C:\Program Files\HvWindowsBootCampaign-A` and the [#300](https://github.com/kuro1337WStuff/hv/pull/300) custody installation at `C:\Program Files\HvWindowsBootCustody-A-153` remain immutable. The #301 v3 helper is from `a2207a26b275fc0d793a22846f8e4926373c965d`. The independent archive is `C:\Users\Loki\projects\hv-operations\evidence\154`, including the staged `package` and `post-controller-observation.host.json`; it is not an alternate installation.

| Binding | Frozen value |
| --- | --- |
| 154 plan / boot SHA-256 | `78f481a168565dfccb25d66326bb30169533c2371313d8f55b939e3c452e4643` / `e5eb95c4af19893954c7ba41b9a03187a67edd6576ca960a52377c1149446bc7` |
| 154 intent / completion SHA-256 | `518aeadfdc57f6028c119cc4f9045150fed63833f998c2c4ac395bd6c9e8d558` / `7df393ee8c7c04fa342f92a266efaad957b8c58ec6b54f62449a35f6efc1052a` |
| Boot-only grant / original boot | [#13 comment 7392186820](https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-7392186820) at `2026-12-03T21:02:15Z` / `2026-12-03 21:44:26 GMT` |
| 153 retained DVD / 154 mounted DVD | `C:\Program Files\HvWindowsBootCampaign-A\media\d4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e.iso` / `C:\Program Files\HvWindowsBootCampaign-A-Post153\media\6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5.iso` |
| Original terminal PNG / observed live RGB565 | `9814a1718586686ecafa45bfcd8f5032bd839bf08cbcfdbe21bba4ae2861bbea` / `306c29ce8de86aa7df3ef8ad7116126d8cd6442d78a48d8d6cc3cfb8ddf5392a` |
| Predicted Saved RGB565, **not an observation** | `3043f2c46eb67d5e7806be4f29e4252dcd45b72a6bddf04cb09854cbe62d357c` |

The first 23 IDs are the exact sorted set in the frozen `package\campaign.plan` and 153 Off receipt (`513626f8bd2b9ee30376f6cdf0c9ce9ea4551d511a0581abb3dbb6bcba91c556`). They include the 153 cold `d3b0fc45-b4ac-4b0b-a461-9bd6f08378c0` → 153 Saved `8312e5e6-56d6-4767-ba83-a016a6c72e72`. ID 24 is the 154 Off child `fb96cd1b-4f79-4fdb-a562-d046f0158f4b` of that Saved checkpoint, containing the 153 DVD. At 21:52 UTC the **running** VM had that cold child as live parent and the **154** DVD mounted. Inspect compares the entire original ID/parent/state tree, both DVD identities, the 154 source chain and the live frame, not just the count. ID 25 must be a *new*, uniquely returned Standard Saved child of ID 24 with the 154 DVD. No such child is claimed here.

The 153 cold checkpoint still has its earlier loader DVD: `C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-loader-D4AE62551BED9D40024FB8572183D88FCC6CC67DB3B37A11C7509C4C18710E98.iso`. Neither the 153 Saved checkpoint nor the 154 cold checkpoint should contain this loader: both need the exact protected 153 return DVD. An equal digest at a different path is not the same device history.

**Review and preview (no install or mutation).** In an ordinary native x64 Windows PowerShell 5.1 console, run the disposable contract test. It uses the reviewed #301 Git object locally; no Hyper-V, live ledger or protected installation. Require exit 0 and `PASS: host-only 154 custody contracts`. For the real read-only preview the operator separately needs host read access and the independently reviewed SHA-256 of the exact entry bytes. Use a fresh no-profile process; the fixed 154 custody root must not exist yet.

```powershell
$ps51 = 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe'
& $ps51 -NoProfile -NonInteractive -File 'C:\Users\Loki\projects\hv-w04-custody154\lab\tests\w04_terminal_custody_test.ps1'
$src = 'C:\Users\Loki\projects\hv-w04-custody154\lab\Invoke-W04TerminalCustody.ps1'
& $ps51 -NoProfile -File $src -PreviewScriptSha256 $reviewedSha256
```

`PreinstallPreviewOnly` issues no owner request and writes no receipt. Both preview and installed inspection take the existing A mutex and exclusively open the existing `active.lock` for read. They release both after inspection. Do not change a board, clear STOP, relax an ACL or install anything to make a refusal go away. In particular, there is **no 154 custody grant supplied** by the boot, by #307, by a fixture or by this text.

**Installed inspection and decision.** Installation is outside this command. Only a separately authorized administrator may stage the reviewed file, without replacement, in the new `C:\Program Files\HvWindowsBootCustody-A-154` root. Require a protected DACL with inheritable Administrators and SYSTEM full control, only trusted writers and protected ownership; independently compare the installed SHA-256 with the reviewed digest. Never reuse or repair a custody store. The entry never elevates, installs, boots, mounts, restores or accepts alternate paths/trials.

```powershell
$dst = 'C:\Program Files\HvWindowsBootCustody-A-154\Invoke-W04TerminalCustody.ps1'
$expires = [datetime]::UtcNow.AddHours(2).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
$r = & $dst -Inspect -Expires $expires
$r | ConvertTo-Json -Depth 8
```

In a fresh native no-profile console, the reviewer records the locked `InspectOnly` output and compares all 24 identities, lineage and evidence. The inspection digest is SHA-256 of the ordered compact JSON in UTF-8 (no BOM or newline), independent of the clock, grant and expiry. Inspection is read-only and cannot post a decision. Only the repository owner can authorize custody by posting the **exact** `OwnerText` as a distinct, new, unedited, post-boot comment on [ledger #13](https://github.com/kuro1337WStuff/hv/issues/13). Neither the 153 custody comment nor the 154 boot comment qualifies. Bind the inspected digest, module, VM, plan, run, operation and exclusive UTC cutoff (at most 24 hours from issue); allow time for fresh verification.

**Only with that separate decision:** the executor uses an already elevated native, foreground, no-profile console, the new decimal `$approval`, and the exact `$inspection` and `$expires` approved above. Do not run Apply to see if it works. Preserve all partial receipts for reconciliation; no retries.

```powershell
& $dst -Apply -ApprovalId $approval -InspectionSha256 $inspection -Expires $expires
# Only after PowerOffObserved: start a NEW native process.
& 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe' -NoProfile -File $dst -VerifyOff -ApprovalId $approval -InspectionSha256 $inspection -Expires $expires
```

The first create-only `intent.json` spends this operation. Apply asks for **one** Standard checkpoint. `saved.json` requires its returned identity, the 25-ID graph and an actual CIM thumbnail from that checkpoint. The predicted comparison plane halves the *already quantized* R5, G6 and B5 channels separately in each little-endian top-down pixel; the live plane is not dimmed. Only after rechecking both real frames, graph, distinct owner decision, vetoes and leases can Apply issue **one** `TurnOff`. No power change on a bad preflight or mismatched Saved observation. `poweroff.json` records an actual Off observation, not authority for any further effect. The fresh `-VerifyOff` process must re-read the protected chain, actual Off state, 25 IDs, DVD and Saved frame before creating `off.json` with the sorted IDs, saved child/parent and receipt hashes. Retain all four receipts. Missing/expired evidence or any partial/uncertain effect is a hold for independent review, not permission to retry or boot #307.
