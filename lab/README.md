# Supervised Hyper-V regression queue

For scheduling across both dedicated lanes, see [task-board dispatch, holds and recovery](#re-read-a-task-board-after-every-result).

From the project root on the Windows lab host (Python 3.11+, PowerShell 5.1, Hyper-V), run:

```powershell
python lab/hv_queue.py run
```

The default order is `l2`, `cpuid`, `npt-write`, `npt-remap`, `npt-cross`. To rebuild and run just two profiles: `python lab/hv_queue.py run --rebuild npt-write npt-remap`. Without `--rebuild`, the runner uses the already-built ISOs in `build/`. It freezes the ordered profiles and SHA-256 digests for this batch before asking Windows to launch the visible Hyper-V worker. Building and staging use the caller's existing privileges. No change to UAC, no service and no per-test approval. An operator must still authorize elevation when Windows requires it.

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

### W01: pinned guest firmware reset to SEC (bench A)

`l1-w01` is an opt-in standalone AMD SVM/NPT profile, not a Windows installer. Build the split OVMF image with `bash lab/w01/build.sh` in the pinned CI container, or download `w01-split-flash` from the corresponding successful project workflow into `build/w01`. Use the CODE and VARS SHA-256 values **from that build’s log**, not values first calculated from the download.

1. Run `python firmware/w01_media.py prepare --inputs build/w01 --code-sha256 CODE_DIGEST --vars-sha256 VARS_DIGEST`. Compare the reported SEC GPA to `SecMain`’s `EntryPoint` in the same build’s `SECFV.Fv.map`.
2. Run `firmware\build.cmd l1-w01`. Before moving A, verify the EFI boot catalog selects the ESP containing the built `EFI/BOOT/BOOTX64.EFI` and the two exact flash files. Record the source revision, complete ISO hash, both guest flash hashes, and the independently derived SEC entry in the reservation.
3. A valid observation must join the reset instruction fetch at `0xfffffff0` to a fetch at that SEC entry **in the same cold L2 run**. On a stop, record the first missing transition and the raw exit fields. Neither a host parser result nor the firmware address printed as an expected value is execution evidence. The profile has no automatic PASS screen; inspect the retained console. No Windows, storage or PEI/DXE claim follows from W01 alone.

### W02: PEI permanent memory followed by DXE (bench A)

`l1-w02` starts from cold reset, not a saved SEC register image. Its guest OVMF contains two lab-only markers. The PEI marker identifies an allocated page; the DXE marker originates inside DXE Core, not DXE IPL. Both must come from their respective pinned module sites in one attempt. The page's first and last words must match the guest's writes, and its backing must belong to that guest. A guessed port value, a previous run's screen, or the host's firmware map cannot establish W02.

Build the `w02-split-flash` artifact with `lab/w02/build.sh` in the pinned CI container. This instrumented single-BSP firmware publishes only 32–128 MiB as permanent memory and omits DXE drivers and storage. The original EDK II PEI allocator, DXE IPL loader and DXE Core are the components under test. Extract to `build/w02`; use the CODE and VARS SHA-256 values from the corresponding hosted build **log**, not just the download:

```bat
python firmware\w02_media.py prepare --inputs build\w02 --code-sha256 CODE_DIGEST --vars-sha256 VARS_DIGEST
firmware\build.cmd l1-w02
```

`build/w02-preboot-map.json` records the section digests and marker RVAs in that flash image. From an x64 MSVC developer prompt, run the host control against those same bytes:

```bat
cl /nologo /TC /std:c11 /O1 /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\tools\edk2\MdePkg\Include /Fobuild\w02_evidence_test.obj /Febuild\w02_evidence_test.exe lab\tests\w02_evidence_test.c
build\w02_evidence_test.exe build\w02\W02CODE.FD
```

Keep W01 and W02 flash and generated pins in their separate build directories. Build with `firmware\build.cmd l1-w02` after admitting the W02 firmware artifacts. Verify the boot-selected ESP, EFI, CODE and VARS hashes before staging the ISO. Use the existing bench A broker and the trial's prior-screen/checkpoint guard. There is no automatic W02 PASS screen. Retain the actual console even on a stop; distinguish an unsupported guest exit or missing marker from a broker or media failure. Do not advance to Windows Boot Manager on the basis of this test.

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

## W03: guest UEFI handoff to Windows Boot Manager

The fixed single-CPU board uses guest boot services to load an original EFI application from private read-only memory. It has no storage controller or Windows installation. The check stops after the first instruction in the measured Windows entry retires; neither a successful `LoadImage` nor a denied instruction fetch can pass.

For an offline build, put the authenticated `W03CODE.FD` and `W03VARS.FD` from the [guest build](https://github.com/kuro1337WStuff/hv/actions/runs/45878506982) in `build/w03/`. Supply the [identified Windows file](https://github.com/kuro1337WStuff/hv/issues/212#issuecomment-7200811702) locally as `build/w03/WINBOOT.EFI`. `python firmware/w03_media.py prepare --code-sha256 <build-log-code-digest> --vars-sha256 <build-log-vars-digest>` generates private pins and the preboot map. `firmware\build.cmd l1-w03` recomputes the pins and packs only matching inputs. Do not publish that ISO; the public firmware build contains no Windows binaries.

For the host integrity control, use `pefile`'s `get_memory_mapped_image(ImageBase=0x04000000)` on the original file. Save the entry section's bytes `[VirtualAddress:VirtualAddress+Misc_VirtualSize]` under `build/`. Build `lab/tests/w03_rebase_test.c` with x64 MSVC (`/std:c11 /W4 /WX` and the EDK II `MdePkg/Include/X64` and `MdePkg/Include` directories). Run it with the original EFI and saved section. It must accept the independently relocated text and its exact four-byte `sub rsp, 40` entry, reject every single-byte substitution at entry (including other REX prefixes), and reject a wrong load base and changed relocation. No guest code runs on the host.

## W04 diagnostic: where does Boot Manager go next?

Use the W03 inputs and pin above. `firmware\build.cmd l1-w04-loader` changes only the standalone L1; it does not add a Windows volume to L2. Use a new A-only reservation and preserve the prior terminal before changing media. Never substitute the W03 ISO.

Read `ENTRY STEPS` first: `1` means the W03 entry check succeeded in this boot. `POST STEPS` counts subsequent retired instructions. Read `POST PC`, `NEXT TARGET`, the exit and the stop reason together. A nonzero `SERVICE OFF` identifies a verified EFI Boot Services table slot, not a return from that service. An unclassified transfer or unsupported instruction identifies where to investigate; neither proves a storage blocker. This profile stops without a kernel verdict. W04 requires the Windows loader followed by a build-identified event from the L2 kernel in one boot.

### W04: did the observed HandleProtocol call return?

Build `firmware\build.cmd l1-w04-return` with the same pinned W03 guest inputs. This is a separate L1 image, not a replay of [trial 146](https://github.com/kuro1337WStuff/hv/blob/6368927a80d042cf7f6d4e7f9a8fd056b825ced2/journal/trials/146.md). It tests one BSP and one call in that exact Windows/DXE pair. A matching return address alone is not sufficient. `RETURNED=1` requires the guest return instruction to pop the original frame and restore the caller's stack; `EFI STATUS` is the full-width value before Windows executes its next instruction. When the edge was not observed the status is omitted, not reported as zero. An EFI error still witnesses a return; neither a return nor an unsupported stop proves a kernel start or measures latency.

`BOOT SVCS` identifies the table checked against its ready-time digest. Once the call frame is verified, `CALL TARGET`, `PRECALL RSP` and `PUSHED PC` are retained even if DXE stops before the return. Compare `PUSHED PC` with `IMAGE BASE + 0x31245`, and, on a witnessed return, `RSP` with `PRECALL RSP`.

Host control, from an x64 MSVC Developer Command Prompt:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_handle_return_test.c /Fobuild\w04_handle_return_test.obj /Febuild\w04_handle_return_test.exe && build\w04_handle_return_test.exe
```

The control checks the return decision, including an unrelated transfer with the same final register values. It does not run firmware. Before booting, [#224](https://github.com/kuro1337WStuff/hv/issues/224) requires pinned source and media, preservation of the live 146 terminal and its checkpoint lineage, and a fresh bench A reservation. No automatic PASS or retry.

### W04: which path did Windows take after the service returned?

`firmware\build.cmd l1-w04-caller` builds a separate, single-vCPU candidate for [#284](https://github.com/kuro1337WStuff/hv/issues/284). It does not replace the return-only image reserved for trial 151. Only after the same verified `RET` and restored stack does it let the guest execute the caller’s `NOP`, `TEST RAX,RAX` and `JNZ`. `CALLER STEPS` counts accepted post-return retirements, not all VM entries. Read the branch RVA as an outcome only with three accepted steps. Zero status must fall through to `0x31251`; **any nonzero 64-bit status**, including a warning, must branch to `0x3144c`. The target instruction itself has not executed. A first stop, even after a witnessed return, is not a branch result or a Windows kernel start.

The relevant architecture contracts are AMD64 APM Vol. 2 (24593), §15.12.2, “#DB (Debug)” (trap versus fault RIP and saved DR6), and Vol. 3 (24594), “TEST”, “Jcc” and “rFLAGS Condition Codes for CMOVcc, Jcc, and SETcc Instructions”. The AMD manual defines the flag and exit semantics; the RVAs are properties of the [specific measured Windows image](https://github.com/kuro1337WStuff/hv/issues/224#issuecomment-7353588975), not CPU specifications. The host control exercises the edge checks, not the silicon:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_caller_edge_test.c /Fobuild\w04_caller_edge_test.obj /Febuild\w04_caller_edge_test.exe && build\w04_caller_edge_test.exe
```

### W04: did Windows ask its source device for a device path?

`firmware\build.cmd l1-w04-source-device` builds the separate host candidate for [#305](https://github.com/kuro1337WStuff/hv/issues/305). It does not modify the frozen caller image. [Trial 154](https://github.com/kuro1337WStuff/hv/issues/305) reached the zero-status fallthrough, **not** the second call. The [offline caller analysis](https://github.com/kuro1337WStuff/hv/blob/b9c8b8c9f6d493a39515b835754e2d4facf88772/journal/trials/146.md#2026-12-03-follow-up--image-handle-first-source-device-handle-second) and [pinned UEFI interface](https://github.com/tianocore/edk2/blob/556dcfb466e9f05affeaff881d738807f8156d3c/MdePkg/Include/Protocol/LoadedImage.h) give these expectations for a **new** trace:

| Boundary | Required evidence |
| --- | --- |
| First `HandleProtocol`, RVA `0x31243` | `RCX` is the incoming image handle, `RDX` names the Loaded Image GUID at image RVA `0xac80`, and `R8` points to `pre-call RSP + 0x98`. Require the service's output in that slot, its frame-consuming return with zero status, and all three caller retirements to `0x31251` before following the interface pointer. |
| Second call setup | Ten retired instructions, starting at `0x31251`, lead to `CALL RAX` at `0x31288`. The caller reloads the first output pointer and reads the x64 Loaded Image `DeviceHandle` at `+0x18`, **not** `ParentHandle` at `+0x08` or `FilePath` at `+0x20`. Second `RCX` must equal that field, even when both are zero. `RDX` points to image RVA `0xac60` and its 16 bytes must identify Device Path `09576e91-6d3f-11d2-8e39-00a0c969723b`, not Loaded Image Device Path. `R8` points to a different output slot, `pre-call RSP + 0x50`. Ten steps reach the call instruction; they do not witness the call or its return. |
| Second call and return | `RAX` must match the authenticated Boot Services `HandleProtocol` slot (`+0x98`) and measured DXE entry (`DXE base + 0x5822`). Match the actual second call's pushed word to `Windows base + 0x3128a` at `pre-call RSP − 8`. Only a guest `RET` consuming **that** frame and restoring that RSP supplies a second status. Check final RIP/RSP, not a prior return to `0x31245`. |

A null source handle is a measured argument, not a missing record or permission to supply a device. If the second service returns a warning or an error such as `EFI_INVALID_PARAMETER`, preserve its full 64-bit value. A first stop before the return has **no second status**; do not report zero. Even a successful lookup does not establish a file or block read, kernel start, or installed-volume process.

From the topic root in an x64 MSVC Developer Command Prompt, run the two preceding W04 controls and the new one:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_source_device_test.c /Fo"%TEMP%\w04_source_device_test.obj" /Fe"%TEMP%\w04_source_device_test.exe" && "%TEMP%\w04_source_device_test.exe"
```

The [new control](tests/w04_source_device_test.c) supplies synthetic addresses, GUIDs and statuses directly to the predicates used by L1. It distinguishes an observed null handle from a mismatched one; swaps argument slots, GUIDs, struct fields and return continuations; and tries skipped steps, a false `RET`, and high-bit substitutions. It does not execute Windows, validate guest page ownership or measure a service returning.

For independent media readback, retain `build\hv-l1-w04-source-device.iso` under a new private freeze path and record its whole-file SHA-256. Follow its **bootable, no-emulation EFI El Torito catalog entry** to the selected ESP extent. Read `/EFI/BOOT/BOOTX64.EFI` from that FAT image and compare it to this build's `build\L1W04SRC.EFI`; compare `/W03CODE.FD`, `/W03VARS.FD` and `/WINBOOT.EFI` to the authenticated prior guest digests, not to another report generated by the packer. Record all four member hashes. A loose ISO file, the prior L1 EFI, or the presence of `ESP.IMG` by name is not sufficient. No VM, mount, publication of private media, or trial-154 replay is part of host qualification.

### W04: supply the EFI source that actually contains Boot Manager

[Trial 155](https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-7417282669) reached the second `HandleProtocol` and returned `EFI_INVALID_PARAMETER`: the previous memory-buffer load supplied no device path. Build the pinned DXE recipe with `W04_BUFFER_SOURCE_PATH=1` for the repaired variant. Its only source is the existing read-only guest memory containing the original Windows image. DXE installs a hardware memory-map device path for those exact bytes before `LoadImage`; the path ends there. It advertises **no filesystem, block device or filename**. See [UEFI §9.1](https://uefi.org/specs/UEFI/2.11/09_Protocols_EFI_Loaded_Image.html) and [§10.3.2](https://uefi.org/specs/UEFI/2.11/10_Protocols_Device_Path_Protocol.html).

Use the same authenticated Windows EFI input, the repaired build's own `W03CODE.FD` and `W03VARS.FD`, then `python firmware/w03_media.py prepare --code-sha256 <code digest> --vars-sha256 <vars digest>` and `firmware\build.cmd l1-w04-buffer-source`. Preparation derives the `HandleProtocol` slot and output-store RVA from this DXE, not the old binary's offsets. The L1 variant compares the handle observed by Windows against the one DXE registered. Success requires the real second invocation to write that registered interface to the caller’s output slot, restore the original stack and return zero at `0x3128a`. A nonzero handle, a host test or even a successful protocol lookup does not establish that `winload` or the kernel ran.

`lab/tests/w04_buffer_source_test.c` runs without a guest. Compile against the x64 EDK II headers with MSVC `/std:c11 /W4 /WX`; it checks the path’s wire format and inclusive bounds and rejects a null or substituted handle/interface. Keep the trial-155 media and receipt as the measured negative baseline.

`DEVICE` is the loaded image's observed device handle; `SRC HANDLE` is the handle DXE registered. Neither establishes a second return. Building `l1-w04-buffer-source` checks its report labels against the writer's 12-byte limit, including spaces.

### W04: where does the successful source-path caller transfer next?

[Trial 157](https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-7419107720) stopped on the second native `RET` at Windows RVA `0x3128a`. It did not observe the next Windows instruction. `l1-w04-after-source` is a separate L1 profile: keep the repaired DXE and original Windows input unchanged. It arms only after the same zero status, restored stack and verified output of the registered path. A warning, error or missing interface still stops at the original boundary.

Static inspection of the pinned `WINBOOT.EFI` (`d99ca68b…aa6f88ef`) identifies ten instructions from `0x3128a` up to, **not including**, `CALL RAX` at `0x312bd`. None overlaps a text relocation. The caller tests the returned status; its zero arm loads the real system table's Boot Services pointer, writes `0x102000` to a qword at `pre-call RSP + 0xa8`, loads table slot `+0x28` and prepares arguments `(AllocateAddress, EfiLoaderData, 1, &qword)`. The qword is on the original private stack page, below the Windows entry return word; it is not the previous `HandleProtocol` output at `+0x50`. `0x102000` is a **requested** physical address, not a pointer L1 follows or a page it maps. In this repaired `W03CODE.FD` the DXE table template has a DIR64 at RVA `0x17a28` naming code RVA `0x8130`. These are input properties, not guest observations.

On a fresh boot, `AFTER STEPS` counts only accepted post-second-return retirements. Read `POST PC`, `RIP`, `NEXT TARGET`, `RSP`, the exit and the stop reason on a divergence. Through step 10, RSP must remain `SECOND RSP`; `PAGE WORD` and `PAGE COUNT` show sampled R9 and R8 after setup, and `PAGE INPUT` shows the qword read after the guest's store. Zero accepted steps retain the previous argument/GUID rows. **Only** `W04 ALLOCATE PAGES CALL` with 11 accepted steps means the call retired, its destination matched both the authenticated slot and sealed DXE entry, RSP became `SECOND RSP − 8`, and `PAGE PUSH` matched `IMAGE BASE + 0x312bf`. At that boundary `SERVICE OFF` changes from `0x98` to `0x28`; `CALL TARGET` and `SECOND ENTRY` still describe the earlier two calls. The allocator's first instruction has **not** executed. There is no allocation, third status, loader or kernel verdict.

From the topic root in an x64 MSVC Developer Command Prompt, with the trial-157 guest inputs in `build\w03\{W03CODE.FD,W03VARS.FD,WINBOOT.EFI}`:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_after_source_test.c /Fo"%TEMP%\w04_after_source_test.obj" /Fe"%TEMP%\w04_after_source_test.exe" && "%TEMP%\w04_after_source_test.exe"
python -B firmware\w03_media.py prepare --code-sha256 c03c5325d66feb6fa5e8eac759128dcd4682b391be8f5ed0c46e7ccd6a7b421c --vars-sha256 5d2ac383371b408398accee7ec27c8c09ea5b74a0de0ceea6513388b15be5d1e
firmware\build.cmd l1-w04-after-source
```

Use the independent boot-catalog/ESP readback above, comparing the selected `BOOTX64.EFI` to `build\L1W04AFT.EFI` and the three guest files to the trial-157 pins. Output: `build\hv-l1-w04-after-source.iso`. Neither the host predicate test nor a packed candidate is evidence that the guest made a call.

### W04: did the guest allocator return to Windows?

[Trial 158](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7419326513) witnessed the Windows `CALL` to the repaired DXE `AllocatePages`, not a result. `l1-w04-allocate-return` changes L1 only. Arm it exclusively on that same authenticated slot `+0x28`, argument tuple, native call, private frame and pushed Windows RVA `0x312bf`. Do not regenerate or alter the guest. The previous `l1-w04-after-source` profile still stops at the call.

The new profile follows real scalar instructions and nested calls/returns anywhere inside the already sealed DXE text, not a predicted allocation path. The only non-scalar forms admitted are the two bounded `REP MOVS` sites of the repaired DXE descriptor-copy helper. Both complete ranges must fit the 64-byte budget and be identity-mapped permanent private NX RAM, outside the Windows image and stack. L1 does not implement a copy service. The CPU executes the original instructions under TF, with all existing intercepts and no NPT changes. The 4,096-step pre-call budget is unchanged; after arming there are at most 16,384 more accepted steps (including repeat iterations and caller continuation), still subject to the original whole-boot time and entry/operation ceilings. No result, guest instruction pointer, stack word or requested physical page is filled in by L1.

Interpret the compact post-call screen in order:

* `PAGE PUSH` is the full return PC pushed by Windows. `PAGE WORD` is the address of its stack qword, not the page it requested. `PAGE STORED=1` requires a native write at repaired DXE RVA `0x297c` through that exact pointer and matching readback. `STORED WORD` can equal `PAGE INPUT`: the request uses `AllocateAddress`.
* Only `PAGE RETURN=1` establishes a plain native `RET` to `PAGE PUSH`, from its original slot, with the pre-call RSP, preserved integer ABI registers and direction flag restored. Read the full `PAGE STATUS`, `RETURN RSP` and `RETURN WORD` together. On error (bit 63 set), the output word is sampled, **not** evidence of an allocation. On non-error the profile also requires the witnessed write and matching requested address before resuming Windows. `W04 ALLOC OUTPUT MISMATCH` separates a real return from an unacceptable output.
* Static inspection shows Windows does **not** branch on `EFI_STATUS` here. It overwrites RAX, initializes image-local fields, then compares RDX and RCX at RVA `0x3132a`. The profile accepts only straight-line native successors to the immediately following unsigned `JB` at `0x3132d`. The terminal `W04 ALLOC CALLER TAKEN` / `FALLTHROUGH` requires `CMP RDX`, `CMP RCX`, carry and actual target to agree (`0x3144c` / `0x31333` relative to `IMAGE BASE`). Neither successor is executed.
* On an earlier stop use the reason, `ALLOC STEPS`, `POST PC`, `RIP`, `NEXT TARGET`, `RSP`, `EXIT`, `INFO1`, `INFO2` and `DR6`. Subtract `DXE BASE` or `IMAGE BASE` to locate the first rejected site. `DATA EA`, when present, is the last checked explicit scalar guest address at `POST PC`, never an address L1 maps on a fault. A rejected instruction has not necessarily retired; a previous #DB is not proof it did. A missing store/return is not an EFI error, and no result here is kernel or filesystem evidence.

Host qualification from the topic root in an x64 MSVC Developer Command Prompt, with the frozen trial-158 inputs and `build\w03_pin.h` already present:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_allocate_return_test.c /Fo"%TEMP%\w04_allocate_return_test.obj" /Fe"%TEMP%\w04_allocate_return_test.exe" && "%TEMP%\w04_allocate_return_test.exe"
firmware\build.cmd l1-w04-allocate-return
```

The host controls exercise return/stack substitution, an unchanged output without a store, error semantics, repeat lengths/direction/progress, and both carry/branch outcomes; they do not execute firmware. Before a bench run, follow the boot catalog to the selected ESP in `build\hv-l1-w04-allocate-return.iso`. Compare `/EFI/BOOT/BOOTX64.EFI` to `build\L1W04ALR.EFI` and independently verify `W03CODE.FD`, `W03VARS.FD`, `WINBOOT.EFI` against the trial-158 inputs (`c03c5325…6a7b421c`, `5d2ac383…8b15be5d1e`, `d99ca68b…aa6f88ef`, respectively). This is candidate qualification only.

### W04: what does Windows do with the source after `EFI_NOT_FOUND`?

[Trial 159](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7419590955) observed the allocator return `EFI_NOT_FOUND`, with no output store, the original `0x102000` input, restored RSP, and the subsequent unsigned branch falling through to RVA `0x31333`. That instruction had **not** run. `l1-w04-post-allocate` resumes only from that same freshly witnessed outcome. It does not grant, map, follow or use the failed allocation address.

The original Windows code next calls `EfiInitpCreateApplicationEntry` at `0x313b0`. Its inputs are the guest EFI system table, a bounded buffer in Windows' own image, the registered source device path and `LoadedImage.FilePath`. These last two pointers mean different things. The source registered by repaired DXE describes the actual immutable Windows buffer with a UEFI `MemMap` node followed by `EndEntire`. It supplies no filesystem or filename. Static inspection of Windows identifies separate device-option and filename-option conversions. Only runtime observations establish which calls, reads, results or return actually happen.

After the measured branch, L1 follows native scalar paths and loops in the sealed Windows text, tracking up to eight nested direct `CALL` frames on the original private stack page. A return must consume the original full-width stacked PC and restore its RSP. Unknown instructions, indirect transfers, low or unowned operands, a changed frame, VM faults or exceeded budgets stop execution. No new page permission, timer, device, guest service or exception handler is installed. The allocator's 16,384-step post-call allowance and whole-boot limits are shared, not renewed.

Two converters use legacy `XORPS XMM0,XMM0` followed by `MOVUPS [R8],XMM0` to initialize an option. Only these exact forms at the reviewed sites can enter the [XMM0 switch](../firmware/w04_xmm0.asm). It saves L1's XMM0 on the host stack, banks the guest lane separately and restores L1's lane before C resumes, including on VMEXIT for a fault. A store requires the real zero producer, the matching conversion call frame, and all 16 bytes in its verified guest-private NX image output. No other SIMD register, vector memory load, arithmetic, MXCSR access or host address is admitted. Guest CR0 and CR4 are never changed to make SSE work.

Read the new screen by stage:

* `PAGE STATUS`, `PAGE STORED` and `RETURN WORD` retain the allocator outcome. `APP STEPS` counts subsequent retirements; `SERVICE OFF=0x28` still names **the previous** EFI call. `DEV OPTION` / `FILE OPTION` are proposed output addresses, not success markers.
* `NODE READS` bit 0 means Windows' native `MOV CL,[RCX]` read type 1 through the actual registered device path; bit 1 means it read `0x7f` through the actual loaded-image file path. `FILE HEADER=0x0004ff7f` identifies an `EndEntire` node with no filename. A missing field was not sampled; an observed null pointer is printed as zero.
* `DEV STATUS` and `FILE STATUS` are the low 32-bit Windows converter results sampled after their respective native returns, **not** EFI statuses. For a valid memory option `SOURCE BASE` is the private input-buffer GPA and `END - START` is the inclusive range difference, not a page count. `EMPTY PATH=1` additionally requires the returned file option to contain the empty flag, expected length and a UTF-16 terminator.
* `W04 APP RETURN EMPTY PATH` requires that evidence and the application-entry builder's native return to `IMAGE BASE + 0x313b5` with its original stack restored. `W04 APP RETURNED` alone makes no claim about an empty path. Neither executes that next caller instruction, opens a file, or proves that the loader needs a filesystem at this point. On divergence retain the terminal reason, `CALL DEPTH`, `POST PC`, `RIP`, `RSP`, `EXIT`, `INFO1/2`, `DR6`, and `DATA EA` when present; `W04 PATH VECTOR UD/NM` additionally prints the unmodified guest controls.

With the same frozen three guest files, `build\w03_pin.h` and `build\w03-preboot-map.json` as trial 159, run from the worktree root in an x64 MSVC Developer Command Prompt:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_post_allocate_test.c /Fo"%TEMP%\w04_post_allocate_test.obj" /Fe"%TEMP%\w04_post_allocate_test.exe" && "%TEMP%\w04_post_allocate_test.exe"
firmware\build.cmd l1-w04-post-allocate
```

The host controls cover the arming tuple, frame substitution, range overflow, wrong node/option data, foreign XMM registers, vector-load substitution and truncated instructions. They are not a guest run. For readback follow the EFI boot catalog in `build\hv-l1-w04-post-allocate.iso`; compare the selected ESP's `BOOTX64.EFI` with `build\L1W04APP.EFI` and all three guest members with the trial-159 pins. Leave the previous candidate and its receipt intact.

### W04: does the EFI entry stub hand a valid parameter block to Boot Manager?

[Trial 160](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7419913072) reached the native return to Windows RVA `0x313b5` with both path-conversion statuses zero, both node reads, and an empty filename. It did **not** execute `0x313b5`. The separate `l1-w04-app-handoff` profile requires those same observations in the current boot. It also witnesses the enclosing `EfiEntry` call at `0x1fbd4` on the way in; it does not infer an outer return from a plausible word found on the stack.

Windows next copies the device descriptor, builds the x64 firmware context and may return a `BOOT APP` block from `EfiInitCreateInputParametersEx`. The candidate checks the block's bounded subobjects, the copied descriptor, the original EFI handle/system table and the packed guest architecture context before accepting a handoff through `EfiEntry` to `BmMain`. `BmMain` and `BlInitializeLibrary` are functions **inside the same original Boot Manager image**, not `winload` or the kernel. Static inspection identifies a phase-zero firmware initialization path, followed by architecture initialization that contains `RDMSR` with ECX `0x10`. That's a possible CPU requirement, not a measured request or evidence that a volume is needed.

The stage uses one dispatcher for native scalar code, repeated loops, direct calls, sealed in-image indirect branches and balanced returns; it does not synthesize the path between milestones. It retains the eight-frame private stack limit, original operation/entry/clock budgets, sealed text and NPT permissions. A small legacy 128-bit move/self-zero decoder banks only XMM0–4, with per-source initialization provenance and full 16-byte range and alignment checks. Vector memory must be inside the loaded image or original private stack page; executable pages are never writable. There is no AVX or host vector input, and no host-MSR or physical-memory interface.

The one `MOV RCX,CR3` must cause an actual CR3-read exit. Its existing guest-only W02 semantics return the validated **guest** CR3; it is not counted as native retirement. The original `SGDT`, `SIDT`, `SLDT` run in the switched guest, and their private outputs must match the guest VMCB. The prior W02 virtual `RDTSC` clock is also unchanged: each authenticated exit advances the same guest timer by 1024. `CLOCK READS` is the count of these **modeled reads**, not wall time or measured processor cycles. `RDMSR` is different: a verified read exit records the index and stops, never returning a value, advancing RIP or reading any host MSR.

`STAGE MARKS` is a bitmask. Read it alongside `STAGE OPS` (accepted native steps **plus** modeled CPU reads), `CONTEXT OPS` (the four validated architecture operations), `CALL DEPTH`, and the terminal reason:

| Bit | Established by the current guest |
| --- | --- |
| `01` | The original input-builder `RET` consumed the captured outer frame; RAX names the validated parameter block. |
| `02` | The real `EfiEntry` call reached `BmMain` with that block in RCX. |
| `04` | `BmMain` called `BlInitializeLibrary` with the same block and a bounded stack argument. `LIB FLAGS` is its sampled first dword. |
| `08` | The library's phase-zero call reached `BlpFwInitialize` with the firmware subobject. |
| `10` | The native phase-zero return had a non-error status and the Windows globals contain the original EFI handle, system table and Boot Services table. |
| `20` | The native phase-zero architecture initialization call reached `BlpArchInitialize`. |

`W04 GUEST RDMSR REQUEST` requires `EXIT=0x7c`, a read in `INFO1`, the unchanged RIP and exact nRIP. Only then is `MSR INDEX` meaningful. `W04 BOOT SERVICE REQUEST` requires a native call/push into sealed DXE and an authenticated slot, either the actual memory-call operand or a native slot load into the very register used by the immediately following call. `W04 DXE CALL SLOT UNKNOWN` is deliberately weaker; a matched callee alone does not name a service. In both cases no callee instruction executes and no result is supplied. A real early `RET` or an unsupported instruction/fault is an alternative terminal. Use `IMAGE BASE`, `POST PC`, `RIP`, `RSP`, `DATA EA` (when sampled), `EXIT`, `INFO1/2` and `DR6` to locate divergence. An earlier #DB in the VMCB is not evidence that a subsequently rejected instruction ran.

From an x64 MSVC Developer Command Prompt in the candidate worktree, using the frozen trial-160 `build\w03` guest files, pin and map:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_stage_edge_test.c /Fo"%TEMP%\w04_stage_edge.obj" /Fe"%TEMP%\w04_stage_edge.exe" && "%TEMP%\w04_stage_edge.exe"
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_stage_context_test.c /Fo"%TEMP%\w04_stage_context.obj" /Fe"%TEMP%\w04_stage_context.exe" && "%TEMP%\w04_stage_context.exe"
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_stage_vector_test.c /Fo"%TEMP%\w04_stage_vector.obj" /Fe"%TEMP%\w04_stage_vector.exe" && "%TEMP%\w04_stage_vector.exe"
firmware\build.cmd l1-w04-app-handoff
```

These host predicates distinguish wrong frames, wrong slots/registers, reads versus writes, substituted guest context, corrupt parameter subobjects, undefined vector sources, and invalid vector forms or ranges. They cannot witness a guest handoff. For independent readback, follow the boot catalog of `build\hv-l1-w04-app-handoff.iso` to the selected ESP, compare its `BOOTX64.EFI` to `build\L1W04HOF.EFI`, and verify all three guest members against trial 160. No guest input or previous profile needs rebuilding.

### W04: read the existing guest clock via RDMSR

[Trial 161](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7420228150) reached `BlpArchInitialize` and intercepted `RDMSR` with ECX=0x10 after one modeled RDTSC; that run did **not** answer it. `l1-w04-guest-tsc-read` gives this architectural read the same fixed W02 counter as RDTSC (advance by 1024 modulo 2^64). There is no host TSC input, frequency estimate, elapsed-time compensation, offset or pass-through. The existing outer time budget is not an input to the guest clock.

AMD64 APM vol. 2 (24593), §§13.2.4 and 15.11, and vol. 3 (24594), “RDMSR” and “RDTSC”: TSC is one 64-bit register; both reads return high:low in EDX:EAX. RDMSR requires CPL0, ECX selects the MSR, and SVM distinguishes a read from a write in EXITINFO1. The opt-in handler checks the owned MSRPM, read/write intercept bits, unprefixed instruction, guest privilege, faulting RIP, `EXIT=7c`, `INFO1=0`, and hardware NRIP. It never answers another MSR or executes a write. The prior app-handoff profile still stops on the same request.

`RDTSC READS` and `MSR TSC READ` are separate counts. `TSC PC`, `TSC NRIP` and `TSC EDX:EAX` describe the last accepted MSR read. `AFTER RETIRE` appears only after the next instruction at that NRIP actually retired under #DB and stayed in sealed text. A `NOT EXECUTED` terminal identifies a decoded requirement, **not** a new exit: `REQUEST ARG` gives the CR number, ECX:EAX subleaf:leaf for CPUID, port for I/O, or MSR index for WRMSR. By contrast `W04 GUEST RDMSR REQUEST` denotes a real unanswered read intercept with `MSR INDEX`. Do not infer a further guest stage from any of these fields.

From the provisioned worktree in an x64 VS developer shell, using the frozen trial-161 guest inputs:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_guest_tsc_test.c /Fo"%TEMP%\w04_guest_tsc.obj" /Fe"%TEMP%\w04_guest_tsc.exe" && "%TEMP%\w04_guest_tsc.exe"
firmware\build.cmd l1-w04-guest-tsc-read
```

Read back `build\hv-l1-w04-guest-tsc-read.iso` via its boot catalog, compare the selected ESP's `BOOTX64.EFI` with `build\L1W04TSC.EFI`, and compare its three guest members with the frozen input hashes. Host controls and ISO readback are not evidence that Windows resumed.

### W04: Windows asks whether five-level paging is active

[Trial 162](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7420440385) stopped **before** executing the CR0 read at `0x07eef5ab`. In the frozen image, `BlArchIsFiveLevelPagingActive` tests CR0.PG, EFER.LMA and CR4.LA57, in that order if paging and long mode are active. This is the static path, not a trace of any of these reads.

`l1-w04-guest-cr0` admits that read-only query in its checked Windows call frame. A read of CR0/CR4 must produce its own SVM read exit at CPL0 with all CR intercepts armed, unchanged destination, exact faulting RIP and matching nRIP. When DecodeAssists is advertised, EXITINFO1 must also identify MOV and its destination. W02 transfers the live **guest VMCB** value into guest RAX; neither host CR is read or written for this request. Only the query's verified `RDMSR(C000_0080h)` gets W02's existing EFER result in EDX:EAX, with the internal VMRUN SVME bit excluded. The input must already be consistent with the W02 four-level long-mode guest (PE, PG, PAE, LME, LMA, long CS; NXE may vary). Unexpected EFER fields, including set RAZ/MBZ bits, are rejected, not silently normalized. No CR/EFER writes, new translations or additional MSR numbers are admitted. The clock profile remains unchanged.

AMD64 APM vol. 2 (24593), §§3.1.1, 3.1.3, 3.1.7 (EFER fig. 3-9), 15.7.1 (nRIP), 15.8.1 (MOV CR decode assist), 15.9 (table 15-7) and 15.11 (MSR intercept); vol. 3 (24594), “MOV CRn” and “RDMSR”. These define the architectural values and receipts, not Windows instruction addresses.

The three output rows show the first query's **modeled guest-register returns**, not native retirement of the privileged instructions. Each `NRIP` is the checked hardware resume address; the corresponding `RETIRED` row is the RIP **after the next instruction**, present only for a separate, successful native #DB. `QUERY RETURN` is the native RET destination after matching the saved stack word and restored RSP; `QUERY AL` is Windows' actual returned byte. Continue to the next bounded terminal. For `NOT EXECUTED`, `REQUEST ARG` is a decoded request and `EXIT` may still be the preceding exit. No field proves that winload or a kernel ran.

From the provisioned worktree in an x64 VS developer shell, with the same trial-162 guest inputs:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_guest_cr_test.c /Fo"%TEMP%\w04_guest_cr.obj" /Fe"%TEMP%\w04_guest_cr.exe" && "%TEMP%\w04_guest_cr.exe"
firmware\build.cmd l1-w04-guest-cr0
```

Qualify `build\hv-l1-w04-guest-cr0.iso` via its boot catalog: compare the selected ESP's `BOOTX64.EFI` to `build\L1W04CR0.EFI` and its three guest members to the frozen inputs. Host checks and ISO inspection do not witness guest execution.

### W04: can Windows reload its guest page-table root?

[Trial 163](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7420675050) returned `AL=0` from the paging-mode query to `0x07ef0ca7`. It stopped **before** the MOV to CR3 at `0x07ef0cc2`; neither the source value nor a switch was measured. The frozen `ArchSetPagingContext` loads RAX from `[R9+8]`, writes CR3, restores RSP with ADD and returns. `l1-w04-guest-cr3` binds the original, natively retired load and its private context slot to that specific MOV. It never substitutes a root or calls a host CR3 intrinsic.

`CR3 FROM RAX` is the requested value (`CR3 BEFORE` is the prior guest root). `CR3 TRAPPED=1` requires its own MOV-to-CR3 VMEXIT `0x13`, unchanged RIP/source/root, CPL0, all control intercepts, exact hardware nRIP and, where available, RAX decode assist. A guest #GP is not that receipt. `CR3 ACCEPTED=1` means the VMCB received the original value only after validating the candidate root, including for a same-value reload. `CR3 RETIRED` is the RIP after the **next** native ADD under the accepted root, not the MOV. `CR3 RETURN` requires a separate native RET to the checked caller and restored stack. Do not infer any of these from an earlier screen field.

Only a bare aligned PML4 in assigned guest RAM is eligible. A read-only prospective walk checks the epilogue, active stack and actual caller under this root. Every traversed table must have its own expected writable/NX RAM backing through the fixed NPT; text must retain sealed executable backing and the stack must be writable/NX. The walk rejects nonidentity leaves, unsupported paging formats, cyclic tables and overlap with the stack. It never edits a PTE or NPT mapping. On `W04 CR3 GUEST WALK`, `WALK VA/TABLE` are **guest** addresses; level 3 is PML4, 0 is PT. Reasons: 2 absent, 3 permission, 4 format/reserved, 5 nonidentity, 6 table not owned with required NPT permissions, 7 stack/table overlap, 8 cycle, 9 unsupported 1-GiB page.

AMD64 APM vol. 2 (24593), §§5.3.2, 15.7.1, 15.8.1, 15.9 and 15.16; vol. 3 (24594), “MOV CRn”. A MOV-to-CR3 intercept does not flush the TLB. The existing `w01_prepare_entry` requests `TLB_CONTROL=1` and clears all VMCB clean bits before **every** VMRUN; the reload gate verifies that policy, the original ASID and the independent NPT root. This profile does not add PCID, PCD/PWT or five-level paging. For a genuinely different root the only admitted continuation is the checked native epilogue through RET; the caller is not entered. For the original root the stage continues to its next requirement. A descriptor `NOT EXECUTED` stop reports the decoded operand address as `REQUEST ARG`; it does not read or load a descriptor.

From the provisioned x64 VS developer shell, keeping the qualified trial-163 guest inputs:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_guest_cr3_test.c /Fo"%TEMP%\w04_guest_cr3.obj" /Fe"%TEMP%\w04_guest_cr3.exe" && "%TEMP%\w04_guest_cr3.exe"
firmware\build.cmd l1-w04-guest-cr3
```

Read `build\hv-l1-w04-guest-cr3.iso` via the boot catalog and compare the selected ESP's `BOOTX64.EFI` with `build\L1W04CR3.EFI` and the three guest members with their frozen input hashes. Neither host checks nor ISO readback witness a CR3 write or return.

### W04: restore the guest's firmware descriptor tables

[Trial 164](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7420895086) observed a same-root CR3 reload, then decoded LGDT at `0x07f2e040` with operand `0x07f6ccb4`. It **did not** read the ten-byte operand or load GDTR. The frozen `ArchSetDescriptorTableContext` contains adjacent LGDT `[RCX]`, LIDT `[RCX+10]`, and LLDT `[RCX+20]`, followed by pushes and a far RET. Those are static facts, not a run result.

`l1-w04-guest-gdtr` binds the original CALL and RCX to the descriptor subobject of the context that supplied the CR3 reload. At that leaf it enables both guest descriptor-write intercepts. Each CPL0 VMEXIT must identify the correct write, unchanged RIP and table register, and exact hardware nRIP. **The intercept precedes the operand read.** Only then does the handler inspect the full ten-byte pseudo-descriptor and the inclusive table span: identity-mapped, assigned guest RAM with exact private NX NPT backing, no flash or MMIO. Base and limit must match the firmware context previously witnessed in this boot. It applies W02's existing guest-only GDTR/IDTR model without modifying host tables, protections, segment selectors, or guest table contents.

`DT TRAPPED`, `DT LOADED`, and `DT PERSIST` are masks (bit 0 GDTR, bit 1 IDTR). `BASE/LIMIT` are sampled operand values, not evidence of acceptance by themselves. `NRIP` is the checked resume PC, not a #DB. The first instruction after LGDT is **another intercepted instruction**, LIDT: its exit can establish GDTR persistence, not native retirement. For the subsequent LLDT only the exact captured, currently null and requested-zero selector may run natively in the existing isolated guest LDTR bank. `LDTR RETIRED` is the checked RIP after its independent native #DB with both guest tables still loaded. A different selector or intercept policy is a `W04 LLDT NOT EXECUTED` stop, not an emulated LDTR. A later `W04 FAR RET NOT EXECUTED` reports two actual guest stack words (`FAR TARGET`, `FAR CS WORD`); it does not switch CS, execute the target, or return from the routine.

AMD64 APM vol. 3 (24594), “LGDT”, “LIDT”, “LLDT”; vol. 2 (24593), §§15.5.2, 15.7.1 and 15.9 (table 15-7), appendices B/C. In 64-bit mode LGDT/LIDT use a 16-bit limit followed by a 64-bit base; LLDT with a null selector invalidates the guest LDTR without fetching an LDT descriptor. These rules do not establish any Windows table address.

From the provisioned x64 VS developer shell, retaining trial-164 guest inputs:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_guest_dt_test.c /Fo"%TEMP%\w04_guest_dt.obj" /Fe"%TEMP%\w04_guest_dt.exe" && "%TEMP%\w04_guest_dt.exe"
firmware\build.cmd l1-w04-guest-gdtr
```

Read back `build\hv-l1-w04-guest-gdtr.iso` through its boot catalog. Compare the selected ESP's `BOOTX64.EFI` to `build\L1W04GDT.EFI` and all three guest members to the frozen inputs. Only a new guest run can establish which loads or retirements occurred.

### W04: restore the GDT from pinned guest firmware

[Trial 165](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7421064209) intercepted LGDT (`0x6b`) and read a private ten-byte operand naming guest `0xfffffeb0` through `0xfffffeef` inclusive. The RAM-only profile rejected that span with `DT LOADED=0`; no successor ran. Independently, the manager matched the 64 bytes at offset `0x37beb0` of the catalog-qualified `W03CODE.FD` to SHA-256 `50c8805600d2c5d3c2e667fc7e16772116b938640549ce7577782486e547f2cb`. That is **offline** provenance, not proof of a live mapping or a reason to hardcode a new table address.

`l1-w04-firmware-gdt` retains the RAM-only rule for the instruction operand, the IDT, and all previous profiles. For GDTR only, it can also admit the full table in the guest CODE member. The original reset path authenticates the entire CODE file and the VTF page, checks the protected-mode transfer, and now samples **guest** GDTR at the first native protected-mode landing. The later base and inclusive limit must match both that sample and the descriptor context actually saved by the guest. A nearby GDT, wrong limit, high alias or span crossing VARS/CODE or 4 GiB is not accepted.

With the live guest CR3, every table page must have an identity-readable four-level guest walk through owned page tables. Independently, all three NPT ancestors and each 4 KiB flash leaf must name the reservation backing for that exact file page. The live leaf must be present, read-only and NX, as established by W02 after leaving the reset vector. No code grants permissions, copies a substitute table or modifies any descriptor. A target in private RAM retains the earlier path. `VTF GDT RO=1` certifies this firmware provenance check **only**; `DT LOADED` still requires the verified VMCB result, `DT PERSIST` a later checked exit, and `LDTR RETIRED` its own native #DB. The profile does not implement a flash-backed IDT, non-null LLDT or far return. `GDT WALK ERR` uses the reason/level encoding of the CR3 runbook above.

AMD64 APM vol. 2 (24593), §§14.4–14.5 (initializing protected/long mode and installing descriptor tables); vol. 3 (24594), “LGDT”. The 64-bit instruction reads a ten-byte pseudo-descriptor. It does not write the referenced GDT. This admission does not authorize subsequent hardware writes, including descriptor accessed-bit updates, if those would be needed for a later operation.

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_firmware_gdt_test.c /Fo"%TEMP%\w04_firmware_gdt.obj" /Fe"%TEMP%\w04_firmware_gdt.exe" && "%TEMP%\w04_firmware_gdt.exe"
firmware\build.cmd l1-w04-firmware-gdt
```

Use the provisioned x64 VS developer shell and frozen guest members. For media qualification read `build\hv-l1-w04-firmware-gdt.iso` via its boot catalog, compare the selected `BOOTX64.EFI` with `build\L1W04FGD.EFI`, and recheck every guest member against its frozen hash. Only a new guest run can witness acceptance.

### W04: can Windows restore its segment context and return?

[Trial 166](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7421217825) loaded the guest firmware GDT and RAM IDT, then retired the null LLDT. It observed, but did not execute, a far return to `0x38:0x07f2e05e`. The staged firmware file contains access byte `0x9b` for selector `0x38`; the file inspection is not a runtime descriptor or landing receipt.

`l1-w04-segment-restore` lets the original `RETFQ` run **in the guest**, not in the monitor. The two words must sit immediately below the verified near-CALL frame, select the saved and live CPL0 CS, and land exactly at the adjacent Windows instruction in sealed text. The firmware GDT is revalidated against the current guest page tables and read-only NPT. The descriptor must be in bounds, present, accessed, flat, nonconforming readable code with L=1/D=0. A required descriptor write, another target, an LDT/system selector, privilege change or unexpected exit stops the run. The handler does not perform the transfer or set the accessed bit itself.

The bounded epilogue is five native MOVs from the same guest context, in DS, ES, GS, FS, SS order. Each source must agree with the earlier capture and the current selector; non-null data selectors require flat, already-accessed, ring-zero writable data. An exact zero selector is allowed only for its existing zero selector/base in this CPL0 long-mode guest. FS/GS remain banked by the existing guest switch. MOV SS and its following near RET are admitted together because of the debug/interrupt shadow: both the RET opcode and the original pushed caller are checked **before** entry. Only a fresh #DB at the sealed caller with restored RSP and the shadow clear certifies that pair. No independent MOV SS exit is claimed.

`FAR TARGET` and `FAR CS WORD` are requests; `FAR CS ATTR` is sampled inside the verified guest GDT. `FAR LANDED` requires the native #DB at the exact landing with CS and stack checked. `SEG RESTORED` counts verified selector loads (0–5); `SEG INDEX` is CS=0, DS=1, ES=2, FS=3, GS=4, SS=5. `SEG RETURN` marks the actual near return to `ArchSwitchContext`, not a return from Boot Manager. The original stage then continues to its next requirement. Earlier faults remain terminal, with their own hardware `EXIT/INFO` and RIP. No new mappings, interrupts, host selector access or emulated segment effects are introduced.

AMD64 APM vol. 3 (24594), “RET (Far)” (same-privilege pseudocode) and “MOV”; vol. 2 (24593), §§4.5.3, 4.8.1–2 (segment caches and attributes), 15.5.2, 15.6, 15.12.2 and 15.21.5 (state switching, #DB and interrupt shadows). These do not predict a particular nested exit.

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_segment_test.c /Fo"%TEMP%\w04_segment.obj" /Fe"%TEMP%\w04_segment.exe" && "%TEMP%\w04_segment.exe"
firmware\build.cmd l1-w04-segment-restore
```

Use the provisioned x64 VS developer shell with the frozen trial-166 guest inputs. Read `build\hv-l1-w04-segment-restore.iso` through its boot catalog; compare the selected ESP's `BOOTX64.EFI` to `build\L1W04SEG.EFI` and all three guest members to their frozen hashes. Host controls and media readback cannot witness a segment transfer.

### W04: which saved guest field disagreed after the native segment load?

[Trial 167](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7421443539) took a real `#DB` at the requested far return landing (`RIP=07f2e05e`, `RSP=07fc9af8`); live GDT entry attributes were `A9B`. The old composite postcondition failed before `FAR LANDED`. The screen **did not identify the failing field**. No data-selector load, near return, file or kernel result was witnessed.

`l1-w04-segment-state` repeats that workload. The frozen 64-byte `W03CODE.FD` span at file offset `37beb0` hashes to `50c8805600d2c5d3c2e667fc7e16772116b938640549ce7577782486e547f2cb`; selector `38` is `00af9b000000ffff`. This checks the fixture only. The native instruction still requires an independently verified, present, ring-zero, accessed code descriptor in immutable guest backing. Nothing reads a host descriptor, changes a mapping, or writes a selector/cache to manufacture a match.

AMD APM vol. 2 (24593 rev. 3.46), §15.5.1 “Segment State in the VMCB”, printed p. 526, **when examining attributes after #VMEXIT**: “CS and TR never contain NULL segments and so their P bit is ignored”; “Retrieve the CPL from the CPL field in the VMCB, not from any segment DPL.” Only CS.P is excluded from the inherited 12-bit post-exit comparison (mask `F7F`); the original descriptor's P, DPL and all other entry checks still apply. The saved selector including RPL, separate VMCB.CPL, L/D mode, zero base, raw DPL and every other previously compared attribute remain checked. In particular §4.8.1 says fields ignored during memory references “are loaded whenever the segment register is loaded in 64-bit mode.” Effective addressing is not a reason to discard G, A or the entire raw cache. For non-null data selectors the mask is still `FFF`; null data selectors have no GDT entry to compare. This architectural distinction does not identify the cause of trial 167.

On a fresh accepted native `#DB`, `AUDIT PC/INDEX` identifies the instruction, not necessarily the eventual terminal. `WANT/PRE/POST SELATTR` put the selector in the high 32 bits and the **unmasked** descriptor or cached attributes in the low 32 bits. The two bases and `PREPOST CPL` (high:low) are separate. For a null operand `WANT` records selector zero with no descriptor. `WANT/AUDIT IP` and `WANT/AUDIT SP` are the requested and observed 64-bit edge; the terminal `RIP/RSP/EXIT` can belong to a later stop. After later loads `FAR D:B:A` preserves three 16-bit CS attributes from the descriptor, before, and after; `FAR SEL:CPL` retains the far selector and separate guest CPL. `FAR LANDED`, `SEG RESTORED`, and `SEG RETURN` still require all receipts above. RET after MOV SS still requires the guest's original caller, stack edge and clear shadow; it is not a second independent debug trap.

`W04 SEG STATE DIFF` does not resume the guest. `FAILED BITS` records **all failing checks**; `FIRST FIELD` gives the ID for the full-width `EXPECTED/OBSERVED` pair (printed in hex). `NOT READ` marks checks unsafe to attempt after a prerequisite failed; it is not a pass. Reservation backing comparisons are booleans only, never addresses. Bit positions in decimal, least significant first:

| Bits | Fields in order |
|---|---|
| 0–8 | immutable flash receipt, tables loaded, tables survived, LLDT receipt, LDTR selector, recorded frame, original caller, guest RCX/context, tracked depth |
| 9–14 | GDT base, GDT limit, IDT base, IDT limit, VMCB.CPL, CS.RPL |
| 15–20 | CR0.PG/PE, CR4.LA57/PAE, CS.L/D, EFER contract excluding optional NXE, other CR4 bits outside floor, CR intercept mask |
| 21–28 | nested paging enabled, nested-root identity (boolean), ASID, flush control, clean bits, guest CR3, CS base, CS selector |
| 29–34 | selected register selector, base, comparison attributes, allowed stack extent, guest stack identity, private RW/NX stack leaf |
| 35–41 | sealed text extent, guest execute identity, sealed executable leaf, next RIP, next RSP, original stack word, MOV SS shadow |
| 42–46 | unclassified inherited guard denial, allowed stack slot, tracked near-return target, admitted frame width, SS/RET pre-RSP |

From the provisioned x64 developer shell, with the same frozen guest inputs:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_segment_test.c /Fo"%TEMP%\w04_segment.obj" /Fe"%TEMP%\w04_segment.exe" && "%TEMP%\w04_segment.exe"
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_segment_state_test.c /Fo"%TEMP%\w04_segment_state.obj" /Fe"%TEMP%\w04_segment_state.exe" && "%TEMP%\w04_segment_state.exe"
firmware\build.cmd l1-w04-segment-state
```

Read `build\hv-l1-w04-segment-state.iso` via its boot catalog; compare the ESP boot executable to `build\L1W04SST.EFI` and all three guest members to the frozen hashes. `l1-w04-segment-restore` remains the original reproduction profile. Neither host controls nor image readback prove a guest return.

### W04: did the guest restore the descriptor's full byte limit?

[Trial 168](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7421684698) reached `0x38:0x07f2e05e`, RSP `0x07fc9af8`, CPL0. Only field 31 differed: live GDT `A9B`, VMCB before and after `29B`; `A1B ^ 21B = 800` under the CS.P rule. No limit was printed, so that boot **does not** establish the byte limit, a verified far landing, a data load, or a near return. Keep `l1-w04-segment-state` for reproduction.

`l1-w04-segment-limit` interprets the read-only guest descriptor and the saved guest register as different formats. AMD APM vol. 2 (24593 rev. 3.46) §4.7.1, pp. 91–92 and §4.12.1, p. 124: concatenate descriptor bits `[51:48]` and `[15:0]`; when G=0 use that unsigned 20-bit value, when G=1 use `(limit20 << 12) | 0xfff` (inclusive). §15.5.1, p. 526: in the VMCB “both base and limit are fully expanded”; G is not listed among the observed CS, SS, DS, ES, FS or GS attributes. Table B-2, pp. 786–787, gives each of these registers a **dword** limit at segment-record offset `+4`. Do not shift this dword again. §4.8.1, p. 99: 64-bit code references do not perform segment-limit checking. Equality here witnesses restored **state**, not instruction-fetch permission; sealed guest text, private stack backing and signed-off control-flow checks are still required.

Linux v6.12 [`svm_get_segment()`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kvm/svm/svm.c#L1709-L1736) notes “the G bit is not observed by the CPU” and derives a legal encoding from `s->limit > 0xfffff` for external consumers. W04 neither synthesizes G nor treats a threshold as equality: below or at `0xfffff` multiple raw encodings can denote the same byte limit. It compares **all 32 bits** against the independently admitted source. At the staged GDT, for example, CS slot `38` expands to `ffffffff`; data slot `18` expands to `ffffffff`, while data slot `30` expands to `0000ffff`. These are offline examples, not which operands the next boot will load.

For **non-null** selectors only, G is consumed in computing the descriptor byte limit rather than compared twice. Every other inherited attribute bit is compared (`77F` for CS, `7FF` for data/SS); the live entry's present bit is still mandatory, and only the old saved-CS.P exception remains. A missing, truncated, wrong-class, not-present, not-accessed, or zero-filled entry never qualifies. A **null selector** is distinct from a nonzero selector addressing a GDT hole. No GDT entry or synthetic limit is assigned to null. Null FS/GS must preserve their pre-load hidden attributes and byte limit (APM §4.5.3, p. 83); for null DS/ES/SS report the two actual limits without claiming descriptor equivalence. Existing selector, base, privilege, GDT, CR3/NPT, stack and native retirement requirements still apply. Nothing is written back to the guest to force a receipt.

Read `ATT:RD:OK:DB` as four 16-bit register bitmaps, high to low: attempted source, GDT actually read, valid non-null entry, accepted #DB before edge verification. Bits CS=0, DS=1, ES=2, FS=3, GS=4, SS=5 (execution order is DS, ES, GS, FS, SS). Each `CS/DS/ES/GS/FS/SS GDT`, `BEFORE` and `AFTER` row packs **selector[63:48], raw attributes[47:32], full byte limit[31:0]**. Missing GDT or AFTER rows are not zeros. A GDT row without an OK bit is a rejected input, not a new cache state. All completed rows survive a subsequent load or later terminal.

`AUDIT PC:IDX` belongs to the most recent real #DB, with `FAILED BITS` and `NOT READ` even when zero. Field 31 still identifies an attribute mismatch; new field 47 (`2f`) identifies byte-limit mismatch and field 48 (`30`) missing/inconsistent descriptor provenance. `FAR LANDED`, `SEG RESTORED`, and `SEG RETURN` retain their stronger edge meanings. `POST PC`, `NEXT TARGET`, `RIP/RSP/EXIT/INFO1/INFO2/DR6` describe the terminal, not necessarily the last audited segment. Decode-only next requests do not imply that instruction retired.

From the provisioned x64 VS developer shell:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_segment_limit_test.c /Fo"%TEMP%\w04_segment_limit.obj" /Fe"%TEMP%\w04_segment_limit.exe" && "%TEMP%\w04_segment_limit.exe"
firmware\build.cmd l1-w04-segment-limit
```

Also run the preceding two host controls with their original commands. Read back `build\hv-l1-w04-segment-limit.iso` via its boot catalog, compare the selected boot executable with `build\L1W04SLM.EFI`, and check the three unchanged guest members against the frozen hashes. Only a new guest run can supply the missing limit or return receipt.

### W04: does Windows enable guest interrupts and return to its caller?

[Trial 169](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7421885840) verified the far landing, five data-register loads and native segment-routine return at `07ef0c5a`. Windows then requested `STI` at `07f2e0e0`; that boot stopped **before** STI. It did not witness guest IF changing or any interrupt arriving.

`l1-w04-guest-if` admits just the pinned `ArchSwitchContext` direct CALL (RVA `10dc76`), its pushed return to `10dc7b`, and `Archpx64EnableInterruptsAsm` (`14b0e0`: `STI; RET`, both single-byte instructions). Before VMRUN, verify both bytes in sealed executable guest text, the caller's actual hardware CALL/push receipt, unchanged private stack word, RSP, active guest paging root, tables and prior segment-return receipt. The helper never sets guest IF, RIP, RSP or shadow in software. The ordinary caller then restores registers; `CALLER STEP` requires a fresh retirement of its first MOV with a five-byte fall-through and unchanged RSP. `ARCH RETURN` appears only after the enclosing routine's tracked native near return.

AMD APM vol. 3 (24594), **STI**, pp. 481–482: CPL ≤ IOPL sets IF. A 0→1 transition inhibits recognition of INTR until after the following instruction; already-set IF is not a new enable. This profile requires CPL=IOPL=0, TF set, and VM/VIF/VIP/RF/NT clear. Vol. 2 (24593), §§15.5.1, 15.6, 15.12.2 and 15.21.1/4/5, pp. 555–557: with `V_INTR_MASKING=1`, “The guest value of EFLAGS.IF controls virtual interrupts only.” Physical INTR uses host IF saved at VMRUN (required clear); VMRUN sets GIF and VMEXIT clears it before monitor code resumes. There is no new host `STI`, GIF override, modelled IRQ, APIC access, or event injection. The existing host CLGI/exit/restore envelope remains intact. Virtual interrupt control must be exactly `1<<24`, with zero pending virtual IRQ/vector, zero EVENTINJ and no valid EXITINTINFO, original exception/CR/DR/misc/SVM intercepts, original private NPT root, full ASID flush and clean bits zero. Recheck the isolation conditions on **every later staged iteration**, not just the two-instruction helper.

Only a fresh single-step `#DB` can certify an edge. A first exit at RET leaves the unchanged caller word on the stack: for IF 0→1 the VMCB must report shadow 1; for 1→1 it must report shadow 0. Only that precise checked RET can resume with shadow 1, through the usual time/entry/step budget. A first exit directly at the caller after 0→1 may certify the pair, with RSP advanced by eight and shadow clear; it does **not** prove a separately sampled intermediate shadow. Both paths require guest flags equal to the pre-state with IF set and a verified sealed caller. A different instruction, event, shadow, exit, return word, target or stack change stops the run. Unrelated STI/CLI, interrupt delivery and device requests are not implemented.

`TRIES:EDGES` counts native entries versus accepted exits. `EXIT1/2 RIP/FLAGS/SHADOW` are the raw guest samples, even on denial, not unconditional retirement claims. `IF OLD:NEW` reports guest IF bits only after an accepted edge; `STI RETURN` requires the native RET and its original RSP transition. `PC:DECODE` packs last decoded guest PC (high dword), then W02 class (`low >> 16`), opcode and second opcode byte. It may describe an unexecuted request. The terminal `POST PC`, `NEXT TARGET`, `RIP/RSP`, `EXIT/INFO1/INFO2/DR6` and any CPU/service request refer to the **actual** subsequent boundary. `CONTROL FAIL` bits 0–13 respectively identify virtual interrupt control, EVENTINJ, valid EXITINTINFO, misc intercepts, exception intercepts, SVM intercepts, clean bits, host IF/TF, DR intercepts, IOPM backing identity, MSRPM backing identity, root/ASID guard, guest CR3, or guest privilege/flags. Zero is not proof of an IRQ.

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_guest_if_test.c /Fo"%TEMP%\w04_guest_if.obj" /Fe"%TEMP%\w04_guest_if.exe" && "%TEMP%\w04_guest_if.exe"
firmware\build.cmd l1-w04-guest-if
```

Use the provisioned x64 VS developer shell, unchanged W03 inputs, and the previous `l1-w04-segment-limit` profile for reproduction. Read back `build\hv-l1-w04-guest-if.iso` through its boot catalog; compare its selected boot executable to `build\L1W04GIF.EFI` and the three guest members to their frozen hashes. Host controls and image inspection cannot establish which shadow or return the bench actually reports.

### W04: Windows calls its CPUID helper

[Trial 170](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7422141782) observed guest IF `0→1`, two native #DBs through STI/RET and the later context return to `07eef48e`. It stopped **before** `CPUID` at `07f2e089` with leaf/subleaf `0:0`; it did not receive identification results. `l1-w04-guest-if` reproduces the preceding contract.

`l1-w04-boot-cpuid` uses the existing W02 single-BSP register bank **from reset onward**, with the project's explicit virtual-machine identity. No result is obtained from host CPUID. Values below are unsigned hexadecimal dwords in architectural **EAX, EBX, ECX, EDX** order:

| Input EAX | EAX | EBX | ECX | EDX |
|---|---|---|---|---|
| `0` | `1` | `68747541` | `444d4163` | `69746e65` |
| `1` | `00020f32` | `00010000` | `80000000` | `07008371` |
| `80000000` | `80000001` | `0` | `0` | `0` |
| `80000001` | `00020f32` | `0` | `0` | `21108371` |
| `40000000` | `40000000` | `614c7648` | `444d4162` | `74736554` |
| Other | `0` | `0` | `0` | `0` |

`AuthenticAMD` is the **virtual CPU** vendor (EBX, EDX, ECX); `HvLabAMDTest` is the project's **hypervisor** identity (EBX, ECX, EDX), also specified by `firmware/floor_contract.h`. Leaf 1 ECX[31] is set for firmware and Windows alike. There are no further hypervisor leaves, advertised Hyper-V interface, host topology, synthetic guest MSRs, nested SVM, XSAVE or AVX. Feature masks and signature are the existing W02 guest contract, not a report about the bench CPU. The listed functions are non-indexed: record incoming ECX but ignore it for lookup. Unlisted leaves yield four zeroes, including feature probes above each advertised maximum. This is an explicit virtual ABI absent-function response, not passthrough or a promise about other processors.

AMD 24593 rev. 3.46, vol. 2 §3.3 p. 73 describes the function/subfunction and registers. §15.7.1 p. 531 describes pre-instruction state and nRIP; Table B-1 p. 781 specifies CPUID intercept bit 18, Table C-1 p. 801 exit `72h`. AMD 24594 rev. 3.39, vol. 3 “CPUID”, p. 171: “In 64-bit mode, this instruction works the same as in legacy mode except that it zero-extends 32-bit register results to 64 bits.” The reply updates only guest RAX and the guest RBX/RCX/RDX bank, and advances to the actual verified hardware nRIP. It is **modeled service**, not native CPUID retirement.

The new Windows gate accepts a native direct CALL into the exact sealed `BlArchCpuId` routine at RVA `14b080`, after the verified context return. It checks the pushed caller and saved RBX, original leaf (ECX), subleaf (EDX), and 16-byte result buffer (R8, copied to R9). Only the caller-local Windows stack slot immediately above the four home slots (`helper frame + 28h`), on the original private writable NX stack page and below the parent return word, is allowed. Other helpers, buffer layouts and arbitrary destinations are not serviced. The CPUID VMEXIT must retain the input registers, stack, IF/privilege, guest tables and NPT isolation, and supply nRIP precisely two bytes ahead. No instruction intercept is disabled.

The four original stores, POP RBX and near RET each execute in the guest under the inherited budget. Each #DB must show its exact stack/IP edge; each destination and dword is verified. The **first** store receipt is distinct from reply installation. `OUT MASK=F` requires all four native stores; `CPU RETURN` additionally requires preserved RBX, the unchanged 16-byte packet and the tracked caller. A caller #DB (`CALLER STEP`) need not imply a read. `READ PC:SLOT` identifies a retired 32-bit caller MOV from the exact packet offset with the matching full destination register. `FIRST READ` and `FIRST RETURN` survive subsequent queries. No comparison, branch or Windows success status is inferred.

`FW HVP:HV ID` counts real firmware responses to leaves `1` and `40000000`, respectively. `CALLS:REPLY`, `CPU RETURNS`, and the dedicated `CPUID EXIT/TRAPPED RIP/EXIT NRIP` separate the requested packet, hardware intercept and observed application return. `LEAF:SUBLEAF` and `ANS EAX:EBX/ECX:EDX` describe the current helper; the first reply is retained if another query follows. `QUERY MASK` bits 0–5 correspond to standard max, standard features, extended max, extended features, hypervisor ID, and absent functions **actually answered to Windows**. `PC:DECODE`, request operands, `RIP/RSP/EXIT/INFO1/INFO2/DR6` show the later terminal, which may not be the CPUID exit.

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_boot_cpuid_test.c /Fo"%TEMP%\w04_old_cpu.obj" /Fe"%TEMP%\w04_old_cpu.exe" && "%TEMP%\w04_old_cpu.exe"
cl /nologo /TC /std:c11 /W4 /WX /DHV_W04_BOOT_CPUID lab\tests\w04_boot_cpuid_test.c /Fo"%TEMP%\w04_boot_cpu.obj" /Fe"%TEMP%\w04_boot_cpu.exe" && "%TEMP%\w04_boot_cpu.exe"
firmware\build.cmd l1-w04-boot-cpuid
```

Use the provisioned x64 VS developer shell and frozen W03 members. Read back `build\hv-l1-w04-boot-cpuid.iso` via its boot catalog and compare the selected boot executable with `build\L1W04CPU.EFI` and all guest members with their pins. The new firmware-visible hypervisor bit may itself select a different path; neither static disassembly nor host tests prove that Windows reached or consumed any particular reply.

### W04: original DXE `GetMemoryMap`

Trial 171 reached the guest's `BootServices+0x38` entry, not its return. `l1-w04-boot-memory-map` continues only that service after a native Windows CALL, an authenticated table-slot load, a matching push and the sealed relocated DxeCore entry. It does not call host UEFI. The x64 EFI arguments in order are `RCX=MemoryMapSize*`, `RDX=MemoryMap`, `R8=MapKey*`, `R9=DescriptorSize*` and `[entry RSP+0x28]=DescriptorVersion*`. The fifth **slot** contains the pointer, not the 32-bit version. No input pointer is dereferenced on the authority of its numeric value alone.

Non-null output storage must be aligned, non-overlapping, writable private NX guest RAM. Scalar destinations are in the original Windows stack above the service frame and clear of tracked return words. A non-stack map buffer additionally requires a native return from the pinned Windows heap allocation of the requested size, the same upper caller's retry and a bounded walk excluding all current paging structures. The service cannot write outside its checked scalar outputs, map capacity, native scratch/home slots and the pinned DXE lock/TPL fields. Sealed text, the service table and the caller's return word are not output storage. A denied pointer or unexpected callback is a boundary, never an instruction to supply a buffer or implement a device.

`w04_boot_map.h` defines the state/receipt contract; `w04_boot_map_runtime.h` binds it to the live guest. The native service walks the guest's current lists; the map key must come from its own relocated DXE global. Native single-step receipts cover the map routines, directly called helpers, bounded `REP MOVS/STOS`, saved return addresses and EFI nonvolatile integer registers. No other firmware method or event callback is admitted. Caps: four Windows-initiated map calls, 64 KiB per buffer, 16 nested DXE calls and 65,536 DXE retirement receipts **in total**. Earlier Windows, time and global entry limits remain. Nothing allocates a retry buffer on Windows' behalf or executes `ExitBootServices`.

Interpret terminal rows using UEFI Specification 2.11 §7.2.3 (`GetMemoryMap`). `CALL:ENTRY`, `FRAME:CALLER`, pointers and `INPUT BYTES` are call evidence, not a status. `STORE:VALID` contains two independent five-bit masks in argument order (size=1, buffer write=2, key=4, stride=8, version=16); a raw store is not necessarily an ABI result. `EFI_BUFFER_TOO_SMALL` validates only the increased size. `EFI_INVALID_PARAMETER` validates no output. Success needs native output stores, the actual key, returned size ≤ capacity, an integral count at the **returned** stride and valid page intervals for each version-1 descriptor. `COUNT:TYPE0`, `PHYS0` and `PAGES0` describe only the first descriptor and total count; described physical addresses are never followed. `RETURN:STEP` distinguishes the verified Windows return PC from a later actual Windows instruction. `STATUS:READS`, `SIZE READ PC`, `DESC READ PC` and `BRANCH:NEXT` are optional caller receipts, not conclusions drawn from disassembly. A new `SERVICE OFF` and push can be a subsequent, **unexecuted** request. A prior clean `#DB` is not evidence that a decoded-but-rejected operation ran.

From the provisioned x64 Visual Studio developer shell:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_boot_map_test.c /Fo"%TEMP%\w04_boot_map.obj" /Fe"%TEMP%\w04_boot_map.exe" && "%TEMP%\w04_boot_map.exe"
firmware\build.cmd l1-w04-boot-memory-map
```

Before any separately authorized guest run, read the selected EFI back from `build\hv-l1-w04-boot-memory-map.iso`'s boot catalog and compare it with `build\L1W04MAP.EFI`; compare the frozen guest members against their W03 pins. The host controls test bounds and receipt rejection, not a map, a retry or a Windows boot outcome.

### W04: bind a mediated DXE call after the map-sizing return

[Trial 172](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7422834894) measured the 576-byte requirement and the next Windows indirect CALL, **not** its source slot, allocation arguments or result. The pinned Windows wrapper contains `MOV R10,[RIP+EfiBS]` (global RVA `0x19ff70`), `MOV RAX,[R10+0x28]` at `0x33470`, four argument moves and `CALL RAX` at `0x3347f`. The old adjacent-load rule deliberately does not bind that sequence. The destination matching DxeCore RVA `0x8130` offline is not enough to call it `AllocatePages`.

`l1-w04-dxe-call-binding` instead follows the actual outer CALL from `MmFwGetMemoryMap` RVA `0x9b1db`. The sizing and Windows branch/read receipts must precede it. This path computes `1 + ceil((required_bytes + 4 * raw_stride) / 4096)` pages; the stride on `EFI_BUFFER_TOO_SMALL` is still only a raw guest store, not a guaranteed error output. The instrumentation checks this calculation against the actual page count. At the wrapper it verifies the owned EfiBS global load, its retired R10 value, the live owner through the original system table and ready-time BootServices digest, the exact slot load into RAX and four consecutive retired ABI moves. A context-switch call invalidates the volatile register provenance: only the genuine second EfiBS load can rearm it. A changed register, stale instruction receipt, different table or same-valued different slot is a denial.

Only after the native CALL pushes its original return word may the pinned guest allocator run. UEFI 2.11 §7.2.1, printed pp. 154–156, defines `RCX=Type`, `RDX=MemoryType`, `R8=Pages`, `R9=EFI_PHYSICAL_ADDRESS*`; for `AllocateAnyPages`, “On input, the address pointed to by Memory is ignored.” This profile accepts only the actual `AllocateAnyPages`/`EfiLoaderData` call from that upper frame. The scratch word must be private writable NX caller memory, disjoint from return addresses, shadow space and the map outputs. The initial word is sampled, never used as an allocation request.

UEFI 2.11 §2.3.4.2, printed p. 30, gives the x64 register order, 16-byte call alignment, and volatile/nonvolatile GPR sets. This is why a previously observed R10 value does not survive a nested CALL as provenance, even if the reloaded bits happen to be identical.

The allocator runs natively in existing sealed guest text. Its active/free descriptor lists must be consistent in both directions; pool membership is recorded per 64-byte cell, not as permission to use the entire page. Mutations are limited to checked scratch and lock/list/accounting objects, enrolled guest descriptor cells, original service stack and the verified caller word. The selected range must be owned private guest RAM, outside live images, descriptor pools, stack and paging structures, and fully covered by one conventional-memory descriptor **before** conversion. Success additionally requires the original DXE store, a balanced native RET, checked status/word and full `EfiLoaderData` coverage **after** conversion. No allocation is inferred from a nonzero word, a candidate address, or a store in isolation. No host allocator, new mapping or injected return is involved. Limits are one invocation, 128 descriptors across at most 16 pool pages, 20 nested return slots and 16,384 native DXE steps. A missing owner, resource-replenishment path, unreviewed helper or callback stops rather than widening authority.

`ARG SITE` distinguishes outer arguments from the actual indirect call. `GLOBAL:LOAD`, `TABLE:SLOT`, `SLOT PC:TRG` and `CALL:ENTRY` are separate receipts; `PHASE=5` means the four moves completed, not that DXE returned. On list-validation failure, `CHECKED EA` names the guest object. `LIST DENIAL` distinguishes head mapping (1), link/count (2), object mapping (3), signature (4, with the raw header word when readable), backward link (5), duplicate/cell owner/limit (6), pool or paging-table check (7), unenrolled object (8), tail (9), covering-count mismatch (10) and conflicting physical interval (11). `FREE:LOADER` distinguishes initial and final type validation. `RETURN:STEP`, `NT RET:CODE`, `BRANCH:NEXT` and `BASE READ PC` require their respective Windows events. A negative-status branch or verified base load is evidence, not an artificial terminal. Windows continues under the existing guards; a different service such as `FreePages` is not authorized by this binding.

From the provisioned x64 Visual Studio developer shell:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_dxe_binding_test.c /Fo"%TEMP%\w04_bind.obj" /Fe"%TEMP%\w04_bind.exe" && "%TEMP%\w04_bind.exe"
firmware\build.cmd l1-w04-dxe-call-binding
```

Read the selected boot executable back from `build\hv-l1-w04-dxe-call-binding.iso` and compare with `build\L1W04BND.EFI` and the frozen W03 guest pins before any separately authorized bench run. This profile derives from the measured map profile, not the independent build-mode change.

### W04: follow the allocation through FreePages, AllocateAddress and the map retry

`l1-w04-after-bound-allocation` is a separate opt-in successor to #356. [Trial 173](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7423210106) witnessed two loader-data pages at `07de0000`, a Windows load of the returned word, and the next indirect CALL `07e16506 -> 07fd2198`. It did **not** witness FreePages executing or returning. Neither these addresses nor a successful result authorize the next call.

The new gate checks the actual x64 arguments and originating frames each time. UEFI 2.11 §7.2.2 (`FreePages`, printed p. 156/PDF p. 240) takes a numeric page-aligned `Memory` and a `Pages` count; no output word or map key is defined. At Windows RVA `9b1f1`, accept only a nonempty subset of the just-proved allocation; complete, prefix, interior and suffix releases are distinct. Bind the global EfiBS load (or its post-context-switch reload), `MOV RAX,[R8+30h]`, its two argument moves and `CALL RAX` to the sealed guest DXE entry. Native `RET` must restore the original call frame, nonvolatiles and flags. Check released pages against the actual DXE descriptors and prove any left/right remainder stays `EfiLoaderData`; a saved-base load at RVA `9b205` is a Windows read of the **earlier** allocation address, not a result from FreePages. Translated status, sign test, conditional branch and successor are distinct observations. A set argument register or static disassembly is not one.

If Windows calls its allocation wrapper again at RVA `9b239`, the bound `+28h` call must request `AllocateAddress`, `EfiLoaderData`, the observed nonzero count and an authenticated address word wholly within the released range. The original allocator must actually change conventional memory back to loader data before Windows can consume the result. If the observed request exceeds these bounds, stop; do not round, substitute an address or silently change allocation policy.

Only after that chain, the `+38h` GetMemoryMap retry at RVA `9b293` can use the nonstack buffer. UEFI 2.11 §7.2.3 defines byte capacity on input, bytes used on success, descriptor stride/version and current map key. The x64 fifth argument is at callee `RSP+28h` (§2.3.4.2). Recheck the complete capacity against the returned allocation and current DXE type; do not borrow the older heap receipt. Read version-1 descriptor prefixes at the returned stride; treat physical addresses as numbers, not mappings. For the original allocation, successful serialized coverage must classify every page exactly once: retained/reallocated pages loader data, released-but-not-reallocated pages conventional memory. `EFI_BUFFER_TOO_SMALL` may establish required size, not a valid key, descriptor array or kernel handoff. There is no simulated status, host mapping, callback implementation or allocation.

Evidence pairs use high:low 32-bit halves. `OWN BASE:N`, `LEFT:RIGHT`, `FREE BASE:N`, `FIX BASE:N` distinguish ownership history from requests. `ARG SITE` is the outer call until the bound indirect call actually supplies arguments. `RETURN:STEP` separates the architecturally checked DXE RET from subsequent Windows execution; `NT RET:CODE` and `BRANCH:NEXT` are later observations. `FILL #:BYTES` counts observed native fill steps and bytes separately. `STORES:VALID` distinguishes raw DXE stores from contract-validated fields (bits: size, buffer, key, stride, version). `LDR:FREEBITS` uses page 0 for bit 0 of `OWN BASE:N`; `DIV:MAP READ` distinguishes computed descriptor count from an actual Windows descriptor read. Missing rows do not establish success. Existing Windows, timer, interrupt isolation, ownership and sealed-code gates remain in force; a refusal reports the first unsupported operation, not evidence that a later service ran.

From a provisioned x64 Visual Studio developer shell, in this worktree:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_after_bound_test.c /Fo"%TEMP%\w04_aba.obj" /Fe"%TEMP%\w04_aba.exe" && "%TEMP%\w04_aba.exe"
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_free_binding_test.c /Fo"%TEMP%\w04_free.obj" /Fe"%TEMP%\w04_free.exe" && "%TEMP%\w04_free.exe"
firmware\build.cmd l1-w04-after-bound-allocation
```

Before a separately authorized boot, read back the selected boot executable in `build\hv-l1-w04-after-bound-allocation.iso`, compare to `build\L1W04ABA.EFI`, and verify the frozen W03 inputs and pins. These host controls and build are not evidence of live FreePages, reallocation, GetMemoryMap success, or Windows consuming any descriptor.

### W04: populate and consume the authenticated DXE memory map

Build `l1-w04-map-population` only for the frozen W03 guest. [Trial 174](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7423588717) on #358 observed FreePages release both pages at `07de0000`, fixed AllocateAddress return one loader-data page, and the `GetMemoryMap` retry enter DXE with this 4096-byte buffer. At `07fccffa`, stores were `1a` (buffer, stride, version), valid `0`. This did **not** establish a populated array, valid map key, native map return, or Windows descriptor use.

**Why the old guard stopped.** The pinned DxeCore image at RVA `2ffa` contains `4c 8b 15 4f 44 01 00`, `MOV R10,[RIP+1444fh]`. It is inside the reviewed CoreGetMemoryMap extent. With the observed image base `07fca000` its seven bytes span `07fccffa..07fcd000`, and its eight-byte source is the **forward-link cell** at `07fe1450` (RVA `17450`), not the code page. `w04_one_page(pc,7)` was false; the old short-circuit did not test the next page or retire the load. A previous #DB and pinned bytes are not evidence about its final byte's live mapping or the cell's contents. The new profile admits no new DXE functions or data mappings. For a split instruction wholly inside one reviewed continuous extent, it checks both endpoints' sealed text, exact reservation-backed NPT RX leaf/ancestors and executable identity translation through private guest page tables. An unreadable/NX/foreign last page is a distinct terminal before VMRUN. Native arrival at the following RIP plus the checked R10 value is a separate receipt.

**Serializer inputs.** The real count and emit passes traverse the locked `gcdm` list at RVA `17750` and `mmap` list at `17450`. Read only the current signed object, its reviewed fields at the actual access width, validated list links, the specific type-stat/lock/TPL/key globals, original arguments, native frame locals, and authenticated buffer fields. Bound traversals, inspect backward links, require tail closure and match emission order to the count pass. Do not follow a descriptor's physical address, an EFI handle or an indirect callback. The original native code emits, merges and compacts descriptors; no map entries, keys or return codes are created by the monitor.

**Serializer outputs.** UEFI 2.11 §7.2.3 (printed pp. 156–160; PDF sheets 240–244) defines the input byte capacity, returned byte size, current map key, and how to walk the returned array using `DescriptorSize`. For this pinned implementation, native stores give a 48-byte stride and descriptor version 1. The 40-byte standard prefix contains five meaningful fields; neither C padding nor vendor padding is a field. Initial REP clear counts as a raw buffer store, never proof of a descriptor. The guard compares native scalar field stores with the pre-instruction value, tracks the bytes actually retired by REP moves in the hardware direction, and transfers their provenance during overlap/compaction. At successful RET, every meaningful byte of every returned prefix must have been written. Check nonzero page counts, aligned nonwrapping physical/virtual intervals and disjoint physical ranges even in an unsorted map. The original allocation bitmap must also match: for the measured input shape this would mean bit 0 loader data and bit 1 still conventional; determine both from this run, never from Trial 174. `EFI_BUFFER_TOO_SMALL` validates only required size. On other errors or failed audit, raw stores and any observed EFI status remain separate from ABI-valid outputs.

**Windows consumption.** A returned buffer and even a native successful `RET` are not a descriptor read. Record the actual resumed instruction, status translation/branch and size ÷ stride, then bind original MOVUPS/MOVSD loads and stores to the live array, destination XMM lane and caller's exact 40-byte stack copy. A subsequent 32-bit Type load (RVA `9b3d9`) uses the stack copy, not the map directly. A vector store, an arbitrary read inside the input capacity or a numeric PhysicalStart value cannot establish this. Continue ordinary execution through the existing gates; the next actual request can still be unsupported.

`CROSS:LAST` gives inclusive instruction endpoints. In `PAGES:WALK` the high half has three completed checks per page (text/NPT/private walk); `3f` proves both pages, not retirement. `HEAD:AFTER` and `CELL:FLINK` distinguish the native load's RIP/post-RIP and sampled list cell/value. `LIST:VISITS` is source validation; `LIST RETIRED` counts matched post-instruction GPR receipts. `SOURCE PC:N` / `SOURCE EA` name the last checked source; `CURRENT EA` is the native instruction's probed operand. `WRITES:FORM` is retired scalar field writes versus complete audited descriptors. `STORES:VALID` qualifies **every** raw size/key/stride/version row; a zero valid mask is not EFI success. `MISSING OFF` is a missing authored byte; `RANGE PAIR` contains implicated zero-based descriptor indices. In the success view, `TYPE LOAD:EA`, `INDEX:WIDTH`, `COPY PC:EA`, and `USE PC:VALUE` distinguish direct vector load (width in bytes), stack store, and later scalar use. Absent evidence is not a zero-valued observation.

From the provisioned x64 Visual Studio developer shell:

```bat
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_population_test.c /Fo"%TEMP%\w04_pop.obj" /Fe"%TEMP%\w04_pop.exe" && "%TEMP%\w04_pop.exe"
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_population_owner_test.c /Fo"%TEMP%\w04_pop_owner.obj" /Fe"%TEMP%\w04_pop_owner.exe" && "%TEMP%\w04_pop_owner.exe"
cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_population_windows_test.c /Fo"%TEMP%\w04_pop_win.obj" /Fe"%TEMP%\w04_pop_win.exe" && "%TEMP%\w04_pop_win.exe"
firmware\build.cmd l1-w04-map-population
```

Before a separately authorized boot, compare the selected EFI from `build\hv-l1-w04-map-population.iso` with `build\L1W04POP.EFI` and verify all three frozen W03 guest inputs in the image. The profile selects the same legacy diagnostic toolchain as #358, not a build-mode change. Host controls are not guest boot evidence.

### W04: distinguish a full call tracker from a refused stack slot

[Trial 175](https://github.com/kuro1337WStuff/hv/issues/219#issuecomment-7424000999) stopped before a Windows call. Build `firmware\build.cmd l1-w04-map-call-edge` with the same private W03 inputs. The monitor still stops at the original guard. It neither adds a ninth frame nor executes the refused call. No new firmware service or Windows milestone is implied.

The operand check already rejects an invalid push slot before reaching the stage guard. That makes a full tracker the expected explanation for trial 175, **not** a measured frame count. At a refused call the diagnostic replaces the map pane. Read pairs as high:low, 32 bits each:

- `AT:BLOCKERS` high half 1 means the operand check stopped execution (use the terminal reason); 2 means the stage call guard did. In the low half bit 0 means no tracker space, bit 1 an invalid stack slot. `2:1` would distinguish a full tracker with a valid slot from `1:3`, an earlier refusal with both conditions present.
- `PUSH SLOT` is the proposed address. `STACK PROOF = 1` means the original stack page was independently checked for a writable identity mapping and private backing. A valid slot is on that page. No store was observed.
- `FRAME:RET` lists tracked stack addresses and return PCs oldest first. `DEPTH:MATCH` gives total depth and the number of consecutive return words matching from the oldest frame. With no stack proof, no words are compared.
- `REL32 DEST` and `IN TEXT` describe a direct target, not a transfer. `MAP N:COPY` separates the number of returned descriptors from completed prefix copies. `SERVICE OFF` remains the previous EFI observation.

From an x64 Visual Studio developer shell, run `cl /nologo /TC /std:c11 /W4 /WX lab\tests\w04_call_stop_test.c /Fo"%TEMP%\w04_stop.obj" /Fe"%TEMP%\w04_stop.exe" && "%TEMP%\w04_stop.exe"`. Before considering a bench run, verify the selected `BOOTX64.EFI` against `build\L1W04MCE.EFI` and the three guest files against their frozen inputs. Only a fresh guest capture can distinguish the actual stop from an earlier divergence.
