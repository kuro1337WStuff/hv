# Benchmark ledger · hvbench records

One row per `hvbench` record, newest last. It tracks how many exits the stock hypervisor takes, from the first baseline through every change made to reduce them.

**Exit counts are the tracked quantity.** They say which guest operations leave the guest and how often, and that does not depend on the outer hypervisor the bench runs under. Times are shown in each record. On the nested bench they are mostly the outer hypervisor's cost of emulating VMRUN and `#VMEXIT`, and they are not comparable to bare metal.

This ledger is separate from the [matched benchmark ledger](reports/benchmark-ledger.svg) of [133](trials/133.md), which compares elapsed times of matched boot cohorts and has no eligible cohort yet.

## How to read a row

- **Exits to C** and **CR8 in stub** are whole-run counts of the profile pass, from the first guest entry to the end of the benchmark, read from the serial end table. They are dominated by boot and logon and move with the length of the boot.
- **CR8 in stub** counts CR8 reads and writes that the entry stub retired without reaching C. They are in no EXITCODE row.
- **The workload columns** are exits per operation in the profile pass, written as *exits to C + CR8 exits in the stub*. They include whatever else ran in the workload's window.
- A change record names the previous row as its baseline. Its **Change** cell says what differs in the hypervisor; everything else in the procedure stays the same.
- Artifacts of record NNN are in `reports/hvbench/NNN/`: the three figures and the CSV files, with the file names the tools gave them.

## Records

| Record | Date | Commit | Change against the previous row | Exits to C | CR8 in stub | `cpuid_leaf0` | `syscall_nt_query_process` | `mem_first_touch_4k` | `qpc_read` | `rdtsc_lfence` | Figures |
|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| [231](trials/231.md) | 2026-12-18 | `ce352ad` | baseline | 7,552,417 | 60,340,017 | 1.132 + 0.226 | 0.006 + 3.997 | 0.561 + 4.037 | 1.214 + 1.587 | 1.114 + 0.120 | [7](reports/hvbench/231/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/231/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/231/guest-exit-cost.vmware-nested.svg) |
| [232](trials/232.md) | 2026-12-18 | `ce352ad` | repeat of 231, same binaries | no profile pass (stopped) | — | — | — | — | — | — | none |
| [233](trials/233.md) | 2026-12-18 | `ffa1e95` | against 231: guest `#PF`, `#BP` and `#OF` no longer intercepted | 6,581,230 | 61,336,389 | 1.134 + 0.354 | 0.021 + 4.056 | 0.361 + 2.956 | 1.171 + 1.311 | 1.146 + 0.482 | [7](reports/hvbench/233/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/233/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/233/guest-exit-cost.vmware-nested.svg) |
| [235](trials/235.md) | 2026-12-18 | `cb43e39` | against 231: CR8 not intercepted (virtual TPR). Does not contain the change of 233 | 5,345,082 | 0 | 1.100 + 0 | 0.000 + 0 | 0.220 + 0 | 1.183 + 0 | 1.102 + 0 | [7](reports/hvbench/235/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/235/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/235/guest-exit-cost.vmware-nested.svg) |
| [238](trials/238.md) | 2026-12-18 | `f2d695b` | against 231: 233 and 235 together, with the shadow fix and reproducible build | 4,551,832 | 0 | 1.126 + 0 | 0.000148 + 0 | 0.122 + 0 | 1.094 + 0 | 1.105 + 0 | [7](reports/hvbench/238/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/238/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/238/guest-exit-cost.vmware-nested.svg) |
| [239](trials/239.md) | 2026-12-18 | `5154ffc` | against 238: quiet `release` and `bench` builds | 4,502,586 | 0 | 1.087 + 0 | 0.000547 + 0 | 0.118 + 0 | 1.090 + 0 | 1.091 + 0 | [7](reports/hvbench/239/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/239/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/239/guest-exit-cost.vmware-nested.svg) |
| [240](trials/240.md) | 2026-12-18 | `d283849` | expanded workload baseline, #424 | 5,241,868 | 0 | 1.107 + 0 | 0.000025 + 0 | 0.119 + 0 | 1.089 + 0 | 1.091 + 0 | [7](reports/hvbench/240/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/240/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/240/guest-exit-cost.vmware-nested.svg) |
| [241](trials/241.md) | 2026-12-18 | `07d7dcf` | against 240: one clock sample per RDTSC exit, #430 | 5,196,783 | 0 | 1.092 + 0 | 0.000238 + 0 | 0.122 + 0 | 1.092 + 0 | 1.090 + 0 | [7](reports/hvbench/241/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/241/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/241/guest-exit-cost.vmware-nested.svg) |
| [242](trials/242.md) | 2026-12-18 | `d283849` | return to the original #424 build, repeat 2 | 5,170,354 | 0 | 1.094 + 0 | 0.000025 + 0 | 0.118 + 0 | 1.092 + 0 | 1.119 + 0 | [7](reports/hvbench/242/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/242/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/242/guest-exit-cost.vmware-nested.svg) |
| [243](trials/243.md) | 2026-12-18 | `07d7dcf` | against 242: one clock sample per RDTSC exit, #430 | 5,076,261 | 0 | 1.088 + 0 | 0.000025 + 0 | 0.117 + 0 | 1.090 + 0 | 1.083 + 0 | [7](reports/hvbench/243/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/243/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/243/guest-exit-cost.vmware-nested.svg) |
| [244](trials/244.md) | 2026-12-18 | `d283849` | return to the original #424 build, repeat 3 | 5,192,900 | 0 | 1.088 + 0 | 0.000025 + 0 | 0.118 + 0 | 1.091 + 0 | 1.122 + 0 | [7](reports/hvbench/244/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/244/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/244/guest-exit-cost.vmware-nested.svg) |
| [245](trials/245.md) | 2026-12-18 | `07d7dcf` | against 244: one clock sample per RDTSC exit, #430 | 5,087,808 | 0 | 1.115 + 0 | 0.000025 + 0 | 0.117 + 0 | 1.090 + 0 | 1.086 + 0 | [7](reports/hvbench/245/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/245/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/245/guest-exit-cost.vmware-nested.svg) |
| [246](trials/246.md) | 2026-12-18 | `d283849` | return to the original #424 build, repeat 4 | 5,037,189 | 0 | 1.115 + 0 | 0.000154 + 0 | 0.121 + 0 | 1.088 + 0 | 1.092 + 0 | [7](reports/hvbench/246/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/246/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/246/guest-exit-cost.vmware-nested.svg) |
| [247](trials/247.md) | 2026-12-19 | `07d7dcf` | against 246: one clock sample per RDTSC exit, #430 | 5,138,467 | 0 | 1.089 + 0 | 0.000025 + 0 | 0.121 + 0 | 1.088 + 0 | 1.096 + 0 | [7](reports/hvbench/247/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/247/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/247/guest-exit-cost.vmware-nested.svg) |
| [248](trials/248.md) | 2026-12-19 | `d283849` | return to the original #424 build, repeat 5 | 5,224,006 | 0 | 1.088 + 0 | 0.000138 + 0 | 0.116 + 0 | 1.088 + 0 | 1.093 + 0 | [7](reports/hvbench/248/guest-benchmark.vmware-nested.svg) · [8](reports/hvbench/248/guest-benchmark-20261026.vmware-nested.svg) · [9](reports/hvbench/248/guest-exit-cost.vmware-nested.svg) |

All rows so far: VMware Workstation nested bench, one vCPU, one boot per arm.

## Notes on rows

- **239:** the timing run logged 11 lines, the profile run 433. The latter counted 57,344 CPUID exits in 57,344 leaf 0 operations and 2,009 exits of other kinds in 3,670,016 system calls. Same guest program source as 238, different builds. No timing comparison.

- **238:** no 08h, 18h or 4Eh row in the Windows profile. The system-call window held 544 exits for 3,670,016 calls; the leaf 0 control held 57,348 CPUID exits for 57,344 operations. Draft [#419](https://github.com/kuro1337WStuff/hv/pull/419), not on `main` when recorded. Busy host, one vCPU under the hypervisor versus four in the control; no timing claim.

- **235:** baseline 231; the branch starts from the revision 231 measured. No CR8 exit is left: 60,340,017 in the stub and 538,280 reaching C in 231, none here. A system call went from 3.997 exits to none. The run reached the end of the benchmark at 56.5 s of the reference clock instead of 164.7 s. Rows the change does not touch moved too (IOIO, RDTSC and MSR lower, HLT exits new) and are not explained. The host was not quiet. Draft [#419](https://github.com/kuro1337WStuff/hv/pull/419), not on `main` when the record was written.
- **233:** baseline 231. The 4Eh row, 790,680 exits in 231, is absent; exits to C are down 12.9 %. Host ticks did not fall (226.66 × 10⁹ to 248.51 × 10⁹), with the cost per exit of untouched rows up several-fold; the host was not quiet during the pair. Draft [#415](https://github.com/kuro1337WStuff/hv/pull/415), not on `main` when the record was written.
- **232:** the control and the timing pass repeated; the profile-on image stopped before logon on a refused nested page fault, so the row has no exit counts and no figures. Its timing-pass CSV files are in `reports/hvbench/232/`. The record compares its times with 231's. The stop is reproduced in a fixture and a fix is in review in [234](trials/234.md).
