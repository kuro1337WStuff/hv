# Supervised Hyper-V regression queue

For scheduling across both dedicated lanes, see [task-board dispatch, holds and recovery](#re-read-a-task-board-after-every-result).

From the project root on the Windows lab host (Python 3.11+, PowerShell 5.1, Hyper-V), run:

```powershell
python lab/hv_queue.py run
```

The default order is `l2`, `cpuid`, `npt-write`, `npt-remap`, `npt-cross`. To rebuild and run just two profiles: `python lab/hv_queue.py run --rebuild npt-write npt-remap`. Without `--rebuild`, the runner uses the already-built ISOs in `build/`. It freezes the ordered profiles and SHA-256 digests for this batch before asking Windows to launch the visible Hyper-V worker. Building and staging use the caller's existing privileges. No change to UAC, no service and no per-test approval. An operator must still authorize elevation when Windows requires it.

From an x64 MSVC developer prompt, `python lab\host_tests.py` builds and runs every host test under `lab/tests` that needs no staged input, as the Host controls workflow does, and those of the run loop where their staged inputs are there. It runs several at a time, at most `--jobs N`; its docstring names what else it needs, and a new test file there fails the run until the runner lists it.

### Windows-visible core and SMT inventory (host only)

From the project root, use an ordinary local x64 Windows shell with x64 Python 3.11+. The first command runs synthetic binary fixtures only; the second inventories the current host. Neither needs Hyper-V, elevation, affinity changes, a driver, or firmware access.

```powershell
python -m unittest -v lab.tests.win_core_inventory_test
python lab/win_core_inventory.py
```

Read `os_visible.cores` as one active physical core per row. Its `logical_processors` are the members of that core (SMT siblings when more than one). `G:N` means Windows processor group `G`, bit `N` of its 64-bit affinity mask; `core-G:N` uses the lowest member as a deterministic label, not a persistent hardware/APIC ID. Identical topology produces identical labels regardless of record order. `independent_active_processors` comes from [`GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)`](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-getactiveprocessorcount). Exit zero means valid inventory and agreeing counts, **not** a target pass. Malformed data or a failed query exits nonzero with a diagnostic; if the two snapshots disagree, the JSON preserves both counts and exits nonzero. Recollect before drawing conclusions.

`target.observed_shape_matches` compares only the observed sibling sets to 16 cores with two threads each (32 total). SMT disabled can legitimately show 16 single-member rows. `cpu_model_registry` is the separate local Windows CPU 0 brand string, or `null` if unavailable. Neither a matching name nor matching counts qualifies a board, shows disabled cores, tests another SKU, or demonstrates that a hypervisor launched any core.

ABI: [`GetLogicalProcessorInformationEx(RelationProcessorCore)`](https://learn.microsoft.com/windows/win32/api/sysinfoapi/nf-sysinfoapi-getlogicalprocessorinformationex) returns one variable-sized [EX record](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-system_logical_processor_information_ex) per active core across all groups. On x64 each [`PROCESSOR_RELATIONSHIP`](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-processor_relationship) for a core has `GroupCount == 1`; the first [`GROUP_AFFINITY`](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-group_affinity) begins at byte 32 of the EX record. The next record starts at the current record's declared `Size`, not a fixed stride.

To map unified L3 sharing on the same local host, run `python lab/win_core_inventory.py --l3`. It adds the Windows release and `major.minor.build` under `windows` alongside `cpu_model_registry`. Each `unified_l3.caches` row gives the reported size in **bytes**, the `G:N` members, and the core labels that intersect them. The extra `RelationCache` query walks each record by `Size`. On x64 the [`CACHE_RELATIONSHIP`](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-cache_relationship) mask starts at EX byte 40: a zero count in the legacy Windows 10 reserved word selects one `GroupMask`; a nonzero `GroupCount` selects that many 16-byte group affinities.

`unified_l3.coverage` is `exact` only when every measured LP belongs to exactly one unified L3, no cache names an unknown LP, and siblings stay together. `absent` means no unified L3 was reported; `inconsistent` retains the memberships and lists missing, unknown, or overlapping LPs and split sibling cores. Both exit nonzero, as does disagreement with the independent active count. A malformed record or failed query instead exits nonzero with a diagnostic, not an empty topology. `target.core_shape_with_exact_l3_coverage` checks the original 16×2 core shape plus those coverage and count checks, not a specific cache size or CPU identity. Cache rows are not CCD IDs, scheduler evidence, benchmarks, or qualification of this or another SKU.

### Host-only legacy PIC discovery and IRQ0 regression

Use the root of the **combined source tree** in an ordinary x64 MSVC Developer Command Prompt. Build and run both controls there; each compile and each program must exit zero. These commands need no firmware build, queue session, VM or port I/O.

```bat
cl /nologo /std:c11 /W4 /WX /TC lab\tests\pic8259_test.c /Fo"%TEMP%\pic8259_test.obj" /Fe"%TEMP%\pic8259_test.exe" && "%TEMP%\pic8259_test.exe"
cl /nologo /std:c11 /W4 /WX /TC lab\tests\pit_pic_test.c /Fo"%TEMP%\pit_pic_test.obj" /Fe"%TEMP%\pit_pic_test.exe" && "%TEMP%\pit_pic_test.exe"
```

- **Discovery/init (`pic8259_test`).** The pinned [`probe_8259A()` and `init_8259A(0)` in Linux v6.18.60](https://github.com/gregkh/linux/blob/v6.18.60/arch/x86/kernel/i8259.c) use scalar bytes (hex here): `a1←ff`, `21←fb`, then read `fb` at `21`. Initialize master `20←11`, `21←30,04,01` and slave `a0←11`, `a1←38,02,01`. Each chip consumes only its own words. ICW1 clears its mask; only after ICW4 does its data port become an IMR again. Both chips must finish for pair readiness; cached masks can then be restored and read back. In the interleaved control the slave finishes first and accepts `38` as a mask while the master still expects ICW4. Wrong words, mid-sequence restarts and unsupported writes must leave the **whole pair** byte-for-byte unchanged; refused reads leave the output sentinel untouched. This tests fixed vector bases, cascade wiring and 8086 normal-EOI *setup*, not command-port status, polling, EOI service, arbitration or cascade/SCI delivery.
- **IRQ0 service (`pit_pic_test`).** `pit_pic.h` shares the master's ports and vector, not the pair's programming state. Check the consumer's vector against wire value `30`, not another model constant. A one-shot expiring while masked must remain pending; unmask with `21←fe`, take it once, then mask with `21←ff` before acknowledging with `20←60`. An edge latched during service survives the EOI. The consumer must refuse early takes, premature/duplicate EOIs, `61` and non-specific `20` EOIs, other IRQ masks and slave accesses without changing state. These controls distinguish an IRQ0 service regression from a PIC setup regression; neither host process delivers an interrupt to a vCPU.

[065](../journal/runs/065-l1-pit-irq0.md) observed two IRQ0 entries and EOIs and one wake on the earlier guest fixture, **not** a guest ICW sequence on this tree. [068](https://github.com/kuro1337WStuff/hv/blob/3dc7e8b23103bfddcf568c708104f88660d5920a/journal/trials/068.md) remains FAIL/ATTENTION: the final refusal receipts for both chip states, cookie and entry count were not visible. [072](https://github.com/kuro1337WStuff/hv/blob/3dc7e8b23103bfddcf568c708104f88660d5920a/journal/trials/072.md) isolated label width, not row exhaustion, using host-supplied values. None of these host controls supplies the missing guest receipts or shows Linux selected a PIC.

### Shared input pulses for PIT channels 0 and 2

[`PitShared`](../firmware/pit_shared.h) accepts the same absolute count of completed PIT pulses for both channels. Reads and writes never advance time. The [host test](tests/pit_shared_test.c) interleaves channel-2 calibration reads and gate changes with channel-0 clockevents; it does not execute Linux, measure TSC frequency or inject interrupts. From the same Developer Command Prompt:

```bat
cl /nologo /O2 /std:c11 /W4 /WX /TC lab\tests\pit_shared_test.c /Fo"%TEMP%\pit_shared_test.obj" /Fe"%TEMP%\pit_shared_test.exe" && "%TEMP%\pit_shared_test.exe"
```

### Host-only PIT fallback calibration (097)

[`pit_fallback_test.c`](tests/pit_fallback_test.c) replays the legacy-PIC-present branch of [`pit_calibrate_tsc()` in Linux v6.18.60](https://github.com/gregkh/linux/blob/v6.18.60/arch/x86/kernel/tsc.c#L414-L491), not the outer retry/reference selection. From this worktree's root in an x64 MSVC Developer Command Prompt:

```bat
cl /nologo /std:c11 /W4 /WX /TC lab\tests\pit_fallback_test.c /Fo"%TEMP%\pit_fallback_test.obj" /Fe"%TEMP%\pit_fallback_test.exe" && "%TEMP%\pit_fallback_test.exe"
```

At a fixed 2.5 GHz **virtual** rate, 10 µs polls observe 1,000 and 5,000 low samples for the 11,931 and 59,659 reloads. The sample at 10 or 50 ms is still low; the next port read is high and supplies no cycle sample. Both estimates should be 2,500,000 virtual kHz. A missing poll (999 lows) and a gap strictly over ten times the minimum should be Linux rejections. A frozen same-time sequence exhausts the harness budget with OUT2 still low: Linux's loop has **not** returned a failure or a rate. These are synthetic schedules, not measurements of a host or observations from an OS.

### Host-only guest UEFI memory-map handoff (125)

From the worktree root in an x64 MSVC Developer Command Prompt:

```bat
cl /nologo /std:c11 /W4 /WX /TC lab\tests\guest_uefi_map_test.c /Fo"%TEMP%\guest_uefi_map_test.obj" /Fe"%TEMP%\guest_uefi_map_test.exe" && "%TEMP%\guest_uefi_map_test.exe"
```

The [fixture](../firmware/guest_uefi_map.h) follows UEFI 2.10 [§7.2.3 GetMemoryMap](https://uefi.org/specs/UEFI/2.10/07_Services_Boot_Services.html#efi-boot-services-getmemorymap) and [§7.4.6 ExitBootServices](https://uefi.org/specs/UEFI/2.10/07_Services_Boot_Services.html#efi-boot-services-exitbootservices). The [test](tests/guest_uefi_map_test.c) checks the required byte count without a partial copy. Allocating guest page `0x101000` as loader data splits four conventional pages into one allocated and three conventional pages; the map grows from 96 to 144 bytes. The old key must fail with `EFI_INVALID_PARAMETER`. Retrying with the key from the new map must succeed once. After success, “unavailable” is a harness observation, **not** an EFI status.

Only these five synthetic guest pages, one fixed allocation, one assumed valid loader, and the key handoff are modeled. The 48-byte descriptor stride and two key values belong to this fixture, not all firmware. A failed exit can partially shut down real boot services; the retry uses only `GetMemoryMap` and `ExitBootServices`, not console, protocols or devices. No system table, events, runtime services, outer firmware map, VM, or Windows boot is exercised.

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

Before each checkpoint, power change, DVD mount or boot-order change, the worker reads the dedicated VM's current settings. Automatic start must be `Nothing`, automatic checkpoints disabled, checkpoint type `Standard`, and Secure Boot `Off`. Drift stops the queue with `ATTENTION` before that action; the worker does not repair the VM. To exercise this guard without Hyper-V or elevation, run `powershell.exe -NoProfile -File .\lab\tests\lane_preflight_test.ps1` from the checkout root.

**Inspect the current dedicated stage without contacting the broker.** From a reviewed supervisor checkout in ordinary 64-bit Windows PowerShell 5.1, run `.\lab\Get-HvStageIdentity.ps1 -LaneRoot C:\path\to\hv-lane-b` (or `hv-lane-a`). A successful result identifies a single stage and the reviewed worker digest. The broker keeps a write handle on that stage's `ready.lease`; after it closes, the file remains but is not evidence of readiness. A matching historical copy is never a substitute for the selected worker. An older session with no witness is unverified; preserve it rather than inventing or deleting a marker.

For a new dedicated session, the broker finishes writing its descriptor in the protected stage, acquires the witness, then renames the completed descriptor to `session.json`. That rename is the publication point. Until then, the observer refuses a live stage with `session.pending`; it checks only file attributes, not the pending or published credentials. The ordinary launcher waits for a changed descriptor with its child's PID, not a matching PID left over from an earlier launch. If publication fails, the broker closes its own witness before removing its pending descriptor. A crash or blocked cleanup can leave descriptor files behind: treat them as private, not as evidence of a running session. Do not delete stages to recover readiness.

This is a point-in-time **observation**, not permission to deploy, mount media, bypass a lane hold, or assume the same session will handle a later request. It does not read session credentials or authenticate a PID. It trusts the broker's protected directory and refuses ambiguous or inaccessible markers, more than 128 candidate stages, and a mismatch in either the staged worker or the runner checkout. Use the reviewed observer that understands pending publication; older launchers and observers do not gain this protection retroactively.

Run `powershell.exe -NoProfile -NonInteractive -File lab\tests\stage_identity_test.ps1` from the checkout root. In addition to the original trial 079 controls, it exercises the broker's publication, the caller's readiness decision and teardown with matching workers and real file conflicts in temporary directories. It does not start an elevated broker, validate a live protected root, contact a listener, operate a VM or release either lane.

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

`l1-page-transition`: build with `firmware\build.cmd l1-page-transition`, or run `python lab/hv_queue.py run --session --rebuild l1-page-transition`. On one stopped BSP-owned vCPU, L1 seals one 4 KiB page at `0x8000`: writable/NX during fixed guest setup, then read-only/NX in both the guest and nested tables. With L2 stopped, L1 checks both complete table trees, all 4,096 candidate bytes (six fixed instruction bytes followed by zeros), the setup code and a private guard. Only the matching page with no writable nested alias becomes read-only/executable; the next entry requests a full local TLB flush (`1`).

All three setup HLTs must stop at `0x1011`. Arm A must report zero writers and bad bytes, gate `0`, then HLT (`0x78`) at `0x8005` with RAX `0x5452414E`. A change to the last byte in B must report one bad byte, no writers and gate `1`; a writable nested alias at `0x1FF000` in C must report one writer, no bad bytes and gate `2`. Neither rejected page executes. Require `A/B/C RUNS` = `2/1/1` and `ENTRIES` = `4`. This fixed fixture requires nested paging, NX and host NXE; it admits no external code, arbitrary entry point or Linux image, and does not test multi-vCPU invalidation or concurrent writers.

`l1-range-audit`: with the pinned inputs in `build/linux-inputs`, build `firmware\build.cmd l1-range-audit`, or run `python lab/hv_queue.py run --session --rebuild l1-range-audit`. Both the packer and L1 check all three compiled SHA-256 pins. L1 makes the copy itself from the unmodified loaded image; it does not simulate earlier Linux writes, set a guest entry point, enable SVM, or grant execute permission. On this stopped BSP, L1 checks the complete four-level NPT in its reservation, including every absent slot, canonical frame ownership, and writable aliases to either protected span. Both spans stay RO/NX through their entire last frame; only the file-backed `0x400` bytes of that frame are evidence about the image. The preceding byte and `0xc00` bytes after the range are separate copy guards, not authenticated kernel bytes.

Preboot oracle (hex, not a recorded result): `L1 RANGE AUDIT PASS`, `COPY AUDITED: STILL NX`, `HV:HANDOFF`; `FILE OFFSET=4000`, `SRC GPA=1000000`, `DST GPA=29c3000`, `DST END=35cf400` (exclusive), `SRC RO NX=DST RO NX=c0d` pages, `COPY BYTES=c0c400`, `LAST BYTES=400`, `GOOD GATE=0`. Flipping only the last copied byte gives `BYTE DIFF=1`, `BYTE GATE=1`. A writable/NX alias of the last frame gives `ALIAS WRITE=1`, `ALIAS GATE=2`. Destinations crossing RAM end and wrapping address space give `BOUNDS GATE=WRAP GATE=3` before traversal. After restoring the byte and leaf, require `REST GATE=WRITERS=ENTRIES=MARKER=0`. This is a snapshot of a never-run root, not a Linux boot, TLB flush, concurrent writer exclusion, or an executable allowlist.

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

### Stock DRAM integration (build only)

`firmware\build.cmd l1-stock-dram` uses the same prepared public flash inputs as W01 below and produces `build\L1STOCKRAM.EFI` and `build\hv-l1-stock-dram.iso`. L1 asks outer UEFI for a separate 2 GiB allocation plus 511 pages of alignment space. The entire returned allocation, including padding, must be disjoint from the control arena and stack and covered by the final loader map. After handoff, L1 clears the aligned 2 GiB subspan. GPA zero refers to its first byte, **not** to host physical zero.

The nested page tables expose only ordinary guest data RAM below 2 GiB: `[0, 640 KiB)` and `[1 MiB, 2 GiB)`, initially read/write and non-executable. The legacy hole, alignment padding and L1 control state have no guest data mappings. The host control also models a hash-verified PEI-FV page transition by splitting the single 8–10 MiB PDE; it must keep other pages RW+NX and set the VMCB full-flush control before resume. This helper is not yet called by the runtime profile. The stock firmware has not discovered RAM: a page-table walk is not a CMOS transaction or PEI memory initialization. The original reset-only execution gate, flash protections and baseline `l1-w01` layout remain. This build is not enrolled in the VM queues or qualified for a stock boot.

Stock memory discovery uses a guest-private CMOS selector at `0x70` and byte data at `0x71`. Size registers read from the admitted DRAM descriptor and refuse writes. The shutdown status register (`0x0f`) is zero on a cold binding; `PlatformPei` can read and clear it without accessing a host RTC. Other data registers are plain memory, except those of the real-time clock ("The guest's date" below); accesses before binding are refused. `lab/tests/stock_dram_npt_test.c` checks CMOS state isolation and sizing, mapped page counts, the RO+X transition for two pinned fixture pages, RW+NX neighbors, invalidation requests and refused mutations. No vCPU is connected to these ports in the reset-only profile.

`python lab/tests/stock_sec_entry_replay.py -v` checks two linked routines in authenticated CODE with Unicorn 2.1.4. The 32-bit VTF search selects BFV `0xfffcc000`, distinct from split-flash base `0xffc00000`. The separate non-TDX x64 SEC replay receives that argument and fills 48 KiB with **`0x5aa55aa55aa55aa5`**, not zero. Sample before the call uses the stack; protecting the last page must leave execution at `REP STOSQ`, not at C entry. This does not exercise the intervening mode transition or SVM.

Pass the two staged paths to the native NPT test (`stock-npt.exe build\w01\W01CODE.FD build\w01\W01VARS.FD`) to exercise `stock_flash_xip_cold`. It authenticates both resident inputs and checks every flash leaf against its private frame. Only the ten SEC instruction pages and the reset page become RO+X. The last SEC `.text` page contains tables and strings and stays RO+NX. Corruption, a substituted host frame, or reuse after enabling execution refuses. This does not change the W01 diagnostic's NX policy.

`python lab/tests/stock_pei_sizing_replay.py` exercises the **linked** RELEASE sizing functions on an emulated x64 CPU. It requires the pinned `build/w01/W01CODE.FD`, Unicorn 2.1.4, CFFI and a native C compiler. The authored PEI Services context uses the real PEI Core `GetHobList`. All I/O goes through the compiled `StockPeiPorts` model. The positive checks the signature and version reads, then the three-entry file directory the guest reads, which names no `etc/e820`, followed by CMOS sizing. The unbound control must stop on the first selector write. This does not exercise the L1 I/O-exit adapter, SEC, PEI publication or a real 2 GiB allocation.

The same fixture starts at the stock PlatformPei board-ID comparison with an authored platform HOB. For Q35, the firmware writes RCBA, disables PCIEXBAR, clears its high dword and enables the 256 MiB ECAM window. The test reads the ICH9 General Control and Status register and the existing PMBASE through the resulting windows. A non-Q35 comparison leaves both windows disabled. This tests the guest-private register decode, not a PEI dispatch, stack migration or guest boot.

`firmware/stock_pei_ports.h` models the diskless board's x86 fw_cfg selector (`OUT16 0x510`) and byte FIFO (`IN8 0x511`). It advertises PIO only, a file directory of three entries (`etc/ramfb`, `etc/acpi/tables`, `etc/table-loader`) and, as the boot CPU count, the board's vCPU count, which is 1 in every image. The ACPI tables are built for that count before the first guest entry (`firmware/stock_acpi.h`); until then the directory is empty. A board has at most 254 vCPUs. `lab/tests/stock_acpi_test.c` checks the one-vCPU bytes and, for 2 to 254 vCPUs, the MADT records and DSDT processor devices; no guest has loaded those. The I/O APIC's ID, in the MADT and in the model's ID register, is the vCPU count, the first number the local APIC IDs leave free (`firmware/stock_ioapic.h`); from 16 vCPUs on it does not fit the four bits of an 82093AA. The Q35 CPU-hotplug probe sees an absent block; stock `PlatformMaxCpuCountInitialization` uses the boot count as the maximum on that path. `lab/tests/stock_pei_ports_test.c` checks probe widths, per-board cursors, EOF, CMOS routing and refusal of DMA. This is device-level coverage, not execution of the firmware's FIFO instructions.

The board serves SEC's byte-wide PIC masks at `0x21` and `0xa1`. Cold masks start at zero; the two `OUT8` operations leave both at `0xff`. This does not provide PIC command or interrupt delivery.

`stock_xapic_test.c` exercises the separate, guest-private BSP timer via 32-bit MMIO at `0xfee00000`. Its virtual bus has one tick/ns before DCR; it shares the PM timer's elapsed-time source, not the host APIC. Pinned SEC enables the controller, programs an unmasked periodic LVT with vector **5** and count `0xffffffff`, then masks it. Counting continues while masked; expiry before masking must not inject vector 5. The control also covers a legal timer vector, priority, IRR/ISR and EOI. Deadline and pending queries are not proof of sleeping or waking a vCPU. The NPT aperture remains unmapped; no privileged exit decoder, SVM injection or guest halt is exercised here.

The same control also covers the processor priority register (TPR sub-class only while the TPR class is not below the in-service class), ICR messages to this one processor (shorthand self, all-including-self, physical ID 0, broadcast, logical flat and cluster), the send-illegal-vector error, the NMI latch and `stock_apic_requeue`. It drives `stock_apic_mmio` directly; the board binding in `stock_pei_mmio` is not exercised.

`stock_scanout_test.c` (`cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_scanout_test.c`) covers the rate limit of the guest-frame copy to the outer display (`firmware/stock_scanout.h`): the first copy is immediate, exit-dense clock samples give one copy per display period instead of one per sample, and a clock that reads earlier than the last copy still copies. The header sets a 60 Hz period; the test accepts any period from 24 to 120 Hz. The copy loop, its call site and the outer surface are not exercised.

`stock_clock_fault_test.c` (`cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_clock_fault_test.c /Fobuild\stock_clock_fault_test.obj /Febuild\stock_clock_fault_test.exe`) covers the rule of the clock-fault image (`firmware/stock_clock_fault.h`, build word `clock-fault`). That image is a negative benchmark image: it hands a guest that reads the TSC in a tight loop at CPL 3 one value below the one before it, so that a benchmark's clock checks can be seen to fire. The test pins the rule: no fault in 63 consecutive RDTSC exits at CPL 3 and one RIP; the 64th is exactly 1000 ticks below the value before it; the next value is the true one; another exit between two RDTSC exits, or another RIP, restarts the count; an exit at CPL 0, 1 or 2 never gets a fault and restarts the count; CPL 3 counts at any address; the fault repeats after 64 more; a previous value below 1000 gives 0. It covers the rule only. What one boot showed for the streak of 64: in journal trial 263 the image took 1,253 faults in the 114,688 timed iterations of the benchmark's `rdtsc_lfence` row, about 70 % of the 1,792 streaks that would fit. That is one boot; nothing guarantees it on another. The call site in `stock_uefi.h`, the guest's registers and the `HV:FAULT:TSC` line are not exercised here: `stock_image_strings_test.py` checks that the line is in a `-clock-fault` image and in no other, and that a guest sees the fault is shown only by a boot of that image.

`outer_nvme_test.c` (`cl /nologo /std:c11 /W4 /WX /TC lab\tests\outer_nvme_test.c /Fobuild\outer_nvme_test.obj /Febuild\outer_nvme_test.exe`, and once more with `/DHV_FAULT_DISK=1`) covers the completion wait of the outer NVMe backend (`firmware/outer_nvme.h`), with plain memory for the registers and queues and a clock the test owns: no clock sample before 4096 polls, a completion after 22.5 s that is recorded as slow, no more than four slow records, a lost command after 60 s or after a clock that went backwards, nothing submitted after a loss or without a clock, and a failed status that is not a loss. It also covers the flush: no command without a volatile write cache, otherwise one Flush whose completion, error or loss is the result. The bring-up is run against a scripted controller: its cache byte, the size of its namespace, and the refusal of a size of 0, of another sector size than 512 bytes and of metadata. No controller is involved; the lines and the stop in `firmware/stock_uefi.h` belong to `stock_disk_stop_test.c`.

`stock_ahci_lost_test.c` (`cl /nologo /std:c11 /W4 /WX /TC lab\tests\stock_ahci_lost_test.c /Fobuild\stock_ahci_lost_test.obj /Febuild\stock_ahci_lost_test.exe`) issues two command slots with one PxCI write and a fake backend that loses a transfer of the first: its only one, or the second of a command longer than 64 KiB. The second slot, a write, a read or IDENTIFY, leaves the AHCI bounce buffer alone and does not call the backend. It also issues the commands that must empty the drive's write cache (FLUSH CACHE, FLUSH CACHE EXT, STANDBY IMMEDIATE, STANDBY, SLEEP, SET FEATURES 82h): each reaches the backend as one flush, and its error is the guest's. After every failed command the port must have halted with the command still issued, run nothing more, and work again once PxCMD.ST was cleared and set. Its long writes have 200 data regions of one sector and 256 regions for a sector count of 0, which means 65536. Data is written and read back through a drive that is memory and compared byte by byte. Further cases: the Register FIS and its error field, READ VERIFY, WRITE DMA FUA EXT, the commands without data, the software reset, a second failure inside the driver's error handler, a command to a stopped port, and for every transfer command a range that ends at the last sector or goes past it.

`stock_disk_stop_test.c` (`cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_disk_stop_test.c /Fobuild\stock_disk_stop_test.obj /Febuild\stock_disk_stop_test.exe`) includes `firmware/stock_uefi.h` itself and covers the board side over the real backend header: what `stock_disk_rw` returns for a completed, a failed and a lost command, the `HV:NVME:SLOW`, `HV:NVME:ERROR`, `HV:NVME:FLUSHERROR` and `HV:NVME:LOST` lines and the stop of `stock_disk_report`, the stop for a refused drive, that `stock_board_cold` binds the disk callback and starts the board, and, with the `disk` component on, that it returns `DISK TIMEOUT` for a command lost before it was called. With `/DHV_FAULT_DISK=1` it also covers the arming of the `disk-lost` fault. No guest is entered; the return of `stock_board_cold` to `run_standalone_l2`, the call of the report after a guest's MMIO exit and the binding of the clock are not exercised.

`stock_exit_handlers_test.c` (`cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_handlers_test.c /Fobuild\stock_exit_handlers_test.obj /Febuild\stock_exit_handlers_test.exe`) includes `firmware/stock_uefi.h` and reads the run loop's own handler table: exactly the codes without an emulation have the refusal handler and end the run with their Table C-1 name; `RSM`, `RDPRU`, `MONITOR` and both `MWAIT` codes inject `#UD` and change nothing; `CPUID` of a leaf outside the policy advances. Exits are authored; no guest is entered.

`stock_step_trap_test.c` (`cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_step_trap_test.c /Fobuild\stock_step_trap_test.obj /Febuild\stock_step_trap_test.exe`, also with `/DHV_BUILD_DEBUG=0`) runs every place that completes an instruction, with `TF` set and clear and with an interrupt shadow set and clear: the intercept retire (`CPUID` at CPL 0 and 3, a `CR4` write and `WBINVD`), `IN` and `OUT`, `REP INSB` and `REP OUTSB`, a device store and a device load, a store to CODE flash and `HLT`. It checks the single `#DB` and `DR6`, the named stops, that a queued exception, interrupt or NMI is not overwritten, that a refusal, a restart and an injected fault leave no trace, and that a vector or NMI waiting behind the shadow follows the trap. A stand-in for the VMware vendor leaf admits `WBINVD`, so only its completion is covered.

`stock_run_vcpu1_test.c` and `stock_run_interleave_test.c` run the loop of a board with several virtual processors (`HV_STOCK_SMP` = 2) and need the staged build inputs; their headers give the command. The first runs scripted exits of vCPU 1 of two (`HLT`, a stepped `CPUID`, `IN`, local APIC store and store to CODE flash, refused and repaired MSR values, `MOV` to `DR6`, `DR7` and `CR8`, a `#GP` that cuts an interrupt's delivery) and requires that each acts on vCPU 1 and leaves vCPU 0 unchanged byte for byte. The second runs two or three loops against each other in seeded orders, once with plain guests and once with guests whose instructions end in a `#DB` or `#GP`. In both no processor is started and no guest instruction runs: the exits are authored, and the guests of the second are models.

`stock_event_test.c` exercises `firmware/stock_event.h` on an authored VMCB page: legal and refused `EVENTINJ` images, re-injection of an interrupted delivery from `EXITINTINFO`, the double-fault combine, delivery above PPR only, the interrupt shadow, the `VINTR` window request, NMI blocking until the intercepted `IRET` retires and the CPUID-gated vNMI path. Every "exit" is written by the test; no VMRUN is executed, so it proves the software decisions, not what a processor or an outer hypervisor reports.

For the ordinary stock BSP, a stopped-vCPU MMIO access needs AMD decode assists, a guest operand that translates to the reported final fault GPA, an absent device mapping in the owned NPT, and an accepted board transaction. The virtual Q35 board owns RCRB and ECAM; neither window maps host chipset registers. ECAM and CF8 share PCI configuration state. The board refuses unsupported registers and remaps rather than treating the windows as RAM. `stock_dram_npt_test.c` exercises this path with authored exits, not live CPU retirement or a timer interrupt.

The device borrows the live NPT owner's RAM descriptor. For an already translated GPA, `stock_fw_cfg_input_gpa` checks the selected nested root and exact writable, non-executable backing before storing one FIFO byte. The physical-store control crosses a sealed boundary and checks that the refused byte is still next after retry.

`stock_fw_cfg_ins.h` handles one element of a stopped CPL0 x64 `REP INSB` IOIO exit at a time. It walks ordinary four-level writable guest tables through the owned nested map, accounts for guest A/D bits, and uses the hardware's following RIP only when the count is exhausted. Unsupported modes and translations refuse rather than emulating success. The NPT host test supplies exit records; it is not an observation of a hardware exit or a normal firmware boot.

The same device control covers the linked PlatformPei timer constructor's Q35 host bridge ID and ICH9 `PMBASE`/`ACPI_CNTL` transactions. The cold PM aperture is disabled. Bind the board's elapsed-nanoseconds source before enabling decode at `0x600`; a 32-bit read at `0x608` returns the low 24 bits of the 3,579,545 Hz count since cold creation. No time passes merely because firmware reads it. Other PCI configuration registers, PM remaps, interrupt delivery and timer wake are not provided by this control. It does not install a runtime clock in the reset-only image.

The normal control arena reserves two private pages for standard-format XSAVE. `stock_switch.asm` combines the GPR switch with VMLOAD/VMSAVE and eager vector-bank exchange; the reset diagnostic does not use it. Before cold use, require the actual BSP's AMD XSAVE error-pointer capability, OS-enabled XSAVE, and a supported XCR0/area. Before each resume, keep guest CR4.OSXSAVE clear, intercept CR4 writes and XSETBV, and retain the other CPU admission checks. The switch alone is not admission.

In an x64 MSVC developer prompt, assemble `ml64 /nologo /c /Ifirmware lab\\tests\\stock_xstate_roundtrip.asm`, then `cl /nologo /std:c11 /O2 /W4 /WX lab\\tests\\stock_xstate_test.c stock_xstate_roundtrip.obj` and run `stock_xstate_test.exe`. This process uses only its own user-mode registers; exit 77 is a capability refusal, **not** a round-trip pass. Separately build `lab/tests/stock_dram_npt_test.c` for the private mapping and changed-control refusals. Neither test samples the outer EFI's CRs or enters L2.

To inspect the actual pinned PEI volume without starting a guest: `python firmware/stock_pei_layout.py build/w01/W01CODE.FD`. The JSON reports initial XIP addresses, file-backed sections and hashes of 4 KiB pages after decompression. `mixed-exec-write` means section bytes of both kinds share one NPT page. It is neither proof of a guest write nor permission to mark that page RWX.

For a stopped permanent-memory **PEI Core shadow**, use `python lab/stock_pei_shadow.py build/w01/W01CODE.FD SHADOW.bin LOAD_BASE HOBS.bin HOB_GPA`. Supply eight image pages and the complete guest HOB list from the same stop; observe both addresses independently. The checker requires one exact eight-page `EfiBootServicesCode` allocation, rejects overlapping or stale descriptors, and checks every image byte including ImageBase, 87 DIR64 fixups and a zero final half-page. It does not authenticate the capture source, grant execute permission or prove L1 backing.

`python lab/tests/stock_pei_shadow_replay.py -v` exercises the linked PEI allocator, independently relocated images (`pefile` 2024.8.26) and the post-shadow structure copies (Unicorn 2.1.4). Page eight contains both `.data` and the end of `CopyMem`; leaving it NX prevents restart. No later writes, SVM entry or guest restart are established by these controls.

Before enabling flash execution, `stock_flash_xip_cold` checks the entire cold NPT. At a final execute fault, `stock_shadow_view` takes only the stopped VMCB, the base of the control arena and an output view. It follows the saved IDTR through guest translation to the PEI Services pointer and private HOB list, walks the PHIT through its end record, and selects the unique eight-page boot-code allocation containing the fault GPA. It verifies identity translation for the HOB and loaded-image spans and rejects overlapping records, changed frames and extra NPT aliases. The shadow stays NX. Returning these read-only views is not image authentication, a permission transition or a guest restart.

`stock_seal_shadow` additionally authenticates the original XIP PE against its independent SHA-256 pin and checks every relocated byte against the verified capture, including all DIR64 targets and the allocation tail. Only then can it split the containing one or two 2 MiB leaves, make exactly eight pages RO+X and request a full flush. It does not resume a CPU, make a later store succeed, or qualify a boot. To exercise the native control with independent inputs: `python lab/tests/stock_pei_shadow_replay.py --native PATH_TO_STOCK_NPT_EXE`. Both the source and relocated samples are temporary files; the allocation record is produced by the pinned allocator in the host replay.

The separate `firmware\build.cmd l1-stock-uefi debug` and `release` profiles use the ordinary `StockSwitch` entry and cold split flash, not `w01_step`. `l1-stock-dram` remains the reset-fetch control. Build in the #371-derived checkout with the staged headers, pinned CODE/VARS and generated W01 input header. The board clock uses Hyper-V's advertised 100 ns partition reference counter, not host port reads or exit counts. Missing host CPU/clock capability is an L1 preflight stop. No disk, NIC, passthrough, injected success, or automatic retry.

`L1 STOCK UEFI STOP` is a terminal receipt, never a boot verdict. When present, `SEC IO PC` is the translated stock SEC port-instruction address; `FV FETCH RIP` and `FV FAULT GPA` identify a protection fault **before** a PEIFV page was allowed to run. `SHADOW BASE` with `HOB GPA`, `HOB BYTES`, `MEM TOP` and `FREE TOP` comes from the stopped, validated guest allocation at the permanent PEI Core restart, not an L1 timer or synthetic EFI event. The raw last exit fields are retained before emulation. These numbers alone do not prove a DXE handoff. Capture receipt and exact input identities remain mandatory. The exit budget is not a preemption timer: time spent in a guest that never exits is not bounded by it.

For an instruction spanning two PEIFV pages, the fault GPA may name the next page while RIP still names the sealed head. The board checks both guest translations, the architectural 15-byte length limit and the tail page hash before retry; it never advances RIP. For the identity-mapped PEI Core restart, the exact address or its 4 KiB page base can identify the final fetch. A neighboring page or a different unaligned address on the same page is refused. An I/O stop also reports `PCI SELECT` and `IO RAX`, so the selector and attempted data can be distinguished from the exit port.

**Firmware code before the DXE core.** From the first sealed page of the PEI volume until the DXE core is admitted, a 64-bit fetch from a page that is not executable is served only for an image of the pinned firmware: the relocatable PEI modules and the DXE core ([`stock_pei_admit.h`](../firmware/stock_pei_admit.h)). The board takes the image from the firmware's own memory allocation records, undoes the load address and the base relocations while it hashes ([`stock_image_pin.h`](../firmware/stock_image_pin.h)), and compares with the pins `stock_pei_layout.py` generates from `W01CODE.FD`. No load address is pinned. Pages with code become read and execute, the others read and write, also when the image lies in two 2 MiB blocks. The check covers the content at entry, and stores into the image until the core is admitted. An image may store into its own writable section. Any other store that faults on one of its pages with code voids the image: none of its pages is executable any more, and the next fetch is judged again; the stores that do not fault are named below. Every image prints `HV:FWIMAGE:VOID:GPA=..:RIP=..:BASE=..:BYTES=..` for the first eight of a boot, with the address and the `RIP` of the store, or of the first fetch of an image loaded over it. The pinned firmware is expected to print none; if a module that is still in use is voided, its next instruction ends the run, with `WHY=ENTRY` while its header is whole. The admission of the core also ends the rules for the PEI volume itself (830000h to 8FFFFFh) and for the sealed pages of the PEI core, where a write stops with `SEALED SHADOW WRITE` until then: from then on both are ordinary memory, at every privilege level.

What stays open is known. First, stores that the rule does not see: from an image's own first store into a page that holds code and data, anybody can change the code of that image in this page; data of a disk command is written into an admitted page with code whatever its rights are (the PEI volume lists no disk driver, so none is expected before the DXE core; with `HV_STOCK_SMP=2` such a command ends the run with `DISK COMMAND BEFORE DXE CORE`, with one virtual processor it does not); and a 64-bit store into a sealed page of the PEI volume is served in this phase. None of them prints `HV:FWIMAGE:VOID`.

Second, an image loaded over another one. Eight of the nine images have the end of their code and the start of their data in one page: `PcdPeim`, `ReportStatusCodeRouterPei`, `TdTcg2Pei`, `PlatformPei`, `DxeIpl`, `S3Resume2Pei` and both `CpuMpPei`; the DXE core has not. Once such an image has stored into that page, the page is writable and executable, and later stores to it are not seen. A changed image loaded over it runs without a comparison if it is entered in that page and covers no other code page of the old one. That takes an old image with one code page (`ReportStatusCodeRouterPei`), or a new one that begins at that page and is entered in its first page (`ReportStatusCodeRouterPei`, `TdTcg2Pei`). The right image loaded there runs too, but is not recorded, and ends the run at its next page with code if it has one. `stock_firmware_image_test.c` goes through every pair of images and has a case that shows such an image run.

Every other fetch of that phase ends the run, on any vCPU that is in long mode. Before the stop, every image prints `HV:FWIMAGE:REFUSED:GPA=..:RIP=..:BASE=..:BYTES=..:CORE=..:WHY=..`.

| Stop | Meaning |
|---|---|
| `DXE CORE CONTENT` | the firmware has named a DXE core, or the image has its content, and it is not the pinned core as the module record describes it |
| `FIRMWARE FETCH BEFORE DXE CORE` | any other refused fetch of the phase |
| `DISK COMMAND BEFORE DXE CORE` | with several virtual processors: the guest wrote the command register of the disk controller. The board copies a command's data into guest memory itself, so the write would not show in the nested table. The pinned firmware has no disk driver before the core |

With several virtual processors some pages are executable without such a check: those a starting processor runs on before 64-bit mode ([`stock_apstart.h`](../firmware/stock_apstart.h)). While the phase lasts, a write to such a page takes its right to execute, so firmware code loaded over it is checked at its first instruction. Until the phase ends, a starting processor gets no page of a firmware image and none of the memory the firmware has unpacked its DXE volume into (`900000h` to `177FFFFh`), and its store into a page of its own ends the run with `NESTED PAGE FAULT`.

`stock_firmware_image_test.c` (`cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_firmware_image_test.c /Fobuild\stock_firmware_image_test.obj /Febuild\stock_firmware_image_test.exe`, also with `/DHV_BUILD_DEBUG=0`, and both again with `/DHV_FAULT_DXE_CORE=1` for the negative image) covers this phase on images it writes itself. With `/DHV_STOCK_SMP=1` or `/DHV_STOCK_SMP=2` the same cases run with per-processor bring-up or several virtual processors compiled in, the second with those of the start pages and the disk command as well; `lab/host_tests.py` builds all of these. Built with `/DSTOCK_STAGED_PINS` and the generated `stock_pei_pins.h` on the include path, the same cases run on the images of the pinned firmware: `python lab/tests/stock_pei_layout_test.py --native PATH_TO_EXE`.

`python lab/stock_status_records.py pei-hob CAPTURE` decodes an exact copy of the pinned status GUID HOB (1,056 bytes, including its header). `dxe-table CAPTURE` decodes the separate 1,036-byte runtime configuration table. Both consider only active records in chronological order. PEI Core can emit the same numeric value as DXE IPL's handoff with an **error** type; only the progress tuple matches. The reader does not search guest RAM, identify an instance or confer a boot verdict. Bind the pointer, extent, capture time and producer to the paused guest independently.

The W01 pack command performs this structural readback automatically. For independent offline review, run `python firmware\verify_w01_media.py build\hv-l1-stock-dram.iso --iso-sha256 ISO_DIGEST --efi-sha256 EFI_DIGEST --code-sha256 CODE_DIGEST --vars-sha256 VARS_DIGEST` with all four expected digests pinned outside the artifact. The verifier checks that the default EFI El Torito entry selects `ESP.IMG`, then reads the FAT and requires exactly `EFI/BOOT/BOOTX64.EFI`, `W01CODE.FD` and `W01VARS.FD` with the expected bytes. `python lab\tests\w01_media_test.py` covers package readback and swapped-pin/extra-payload refusals using synthetic inputs. Offline media verification does not qualify firmware execution or VM admission.

### Stock board: build configuration

`firmware\build.cmd l1-stock-uefi <preset> [word]...` builds the board with a chosen set of diagnostic components. A preset only chooses defaults; every component can be switched on its own with any preset.

| Preset | Compiler | Components on |
|---|---|---|
| `debug` | `/O1` | all |
| `release` | `/O2` | none |
| `bench` | `/O2` | `profile` only |

| Word | Meaning |
|---|---|
| `+NAME`, `-NAME` | one component on or off; `NAME` is a row of the next table, or `smp` |
| `profile-off` | the same as `-profile` |
| `event-fixture`, `event-fixture-negative`, `event-fixture-sti` | start the board in a fixture guest (below) |
| `clock-fault` | a negative benchmark image, not a board to measure: a guest that reads the TSC in a tight loop at CPL 3 gets one value 1000 ticks below the one before it, once for every 64 RDTSC exits in a row from one RIP (`firmware/stock_clock_fault.h`, `HV_FAULT_CLOCK=1`). The first four of a run are logged as `HV:FAULT:TSC:N=..:X=..:RIP=..:V=..:P=..`. No other image holds this code or line. |
| `disk-lost` | a negative image of the disk backend, not a board to measure: the first disk command issued after the board starts is never handed to the device (`HV_FAULT_DISK=1`), so after 60 s the image must print `HV:NVME:LOST` and stop with `DISK TIMEOUT`. No disk write is submitted before that command. No other image holds this code. |
| `dxe-core-changed` | a negative image of the firmware admission, not a board to measure: one code byte of the loaded DXE core is changed before its content is compared (`HV_FAULT_DXE_CORE=1`), so the image must print `HV:FWIMAGE:REFUSED` with `WHY=CONTENT` and stop with `DXE CORE CONTENT` before the core runs. No other image holds this code. |
| `tsc-probe`, `tsc-probe-negative` | a fixture image, not a board to run an operating system on: the vCPU starts in `firmware/tsc_probe_guest.asm` (`HV_TSC_PROBE=1`, `2`). It reports what a guest reads with the RDTSC intercept clear and `TSC_OFFSET` 0, positive and negative, and whether its local APIC timer's handler runs during a loop without exits, a loop of intercepted RDTSC and a loop of unintercepted RDTSC; with `+smp` also each processor's TSC against the first's. The lines and their meaning are in `firmware/stock_tsc_probe.h`; the negative must print the `FAIL` and `DISAGREE` lines |
| `+smp` | per-processor bring-up (`HV_STOCK_SMP=1`): every processor is admitted and probed, the others then park; the environment variable `HV_STOCK_SMP=1` means the same |
| `+smp2` | one vCPU per admitted processor (`HV_STOCK_SMP=2`); the environment variable `HV_STOCK_SMP=2` means the same. |
| `smp-fixture`, `smp-fixture-absent` | start the `HV_STOCK_SMP=2` board, which these words imply, in the multiprocessor fixture guest (below) |
| `smp-stress` | start the same board in the multiprocessor stress guest (below) |
| `nokick`, `editlive`, `noflush` | with `smp-fixture` or `smp-stress` only: a negative image of the nested-table protocol (`HV_FAULT_SMP=1`, `2`, `3`), which must stop by name: `PROCESSOR NO ANSWER`, `NPT EDIT WITH PROCESSOR IN GUEST` and `ENTRY WITH STALE EPOCH` |
| `dropevent` | with `smp-stress` only: a negative image of the injected events (`HV_FAULT_SMP=4`). The board loses an exception or NMI that it injects while a kick is outstanding; the guest must name it |
| `keepvector` | with `smp-stress` only: a negative image of INIT (`HV_FAULT_SMP=5`). An interrupt requested before an INIT stays requested; the guest must name it |
| `nearflush` | with `smp-stress` only: a second negative image of the nested-table protocol (`HV_FAULT_SMP=6`). After a change only one other vCPU flushes, and the board's own check does not notice. With three or more vCPUs the guest names it on the replay; on VMware nested SVM it passed (trial 310, below) |
| `wrongfault` | with `event-fixture` or `smp-fixture` only: a negative image of the refused register accesses (`HV_FAULT_REG=1`). The board keeps a bit of a refused `EFER` value, raises nothing for a refused `APIC_BASE` value and gives an exception in real mode an error code; the guest must name it (below) |
| `apstart-high`, `apstart-pages`, `apstart-io`, `apstart-real` | the board and guest of `smp-fixture` with start pages the board must refuse (below); the images must stop with `NESTED PAGE FAULT`, `AP START PAGE LIMIT`, `IOIO REFUSED` and `NESTED PAGE FAULT` |
| `apstart-observe` | with `debug` only: the observation image of the processor start, not a production board (`HV_APSTART_OBSERVE=1`). The `HV_STOCK_SMP=2` board, which the word implies, starts at the reset vector, prints every step a started processor takes before 64-bit mode as `HV:APSTART:` lines, serves its port accesses and does not enforce the page and write limits. The lines and their bounds are in `firmware/stock_apstart.h` |
| `fexit-events`, `fexit-events-negative`, `fexit-events-lost` | a fixture image, not a board to run an operating system on: the vCPU starts in `firmware/fexit_guest.asm` (`HV_FEXIT_EVENTS=1`, `2`, `3`), whose timer ticks meet injected events, single steps, stretches with IF = 0, interrupt shadows and a raised TPR. Meant for `+forced-exit`: each part reports whether every tick and event arrived exactly once and how many forced exits fell where it matters. A part prints `NOTSHOWN` when nothing went wrong but no forced exit fell on what it is about: directly behind an event the board injected or into its delivery (`INJECT`, `STEP`), on an instruction with `RFLAGS.TF` set (`STEP`), or on the instruction behind an STI or MOV SS (`SHADOW`, where a processor need not take an interrupt at all). That is a statement about the run and no failure of the board. Without `+forced-exit` every part must print `FAIL:LOST`. The negative with `+forced-exit` must fail each part by its own name; only `SHADOW` may print `NOTSHOWN` instead. In `fexit-events-lost` with `+forced-exit` the board's own timer is dead behind its self-test: every part must print `FAIL:LOST`, two `HV:FEXIT:LOST:NOW` lines must come, and `HV:FEXIT:TOTAL`, in an image with `counters`, must count one `LOST` for each part and no exit. The lines and their meaning are in `firmware/fexit_fixture.h`. Not with `+smp`, `+smp2`, a fixture guest, the TSC probe or a fault word. |
| `reset-fixture`, `reset-fixture-kbc`, `reset-fixture-port92`, `reset-fixture-shutdown`, `reset-fixture-poweroff` | a fixture image, not a board to run an operating system on: the vCPU starts in `firmware/reset_guest.asm` (`HV_RESET_FIXTURE=1` to `5`; `FIX` is B1h to B5h), prints `RESET:FIXTURE:WAY=<1-5>` and asks for a reset by port CF9h, port 64h, port 92h or a triple fault, or for a power-off. Passed when the line of that way follows and the machine starts again (a second `HV:STOCK:RUN`) or is off. The guest does the same at every start: end the run at the second one. `RESET:FIXTURE:FAIL` or a stop is a failure |
| `+disk-cache` | the board treats the outer drive as one with a volatile write cache, whatever the drive says (`HV_DISK_CACHE=1`, `firmware/outer_nvme.h`): the guest's IDENTIFY data reports a cache, and the guest's flushes are sent to the drive. It is meant for a machine whose drive reports none: by the specification a Flush then succeeds without effect (NVM Express 1.0e, section 5.11, physical p. 74), and only a run shows whether the drive at hand does so. Such a run shows the way of a flush from the guest to the drive and back, not that data is safe. `VWC` in `HV:NVME:INIT` stays the drive's own answer; add `+counters` for `HV:NVME:FLUSH`. It combines with every other word. |
| `+forced-exit` | the board ends a guest's run when its next emulated timer is due, with its own processor's local APIC timer, taken as exit `60h` (`HV_FORCED_EXIT=1`, `firmware/stock_forced_exit.h`). Without it an emulated timer is raised only at the guest's next exit, however late. While an NMI for the guest waits and no exit is certain to come for it, the board also ends the run after 1 ms to look again. It masks the host's other interrupt sources for the run and stops before the first guest entry when its setup or self-test fails. The names of those stops are explained [below](#stock-board-what-the-forced-exit-stops-on). Lines with `boot`: `HV:FEXIT:SETUP:APIC`, `HV:FEXIT:SETUP:VMCR` and `HV:FEXIT:SETUP:TEST` before the three setup steps that could halt the machine without a word, then `HV:FEXIT:ON`. Lines with `counters`: at the end of the run the first four such exits as `HV:FEXIT:N` and one `HV:FEXIT:TOTAL`; they also come during the run, at most four times, each time a program in the guest ends its wire session (`hvwire.exe`, `hvbench.exe`), just before the `HV:WIRE` line of that request: a machine that is reset or powered off from outside prints no end. The last `HV:FEXIT:TOTAL` counts. Its `SAMERIP`, and up to four `HV:FEXIT:SAMERIP` lines before it, are such exits that found the guest at the address where an event had just been injected: either its handler had already returned there, or the event was never delivered. The board cannot tell which, so this is a hint for a guest that hangs and no error. For an interrupt that is still in service and for an NMI, whose handlers normally leave the guest before they return, the line also comes at once, at most twice a run, as `HV:FEXIT:SAMERIP:NOW`: the event was most likely never delivered. `LOST` in `HV:FEXIT:TOTAL` counts interrupts of that timer that never came: its count had ended and no request for the interrupt was found. The guest itself only sees a delay. The first two also come at once, as `HV:FEXIT:LOST:NOW`. Two failures leave `LOST` at 0, a count that stands still above 0 and a request that is there but never ends the guest's run; `MAXLATE`, the largest lateness in ns, shows them. `LOCKWAIT` is the longest time in ns from taking that timer's interrupt to the exit's clock sample under the board lock; it is a part of the lateness. `WAITS` is how often the board had to wait to find out. `EARLY` counts the interrupts that came before the deadline the timer was set for, and `EARLYMAX` is the most, in ns, that one came early since the last `HV:FEXIT:TOTAL` of a wire session. When the timer has to be stopped or set for a later deadline and the interrupt of the last one still waits, the board takes that interrupt first: `TAKEN` counts these, and they are not in `EXITS`. `OVER` counts how often the timer was set again after its deadline had passed and without its interrupt having been taken: none was there yet, and one that comes later ends a later run early, or the new deadline had passed as well and the interrupt was left to end the next run at once. `KICKS` and `HLT` are the guest's runs that ended with an NMI (exit `61h`) and with `HLT` (exit `78h`): with `+smp2` a processor that computes shows few `HLT`. `TIME` is the board's time in ns, so that two totals give a rate. `HV:FEXIT:TEST` says how far a refused self-test came, `HV:FEXIT:STRAY` gives the vector of a `HOST VECTOR` stop. `HV:FEXIT:GATE` as the last line means that an interrupt, NMI or `#SX` arrived outside the window that takes them, and the machine halted. With `+smp` one timer serves the processor that runs the guest, with `+smp2` each processor that runs a virtual processor has its own. Tried on no physical machine. No preset selects it |

The observation image checks the firmware's DXE core as every image does ("Firmware code before the DXE core", above), and says so once: `HV:APSTART:DXECORE:CHECKED:BASE=<base>`. A core that differs stops the board before that line.

Words may come in any order. An unknown word, a second fixture, a second fault word, a second probe word, `+NAME` with `-NAME`, `+smp` with `+smp2`, an event fixture, `fexit-events` or a `reset-fixture` word with `smp`, a multiprocessor fixture with `+smp` or `-smp`, `clock-fault`, `disk-lost` or `dxe-core-changed` with a fixture or with `smp`, a probe word with a fixture, a fault word or `+smp2`, `nokick`, `editlive` or `noflush` without `smp-fixture` or `smp-stress`, `dropevent`, `keepvector` or `nearflush` without `smp-stress`, `wrongfault` without `event-fixture` or `smp-fixture`, and `apstart-observe` with `release`, `bench`, `+smp`, `-smp`, `+forced-exit`, a fixture, a fault word or a probe word are refused.

| Component | Define | Serial lines and work it switches |
|---|---|---|
| `npt` | `HV_DBG_NPT` | `HV:SHADOW:*` (one line per execute fault the board resolves lazily: 4,271 of the 4,374 serial lines of one Windows boot of the debug image), `HV:PEIBA`, `HV:MW:LV`, `HV:NPT:RETRY`, `HV:NPT:INTSHADOW`; on a board with several virtual processors `HV:NPT:AGAIN` (below) |
| `event` | `HV_DBG_EVENT` | `HV:EVT:*`, `HV:APICW`, `HV:HLT`, `HV:EXC` (`GPA=FFFFFFFFFFFFFFFF` and no `B=`: the guest's tables do not translate `RIP`), event counters and the exception log's opcode and stack walks. The code-byte reads that decide interrupted `INT1` delivery always run when due. |
| `cpu` | `HV_DBG_CPU` | `HV:MSR:SAME`; `HV:CPU:VECTOR5`, once per boot: which of `INVLPGB` (1), `INVPCID` (4) and `TLBSYNC` (10h) the board asked the processor to intercept; the lines of injected faults `HV:MSR:UNLISTED`, `HV:MSR:DENIED`, `HV:CR4:GP`, `HV:RDPMC:GP`, `HV:XSETBV:UD`, `HV:SVM:UD`, `HV:VMMCALL:UD`, `HV:RDTSCP:UD`, `HV:RSM:UD`, `HV:RDPRU:UD`, `HV:MONITOR:UD`, `HV:MWAIT:UD`, `HV:TLB:UD`; `HV:CPUID:ZERO` (below) |
| `fwcfg` | `HV_DBG_FWCFG` | `HV:FWCFG:ITEM`, `HV:RAMFBDIR`, `HV:RAMFB:*` |
| `disk` | `HV_DBG_DISK` | `HV:DISK:*`, `HV:PCI:NOHANDLES`, `HV:NVME:*` except `LOST`, `SLOW`, `ERROR`, `FLUSHERROR`, `FORMAT` and `FLUSH`, with the block-device listing and the three probe reads those lines report |
| `boot` | `HV_DBG_BOOT` | once-per-boot receipts: `HV:NPT:PLAN`, `HV:DXECORE` (base, code range and number of 2 MiB blocks of the admitted DXE core), `HV:RTC:DATE` (below), and `HV:SMP:*` in an image with `smp`, except the `HV:SMP:STOP:*` lines (below); with `+forced-exit` also `HV:FEXIT:SETUP:*` and `HV:FEXIT:ON` |
| `counters` | `HV_DBG_COUNTERS` | the IOIO / NPF / retired-instruction counters and their three screen rows, and `HV:NVME:FLUSH` (below); with `+forced-exit` also `HV:FEXIT:N`, `HV:FEXIT:SAMERIP=<number>` and `HV:FEXIT:TOTAL` |
| `profile` | `HV_WITH_EXIT_PROFILE` | the exit-cost profile and `HV:XPROF:*` (`lab/measurement/README.md`) |

Never switched, in every image: `HV:CFG`, `HV:STOCK:RUN`, `HV:STOCK:STOP`, `HV:STOCK:FAIL`, `HV:NPF:*`, `HV:UNH*`, `HV:IOFAIL`, `HV:CC`, `HV:XSTATE`, `HV:NPT:REFUSED`, `HV:FWIMAGE:REFUSED`, `HV:MEMTYPE:REFUSED`, `HV:FWIMAGE:VOID`, on a board with one virtual processor `HV:REPEXE` (with several it is never printed), on one with several `HV:NPT:LOOP` (below; no stop), with `+smp2` the lines `HV:SMP:STOP:*` before the stop of a board with several virtual processors, the disk lines `HV:NVME:LOST`, `HV:NVME:SLOW`, `HV:NVME:ERROR`, `HV:NVME:FLUSHERROR` and `HV:NVME:FORMAT` (below), `HV:RTC:NODATE` (below), with `+forced-exit` the lines `HV:FEXIT:SAMERIP:NOW`, `HV:FEXIT:LOST:NOW`, `HV:FEXIT:TEST`, `HV:FEXIT:STRAY` and `HV:FEXIT:GATE`, which only come when something is wrong, and the wire receipt `HV:WIRE`. A component that is off leaves no code and no string in the image (`firmware/hv_config.h`).

**What the virtual CPU does not offer.** A guest program can execute these and the run goes on, except where `stock_cpu_insn_gate` refuses the state of a `CPUID`, for any leaf: virtual-8086 mode, CPL 1 or 2, or CPL 0 with a breakpoint enabled in `DR7`. That still ends the run. `RSM`, `RDPRU`, `MONITOR`/`MONITORX`, `MWAIT`/`MWAITX`, `INVLPGB`, `INVPCID` and `TLBSYNC` raise `#UD` at the instruction (`stock_exit_rsm` and its neighbours, [`stock_cpu_exit.h`](../firmware/stock_cpu_exit.h)). Where the processor lacks one of them it raises the `#UD` itself, which reaches the board as an exception exit and is injected without one of these lines; where it has `MONITORX` or `MWAITX`, a bad operand reaches the guest as that fault, which the processor checks before the intercept. `CPUID` of a leaf outside `0000_xxxxh`, `4000_xxxxh` and `8000_xxxxh` returns zero in `EAX`, `EBX`, `ECX` and `EDX` and retires, with the marker `HV:CPUID:ZERO`; the manual gives no value for such a leaf. That line is written after the answer, so its `RAX` and `RCX` are zero. A diagnostic-wire request is still consumed first. `RDPMC` of the counters 0 to 3 returns what the guest last wrote to `C001_0004h` to `C001_0007h`, zero before that: nothing counts. Another counter number is `#GP(0)`.

**Instructions the board completes.** An intercepted or emulated instruction ends like one the processor completed (`stock_event_insn_done`, [`stock_event.h`](../firmware/stock_event.h)). That covers every intercept the board retires (`CPUID`, `RDMSR`, `WRMSR`, `MOV` to `CR4` and `CR8`, `MOV` to and from a debug register, `RDTSC`, `RDPMC`, `WBINVD`), `HLT`, `IN` and `OUT`, the last element of `REP INSB` and `REP OUTSB` on fw_cfg, a `MOV` to or from a device register and a store to the read-only CODE flash, which changes nothing there: `RIP` moves past it, the interrupt shadow ends, `RFLAGS.RF` is cleared, and with `RFLAGS.TF` set one `#DB` is injected with `DR6.BS` set and `B3`-`B0` clear. A vector or NMI that waited behind the shadow is delivered after that `#DB`. `DebugCtl` (`1D9h`) keeps `LBR` and `BTF` per vCPU, and a `#DB` that the board injects clears both, but they have no other effect: no branch is recorded (`1DBh`-`1DEh` read 0), and `TF` traps after every instruction also with `BTF` set. Each of these instructions may start with `RF` set, as it does when a fault handler returns to it (APM Vol. 2 §3.1.6). An exit that completes nothing (an injected fault, a refusal, a restart of the faulting instruction, a `REP` element with more to go) queues no `#DB` and leaves the shadow and `RF`. These cases remain named stops:

| Stop | When |
|---|---|
| `HLT WITH TF` | a single-stepped `HLT`: the manual does not say whether its trap comes before or after the halt |
| `HV:IOFAIL` with `WHY=IOIO REP WITH TF` | `REP INSB` or `REP OUTSB` with `TF` set and more than one element left: the processor may trap between iterations, which the board does not model |
| `SINGLE STEP WITH EVENT QUEUED` (`NESTED PAGE FAULT` from a device access or a store to CODE flash, `HV:IOFAIL` from a port) | the trap is due and another event already waits for the next entry |

**Extended feature flags.** `CPUID` leaf `80000001h` `EDX` repeats every flag it shares with leaf 1 (`STOCK_CPU_EXT_EDX`, [`stock_exit_cpuid.h`](../firmware/stock_exit_cpuid.h); APM Vol. 3 §E.4.2). Cold admission requires each of them from the host's own extended word as well and otherwise stops with `CPU FLOOR REFUSED`.

**The guest's date.** The board reads the machine's own clock chip once, before the first guest entry, and never writes its time. The guest's clock starts with the same numbers, local time or UTC as the machine keeps it, and then runs on the board clock ([`q35_rtc.h`](../firmware/q35_rtc.h), [`stock_machine_date.h`](../firmware/stock_machine_date.h)). A time the guest sets moves the guest's clock only and is gone at the next start of the board. With the component `boot`, `HV:RTC:DATE=00<YYYYMMDDhhmmss>` gives the date in decimal digits. When the chip gives no date, every image, whatever its components, prints `HV:RTC:NODATE:WHY=<UPDATE|BATTERY|VALUE>:A=..:B=..:D=..:RAW=..` with the bytes it read, and the guest starts at 2000-01-01 00:00:00. The alarm and the update interrupt are not modelled. Host control: `cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\q35_rtc_test.c /Fobuild\q35_rtc_test.obj /Febuild\q35_rtc_test.exe`.

**Disk commands.** The board serves a guest disk command inside one exit, with one command outstanding on the outer NVMe controller: while the reference counter advances, either its completion is seen or the run ends. The wait is bounded by 60 s of that counter (100 ns ticks), far above the 22.5 s one write was observed to take on the VMware bench (journal trial 272). No poll count stands behind the counter: if it stands still and no completion arrives, the wait does not end and nothing is printed. When the bound passes, or the counter goes backwards, the board prints `HV:NVME:LOST:W=..:LBA=..:N=..:MS=..` and stops with `HV:STOCK:STOP:DISK TIMEOUT`. The guest does not execute again, so it is not told that the command failed; nothing further is submitted, and the buffer of the lost command is not written again. In an image with the `disk` component, one of its probe reads lost before the board runs stops the run the same way, before the guest is entered. A command that completes 1 s or longer after the first clock sample of its wait (taken after 4096 polls) prints `HV:NVME:SLOW:` with the same fields, the first four of a run. `W` is 1 for a write; `LBA`, `N` (512-byte sectors) and `MS` (milliseconds) are 16 hexadecimal digits. A command that completes with an error status is reported to the guest as an error and does not stop the run: a read whose data the drive could not recover (`281h` in bits 10:0 of the status) as UNCORRECTABLE ERROR, any other one as ABORT. The address in that report is the first sector of the command, not the unreadable one. A read or write prints `HV:NVME:ERROR:W=..:LBA=..:N=..:ST=..`, a flush `HV:NVME:FLUSHERROR:ST=..`, the first four of each in a run; `ST` is the drive's status field without the phase bit, 16 hexadecimal digits, and with several virtual processors `:V=..` names the one whose exit ran the command. A guest may report a failed flush to its programs as done, so the line can be the only trace. A request that the board refuses itself prints nothing. The guest's disk has the size of the outer drive. A transfer that does not lie on it as a whole ends with ID NOT FOUND, and nothing reaches the drive. A drive that cannot be used ends the run before the guest is entered: `HV:STOCK:STOP:DISK SECTOR SIZE` for sectors other than 512 bytes or with metadata, `HV:STOCK:STOP:DISK SIZE ZERO` for a size of 0. Before either stop, `HV:NVME:FORMAT:NSZE=..:NLBAF=..:FLBAS=..:LBAF=..` gives what the drive said: its size in sectors, the number of its formats less 1, the byte that names the format in use, and that format's dword. A guest command that must empty the drive's write cache, or a write with FUA, is answered after a Flush of the outer drive has completed; if that drive reports no volatile write cache, no Flush is sent. The guest's IDENTIFY data reports a write cache exactly when the outer drive has one. An image with `+disk-cache` does both as if the drive had one. A guest can switch it off (SET FEATURES 82h); each of its writes is then flushed before it completes. With the `counters` component, `HV:NVME:FLUSH:N=..:US=..` gives the flushes sent so far and the longest one in microseconds. It is printed at every power of two and when the longest has at least doubled, fewer than 100 lines in a run.

**Reset and power-off.** A reset by the guest is a reset of the machine, and a power-off a power-off of the machine ([`stock_machine_end.h`](../firmware/stock_machine_end.h)). The board recognises bit 2 of port CF9h going from 0 to 1, command FEh at port 64h, and bit 0 of port 92h as a reset, and `SLP_EN` in `PM1_CNT` with sleep type 0 or 7 as a power-off. It then parks every processor, flushes the drive and shuts its controller down, has the firmware's `BootNext` name the boot option of this start, prints `HV:STOCK:RESET` or `HV:STOCK:POWEROFF` and calls the firmware's `ResetSystem`. No other firmware variable is written, and `BootNext` only when it does not hold the value already.

```text
HV:STOCK:BOOTCURRENT=<16 hexadecimal digits, or NONE>
HV:STOCK:FIRMWARE:<stop>
HV:STOCK:RESET:HOW=<CF9|KBC|PORT92|SHUTDOWN>
HV:STOCK:POWEROFF
```

`HV:STOCK:BOOTCURRENT` comes once at every start, before `HV:STOCK:RUN`: the boot option the firmware chose. With `NONE` the run goes on, but a reset by the guest will end as `RESET BOOTCURRENT`. `HV:STOCK:FIRMWARE` comes after the drive is shut down and before the first call of a firmware service; a log that ends with it ended inside the firmware.

A triple fault is no reset: it ends the run as `GUEST SHUTDOWN` or `GUEST TRIPLE FAULT` after its `HV:UNH` record. The board can cause one itself, and a machine that started again would repeat it without an end. `HV_TRIPLE_FAULT_RESET=1` (`firmware/hv_config.h`, off by default, no build word) makes it a reset with `HOW=SHUTDOWN` behind the same record; of the images only `reset-fixture-shutdown` has it. After a reset the serial log holds a second `HV:STOCK:RUN`. A guest that resets for ever makes the board start for ever, so whoever runs a board counts the reset lines and ends the run. Nothing is reset when a step fails; the run ends with a stop instead: `DISK TIMEOUT` after a lost disk command, `RESET DISK FLUSH` or `RESET DISK SHUTDOWN` when the drive refuses or does not finish, `RESET BOOTCURRENT` when the firmware does not say what it started, `RESET BOOTNEXT` when the value is not there after the write. A processor that did not park keeps the machine from being reset too: `HV:SMP:STOP:SILENT` names it, and the stop is the request's own name. If `ResetSystem` comes back, the board prints `HV:STOCK:FAIL:MACHINE RESET`. The reset fixture's images do the same. An image with any other fixture guest never resets the machine (`HV_GUEST_RESET=0`): there each request ends the run as `GUEST RESET CF9`, `GUEST RESET KBC`, `GUEST RESET PORT92`, `GUEST SHUTDOWN`, `GUEST TRIPLE FAULT` or `GUEST POWEROFF`. Another sleep type is `GUEST SLEEP STATE` in every image: the board has no sleep states.

**Names.** The tag states the configuration, not the command line: `debug`, `release` or `bench` (release with the profile on is `bench`), then `-NAME-on` or `-NAME-off` for each component that differs from that name's defaults, in the order of the table, then the fixture, then the fault word, then `-tsc-probe[-negative]`, `-fexit-events[-negative|-lost]` or `-reset-fixture[-kbc|-port92|-shutdown|-poweroff]`, then `-smp1` or `-smp2`, then `-forced-exit`, then `-disk-cache`. Outputs are `build\L1STOCKUEFI-<tag>.EFI`, `build\hv-l1-stock-uefi-<tag>.iso` and objects in `build\stock-uefi-<tag>\`. `debug profile-off` is `debug-profile-off`; `release +event +npt` in either order is `release-npt-on-event-on`.

`release +profile` and `bench` name the same image; `bench -profile`, `release profile-off` and `release` also name one image. `release +boot` adds `-boot-on` to the tag; `release -boot` is already the default. A valid stock command removes the old EFI, map, ISO and build record for its tag before checking inputs. Use only a successful build with a matching record. A rejected argument does not start a rebuild.

**Boot line.** After the outer-hypervisor check, the first serial line states the same switches, each value as 16 hexadecimal digits:

```text
HV:CFG:V=<1>:DEBUG=<0|1>:MASK=<components on>:DEF=<what DEBUG alone selects>:OPT=<1 /O1, 2 /O2>:FIX=<0 board at the reset vector; 1-5 fixture guest; 10h clock fault; 20h disk fault; 31h, 32h TSC probe and its negative; 41h-43h nokick, editlive, noflush; 51h-53h fexit-events, its negative, fexit-events-lost; 61h stress guest; 62h-67h the same with nokick, editlive, noflush, dropevent, keepvector, nearflush; 70h apstart-observe; 71h-74h apstart-high, apstart-pages, apstart-io, apstart-real; 80h changed DXE core; 91h, 94h wrongfault with event-fixture, smp-fixture; B1h-B5h reset fixture>:SMP=<0|1|2>
```

`MASK` and `DEF` have one bit per component in the order of the table (`npt` = 01h, `event` = 02h, `cpu` = 04h, `fwcfg` = 08h, `disk` = 10h, `boot` = 20h, `counters` = 40h, `profile` = 80h); `+forced-exit` and `+disk-cache`, which are no components, add 100h and 400h to `MASK` and nothing to `DEF`. An image that carries out the guest's reset on the machine (above) adds 200h in the same way: every image without a fixture guest, and the reset fixture. `HV_TRIPLE_FAULT_RESET` adds 800h. So `debug` prints `MASK=..2FF:DEF=..FF`, `release` `MASK=..200:DEF=..00`, `bench` `MASK=..280:DEF=..00`. `DEF` is the default for `HV_BUILD_DEBUG`, so `bench` shows profiling as an addition to `release`. `FIX` is 1 to 3 for an event fixture guest, 4 for `smp-fixture`, 5 for `smp-fixture-absent`, 10h for a `clock-fault` image, 20h for a `disk-lost` image, 31h and 32h for a `tsc-probe` and a `tsc-probe-negative` image, 41h to 43h for a `nokick`, `editlive` or `noflush` image of `smp-fixture`, 51h to 53h for a `fexit-events`, `fexit-events-negative` or `fexit-events-lost` image, 61h for `smp-stress`, 62h to 67h for its `nokick`, `editlive`, `noflush`, `dropevent`, `keepvector` and `nearflush` images, 70h for an `apstart-observe` image, 71h to 74h for an `apstart-high`, `apstart-pages`, `apstart-io` or `apstart-real` image, 80h for a `dxe-core-changed` image, 91h and 94h for a `wrongfault` image of `event-fixture` and of `smp-fixture`, B1h to B5h for the five `reset-fixture` images and 0 otherwise.

**A fixture's evidence lines are component output.** `HV:EVT:*`, `HV:MSR:SAME`, `HV:NPT:INTSHADOW` and `HV:SHADOW:F=` are printed by the board, behind `event`, `cpu` and `npt`. The fixture guests print their own `EVENT:` lines through the emulated UART, in every image, and a fixture's verdict is its `EVENT:FIXTURE:...PASS` or `FAIL` line: it does not depend on the board's lines. A record that needs the board's lines uses `debug`, or `release +event +cpu +npt`. The stop of `event-fixture-negative` (`HV:UNH:...` and `HV:STOCK:STOP:MSR WRITE REFUSED`) is in every image.

**Checks.** `python lab\tests\stock_image_strings_test.py` runs the rules on synthetic images. Given `build\L1STOCKUEFI-<tag>.EFI` files, it checks their strings against their names and prints the expected `HV:CFG` lines. `--matrix` builds every preset with each single switch flipped, fixtures, the clock and disk fault words and SMP in a scratch directory; its `smp2` and multiprocessor-fixture images need the run loop's `StockSmpRunAp`. It checks images and records, refused commands, stale outputs, the configuration header and event fixture callers with diagnostics on and off. It cannot observe serial output from a boot.

### Stock board: what the forced exit stops on

An image with the forced exit needs more of the machine than one without it. What it does not find ends the boot with `HV:STOCK:STOP:<name>`, in every image. A machine that boots without the forced exit can stop on one of these names with it. That is on purpose: going on would leave the guest's timers late without a word. Page numbers are physical pages of the AMD APM vol. 2 (24593 Rev. 3.46). The rules are the manual's; how a physical machine behaves here has not been tried.

Before the first guest entry:

| Name | What was found | What it means for a machine |
|---|---|---|
| `HOST APIC DISABLED` | `AE` in the APIC base register (MSR `1Bh`) is 0 | the firmware left the local APIC switched off, its timer with it (p. 1123). The board does not switch it on |
| `HOST APIC UNMAPPED` | in xAPIC mode, the APIC's register page is not mapped writable at its own address in the page tables the board runs on | the board cannot reach the timer. In x2APIC mode the registers are MSRs (p. 1151) and this stop does not exist |
| `HOST TIMER LVT` | fewer than six entries in the local vector table, or more than eight extended ones | the APIC's version register gives the number of entries (p. 1127), and the manual counts eight extended ones "currently" (p. 1133); a processor with more has interrupt sources the board does not save and mask |
| `HOST INIT REDIRECT` | `VM_CR.R_INIT` reads 0 after it was set | an INIT could reset the processor while the board takes its interrupts. `VM_CR.LOCK` does not protect this bit (p. 1070), so look for a hypervisor underneath that ignores the write |
| `HOST TIMER RATE` | three measurements of 10 ms against the reference counter gave no rate: the count did not fall, or the bounds were more than 1 % apart | the timer does not count, or the processor was taken away during each measurement. The manual gives no rate, it is in the processor's own document (p. 1130) |
| `HOST TIMER` | a test count of 100 us ended and its interrupt did not come within two waits of 10 ms, or the count did not end | `HV:FEXIT:TEST` says which. With `COUNT` 0 the interrupt is missing, else the count stands |

In the test before the first entry, and at any exit `60h` of the run:

| Name | What was found | What it means for a machine |
|---|---|---|
| `HOST VECTOR` | an interrupt with a vector from `F1h` to `FEh`; `HV:FEXIT:STRAY` gives it | a device or a processor still sends what the firmware set up. The board holds back every lower priority class (pp. 1144-1145), not its own, class 15 |
| `PHYSICAL NMI` | an NMI while the board took its timer's interrupt | an NMI goes straight to the processor, no priority holds it back (p. 1141). The board does not find out who sent it |
| `PHYSICAL INIT` | an INIT, which arrives as `#SX` (pp. 1021, 1050) | something reset this processor from outside |
| `INTR NOT TAKEN` | exit `60h`, and 16 looks found no interrupt; never in the test | the interrupt was withdrawn, or it is one the priority holds back and that should not have ended the run |

On a board with one virtual processor an NMI that ends the guest's run itself is the stop `VMEXIT_NMI`, with or without the forced exit.

With `+smp2` every processor that runs a virtual processor sets up and tests a timer of its own, and each of the names above can come from any of them. The processors also send each other NMIs, their kicks. A kick that arrives while a processor takes its timer's interrupt is counted as that kick; `PHYSICAL NMI` is then an NMI that none of them sent. Until the first guest entry and at the end of a run the first processor prints the lines about the timers, for all of them; if it does not answer the stop, they are missing. In between, the processor whose exit caused such a line prints it, with the board lock held. The first processor's own `HV:FEXIT:SETUP:*` lines, its `HV:FEXIT:ON` line and the lines of its refused setup are those of a board with one. Every other line about a timer ends with `:VCPU=<k>`:

- `HV:FEXIT:ON` of the others comes once all have arrived (`boot`).
- `HV:FEXIT:TEST` of another processor whose setup was refused comes at the stop, before any guest was entered. `HV:FEXIT:STRAY` comes there too, or at the exit `60h` of the run that found the vector.
- `HV:FEXIT:SETUP:STEP=<n>` follows the line of a processor that did not arrive: 0 it had not begun its setup, 1 to 3 the step it was in, in the order `APIC`, `VMCR`, `TEST` (`boot`).
- `HV:FEXIT:TOTAL` comes once per virtual processor (`counters`). At the end of a run one that had not parked has none, and `HV:SMP:STOP:SILENT` names it.

### Stock board: event-delivery fixture (opt-in build)

`firmware\build.cmd l1-stock-uefi debug event-fixture` builds `build\hv-l1-stock-uefi-debug-event-fixture.iso`. The board, its exit handlers, intercepts and nested page table policy are those of the default image. Only the cold guest differs: [`event_fixture.h`](../firmware/event_fixture.h) loads the fixed guest [`event_guest.asm`](../firmware/event_guest.asm) into the board's private DRAM and starts the vCPU there, in 64-bit mode at CPL 0, instead of at the OVMF reset vector. No OVMF or Windows code runs. The guest takes as many pages as its assembled size needs. The board admits a page for execution at its first fetch and refuses that fault in an interrupt shadow when it interrupted an event delivery, so each guest first executes one `RET` in every page that holds its code (one `HV:SHADOW:F=` line each, before the first `EVENT:FIXTURE:` line); a guest with 4096 bytes of code without such a touch point, or one that would not end inside its 2 MiB block, does not assemble (`EVENT FIXTURE TOUCH GAP`, `EVENT FIXTURE BLOB TOO LARGE`). Without the third argument the build is the default image. The build refuses the fixture together with `HV_STOCK_SMP=1`.

The guest prints on the board's COM1, so its `EVENT:FIXTURE:` lines share the serial log with the hypervisor's `HV:` lines. It rewrites `APIC_BASE` with the value it read. It then raises four events whose delivery takes a nested page fault on the first push of the interrupt frame. Before each event it executes the `RET` at the start of a fresh page, which the stock policy then keeps read+execute and not writable, and points `RSP` at the end of that page. The fault leaves `EXITINTINFO` valid, the ordinary page owner makes the page writable, and the event layer has to finish the delivery: by letting `INT 41h` (type 4) and `INT3` (type 3, vector 3) execute again, by injecting the intercepted `#UD` again (type 3), and by injecting the xAPIC timer vector it had armed as a virtual interrupt (type 0). The board does not intercept `#BP`, so the `INT3` is the processor's own delivery. The manual has no sentence for the `RIP` saved when a nested page fault interrupts it (§15.12 speaks of an intercept caused by the instruction); a nested SVM implementation saved the `INT3` itself ([trial 233](../journal/trials/233.md)). Each handler must run exactly once with the expected return `RIP` and stack. NMI (type 2) is not covered.

Then it executes `INT1` (ICEBP, opcode `F1h`) twice. The board does not request that intercept, and the `#DB` of an `INT1` does not trigger the `#DB` exception intercept either (AMD64 APM Vol. 2 §15.9 Table 15-7, §15.12.2), so the processor delivers it. The first `INT1` runs on a writable stack: no exit belongs to its delivery, and no `HV:` line. The second runs on an armed page like the four events above, and `EXITINTINFO` reports it as an exception, type 3 vector 1 (§15.7.2), which the event layer has to complete as described below. In both cases the vector 1 handler must run once with the byte after the `INT1` as return `RIP` (§8.2.2), and `DR6` as the handler reads it must equal `DR6` read before the instruction: §13.1.1.3 defines no status bit for `INT1`.

The next case, STEP, is one single-step trap: `POPF` sets `RFLAGS.TF` and the trap follows the next instruction, a `NOP` (§13.1.4). This `#DB` has a cause, so unlike the one of an `INT1` it triggers the `#DB` intercept: the board sees EXITCODE 41h, logs `HV:EXC=0000000000000001`, and injects it. The handler must run once with the byte after the `NOP` as return `RIP` and read `DR6` with BS (bit 14) set. The stack of this case is writable; the same trap on an armed page is not a case of this guest.

Then come three guest page faults. The board intercepts neither `#PF` nor `#BP` nor `#OF` ([`stock_exit_policy.h`](../firmware/stock_exit_policy.h)), and with nested paging the processor delivers a guest page fault without the hypervisor (§15.25.7). The `#PF` gate uses IST 1 of a 64-bit TSS that the image builder places after the trap pages (§8.9.4, §12.2.5), so its handler has a stack whatever `RSP` was.

| Case | What the guest does | What must happen |
|---|---|---|
| `PF` | stores a byte to an address its tables do not map, the first 2 MiB boundary above the code; the handler's stack is writable | the handler runs once with the store as pushed `RIP`, the `RSP` of the case, error code 2 (not present, write, supervisor; §8.4.2) and the address in `CR2` (§8.2.15). No exit belongs to it and no `HV:` line |
| `PF-NPF` | the same store, with the handler's stack on an armed page | the first push of the `#PF` frame takes a nested page fault; `EXITINTINFO` holds exception 14 with its error code and the event layer injects it again. `CR2` was written before the exit and the board leaves it alone |
| `BP-PF` | executes `INT3` with `RSP` at the end of an unmapped page | the push of the `#BP` frame takes a guest `#PF`, which the processor delivers with the `INT3` as return `RIP` (§8.2.15). The handler gives the code a mapped stack, the `INT3` executes again and the `#BP` handler runs once. No exit belongs to it |

`BP-PF` is the case that reflecting `#BP` from the hypervisor would fail: a `#BP` injected at an advanced `RIP` makes the `#PF` return past the `INT3`, the breakpoint is lost, and the guest prints `PF:FAIL` with `RIP=<bp-pf + 1>` and `DELIVER:FAIL:COUNT=0000000000000000:CASE=BP-PF`. A `#PF` that no case asked for ends the run with `EVENT:FIXTURE:FAIL:TRAP:S0=<error code>:S1=<RIP>:S2=<CS>`.

Between STEP and the page faults the guest runs the TPR case. With `V_INTR_MASKING`, `MOV` to and from `CR8` normally accesses the processor's virtual TPR directly (§15.21.2). The event layer offers a vector masked only by task priority as `V_IRQ` with its priority, so the processor can take it when the guest lowers `CR8` (§15.21.4; see [stock_event.h](../firmware/stock_event.h)).

The guest writes `CR8` = 4, the class of its timer vector `42h`, and must read 4 back from `CR8` and `40h` from the xAPIC TPR. It then stores `45h` to the xAPIC TPR and writes `CR8` = 4 again. The virtual TPR cannot carry the sub-class, so the board intercepts `CR8` writes while one is set (EXITCODE 18h). This write must clear it (§16.6.4), which the guest checks by reading `40h` from the xAPIC TPR.

The guest starts the one-shot timer with `IF` = 1 and reads `IRR` until the vector is requested; the vector must then be absent from `ISR`, the handler must not have run and `PPR` must read `40h`. It writes `CR8` = 0 and the handler must run once with the byte after that `MOV` as return `RIP`; afterwards `IRR` and `ISR` no longer hold the vector and `CR8` reads 0. The stack of this case is writable, so no exit belongs to the delivery. The hypervisor learns that the processor took the vector at the next exit, the handler's EOI store, and prints `HV:EVT:TPR:TAKEN:V=<vector>:EX=<EXITCODE>:TPR=<V_TPR>:RIP=<rip>` for the first eight vectors taken this way.

A second case, TPR-NPF, repeats the raise, the wait and the lowering on an armed page, so that the delivery the processor started is interrupted by a nested page fault: the event layer must then accept the vector and inject it again, once. The manual names no feature flag for the virtual TPR, so whether a processor or an outer hypervisor implements it this way is what these cases are booted for; run this image before any other image of the same revision on a platform.

Then comes what the virtual CPU does not offer. The guest executes `RSM`, `RDPRU`, `MONITORX` and `MWAITX` on a writable stack; each must enter the `#UD` handler exactly once with the instruction itself as return `RIP`. It then executes `CPUID` with `EAX` = `20000000h` and all ones in `RBX`, `RCX` and `RDX`; all four registers must be zero. Last in that part, it reads `EDX` of `CPUID` leaves 1 and `80000001h`: the flags the two words share (mask `0183F3FFh`, APM Vol. 3 §E.4.2) must be equal. The cases run at CPL 0: the board's handlers for the four instructions do not look at the CPL and `#UD` has no error code, and the `CPUID` handler treats CPL 0 and 3 alike. In the board's lines, `HV:RSM:UD` and `HV:CPUID:ZERO` are expected wherever the run is: the `RSM` intercept takes priority over any exception (§15.9 Table 15-7) and `CPUID` is always intercepted; both lines were observed on VMware nested SVM. `HV:RDPRU:UD`, `HV:MONITOR:UD` and `HV:MWAIT:UD` appear only where the processor, or the outer hypervisor, offers the instruction to this guest. Without it the `#UD` was the processor's own: the board intercepts that as EXITCODE 46h and injects it, a `debug` image prints `HV:EXC=0000000000000006` there instead, and the guest's verdict is the same.

After that come the instructions the board completes. `POPF` sets `TF` and the guest executes `CPUID` (leaf 0), `RDTSC` and, at the end, `IN AL,DX` from COM1's line status register: each must enter the `#DB` handler exactly once with the byte after the instruction as return `RIP` and `DR6.BS` set, so for `RDTSC` the address of the `NOP` that follows it. Between them, `CPUID` directly after `MOV SS` must return the leaf 0 values. The board injects these `#DB`, so no `HV:EXC` line belongs to them.

Then come three `WRMSR` values the processor does not take as they are. The checks of a given MSR come after its intercept (§15.11), so the board makes them itself ([`stock_exit_msr.h`](../firmware/stock_exit_msr.h)). The guest writes the first value of each register back afterwards.

| Case | What the guest writes | What must happen |
|---|---|---|
| `MSR-ADDR` | a canonical `FS.base`, then `0000800000000000h`, which is not canonical with 48 bits (§4.5.3) | the `#GP` handler runs once with the second `WRMSR` as return `RIP` and error code 0 (§8.2.14), and `FS.base` still reads the canonical value |
| `MSR-SFMASK` | ones in `SFMASK` bits 63:32, which read as zero (Figure 6-1) | no exception; only bits 31:0 read back |
| `MSR-PAT` | the `PAT` value it read, with the undefined memory type 2 in `PA7` (§7.8.1) | as for `MSR-ADDR`, and the old value reads back |

A board without these checks fails `MSR-ADDR` and `MSR-PAT`. By the manual it does not get past `MSR-PAT`: `VMRUN` refuses the value as `G_PAT` (§15.25.4) and the board stops with `HV:STOCK:STOP:INVALID VMCB`. VMware nested SVM did not refuse it (trial 285, boot 5): the guest read the bad value back and printed `EVENT:FIXTURE:FAIL:MSR-PAT`. Because of the first ending `MSR-PAT` is the last of the three. On such a board `MSR-SFMASK` may still pass, because the value goes through the processor's own register between the write and the read. A pass of that case alone therefore does not show that the board dropped the bits.

The next part, DR-COMPAT, writes `DR6` and `DR7` from ring 0 code in compatibility mode, where the operand is 32 bits (APM Vol. 3, `MOV DRn`). The guest loads its own GDT with a 32-bit code segment, puts ones in bits 63:32 of `RAX` and `RCX`, goes there and back with far returns, and must read `FFFF4FF0h` and `F0400h`, the low halves (`stock_exit_dr`, [`stock_cpu_exit.h`](../firmware/stock_cpu_exit.h)). The `DR7` value sets no enable bit. Both registers get their first values back. A board that takes all 64 bits ends there with `HV:STOCK:STOP:INVALID VMCB`, because `VMRUN` refuses ones in the upper halves (Vol. 2 §15.5.1).

**When a pass of DR-COMPAT proves nothing.** The processor does not preserve bits 63:32 of a register across the change of mode, and they are undefined in compatibility mode (APM Vol. 1 §3.1.2.4), so the guest cannot see whether they still held ones when the `MOV` ran. It prints `RAX` and `RCX` as they are back in 64-bit code and does not judge them. If their upper halves are zero there, a pass says nothing about the board, and a board without the fix can pass too. Ones there make it likely, not certain, that the board was given ones.

The last part starts four instructions the board completes with `RFLAGS.RF` set. A fault pushes `RFLAGS` with `RF` set and the `IRET` of its handler loads it, so a restarted instruction starts that way; the processor clears `RF` when the instruction completes (APM Vol. 2 §3.1.6, §8.2.2).

| Case | The instruction | How it gets `RF` | What it must read back |
|---|---|---|---|
| `RF-GP` | `WRMSR` of `FS.base` | the value is not canonical; the `#GP` handler repairs it and returns to the `WRMSR` | the repaired value |
| `RF-MSR` | `RDMSR` of `APIC_BASE` | an `IRETQ` with `RF` set in its frame | the value read before |
| `RF-IN` | `IN AL,DX` from the fw_cfg data port 511h | the same | `Q`, and `E` from a second `IN`: the first was performed once |
| `RF-PF` | a load whose address is not mapped | the `#PF` handler repairs the address and returns to the load | the xAPIC version register |

An `INT 41h` directly follows each instruction, and `RF` must be clear in the `RFLAGS` image it pushes (`AFTER`); `PUSHF` cannot show it, because it clears `RF` in its image. A board that refuses `RF` stops at the first of them: with `HV:STOCK:STOP:INSTRUCTION EXIT WITH DEBUG STATE` at an MSR access, `HV:STOCK:STOP:IOIO REFUSED` at `RF-IN` and `HV:STOCK:STOP:NESTED PAGE FAULT` at `RF-PF`.

**When a pass of the `RF` cases proves nothing.** The `CONTROL` line is the image of an `INT 41h` that itself started with `RF` set. With bit 16 (`10000h`) clear there, the platform does not show `RF` in that image, and a clear bit in `AFTER` says nothing. `START` is the `RFLAGS` image the instruction was started with; with bit 16 clear there, it did not start with `RF` set, and a board that refuses `RF` passes the case too. The guest prints both and judges neither.

The last part makes register accesses that a processor with the board's `CPUID` refuses, and legal ones beside them, so that a board that refuses everything fails too ([`stock_cpu_exit.h`](../firmware/stock_cpu_exit.h)). Each case prints one `EVENT:FIXTURE:REG` line with all that came. A refused case passes only with exactly one fault, at the instruction, with its error code, with the `RFLAGS` and `SS` of the interrupted code in the frame, and with the register unchanged. The refused values of `EFER` and `CR4` also flip every bit that is legal alone, so that a write taken in part shows in `VALUE`. `RF` in the pushed `RFLAGS` (bit 16, `FLAGS=10093`) is printed and not judged: the manual says that a fault "normally" sets it (Vol. 2, 24593 Rev. 3.46, §8.2.2, physical p. 713).

| Case | What the guest does | What must happen |
|---|---|---|
| `EFER-SVME`, `EFER-SCE` | `WRMSR` of `EFER` with `SVME`, `SCE` and `NXE` flipped; then `SCE` alone | `#GP(0)` and `EFER` unchanged; then the value |
| `CR4-SMEP`, `CR4-PAE` | `MOV CR4` with `SMEP`, or without `PAE`, and with every bit flipped that the board shows (7DCh) | `#GP(0)` and `CR4` unchanged |
| `CR4-TSD`, `TSD-CPL0`, `TSD-CPL3` | sets `CR4.TSD`; `RDTSC` at CPL 0 and at CPL 3 | taken; a value above the last one; `#GP(0)` with `RAX` and `RDX` unchanged |
| `CR4-TSD-OFF`, `TSC-CPL3` | clears `CR4.TSD`; `RDTSC` at CPL 3 | taken; a value above the last one |
| `APIC-EXTD` | `WRMSR` of `APIC_BASE` with `EXTD` (x2APIC) | `#GP(0)` and `APIC_BASE` unchanged |
| `RDPMC-0`, `RDPMC-4` | writes counter 0 and reads it with `RDPMC`; reads counter 4, which is not shown | the value written; `#GP(0)` |
| `PCE-OFF`, `CR4-PCE`, `PCE-ON` | `RDPMC` of counter 0 at CPL 3 without `CR4.PCE`; sets it; the same again | `#GP(0)`; taken; the value |
| `INVLPGB`, `INVPCID`, `TLBSYNC` | the instruction at CPL 0 | `#UD`, or `RAN` (below) |

The guest goes to CPL 3 for one instruction at a time and undoes what it needs for that. The way back is the `#UD` of a `UD2`, which is why `TSC-CPL3` and `PCE-ON` pass with `VEC=6`. The `#GP` of `TSD-CPL3` and `PCE-OFF` is the processor's: it checks the privilege level before the intercept (Vol. 2, 24593 Rev. 3.46, Table 15-7, physical p. 998), and the board answers both exits without looking at it. A platform that reports the exit first fails these two cases; VMware does not, both pass there ([trial 331](https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-7988376127)).

**`RAN`.** When one of the three TLB instructions runs through, with no fault and nothing changed, its line is `EVENT:FIXTURE:REG:RAN:CASE=<case>:COUNT=0:..:SITE=<s>:..`, neither `OK` nor `FAIL`. If nothing failed, the run then ends with `EVENT:FIXTURE:PASS:RAN=<number of such cases>` in place of `EVENT:FIXTURE:PASS`. The board asks for the intercept of each of them when the processor reports the instruction (`STOCK_POLICY_VECTOR5_GATED`, [`stock_exit_policy.h`](../firmware/stock_exit_policy.h); VMCB offset 014h, Vol. 2, 24593 Rev. 3.46, Table B-1, physical p. 1243). A processor that honours the request leaves no `RAN`, so a run on a physical processor must not have one. The guest cannot tell an ignored request from a board that never asked, or from one that took the exit and skipped the instruction. The debug log decides it. A `RAN` case counts only when the bit of its instruction is set in `HV:CPU:VECTOR5` and the exit profile has no row of its exit: `HV:XPROF:K=00000000000000A0` for `INVLPGB`, `..A2` for `INVPCID`, `..A4` for `TLBSYNC`. A row there means that the board got the exit and did not answer with `#UD`, and the case has failed. The profile must be whole for this: `HV:XPROF:END` is there and `HV:XPROF:OVF:N=0000000000000000`.

**What a debug boot must show.** The guest sees that a fault came, not who raised it, so a pass by itself does not show that the board refuses anything. These lines are required in the debug log, each between the `REG` line before its case and that of the case:

| Case | Line |
|---|---|
| `EFER-SVME` | `HV:MSR:DENIED:..:RCX=00000000C0000080:..` |
| `CR4-SMEP` | `HV:CR4:GP:..` |
| `APIC-EXTD` | `HV:MSR:DENIED:..:RCX=000000000000001B:..` |
| `RDPMC-4` | `HV:RDPMC:GP:..` |

A debug boot without one of them has not shown that refusal, whatever the guest says. A release image prints none of them: its pass counts beside a debug boot of the same commit that has them all. In trial 331 all four came from the board. The faults of `CR4-PAE`, `TSD-CPL3`, `PCE-OFF`, `INVLPGB` and `TLBSYNC` came from the platform, so on VMware the board's own answer to those five is shown by the host tests only. The four `EVENT:FIXTURE:RF:OK` lines count only with bit 16 set in `START`, for the reason given above.

**Observed on VMware nested SVM (trial 331).** `INVPCID` ran through with `COUNT=0` in all four boots; that guest had no `RAN` yet and named the case as failed. The CPUID that VMware shows the board has `INVPCID` (Fn0000_0007 EBX bit 10) and neither `INVLPGB` (Fn8000_0008 EBX bit 3) nor the `TLBSYNC` intercept (Fn8000_000A EDX bit 24; Vol. 3, 24594 Rev. 3.39, physical pp. 1961, 1985, 1987). By its code the board therefore asked for `INVPCID` alone, `HV:CPU:VECTOR5=0000000000000004`, and VMware ran the instruction all the same. That line was not yet in those images. `INVLPGB` and `TLBSYNC` gave their `#UD`. A plan for VMware declares `REG:RAN:CASE=INVPCID` and `PASS:RAN=0000000000000001`.

**Interrupted `INT1`.** The manual has no sentence for the `RIP` saved when the delivery of an `INT1` is interrupted. §15.12.2 puts it after the instruction for a trap-type `#DB`; a nested SVM implementation reported the `INT1` itself, and re-injecting the `#DB` at that `RIP` ran the handler twice ([trial 229](../journal/trials/229.md), run 4). The event layer therefore decides at each such exit (`stock_event_int1`, [`stock_event.h`](../firmware/stock_event.h)). An interrupted exception with vector 1 that the board did not inject, from an entry that intercepted `#DB`, can only be the `#DB` of an `INT1`, because every other `#DB` would have caused EXITCODE 41h instead (§15.12.2). The hypervisor then reads the two code bytes around the saved `RIP` and prints `HV:EVT:INT1:<word>:RIP=<saved RIP>:PREV=<byte before>:AT=<byte at>`:

| Word | Bytes | Meaning | Action |
|---|---|---|---|
| `REEXEC` | `F1h` at `RIP`, not before | the `INT1` did not retire | nothing is injected; it executes again |
| `RETIRED` | `F1h` before `RIP`, not at | the `INT1` retired, as §15.12.2 reads | the `#DB` is injected again |
| `AMBIGUOUS` | `F1h` at both | cannot be told apart | injected again |
| `NEITHER` | `F1h` at neither | for example a prefixed `INT1` that did not retire | injected again |
| `UNREAD` | a byte could not be read | not long mode, not mapped, not DRAM | injected again |

Only `REEXEC` changes what the board did before. The other four can still deliver one `#DB` too many where the instruction had not retired. None loses one when a nested page fault interrupted the delivery, which is the only kind the fixture produces. A delivery interrupted by an intercepted exception instead is an open limit that has not been observed: the event layer then delivers the new exception and drops the queued `#DB` as regenerated by re-execution, which is wrong for an `INT1` that had retired and for a single-step trap, so that `#DB` is lost.

A passing `debug` run contains these lines in this order, with other `HV:` lines between them (the `RDPRU`, `MONITOR` and `MWAIT` lines only where the platform has the instruction, as above):

```text
HV:EVT:FIXTURE:MODE=0000000000000001:RIP=...:BYTES=...:TRAP=...
EVENT:FIXTURE:SITES:SOFT=<soft>:BP=<bp>:UD=<ud>:HLT=<hlt>
HV:MSR:SAME:MSR=000000000000001B:N=0000000000000001:RIP=...
EVENT:FIXTURE:APICBASE:SAME:OK:A=00000000FEE00900:B=00000000FEE00900
HV:EVT:ID:EX=0000000000000400:EI=........80000441:Q=0000000000000000:RIP=<soft>
EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=SOFT
HV:EVT:ID:EX=0000000000000400:EI=........80000303:Q=0000000000000000:RIP=<bp>
EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=BP
HV:EVT:ID:EX=0000000000000400:EI=........80000306:Q=0000000080000306:RIP=<ud>
EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=UD
HV:EVT:ID:EX=0000000000000400:EI=........80000042:Q=0000000080000042:RIP=<hlt + 1>
EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=TIMER
EVENT:FIXTURE:SITES:ICEBP=<icebp>:ICEBP-NPF=<icebp-npf>
EVENT:FIXTURE:DR6:OK:CASE=ICEBP:DR6=00000000FFFF0FF0
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=ICEBP
HV:EVT:INT1:REEXEC:RIP=<icebp-npf>:PREV=0000000000000000:AT=00000000000000F1
HV:EVT:ID:EX=0000000000000400:EI=........80000301:Q=0000000000000000:RIP=<icebp-npf>
EVENT:FIXTURE:DR6:OK:CASE=ICEBP-NPF:DR6=00000000FFFF0FF0
EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=ICEBP-NPF
EVENT:FIXTURE:SITES:STEP=<step>
HV:EXC=0000000000000001:RIP=<step + 1>:...:DR6=00000000FFFF4FF0:...
EVENT:FIXTURE:DR6:OK:CASE=STEP:DR6=00000000FFFF4FF0
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP
EVENT:FIXTURE:SITES:TPR=<tpr>:TPR-NPF=<tpr-npf>
EVENT:FIXTURE:TPR:RAISE:OK:CR8=0000000000000004:APIC=0000000000000040:SUB=0000000000000040
EVENT:FIXTURE:TPR:MASKED:OK:COUNT=0000000000000000:IRR=0000000000000004:ISR=0000000000000000:PPR=0000000000000040
HV:EVT:TPR:TAKEN:V=0000000000000042:EX=0000000000000400:TPR=0000000000000000:RIP=...
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=TPR
EVENT:FIXTURE:TPR:AFTER:OK:COUNT=0000000000000001:IRR=0000000000000000:ISR=0000000000000000:CR8=0000000000000000
HV:EVT:TPR:TAKEN:V=0000000000000042:EX=0000000000000400:TPR=0000000000000000:RIP=<tpr-npf + 4>
HV:EVT:ID:EX=0000000000000400:EI=........80000042:Q=0000000080000042:RIP=<tpr-npf + 4>
EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=TPR-NPF
EVENT:FIXTURE:SITES:PF=<pf>:PF-NPF=<pf-npf>:BP-PF=<bp-pf>:BAD=<bad>
EVENT:FIXTURE:PF:OK:CASE=PF:COUNT=0000000000000001:RIP=<pf>:RSP=...:ERR=0000000000000002:CR2=<bad>
HV:EVT:ID:EX=0000000000000400:EI=0000000280000B0E:Q=0000000280000B0E:RIP=<pf-npf>
EVENT:FIXTURE:PF:OK:CASE=PF-NPF:COUNT=0000000000000001:RIP=<pf-npf>:RSP=...:ERR=0000000000000002:CR2=<bad>
EVENT:FIXTURE:PF:OK:CASE=BP-PF:COUNT=0000000000000001:RIP=<bp-pf>:RSP=<bad + 1000h>:ERR=0000000000000002:CR2=<within the 40 bytes below bad + 1000h>
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=BP-PF
EVENT:FIXTURE:SITES:RSM=<rsm>:RDPRU=<rdpru>:MONITORX=<monitorx>:MWAITX=<mwaitx>
HV:RSM:UD:EX=0000000000000073:RIP=<rsm>:...:K=VMEXIT_RSM
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RSM
HV:RDPRU:UD:EX=000000000000008E:RIP=<rdpru>:...:K=VMEXIT_RDPRU
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RDPRU
HV:MONITOR:UD:EX=000000000000008A:RIP=<monitorx>:...:K=VMEXIT_MONITOR
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MONITORX
HV:MWAIT:UD:EX=...:RIP=<mwaitx>:...:K=VMEXIT_MWAIT or VMEXIT_MWAIT_CONDITIONAL
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MWAITX
HV:CPUID:ZERO:EX=0000000000000072:RIP=...:INFO1=...:RCX=0000000000000000:RAX=0000000000000000:K=VMEXIT_CPUID
EVENT:FIXTURE:CPUID:OK:EAX=0000000000000000:EBX=0000000000000000:ECX=0000000000000000:EDX=0000000000000000
EVENT:FIXTURE:EDX:OK:EDX1=000000000789F3FD:EDX81=000000002191FBFD
EVENT:FIXTURE:SITES:STEP-CPUID=<a>:STEP-RDTSC=<b>:SS-CPUID=<c>:STEP-IN=<d>
EVENT:FIXTURE:DR6:OK:CASE=STEP-CPUID:DR6=00000000FFFF4FF0
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP-CPUID
EVENT:FIXTURE:DR6:OK:CASE=STEP-RDTSC:DR6=00000000FFFF4FF0
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP-RDTSC
EVENT:FIXTURE:SSCPUID:OK:EAX=0000000000000006:EBX=0000000068747541:ECX=00000000444D4163:EDX=0000000069746E65
EVENT:FIXTURE:DR6:OK:CASE=STEP-IN:DR6=00000000FFFF4FF0
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP-IN
EVENT:FIXTURE:SITES:MSR-ADDR=<a>:MSR-PAT=<b>
HV:MSR:DENIED:EX=000000000000007C:RIP=<a>:...:RCX=00000000C0000100:...:K=VMEXIT_MSR
EVENT:FIXTURE:MSR:OK:CASE=MSR-ADDR:ERR=0000000000000000:OLD=0000123456789000:READ=0000123456789000
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MSR-ADDR
EVENT:FIXTURE:MSR:OK:CASE=MSR-SFMASK:WROTE=FFFFFFFF00047700:READ=0000000000047700
HV:MSR:DENIED:EX=000000000000007C:RIP=<b>:...:RCX=0000000000000277:...:K=VMEXIT_MSR
EVENT:FIXTURE:MSR:OK:CASE=MSR-PAT:ERR=0000000000000000:OLD=0007040600070406:READ=0007040600070406
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MSR-PAT
EVENT:FIXTURE:SITES:DR-COMPAT=<a>
EVENT:FIXTURE:DR:OK:CASE=DR-COMPAT:DR6=00000000FFFF4FF0:DR7=00000000000F0400:RAX=........FFFF4FF0:RCX=........000F0400
EVENT:FIXTURE:SITES:RF-GP=<a>:RF-MSR=<b>:RF-IN=<c>:RF-PF=<d>
EVENT:FIXTURE:RF:CONTROL:IMAGE=000000000001....
HV:MSR:DENIED:EX=000000000000007C:RIP=<a>:...:RCX=00000000C0000100:...:K=VMEXIT_MSR
EVENT:FIXTURE:RF:OK:CASE=RF-GP:START=000000000001....:AFTER=000000000000....:FAULTS=0000000000000001:VALUE=0000000056789000:WANT=0000000056789000
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RF-GP
EVENT:FIXTURE:RF:OK:CASE=RF-MSR:START=000000000001....:AFTER=000000000000....:FAULTS=0000000000000000:VALUE=00000000FEE00900:WANT=00000000FEE00900
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RF-MSR
HV:FWCFG:ITEM=0000000000000000
EVENT:FIXTURE:RF:OK:CASE=RF-IN:START=000000000001....:AFTER=000000000000....:FAULTS=0000000000000000:VALUE=0000000000004551:WANT=0000000000004551
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RF-IN
EVENT:FIXTURE:RF:OK:CASE=RF-PF:START=000000000001....:AFTER=000000000000....:FAULTS=0000000000000001:VALUE=0000000000050014:WANT=0000000000050014
EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RF-PF
HV:MSR:DENIED:EX=000000000000007C:RIP=<s>:...:RCX=00000000C0000080:...:K=VMEXIT_MSR
EVENT:FIXTURE:REG:OK:CASE=EFER-SVME:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=500:WANT=500
EVENT:FIXTURE:REG:OK:CASE=EFER-SCE:COUNT=0:VEC=0:ERR=FFFFFFFFFFFFFFFF:RIP=0:SITE=0:CS=0:FLAGS=0:RSP=0:SS=0:VALUE=501:WANT=501
EVENT:FIXTURE:REG:OK:CASE=CR4-SMEP:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=20:WANT=20
EVENT:FIXTURE:REG:OK:CASE=CR4-PAE:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=20:WANT=20
EVENT:FIXTURE:REG:OK:CASE=CR4-TSD:COUNT=0:...:VALUE=24:WANT=24
EVENT:FIXTURE:REG:OK:CASE=TSD-CPL0:COUNT=0:...:VALUE=<t>:WANT=<t>
EVENT:FIXTURE:REG:OK:CASE=TSD-CPL3:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=23:FLAGS=10093:RSP=<r>:SS=1B:VALUE=A5A55A5A5A5AA5A5:WANT=A5A55A5A5A5AA5A5
EVENT:FIXTURE:REG:OK:CASE=CR4-TSD-OFF:COUNT=0:...:VALUE=20:WANT=20
EVENT:FIXTURE:REG:OK:CASE=TSC-CPL3:COUNT=1:VEC=6:ERR=FFFFFFFFFFFFFFFF:RIP=<s>:SITE=<s>:CS=23:FLAGS=10093:RSP=<r>:SS=1B:VALUE=<t>:WANT=<t>
HV:MSR:DENIED:EX=000000000000007C:RIP=<s>:...:RCX=000000000000001B:...:K=VMEXIT_MSR
EVENT:FIXTURE:REG:OK:CASE=APIC-EXTD:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=FEE00900:WANT=FEE00900
EVENT:FIXTURE:REG:OK:CASE=RDPMC-0:COUNT=0:...:VALUE=123456789ABC:WANT=123456789ABC
EVENT:FIXTURE:REG:OK:CASE=RDPMC-4:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=A5A55A5A5A5AA5A5:WANT=A5A55A5A5A5AA5A5
EVENT:FIXTURE:REG:OK:CASE=PCE-OFF:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=23:FLAGS=10093:RSP=<r>:SS=1B:VALUE=A5A55A5A5A5AA5A5:WANT=A5A55A5A5A5AA5A5
EVENT:FIXTURE:REG:OK:CASE=CR4-PCE:COUNT=0:...:VALUE=120:WANT=120
EVENT:FIXTURE:REG:OK:CASE=PCE-ON:COUNT=1:VEC=6:ERR=FFFFFFFFFFFFFFFF:RIP=<s>:SITE=<s>:CS=23:FLAGS=10093:RSP=<r>:SS=1B:VALUE=123456789ABC:WANT=123456789ABC
EVENT:FIXTURE:REG:OK:CASE=INVLPGB:COUNT=1:VEC=6:ERR=FFFFFFFFFFFFFFFF:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=0:WANT=0
EVENT:FIXTURE:REG:OK:CASE=INVPCID:COUNT=1:VEC=6:ERR=FFFFFFFFFFFFFFFF:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=<d>:WANT=<d>
EVENT:FIXTURE:REG:OK:CASE=TLBSYNC:COUNT=1:VEC=6:ERR=FFFFFFFFFFFFFFFF:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=0:WANT=0
EVENT:FIXTURE:PASS
HV:STOCK:STOP:GUEST HLT
```

The `REG` lines are shortened: every field has 16 digits, `<s>` differs from line to line and `<r>` is the end of the last trap page. The lines of the board that must stand between them are listed above ("What a debug boot must show"). The other cases can have one too, `HV:CR4:GP` or `HV:TLB:UD` where the board raised the fault, `HV:EXC` where the processor did; both are right.

Each TPR case needs its `HV:EVT:TPR:TAKEN` line, two in the run, with `EX=0000000000000400` and `TPR=0`: without it the vector was not delivered through the offer. The first is reported at the handler's EOI store, and between `SITES:TPR` and `TPR:AFTER` there must be no `HV:EVT:ID` line; the second is reported at the nested page fault that interrupted the delivery and is followed by its `HV:EVT:ID` line. In the exit profile that a profile-on image prints at the stop, the whole run must have no row `HV:XPROF:K=0000000000000008` (CR8 read), the row `HV:XPROF:K=0000000000000018:N=0000000000000001` (the one CR8 write after the sub-class store), and `HV:XPROF:FAST:N=0000000000000000:C=0000000000000000`: of the guest's six `MOV` to `CR8` and two from it, five and two caused no exit. `TPR:RAISE:FAIL` with `SUB=45` means the intercepted write did not clear the sub-class. `TPR:RAISE:FAIL` with `APIC=0` means the processor did not write the virtual TPR back to the VMCB; `TPR:MASKED:FAIL` with `COUNT=1` that it took the vector against the virtual TPR; `DELIVER:FAIL:COUNT=0...:CASE=TPR` that lowering `CR8` did not deliver it, and a `RIP` one byte past `WANT` that it was delivered an instruction late. `HV:STOCK:STOP:VIRTUAL INTERRUPT NOT REQUESTED` means the processor took a vector the xAPIC model no longer requested, and `HV:STOCK:STOP:VIRTUAL INTERRUPT DELIVERED WITH V_IRQ SET` that `EXITINTINFO` reported the offered vector while `V_IRQ` was still set, against §15.21.4.

`HV:MSR:SAME` is the hypervisor's record of a `WRMSR` it accepted because the value equals the row's fixed value in the MSR contract (`APIC_BASE` today). It prints the MSR, the count so far and the guest `RIP` for the first four such writes of a run, in every `l1-stock-uefi` build, so a Windows boot that rewrites `APIC_BASE` shows it too.

Both halves are needed. An `EVENT:FIXTURE:REINJECT:OK` line without its `HV:EVT:ID` line means the delivery was not interrupted, so nothing was re-injected; the guest cannot see that. `EVENT:FIXTURE:PASS` alone does not show that `CR8` stayed out of the exit path either: that is the `HV:EVT:TPR:TAKEN` lines and the profile rows above. The reverse holds for the first `INT1`: between the `SITES:ICEBP` line and `DELIVER:OK` there must be no `HV:EVT:ID` line, no `HV:EXC=0000000000000001` line and no stop. An `HV:UNH:UNREQUESTED:...:K=VMEXIT_ICEBP` stop there means the outer hypervisor reported the intercept although it was not requested. The page-fault part has the same rule: the only `HV:EVT:ID` line after `SITES:PF` is the one of PF-NPF, and the log has no `HV:EXC=000000000000000E`, `HV:EXC=0000000000000003` or `HV:EXC=0000000000000004` line anywhere. A stop `HV:STOCK:STOP:EXIT NOT IN INTERCEPT POLICY` with `EX=000000000000004E`, `43` or `44` means the outer hypervisor reported an exception intercept the board did not request.

The BP line is the one for a saved `RIP` at the `INT3`, as observed in trial 233. A platform that saved the address after it would lose that `#BP`, because nothing is injected, and the guest prints `EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000000:CASE=BP`.

The two ICEBP-NPF lines above are the ones for a saved `RIP` at the `INT1`. Where the saved `RIP` follows the `INT1`, they read `HV:EVT:INT1:RETIRED:RIP=<icebp-npf + 1>:PREV=00000000000000F1:AT=...` and `HV:EVT:ID:...:Q=0000000080000301:RIP=<icebp-npf + 1>`; the guest's lines are the same in both. The STEP case needs its `HV:EXC=0000000000000001` line: without it the trap was not intercepted, and the reasoning above about which vector 1 exceptions can be delivered does not hold on that platform. The upper half of `EI` is undefined when the event has no error code. A failed part prints `EVENT:FIXTURE:REINJECT:FAIL:COUNT=...`, `EVENT:FIXTURE:DELIVER:FAIL:COUNT=...`, `EVENT:FIXTURE:DR6:FAIL:...`, `EVENT:FIXTURE:TPR:<RAISE|MASKED|AFTER>:FAIL:...`, `EVENT:FIXTURE:PF:FAIL:CASE=...`, `EVENT:FIXTURE:MSR:FAIL:CASE=...`, `EVENT:FIXTURE:DR:FAIL:CASE=DR-COMPAT:...`, `EVENT:FIXTURE:RF:FAIL:CASE=...`, `EVENT:FIXTURE:REG:FAIL:CASE=...` or `EVENT:FIXTURE:APICBASE:SAME:FAIL:...` and the run ends with one `EVENT:FIXTURE:FAIL:<part>` line per failed part instead of `EVENT:FIXTURE:PASS`. All lines are listed at the top of `event_guest.asm`.

`firmware\build.cmd l1-stock-uefi debug event-fixture-negative` builds `build\hv-l1-stock-uefi-debug-event-fixture-negative.iso`. Its guest only writes `APIC_BASE` with the enable bit cleared, which the board must refuse. Expected: `HV:EVT:FIXTURE:MODE=0000000000000002:...`, `EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE`, then `HV:UNH:EX=000000000000007C:...:RCX=000000000000001B:RAX=00000000FEE00100:K=VMEXIT_MSR` and `HV:STOCK:STOP:MSR WRITE REFUSED`. `EVENT:FIXTURE:FAIL:NEGATIVE` means the write was accepted. This image never prints `EVENT:FIXTURE:PASS`.

`firmware\build.cmd l1-stock-uefi debug event-fixture wrongfault` builds the event fixture on a board with two wrong answers. Every line up to the `REG` lines is that of a pass. The run must have exactly two failed cases and end without `EVENT:FIXTURE:PASS`:

```text
EVENT:FIXTURE:REG:FAIL:CASE=EFER-SVME:COUNT=1:VEC=D:ERR=0:RIP=<s>:SITE=<s>:CS=8:FLAGS=10093:RSP=<r>:SS=10:VALUE=501:WANT=500
EVENT:FIXTURE:REG:FAIL:CASE=APIC-EXTD:COUNT=0:VEC=0:ERR=FFFFFFFFFFFFFFFF:RIP=0:SITE=<s>:CS=0:FLAGS=0:RSP=0:SS=0:VALUE=FEE00900:WANT=FEE00900
EVENT:FIXTURE:FAIL:EFER-SVME
EVENT:FIXTURE:FAIL:APIC-EXTD
HV:STOCK:STOP:GUEST HLT
```

Two host controls run without a VM. `lab/tests/event_fixture_test.c` drives the image builder and the firmware's own owners on authored exits: refused builder input, the guest's tables as the board walks them, the per-entry control check, the fetch and write faults of a trap page, the event layer's answer to each interrupted delivery, the offer and acceptance of the vector of the TPR case with no `CR8` intercept in any entry, and the board's handling of the guest's xAPIC stores and loads, COM1 bytes and `APIC_BASE` writes, and its answers to the register accesses of the last part. Build it alone, or with the assembled guest as data:

```powershell
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\event_fixture_test.c
cl /nologo /std:c11 /O2 /W4 /WX /TC /DEVENT_FIXTURE_BLOB lab\tests\event_fixture_test.c /link build\stock-uefi-debug-event-fixture\event_guest.obj
```

`lab/tests/event_fixture_replay.py` executes the assembled guest under Unicorn 2.1.4 on the image that second build writes, with a model of the board's page rights, devices and event delivery. It checks the serial lines above and that the guest's verdict fails when the model loses an event, delivers one twice, takes the timer vector at the `HLT`, completes the interrupted `INT1` with the address of the `INT1`, changes `DR6` at the `INT1`, takes the single-step trap before the stepped instruction or with another `DR6` bit, never delivers a page fault, delivers it with a wrong error code, `CR2` or `RSP`, delivers one no case asked for, returns past the `INT3` after the page fault inside its delivery, changes `APIC_BASE` or accepts the cleared enable bit, drops the `#UD` of an instruction the CPU does not offer, delivers it twice or with a wrong `RIP`, leaves a `CPUID` register or an upper half unwritten, omits a shared flag from the extended `EDX` or adds one that leaf 1 lacks, completes an instruction without its single-step trap or delivers it twice or without `DR6.BS`, answers `CPUID` leaf 0 wrongly, stores a refused MSR value, loses its `#GP`, delivers it twice or with a wrong `RIP` or error code, keeps `SFMASK` bits 63:32, takes 64 bits of a `DR6` or `DR7` write in compatibility mode or drops the write, leaves `RF` set after an instruction that started with it, loses that instruction or performs its port read twice, takes a refused register access or a part of it, swallows its fault (`RAN` for a TLB instruction that changed nothing), delivers it twice, past the instruction, with a wrong error code or as another vector, refuses a legal one, lets `CR8` and the xAPIC TPR disagree, keeps the sub-class across a `MOV` to `CR8`, shows a masked vector in service, or takes it while masked, late, twice or never:

```powershell
.\event_fixture_test.exe --image build\event_fixture.img
python lab\tests\event_fixture_replay.py -v
```

Neither control runs SVM. What a processor or an outer hypervisor reports in `EXITINTINFO`, and whether the re-injected event arrives once, is only shown by booting the image.

### Stock board: interrupt-shadow guest of the event fixture (opt-in build)

`firmware\build.cmd l1-stock-uefi debug event-fixture-sti` builds `build\hv-l1-stock-uefi-debug-event-fixture-sti.iso`. It is the event fixture with a second guest, `EfStiStart` in [`event_guest.asm`](../firmware/event_guest.asm), loaded into the same pages; the board is the default one.

The board admits a guest page for execution at the first fetch from it and makes a read+execute page writable at the first store to it. Both are nested page faults that restart the instruction: nothing is retired and nothing is injected. The guest takes such faults in the one-instruction interrupt shadow that follows `STI` (AMD64 APM Vol. 2 §15.21.5: the shadow is saved in VMCB 068h bit 0 at `#VMEXIT` and loaded again by `VMRUN`). A Windows boot stopped on such a fetch fault when the board still refused every shadow ([trial 232](../journal/trials/232.md)). The lazy page owners accept that state when the exit interrupted no event delivery, and leave `RIP` and the shadow as the exit saved them (`stock_lazy_long_profile`, [`stock_data_walk.h`](../firmware/stock_data_walk.h)). A fault taken in a shadow together with a valid `EXITINTINFO` stays the board's `NESTED PAGE FAULT` stop, as does an armed `DR7` breakpoint at CPL 0. An emulated device access inside a shadow is not one of these: the board completes it, which ends the shadow.

The guest copies six 21-byte stubs into the trap pages, each across one page boundary, so that the instruction at page offset `FFBh` crosses into a page that has never been fetched from. It then runs ten cases:

| Case | What executes | Nested page fault under test |
|---|---|---|
| `PLAIN` | crossing `MOV RAX,imm64` | fetch on the second page, no shadow (control) |
| `STI-WRITE` | `MOV [xAPIC EOI],EAX`; `STI`; crossing `MOV RAX,imm64`; `CLI` | fetch on the second page, in the shadow |
| `STI-READ` | `MOV ECX,[xAPIC version]`; `STI`; crossing `MOV RAX,imm64`; `CLI` | the same |
| `STI-STORE` | `STI`; `MOV [page],EAX` to a read+execute page; `CLI` | write, in the shadow |
| `STI-IRQ` | with the xAPIC timer vector pending and IF = 0: `STI`; crossing `MOV RAX,imm64`; `CLI` | fetch on the second page, in the shadow, and the shadow after the restart: the vector's handler must see the `CLI` as return `RIP` |
| `MMIO-WRITE` | a `MOV [xAPIC EOI],EAX` that itself crosses the boundary | fetch on the second page, then the emulated store (control) |
| `MMIO-READ` | a crossing `MOV ECX,[xAPIC version]` | the same for a load (control) |
| `STEP-FETCH` | with `RFLAGS.TF` set by an `IRETQ`: the `RET` of a page never fetched from | fetch, with `TF` set |
| `STEP-STORE` | the same: `MOV [page],EAX` to that page | write to a read+execute page, with `TF` set |
| `STEP-PUSH` | the same: `NOP`, with the stack at the end of a read+execute page | the push of the `#DB` frame, during its delivery |

Each `STEP` case must enter the `#DB` handler once, with the address after the instruction and `DR6` = `FFFF4FF0h`; the debug image prints `HV:EXC=0000000000000001` for each. They run at CPL 0. A board whose lazy owners refuse `TF` passes `MMIO-READ` and then stops at `STEP-FETCH` with `HV:STOCK:STOP:NESTED PAGE FAULT`.

The xAPIC access before each `STI` is emulated to its end inside its own exit; nothing of it is pending when the fetch faults.

`STI-IRQ` is the case that shows the shadow outliving the restart. The first four cases pass on a board that clears VMCB 068h in the page owner, and under an outer hypervisor that ignores the field at `VMRUN`: with nothing pending, nobody can tell whether the restarted instruction ran inside a shadow. Here the timer vector is pending when the `STI` executes. The event layer has requested the VINTR window; the fetch fault of the `MOV` exits with the shadow set, and the next entry keeps the window and arms nothing. The processor then runs the `MOV`, takes the VINTR intercept at the `CLI`, and the vector is armed and delivered there. Had the shadow been lost, the vector would arrive before the `MOV` and the case prints `EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:COUNT=...:RIP=<page 3 + FFBh>:WANT=<page 4 + 5>:...`. The board prints no line for the window or the VINTR exit; with the exit profile on, the `HV:XPROF` table has a row for EXITCODE 64h.

A passing run contains these lines in this order, with other `HV:` lines between them. `<t>` is the `TRAP=` address of the first line; page `n` is `<t> + n * 1000h`:

```text
HV:EVT:FIXTURE:MODE=0000000000000003:RIP=...:BYTES=...:TRAP=<t>
EVENT:FIXTURE:STI:SITES:FIRST=<t + FFBh>:STORE=<store>
HV:SHADOW:F=<page 1>:IP=<t + FFBh>:IDT=...
EVENT:FIXTURE:STI:OK:CASE=PLAIN
HV:APICW=00000000FEE000B0:0000000000000000:0000000000000004
HV:NPT:INTSHADOW:GPA=<page 2>:RIP=<page 1 + FFBh>:INFO=0000000100000011:N=0000000000000001
EVENT:FIXTURE:STI:OK:CASE=STI-WRITE
HV:NPT:INTSHADOW:GPA=<page 3>:RIP=<page 2 + FFBh>:INFO=0000000100000011:N=0000000000000002
EVENT:FIXTURE:STI:OK:CASE=STI-READ
HV:NPT:INTSHADOW:GPA=<page 0 + 800h>:RIP=<store>:INFO=0000000100000003:N=0000000000000003
EVENT:FIXTURE:STI:OK:CASE=STI-STORE
HV:APICW=00000000FEE000F0:00000000000001FF:0000000000000004
HV:APICW=00000000FEE003E0:000000000000000B:0000000000000004
HV:APICW=00000000FEE00320:0000000000000042:0000000000000004
HV:NPT:INTSHADOW:GPA=<page 4>:RIP=<page 3 + FFBh>:INFO=0000000100000011:N=0000000000000004
EVENT:FIXTURE:STI:OK:CASE=STI-IRQ
HV:SHADOW:F=<page 5>:IP=<page 4 + FFBh>:IDT=...
EVENT:FIXTURE:STI:OK:CASE=MMIO-WRITE
HV:SHADOW:F=<page 6>:IP=<page 5 + FFBh>:IDT=...
EVENT:FIXTURE:STI:OK:CASE=MMIO-READ
EVENT:FIXTURE:STI:OK:CASE=STEP-FETCH
EVENT:FIXTURE:STI:OK:CASE=STEP-STORE
EVENT:FIXTURE:STI:OK:CASE=STEP-PUSH
EVENT:FIXTURE:STI:PASS
HV:NPT:INTSHADOW:TOTAL=0000000000000004
HV:STOCK:STOP:GUEST HLT
```

`HV:NPT:INTSHADOW` is the board's record of a lazy permission change made for a guest in an interrupt shadow: the faulting guest-physical address, the guest `RIP`, `EXITINFO1` without its U/S bit and the count so far. It prints the first eight of a run in every `l1-stock-uefi` build, and when the run ends `HV:NPT:INTSHADOW:TOTAL=<count>` with all of them, if there were any. `HV:SHADOW:F=` is the existing line for a fetch fault outside a shadow; none may appear for the three `STI` crossings. Both halves are needed: an `OK` line for an `STI` case without its `HV:NPT:INTSHADOW` line means the fault was not taken in the shadow, or not reported so, and the case showed nothing.

A board whose lazy owners refuse a fault taken in a shadow passes `PLAIN` and then stops at `STI-WRITE`: `HV:NPF:GPA=<page 2>:RIP=<page 1 + FFBh>:INFO=0000000100000011:...:SH=0000000000000001:...:LZ=0000000000000001:EI=...` and `HV:STOCK:STOP:NESTED PAGE FAULT`, with no later `EVENT:FIXTURE:STI:` line ([trial 234](../journal/trials/234.md), run 1). A failed case prints `EVENT:FIXTURE:STI:FAIL:CASE=<case>:RAX=...:WANT=...:RCX=...:WANT=...` and the run ends with `EVENT:FIXTURE:STI:FAIL`; an event delivered to the guest prints `EVENT:FIXTURE:STI:FAIL:TRAP:...`. All lines are listed beside `EfStiStart`.

In every `HV:NPF:` stop line, `MST`, `MVA` and `MWG` describe what the MMIO owner did with the stopping exit and nothing earlier (`MST=0`: refused at its entry check, for example because the fault interrupted a delivery; `MST=1`: not a not-present data access to a device hole, as for a fetch; a device access is retired inside one exit or not at all), and `LZ` is the stage at which the lazy execute owner refused (`LZ=1`: fault shape or processor state; `0`: it was not asked or did not refuse). `EI` is EXITINTINFO (VMCB 088h); with bit 31 set the fault interrupted an event delivery, which together with `SH=1` is a state both lazy owners refuse. The stages are listed beside `StockMmioLast.stage` and `StockLazyLast.stage` ([`stock_last_call.h`](../firmware/stock_last_call.h)).

Two host controls run without a VM. `lab/tests/stock_lazy_shadow_test.c` drives the firmware's own page owners, MMIO emulation and event layer over the exits of the first seven cases and over single-stepped faults, then over the refused ones. `lab/tests/event_fixture_sti_replay.py` executes the assembled guest under Unicorn 2.1.4 with the board model of `event_fixture_replay.py`, on a board that admits the faults and on one that refuses them:

```powershell
cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_lazy_shadow_test.c
cl /nologo /std:c11 /O2 /W4 /WX /TC /DEVENT_FIXTURE_BLOB lab\tests\stock_lazy_shadow_test.c /link build\stock-uefi-debug-event-fixture-sti\event_guest.obj
.\stock_lazy_shadow_test.exe --image build\event_fixture_sti.img
python lab\tests\event_fixture_sti_replay.py -v
```

Neither control runs SVM. What a processor or an outer hypervisor does at these faults is shown only by booting the image. On the nested bench the run printed every line above: the shadow was reported at each of the four faults, and the vector of `STI-IRQ` was delivered once with the `CLI` as return `RIP` ([trial 236](../journal/trials/236.md), run 1; [234](../journal/trials/234.md) has the six cases before `STI-IRQ` existed). The same record has the stop without the rule, with `MST=0`, `LZ=1` and `EI=0`.

What that run shows and what it does not:

- It shows that the vector was not taken before the `MOV`, so the shadow survived the restart there.
- It does not show what held the vector back. A board that armed the vector inside the shadow would be covered by the processor, which holds an armed virtual interrupt back for the same instruction, and the guest would print the same `OK` line. That the event layer arms nothing on that entry is pinned by `stock_lazy_shadow_test.c`; in the boot, the one EXITCODE 64h row of the exit profile is the window exit that would be absent otherwise.
- Not run: a processor without an outer hypervisor, a shadow opened by `MOV SS` or `POP SS`, a vector already armed as V_IRQ or a pending V_NMI at such a restart, and a Windows boot that takes the path (no Windows log has an `HV:NPT:INTSHADOW` line yet).

### Stock board: multiprocessor fixture (opt-in build)

`firmware\build.cmd l1-stock-uefi debug smp-fixture` builds `build\hv-l1-stock-uefi-debug-smp-fixture-smp2.iso`, the `HV_STOCK_SMP=2` board whose vCPU 0 starts in [`smp_guest.asm`](../firmware/smp_guest.asm) instead of at the OVMF reset vector; [`smp_fixture.h`](../firmware/smp_fixture.h) lays out its memory and the start pages through which the guest starts vCPU 1 with INIT and STARTUP. The other vCPUs are never started. The guest needs a processor count of at least 2.

It runs ten parts and prints one verdict line each on COM1: `IDENTITY`, `START`, `REALGP`, `MESSAGES`, `HALT`, `NOVCPU`, `CLOCK`, `REGS`, `SPIN` and `APSTART`. A passing run ends with `SMP:FIXTURE:PASS`, every vCPU halted and the board's `GUEST HLT` stop. With `+forced-exit` there are two more parts between `SPIN` and `APSTART`, which only a board that ends a guest's run by itself can pass: in `COMPUTE` both vCPUs wait in loops without an exit, each for its own timer, and in `RTC` the periodic interrupt of the RTC has to reach vCPU 1 while both compute. A failure is `SMP:FIXTURE:<part>:FAIL:CASE=<case>:GOT=..:WANT=..:AP=<vCPU 1's code>` and ends the run at that part. All lines and every wait of the guest are described at the head of `smp_guest.asm`. The guest's lines are on COM1 in every build. A release image prints none of the board's `HV:SMP` receipts, among them `HV:SMP:FIXTURE`, which says that the fixture was loaded: record a boot with a debug or a `+boot` image.

`REALGP` (part 11) judges a fault that vCPU 1 raises in real mode, in the code of its first start: a `WRMSR` of `EFER` with `SVME`, which the board refuses with `#GP`. In real mode the frame is `FLAGS`, `CS` and `IP`, six bytes without an error code (AMD64 APM Vol. 2, 24593 Rev. 3.46, §8.6, physical pp. 733-734). The handler keeps `SP` and the frame, and vCPU 0 checks them, the number of entries and `EFER`. The line of a pass is `SMP:FIXTURE:REALGP:PASS:SP=00000000000007FA:IP=0000000000000128:CS=0000000000000900:FLAGS=<16 digits>`. A failure names `HANDLER-ONCE`, `FRAME-6-BYTES`, `RETURN-IP`, `RETURN-CS`, `RETURN-FLAGS` or `EFER-KEPT`. A debug boot must show the board's `HV:MSR:DENIED:..:RCX=00000000C0000080:..:V=0000000000000001` before this line. On VMware the case cannot show a board that asks for an error code in real mode, because that platform pushes none (`wrongfault` below); there `stock_run_smp_test.c` and `stock_event_test.c` are the check.

The last part, `APSTART` (part 12), starts vCPU 1 twice more on pages nobody has executed, the way the pinned firmware does it: real-mode code on a page below 1 MiB, then 32-bit and 64-bit code on a page above. The guest cannot see what the board admitted for that. In a debug or `+boot` image the board counts it at its stop, and a boot shows the path only with this line: `HV:SMP:APSTART:VCPU=0000000000000001:PAGES=0000000000000002:HIGH=0000000000000001:FLIPS=0000000000000001`. `FLIPS` is the one store the second start makes into its own page before 64-bit mode.

**The same nested page fault again.** On a board with several virtual processors one of them can legally report one fault, the same address, `RIP` and access, more than once: another one took the right away again before the instruction ran. The board looks at the page's nested entry before every entry of the guest and answers such a repeat however often it comes. A repeat that no lost right explains is answered once for each state of that entry and then ends the run (`stock_npf_judge`, [`stock_npt_fault.h`](../firmware/stock_npt_fault.h)). An owner that answers and never grants the access stops the board at the second report, or at the third when the table changed between the first entry and its report.

| Stop | The virtual processor entered on a nested entry that |
|---|---|
| `NPF NOT GRANTED REPEAT` | refused the access, although the fault had been answered |
| `NPF UNEXPLAINED REPEAT`, `NPF SPURIOUS REPEAT` | granted the access, and the processor reported it all the same (`P` = 1, `P` = 0), also after a flush |

The line before the stop is `HV:NPF:CLASS=..:GPA=..:RIP=..:INFO=..:LEAF=..:FRAME=..:FOREIGN=..:N=<reports in a row>:SEEN=<the last four>:V=<virtual processor>`. `SEEN` has four digits for each report, the latest last: what was reported (1 `P`, 2 write, 4 guest page table, 8 fetch), the entry the guest ran on, the entry when the board looked (0 absent, 1 read only, 3 writable, 5 executable, 7 both, 8 unusable, `F` not known), and the answer (0 stop, 1 first report, 2 again, 3 again after a lost right). `93319330` is a fetch from a writable page, answered once and not granted.

A debug image prints `HV:NPT:AGAIN:GPA=..:RIP=..:N=..:SEEN=..:V=..` for repeats that were answered and `HV:NPT:AGAIN:EXEC:P=..` where a board with one virtual processor prints `HV:REPEXE`, sixteen of the two together in a boot, and at the end `:REFAULTS=<n>` in each `HV:SMP:RUN` line: how often in a row, at most, one fault of that virtual processor came again after a lost right. A board with one virtual processor keeps its rule, one resume and then the stop, and its lines.

On a board with several virtual processors every image, release included, prints `HV:NPT:LOOP:P=<page>:H=..:RIP=..:CUR=..:NEW=..:TI=..:PDE=..:LW=<page last made writable>:V=<virtual processor>` when one of them has come back to one page to execute it 1000 times, with no other page made executable for it in between. The fields are those of `HV:REPEXE`: `H` is the owner that answered (1 PEI image, 2 loaded image, 3 any other page), and `CUR`, `NEW`, `TI` and `PDE` are of the last answer of owner 3. The line comes at most once for each virtual processor in a run. It is not a stop and no result tool takes it for one: the run goes on.

It shows a loop that the rule above does not see, because that compares a fault with the one before it only. One instruction that lies across a page boundary in a loaded image and writes the page it runs into loses execute to its write and write to its fetch, for ever; `LW` is then the same page as `P`. Two virtual processors of which one writes such a page and the other executes it get there legally, so the line is a reason to look and not a failure by itself.

Who can get there follows from the owners in [`stock_dxe_admit.h`](../firmware/stock_dxe_admit.h). Apart from the admissions of the PEI phase, of which a boot has fewer than twenty, a page loses execute again in two ways only: code at CPL 0 with `RIP` below 2 GiB writes a page of a loaded image, or such an image executes a page of its own that is not executable yet, which gives its whole 2 MiB block the rights of the images again. That is the firmware and the boot loader, and for them the source does not exclude the line. An operating system's kernel at high addresses and all code at CPL 3 do neither, also in memory an image used before: their first write leaves the page writable and executable, and it does not come back. A guest whose memory holds no PE image, such as the multiprocessor fixture, cannot get there at all.

A device access has a second case. The board walks the guest's page tables itself, after the processor did, and another virtual processor can change them in between. When they no longer lead to the reported address, nothing has reached the device yet: the access is resumed once, with a flush, so that the processor walks them again, and a debug image prints `HV:NPT:AGAIN:WALK:GPA=..:RIP=..:VA=..:WGPA=<where the tables lead now, 0: nowhere>:V=..` within the same sixteen lines. The same access with the same result at the next exit is the `NESTED PAGE FAULT` stop with `MST` 4 or 5. The `HV:MW:LV` lines of a walk that led nowhere are printed for the first four such walks of a boot on a board with several virtual processors.

`lab/tests/stock_npf_repeat_test.c` checks the rule and its bound without a board; `stock_run_smp_test.c` and `stock_run_interleave_test.c` run it in the run loop, the second in seeded orders of two to four virtual processors, also where the first one starts the others as the pinned firmware and Windows do. None of them has a TLB.

`smp-fixture-absent` builds the same guest with `SMP_FIXTURE_ABSENT`: vCPU 0 sends INIT and STARTUP to the APIC ID that does not exist and halts. It prints `SMP:FIXTURE:ABSENT:SENT:ID=<n>`, never a `PASS` line, and must end in `GUEST HLT`.

`nokick`, `editlive` and `noflush` break one step of the board's nested-table protocol in the `smp-fixture` image. Part 8 of the guest, where vCPU 1 runs a loop that only the board's kick can end and vCPU 0 makes the first fetch from a page, then reaches the stop at the latest: `PROCESSOR NO ANSWER`, `NPT EDIT WITH PROCESSOR IN GUEST` or `ENTRY WITH STALE EPOCH`.

`wrongfault` gives the `#GP` of `REALGP` an error code. The run prints `IDENTITY` and `START` and must end with `SMP:FIXTURE:REALGP:FAIL:CASE=FRAME-6-BYTES:GOT=00000000000007F8:WANT=00000000000007FA:AP=..`. The manual lets `VMRUN` refuse an event that is impossible in the guest's mode (Vol. 2 §15.20, physical p. 1016): the board's stop `INVALID VMCB` after `START` shows the fault as well. `EFER-KEPT` in its place means that the platform ignored the error code. Observed on VMware nested SVM (trial 331): `CASE=EFER-KEPT:GOT=0000000000000001`, so VMware pushes no error code in real mode although `EVENTINJ` asks for one, and this image shows itself there by the kept `EFER` bit only.

`apstart-high`, `apstart-pages`, `apstart-io` and `apstart-real` are the negative images of `APSTART`. The board and the guest's code are those of `smp-fixture`; only the pages differ on which the last part starts vCPU 1. Each prints every verdict line up to `SPIN` and then has to stop, without `SMP:FIXTURE:APSTART:PASS`:

| Image | What vCPU 1 does | Line and stop |
|---|---|---|
| `apstart-high` | jumps in protected mode to `900100h`, ordinary DRAM behind the PEI volume, in the 2 MiB block a started processor gets no page of | `HV:NPF:GPA=` in page `900000h` with `:RIP=0000000000900100`, `NESTED PAGE FAULT` |
| `apstart-real` | jumps in real mode to `FFFF:0010h`, which is `100000h`; a page from 1 MiB up is served in protected mode only | `HV:NPF:GPA=` in page `100000h` with `:RIP=0000000000000010`, `NESTED PAGE FAULT` |
| `apstart-pages` | runs through 8 pages with one far jump each, as many as one vCPU may be granted; its start page would be the 9th | `HV:SMP:STOP:AP START:VCPU=0000000000000001:GPA=0000000000028000:PAGES=0000000000000008`, `AP START PAGE LIMIT` |
| `apstart-io` | writes a byte to COM1 in real mode, a port the board serves in 64-bit mode | `HV:IOFAIL=` with `:WHY=IOIO PRECONDITION`, `IOIO REFUSED` |

A starting processor has two more limits, which no image reaches: a fifth page from 1 MiB up ends the run with `AP START HIGH PAGE LIMIT`, a ninth write of one start to a start page with `AP START FLIP LIMIT`. The `HV:SMP:STOP:AP START` line before the stop gives the counts.

Host control, from a `vcvars64` prompt: `python -B lab\tests\smp_fixture_replay.py` runs the assembled guest under Unicorn 2.1.4 as two processors over one memory against a model of the board, on several fixed schedules, and checks that a defect of the model ends in the guest line that names it. It also checks that the four negative `apstart-` images stop in the model, and that each prints `PASS` when the model lacks the rule it tests. It runs no hypervisor code and no SVM; its file comment lists what it cannot show.

### Stock board: multiprocessor stress guest (opt-in build)

`firmware\build.cmd l1-stock-uefi release smp-stress` builds `build\hv-l1-stock-uefi-release-smp-stress-smp2.iso`, the same board with vCPU 0 in [`smp_stress_guest.asm`](../firmware/smp_stress_guest.asm). It starts and uses every vCPU, two to eight of them, and repeats a few operations often and on all of them at once. It needs no disk.

It prints one verdict line for each of its six parts: `START`, `MESSAGES` (each vCPU sends fixed interrupts to each other one, running and halted, and no two of these are ever outstanding with one vector, so that every loss shows; then each vCPU gets a vector again while the first one is in service, which has to arrive once more behind the EOI), `TOUCH` (a page's rights change while the other vCPUs run without an exit, and no vCPU may go on with the old ones; every pair of a changing and a storing vCPU has its turn, and each vCPU once sleeps in HLT across the change), `RACE` (all vCPUs make the first fetch and the first store in fresh pages at the same moment), `EVENTS` (single-step traps and NMIs that the board injects into one vCPU while the others make it leave the guest; none may be lost or come twice) and `INIT` (vCPU 0 resets each other vCPU while it runs and while it is halted, and starts it again; its general registers, `CR2` and `DR6` must be reset, a vector requested before the INIT must be gone, and no other vCPU may be reset). `INIT` does not look at `DR0` to `DR3`, `DR7`, `RDX` or a vector in service, nor at what an INIT leaves alone (SSE state and most MSRs), nor at an NMI that arrives between the INIT and the STARTUP. The lines carry the numbers of messages, halts, checks and rounds that really happened. A passing run ends with `SMP:STRESS:PASS` and the board's `GUEST HLT` stop. A failure is `SMP:STRESS:<part>:FAIL:CASE=<case>:VCPU=..:AT=..:GOT=..:WANT=..:ROUND=..:BY=..` and ends the run. The head of `smp_stress_guest.asm` describes the lines, the cases and what a pass cannot show.

`EVENTS` passes only if a kick really ended entries that carried an event, of both kinds. The board counts them in images with the `boot` component. With a count of 0 the part prints `SMP:STRESS:EVENTS:SHOWS-NOTHING`, without the counter `SMP:STRESS:EVENTS:NOT-COUNTED`, and the run then ends with `SMP:STRESS:NO-VERDICT` instead of `SMP:STRESS:PASS`. A plain `release` image therefore never prints `PASS`: use `debug` or `release +boot` for this part.

With `nokick`, `editlive` or `noflush` the run passes `START` and `MESSAGES` and must take the named stop at the first change of the table in `TOUCH`. With `dropevent` it passes the first four parts and must end in `SMP:STRESS:EVENTS:FAIL:CASE=STEP-LOST`. With `keepvector` it passes the first five and must end in `SMP:STRESS:INIT:FAIL:CASE=OLD-VECTOR`. With `nearflush` and three or more vCPUs the replay passes `START` and `MESSAGES` and ends in `SMP:STRESS:TOUCH:FAIL:CASE=OLD-TRANSLATION`; with two vCPUs that board has no defect.

In trial 310 `nearflush` passed in both boots, although that board, with four vCPUs, leaves out the flush for 8 of the 12 pairs and for every sleeper: the old translation can be gone for another reason, for example because the processor replaced it. So on VMware nested SVM a pass of `TOUCH`, pairs and sleepers, does not show that a processor was flushed. That rests on the host tests and the replay. With two vCPUs a pass of the pairs shows less still, because each change then has only one other vCPU to reach. A sleeper gets 2 ms to reach its HLT, and nothing proves that it did.

Host control, from a `vcvars64` prompt: `python -B lab\tests\smp_stress_replay.py`, with the same limits as the replay of the fixture.

### Windows program that uses the debug facilities (`userprobe.exe`)

`lab\guest\build_userprobe.cmd` builds `build\userprobe.exe`, a console program without a driver and without administrator rights. `userprobe.exe [--log PATH] [--tag NAME] [--seconds N] all | <case>...` does what a normal program can do that has stopped the board or shows it. It writes `USERPROBE:<case>:BEGIN` to the disk before each case and `:OK:` or `:WRONG:` with values behind it, then `USERPROBE:END:ok=..:wrong=..`. Without an `END` line the last line names the case that was running when the machine ended, which need not be the cause: a stop between the end of a case and its `OK` line is charged to it too. On a machine without any hypervisor every case must be `OK` (exit code 0).

An `OK` says that the guest survived the case and that the program saw what the table names. It never says that the board cannot be seen.

| Case | `OK` proves | It does not prove |
|---|---|---|
| `step-new-page`, `step-write-code` | single steps into pages never executed, and over a store to a page that was executed, trap at the right addresses | that `DR6` is right: Windows shows a program 0 for a plain step |
| `ticks` | computing threads take turns on each processor, interrupts were counted there, and Windows' clock neither stood nor jumped by more than 1 s | that it was that processor's own timer, or that the clock is right. `LONGEST_GAP_US` is a step of the one clock that all processors share |
| `spin-sleep` | a sleep of 1 ms ends within 1 s while another thread of the same processor spins | on several processors, that the timer of the spinning one works: another processor may bring the clock interrupt |
| `dr7-100`, `dr7-200`, `dr7-300` | `DR7` bits 8 and 9 survive system calls and waits | that Windows wrote `DebugCtl`, or that the write had an effect. Only a board that refuses MSR 1D9h and logs it shows the first |
| `dr7-300-step` | all five steps (`N=5`), or only the two at branches (`N=2`) | that the board filters by branches: `N` tells |
| `cpuid-4g`, `rdtsc-4g` | the instruction in the last bytes below 4 GiB completes and the fetch behind it faults | which address is right for that fault, 0 or 1_0000_0000h: `RIP` is reported |
| `ss-ud2` | 256 times `UD2` behind `MOV SS`, 256 exceptions, the last one `#UD` | that the stop is gone: it also needs a page fault of the board during the delivery, which a program cannot arrange |
| `privileged` | each of 11 instructions raised an exception | that it was the right one: `KINDS` tells (`U` for `#UD`, `G` for `#GP`) |
| `vmmcall`, `cpuid-hv` | nothing, they are always `OK` and only report | |
| `svm-cpl3` | the seven SVM instructions raise what a processor with SVM off raises | anything about `VMMCALL`, which has its own case |
| `bp-exec`, `bp-write`, `bp-rw`, `bp-syscall` | hardware breakpoints of a program hit at the right place, the right number of times, with the right bit of `DR6` | breakpoints on ports, or those that the kernel sets for itself |

`spin-sleep` is the shortest proof of what the forced exit is for. The spinning thread leaves the guest by nothing, so on one processor a board without the forced exit raises no timer and the sleep does not end. A count of rounds (`OF=`, about 5 s and at least 20 million) ends the loop, and the case says `WRONG` with `ROUNDS` equal to `OF`. In no other case does a thread spin while another one sleeps.

`svm-cpl3`: with `EFER.SVME` = 0 the instructions `VMRUN`, `VMLOAD`, `VMSAVE`, `CLGI` and `INVLPGA` are `#UD` (AMD APM vol. 3, 24594 Rev. 3.39, physical pages 1836, 1830, 1838, 1708, 1722). `STGI` and `SKINIT` are `#UD` only if `CPUID` shows neither SKINIT nor SVM-Lock, else `#GP` (pages 1809, 1802). A guest runs with `EFER.SVME` = 1 in the processor, and the `#GP` for the privilege level comes before the intercept (vol. 2, 24593 Rev. 3.46, pages 989, 999), so a hypervisor that uses SVM can show itself here. The board tells the guest that there is no SVM, so there all seven have to be `#UD`. A machine without a hypervisor that offers SVM gives five `#UD` and two `#GP`. A virtual machine without the board may say `WRONG` for the hypervisor below it; so this case is reported in both arms and judged by nobody.

`vmmcall` reports whether `VMMCALL` faulted (`CAUGHT=`), with which exception (`EXC=`) and which general registers it changed (`CHANGED=`). A VMware VM without the board ran it without a fault, while the board raises `#UD`, as a processor without a hypervisor does. `cpuid-hv` reports `CPUID` 1 `ECX`[31], 4000_0000h to 4000_0005h, 8000_0001h `ECX`[2] and [12], and 8000_000Ah. Where a board and its control differ, that is a finding and no error of the test, because a program can compare too.

The cases are described in [`userprobe.c`](guest/userprobe.c); `lab/tests/userprobe_log_test.py` holds the parser of the log.

### W01: pinned guest firmware reset to SEC (bench A)

`l1-w01` is an opt-in standalone AMD SVM/NPT profile, not a Windows installer. Build the split OVMF image with `bash lab/w01/build.sh` in the pinned CI container, or download `w01-split-flash` from the corresponding successful project workflow into `build/w01`. Use the CODE and VARS SHA-256 values **from that build’s log**, not values first calculated from the download.

1. Run `python firmware/w01_media.py prepare --inputs build/w01 --code-sha256 CODE_DIGEST --vars-sha256 VARS_DIGEST`. Compare the reported SEC GPA to `SecMain`’s `EntryPoint` in the same build’s `SECFV.Fv.map`.
2. Run `firmware\build.cmd l1-w01`. Before moving A, verify the EFI boot catalog selects the ESP containing the built `EFI/BOOT/BOOTX64.EFI` and the two exact flash files. Record the source revision, complete ISO hash, both guest flash hashes, and the independently derived SEC entry in the reservation.
3. A valid observation must join the reset instruction fetch at `0xfffffff0` to a fetch at that SEC entry **in the same cold L2 run**. On a stop, record the first missing transition and the raw exit fields. Neither a host parser result nor the firmware address printed as an expected value is execution evidence. The profile has no automatic PASS screen; inspect the retained console. No Windows, storage or PEI/DXE claim follows from W01 alone.

### Re-read a task board after every result

From the supervisor checkout, run `python lab/hv_plan.py status "board.md"`, then `python lab/hv_plan.py run "board.md" --max-cards 2 --minutes 15`. The two sibling runner sessions above must already be open. The supervisor has no build, elevation or deployment step. Each completed worker triggers a fresh read; independent A/B cards may overlap, but never two on the same lane. The count and time limit apply to **admissions**; previously admitted finite batches may finish. A new or edited binding needs a new invocation. It exits when nothing eligible remains.

Use top-level Markdown checkboxes (`- [ ] R01 My frozen regression`). In one `<!-- hv-plan` comment, put a JSON object on the following lines and close with `-->` on a separate line. Keys are board IDs; every automatic `Rnn` card needs `lane` (`a` or `b`), `profile`, lowercase SHA-256 `iso` (frozen media), and `screen` (reviewed RGB565 framebuffer). Optional `after` lists prerequisite IDs; `note` states a manual blocker. Omit all four pins for a manual task. Board order breaks ties. A checked manual prerequisite or matching `COMPLETE` receipt can release a dependent; a checked regression without a receipt cannot. The supervisor never edits checkboxes or runs instructions from Markdown.

To fence a lane **without a board run ID**, use `python lab/hv_plan.py hold "board.md" --lane a --reason "Untracked session; owner has not confirmed shutdown"`. The supervisor will neither reserve nor submit work on A; independent work on B can still finish. `status` and the final `run` report list lane holds and their reasons even if there is no card on that lane. Removing a card, restarting the supervisor, or clearing a global stop does not remove a lane hold.

Only after independently verifying the lane is clear, use `python lab/hv_plan.py unhold "board.md" --lane a --reason "Operator verified VM off and external session closed"`. Both `hold` and `unhold` need the same exclusive board lock as `run`: if the supervisor owns it, request `stop` and wait for the supervisor to exit first. These commands affect admissions from this board only; they do not stop an external session, clear a run receipt, or grant a PASS.

`stop "board.md"` or Ctrl+C fences the whole board and forwards STOP to its active batches. An unexplained exit, `ATTENTION`, or uncertain `ACTIVE` reservation holds the recorded lane across restarts. Inspect the retained run ID, console and real session before recovery. After the worker is known stopped and the lane independently cleared, `release "board.md" --run-id ID --reason "evidence and decision"` removes only that run's hold; it neither changes the verdict nor replays the ID, and does not clear an external hold. `resume "board.md"` clears only the global stop. Prefix each action with `python lab/hv_plan.py`.

State is in `.hv-plan/<board stem>/` beside the board. `external-holds.json` is a JSON array of operator decisions in order (`lane`, `action` = `hold` or `unhold`, UTC `time`, and `reason`); `receipts.json` records board attempts separately. Keep both local, on one machine; never edit, sync or delete them to clear a hold. The lock is per board: use one canonical board for the two dedicated lanes. Raw receipts do not replace reviewed journal entries.

## Offline WinPE storage-driver evidence

Use a fresh private extraction, not the host Windows directory, a mounted image or a merged pair of indexes. Record the `boot.wim` hash, boot/Setup index, architecture, locale, build and product type from the archive. For that **same** index extract every direct `Windows/INF/*.inf` and `Windows/System32/drivers/*.sys` with paths preserved. Independently list those two flat sets from the archive into `index-paths.txt`: UTF-8, one index-relative filename per line, e.g. `Windows/INF/mshdc.inf`. No leading slash, index prefix, header or quotes. Check the extracted bytes against archive hashes separately. A list made from the extraction itself is not evidence of completeness. An entire extracted index also works with the same independent list.

For the en-US, AMD64, `10.0.19041` WinNT (product type 1) Setup index, run:

```text
python lab/winpe_storage.py INDEX_ROOT --inventory index-paths.txt --build 19041 --product-type 1
python -m unittest lab.tests.winpe_storage_test
```

The scanner compares both name sets, then follows `[Manufacturer]` → selected AMD64 models → DDInstall → matching `.Services` → the one `AddService` with `SPSVCINST_ASSOCSERVICE` → local kernel service → `%12%\name.sys` with an AMD64 PE32+ header. `id_field=1` is the model's first ID; `2` onward are its additional compatible IDs. Check the independent `mshdc.inf` AHCI control (`PCI\CC_010601` → `storahci`), the selected section names, entry counts, `model_scope_gaps` and each candidate's `chain_gap`. `literal_mentions_not_models` is a separate file-level cross-check; an ID in prose or another vendor's `DEV_1048` is not a model match.

`excluded_ids` preserves DDInstall exclusions that may disqualify a particular controller even when the class has a local service/binary chain. An explicitly excluded model ID never counts as a positive. A class-level result without the actual controller's complete IDs is not a binding decision.

For [modern virtio-SCSI](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html), device type 8 plus `0x1040` gives `PCI\VEN_1AF4&DEV_1048`. `PCI\VEN_1AF4` is a [vendor-only compatible ID](https://learn.microsoft.com/windows-hardware/drivers/install/identifiers-for-pci-devices), not SCSI-specific. Revision, subsystem and class/configuration-specific matches require more PCI fields than this design supplies. A SCSI class model is conditional; `1AF4:1004` denotes transitional SCSI, and block/network transport IDs do not substitute. Only published INFs are binding evidence here: a staged-only `DriverStore/FileRepository` INF, `.sys` basename or wildcard is insufficient. A separate package inventory can corroborate what is staged, not what is published.

This is an offline declaration search, not SetupAPI selection. The parser targets en-US NT 10.0 AMD64; unsupported/ambiguous decorations, suite masks, string syntax, cross-INF service resolution and paths such as DriverStore DIRID 13 do not establish a chain. It does not replay DDInstall directives, authenticate packages, inspect registry activation, rank competing drivers or predict load/boot/I/O. A complete negative is only **no exact ID in the reviewed models**, not proof that no compatible driver exists. Exit `0` means the JSON report was produced (possibly inconclusive); `2` means input/authority failure, no conclusion. Keep all archive data, inventories and extractions outside Git.

## Check the optical installation payload without booting it

Run these **host-only** steps in a Python 3.10+ virtual environment. Do not mount the image. First verify the ISO size and full SHA-256 against the journal. An invented image or the right bytes in a different ISO is not the pinned installation medium.

1. `python -B lab/install_file_reference.py IMAGE --seven-zip PATH_TO_7Z` streams the outer `sources/install.esd` by name. Retain the file size, full file digest, and digest at byte 65520 for 64 bytes. This does not use the proposed sector address or unpack Windows to disk.
2. `python -m pip install --only-binary=:all: --no-deps --require-hashes -r lab/install-udf-requirements.txt` installs the optional UDF parser; use `--no-index --find-links WHEELHOUSE` with the pinned wheel offline. `python -B lab/install_udf_extent.py IMAGE` derives the file size and absolute sector containing byte 65520 from UDF metadata. Require the size to agree with step 1.
3. `python -B lab/install_content_witness.py IMAGE --media-size MEDIA_BYTES --file-size FILE_BYTES --file-offset 65520 --length 64 --first-lba ABSOLUTE_SECTOR --expected-sha256 RANGE_DIGEST` opens the raw image read-only. The expected digest must come from step 1, not from the address under test. The range uses the last 16 bytes of one 2048-byte sector and the first 48 of its successor. A matching digest establishes the expected host bytes, not a Windows guest read.

### Replay the two-sector optical command on the host

`lab/optical_media.h` routes optical commands on a host fixture, not an AHCI controller. The replay sends `28 00 00 03 c5 15 00 00 02 00` through it to the existing `READ(10)` handler, never to a device. Build `lab/tests/optical_read10_replay.c` with a C11 host compiler. For example:

```
cc -std=c11 -O2 lab/tests/optical_read10_replay.c -o optical-replay
python -B lab/replay_optical_read10.py IMAGE TRIAL_134_WITNESS_JSON ./optical-replay
```

Use the [published trial 134 receipt](https://github.com/kuro1337WStuff/hv/blob/1e12ac6ad4229c237f6252f57bd6416d9cdee50c/journal/reports/install-content-134.witness.json). The wrapper checks the ISO identity and compares the returned payload with that independent reference. Run the wrapper, not the reader executable directly: its binary stdout belongs to the wrapper, not a terminal or journal. CI uses authored bytes; it needs no installation media.

### Check optical geometry without an image

Build `lab/tests/optical_capacity_test.c` as C11. Run without arguments for the authored-medium checks. Run `optical-capacity --media-bytes 3839819776` for the size in trial 134's receipt. It takes a byte count, not a filename. The two big-endian words in the reply are **last addressable block** and **bytes per block**; the block count is one greater than the last address. Empty media are not reportable. A last address of `0xffffffff` or greater is reported as the `0xffffffff` sentinel; capacity discovery beyond it requires READ CAPACITY(16), which is not implemented.

### Discover the drive independently of its disc

Compile and run `lab/tests/optical_discovery_test.c` as C11. It uses authored memory only. A null target is absent; an attached target with zero blocks is an empty drive, so it can identify itself but cannot serve sector data. Standard INQUIRY returns up to 36 identity bytes, limited by its allocation length. A caller buffer smaller than that reply is rejected, not silently overrun. TEST UNIT READY can succeed with zero transferred bytes; check the acceptance flag separately from the byte count.

This is the plain six-byte discovery profile used by the pinned firmware, not a controller or full SCSI implementation. It does not implement vital product data pages, target status or sense records, or show that a guest loaded an optical driver.
