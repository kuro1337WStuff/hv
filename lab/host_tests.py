"""Run every host test under lab/tests that needs no staged input, and those of
the run loop (STAGED) where their staged inputs are there.

The hosted checks and local use share this runner. From an x64 MSVC developer
prompt, run `python lab\\host_tests.py`. Besides `cl`, `ml64`, `dumpbin`,
`powershell.exe`, the packages in firmware/pack-requirements.txt, and
capstone==5.0.7 and unicorn==2.1.4, it needs git on PATH, Python 3.12 or
later and about 3.9 GB of free temporary space (check_optical_replay.py writes
an ISO-sized file there).

It builds each test into a temporary directory, runs it from the repository
root and prints one line per test. Some tests write their own files under
build/. Several tests run at a time, `--jobs N` of them (default: one per
processor, at most 8). The lines come in the same order for every N. A test that
reads what another one writes is in AFTER; no two others may share a file. A test
in ALONE starts when all the others have ended, and nothing runs beside it.

Every file under lab/tests must be in one of its lists unless it is a header,
assembly or data file (`.h`, `.asm`, `.json`); a file in none, or a listed file
that is gone, fails the run. Add a new test to a list; put it in STAGED or, with
its reason, in NOT_RUN only if it needs input that a clean checkout lacks. A
STAGED test runs in every build listed there when all its inputs exist, and is
printed as not run, with what is missing, otherwise. Build variants
come from HOST_CASES and INVALID_CASES in lab/tests/stock_image_strings_test.py,
the table its `--matrix` runs. For stock_image_strings_test.py it also calls
refused_cases(), the refused build arguments that --matrix checks and that need
no staged input.

Cases a unittest skips are counted on the test's line and in the last line;
they do not fail the run.

Exit 77 from stock_xstate_test means this processor was refused admission: it
is reported as refused, not as a pass, and it does not fail the run.

Exit status: 0 if all ran tests passed; 1 if a test failed or did not build,
or the lists and lab/tests disagree; 2 if the MSVC tools are not on PATH or the
arguments are wrong.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import contextlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import traceback

ROOT = Path(__file__).resolve().parents[1]
TESTS = ROOT / 'lab' / 'tests'
BUILD = ROOT / 'build'

sys.dont_write_bytecode = True
sys.path.insert(0, str(TESTS))
from stock_image_strings_test import HOST_CASES, INVALID_CASES, refused_cases  # noqa: E402  (--matrix runs these too)

# cl /std:c11 /O2 /W4 /WX, one program, run without arguments.
C_O2 = """amd_vi_ivrs com_pm1_scalar_io exit_budget fexit_fixture fp_cold
ip_acpi ip_acpi_without ip_admit ip_alike ip_apic_store ip_clock ip_cost ip_cost_run ip_event ip_exit ip_fixture_delivery ip_fixture_smp ip_gate ip_image ip_log ip_log_pci ip_look ip_look_boot ip_look_iommu ip_look_link ip_look_net ip_look_page ip_look_shut ip_look_smbios ip_mov_store ip_pci_hide ip_pci_way ip_port ip_reset ip_screen ip_smp ip_start_page
ip_debug ip_fixture_breakpoint ip_fixture_call ip_fixture_call_run ip_fixture_serial ip_fixture_serial_run ip_fixture_track ip_fixture_track_run ip_fixture_trap ip_fixture_trap_run ip_fixture_view ip_listen ip_order ip_orders ip_state ip_tables ip_uart
 ip_calls ip_copy ip_copying ip_fixture_copy_run ip_serial ip_track ip_track_roots ip_tracking ip_trap ip_trap_calls ip_trap_parts ip_trapping ip_view ip_volume ip_walk ip_watch
 ip_fixture_aml ip_shut ip_shut_moves ip_shut_port ip_shut_record
 ip_shut_alone
linux_acpi_layout nested_npt nested_reflect nested_svm nested_vmcb optical_discovery optical_read10
ip_fixture_packets ip_hmac ip_link ip_link_card ip_link_file ip_link_in ip_link_port ip_iommu_map ip_iommu_port ip_iommu_start ip_iommu_take
ip_net_82574 ip_net_above ip_net_aqtion ip_net_guest ip_outside ip_outside_run ip_packets ip_random ip_udp
ip_link_out optical_select page_fixture_entry pit_channel2 pit_quick pit_shared pit_uart_pic platform_clock platform_s5 platform_s5_tx
power_event power_request power_sci power_tables q35_rtc shared_sci_pic stock_apstart stock_board_lock stock_clock
stock_clock_fault stock_cpu_exit
stock_diag_scope stock_disk_stop stock_dram_npt stock_dxe_state stock_event stock_exit_cpuid
stock_exit_dispatch stock_exit_handlers stock_exit_ioio stock_exit_msr stock_exit_policy stock_exit_profile stock_exit_table
stock_firmware_image stock_forced_exit stock_forced_exit_setup
stock_hypercall stock_ioapic_route stock_kick stock_machine_end stock_memory_type stock_npf_repeat stock_npt_fault stock_npt_invalidate stock_npt_paths stock_npt_plan
stock_pei_ports stock_port_exit stock_scanout stock_smp_admit stock_smp_host stock_smp_ipi stock_smp_madt
stock_smp_npt stock_smp_tramp stock_smp_wait stock_step_trap stock_tsc_probe stock_vcpu_layout stock_vcpu_wait
stock_xapic uart16450 ip_map""".split()
# The documented command of these has no /O2.
C_PLAIN = """fetch_walk fixed_npt guest_tx_capture guest_uefi_map legacy_com legacy_elcr outer_nvme
ovmf_flash pic8259 pit_cycle_clock pit_fallback pit_periodic pit_pic q35_low_ram sha256 stock_acpi
stock_ahci_lost""".split()
# Names above are without the `_test.c` suffix.
PY_SCRIPTS = ['smp_fixture_replay', 'smp_stress_replay', 'stock_forced_exit_entry_test', 'stock_kick_entry_test',
              'stock_smp_entry_test', 'stock_status_records_test', 'w01_host_gdt_test', 'w01_media_test']
PY_MODULES = """guest_tx_evidence_test hv_plan_test hvorder_test inspect_exec_layout_test install_content_witness_test
install_udf_extent_test inventory_compare_test paired_boot_evidence_test plan_cards_test plant_marker_test userprobe_log_test
hvlink_test make_cd_test
net_echo_test trap_parts_test
verify_initramfs_test win_core_inventory_test winpe_optical_test winpe_storage_test""".split()
POWERSHELL = ['lane_preflight_test', 'stage_identity_test']
NOT_RUN = {
    'hv_boot_recovery_test.c': 'needs the EDK II headers under build/tools',
    'hv_handoff_test.c': 'needs the EDK II headers under build/tools',
    'loader_reservation_scope_test.c': 'needs the EDK II headers under build/tools',
    'stock_dram_reservation_test.c': 'needs the EDK II headers under build/tools',
    'entry_guard_test.c': 'needs the staged Linux inputs',
    'linux_entry_test.c': 'needs the staged Linux inputs',
    'linux_final_inputs_test.c': 'needs the staged Linux inputs',
    'linux_layout_test.c': 'needs the staged Linux inputs',
    'stock_pei_layout_test.py': 'needs the staged W01 firmware under build/w01',
    'stock_pei_shadow_replay.py': 'needs the staged W01 firmware under build/w01 and pefile',
    'stock_pei_sizing_replay.py': 'needs the staged W01 firmware under build/w01 and cffi',
    'stock_sec_entry_replay.py': 'needs the staged W01 firmware under build/w01',
    'reproducible_image_test.py': 'builds images: needs build/tools and the staged inputs',
    'journal_gate.py': 'not a test: the Journal gate workflow runs it on a pull request event',
}

# Tests of the run loop and the bring-up on the firmware's own headers. Each: the inputs it needs and the
# defines of every build to run. The EDK II headers and the W01 firmware with its pin are staged by hand;
# `firmware\build.cmd l1-stock-uefi debug` writes stock_pei_pins.h.
EDK2 = 'build/tools/edk2/MdePkg/Include'
HARNESS = (EDK2, 'build/w01_pin.h', 'build/stock-uefi-debug/stock_pei_pins.h')
RELEASE = '/DHV_BUILD_DEBUG=0'
FORCED = ('/DHV_FORCED_EXIT=1', f'{RELEASE} /DHV_FORCED_EXIT=1')
STAGED = {
    'stock_board_join_test.c': (HARNESS, ('', '/DHV_OUTER_NVME', '/DHV_OUTER_NVME /DHV_FORCED_EXIT=1')),
    'stock_board_stop_test.c': (HARNESS, ('', RELEASE, *FORCED)),
    'stock_run_loop_test.c': (HARNESS, ('', RELEASE)),
    'stock_svm_ud_test.c': (HARNESS, ('', RELEASE)),
    'stock_run_join_test.c': (HARNESS, ('', RELEASE, *FORCED)),
    'stock_run_launch_test.c': ((*HARNESS, 'build/w01'), ('', RELEASE, FORCED[0])),
    'stock_run_interleave_test.c': (HARNESS, ('', FORCED[0])),
    'stock_run_vcpu1_test.c': (HARNESS, ('', RELEASE, *FORCED)),
    # Seven are the fault images: only the third of HV_FAULT_SMP reaches the check for a stale epoch.
    'stock_run_smp_test.c': (HARNESS, ('', RELEASE, '/DHV_APSTART_OBSERVE=1',
                                       '/DHV_FAULT_SMP=1', '/DHV_FAULT_SMP=2', '/DHV_FAULT_SMP=3',
                                       '/DHV_FAULT_SMP=4', '/DHV_FAULT_SMP=5', '/DHV_FAULT_SMP=6',
                                       '/DHV_FAULT_REG=1', '/DHV_FAULT_CLOCK=2', *FORCED,
                                       # A board without the diagnostic wire, as a product image is.
                                       '/DHV_WIRE=0 /DHV_FORCED_EXIT=1', f'/DHV_WIRE=0 {RELEASE}')),
    'stock_smp_join_test.c': ((EDK2,), ('', '/DHV_STOCK_SMP=1')),
    'ip_port_take_test.c': ((EDK2,), ('', '/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=1 /DHV_IP_LINK_START=2',
                                      '/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0200 /DHV_IP_LINK=2 /DHV_IP_LINK_START=3')),
    'ip_net_echo_test.c': ((EDK2,), ('/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1 /DHV_IP_NET=1',
                                     '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1 /DHV_IP_NET=2',
                                     '/DHV_INPLACE=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1 /DHV_IP_NET=4')),
    'ip_fixture_iommu_test.c': ((EDK2,), ('', '/DHV_UNIT_SHOTS=1')),
    'ip_ivrs_test.c': ((EDK2,), ('',)),
    'ip_ask_cpu_test.c': ((EDK2,), ('/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_ASK_CPU=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1',
                                    # The negative, which changes one answer.
                                    '/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_ASK_CPU=2 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1')),
    'ip_ask_test.c': ((EDK2,), ('/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1',
                                # The negative, which leaves one processor in x2APIC mode.
                                '/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_IOMMU=7 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1')),
    'ip_shut_start_test.c': ((EDK2,), ('', '/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DHV_IP_PACKETS=1',
                                       '/DHV_INPLACE=1 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 /DHV_IP_PACKETS=1 '
                                       '/DHV_IP_IOMMU=4')),
    'ip_loader_test.c': ((EDK2,), ('/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_HIDE_CLASS=0x0403 /DHV_IP_LINK=1 '
                                   '/DHV_IP_LINK_SHARED=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1',
                                   '/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 '
                                   '/DHV_IP_PACKETS=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1',
                                   '/DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_PORT_ID=0x10d38086 /DHV_IP_LINK=1 '
                                   '/DHV_IP_PACKETS=1 /DHV_IP_IOMMU=4 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1')),
    'ip_loader_link_test.py': ((EDK2,), ('',)),
    'stock_vcpu_cold_test.c': (HARNESS, ('', '/DHV_FORCED_EXIT=1')),
    'stock_vcpu_init_test.c': (HARNESS, ('',)),
    'stock_vcpu_state_test.c': (HARNESS, ('', '/DHV_FORCED_EXIT=1')),
    'stock_tsc_probe_loop_test.c': (HARNESS, ('/DHV_TSC_PROBE=1', '/DHV_TSC_PROBE=1 /DHV_FORCED_EXIT=1')),
    'stock_tsc_probe_smp_test.c': (HARNESS, ('/DHV_TSC_PROBE=1 /DHV_STOCK_SMP=1',)),
    'stock_forced_exit_loop_test.c': (HARNESS, (*FORCED, '/DHV_WIRE=0 /DHV_FORCED_EXIT=1')),
    'fexit_fixture_loop_test.c': (HARNESS, ('/DHV_FEXIT_EVENTS=1 /DHV_FORCED_EXIT=1', '/DHV_FEXIT_EVENTS=2 /DHV_FORCED_EXIT=1',
                                              '/DHV_FEXIT_EVENTS=3 /DHV_FORCED_EXIT=1')),
}
STAGED_INCLUDES = ['/Ibuild\\tools\\edk2\\MdePkg\\Include', '/Ibuild\\tools\\edk2\\MdePkg\\Include\\X64',
                   '/Ibuild\\stock-uefi-debug']

# Parts of a test that runs here and passes without them.
PART_NOT_RUN = {'ip_look_test.c': 'its object and image checks need `build.cmd inplace look` in this tree',
                'stock_dram_npt_test.c':
                'check_split_fetch, check_shadow_view and check_xip need the staged W01 firmware under build/w01',
                'stock_firmware_image_test.c':
                'the /DSTOCK_STAGED_PINS build needs a built stock_pei_pins.h and the staged W01 firmware under build/w01',
                'stock_image_strings_test.py':
                'the image builds of --matrix need build/tools and the staged inputs'}
SUPPORT_SUFFIXES = {'.h', '.asm', '.json'}
# Python 3.14 can colour unittest's summary; the skip count is read from plain text.
CHILD_ENV = {**os.environ, 'PYTHON_COLORS': '0'}

CL = ['cl', '/nologo', '/std:c11', '/O2', '/W4', '/WX', '/TC']
CL_PLAIN = ['cl', '/nologo', '/std:c11', '/W4', '/WX', '/TC']
EVENT_GUEST = ROOT / 'firmware' / 'event_guest.asm'
NESTED_GUEST = ROOT / 'firmware' / 'nested_guest.asm'
STAGED_GUEST = {'stock_tsc_probe_loop_test.c': ROOT / 'firmware' / 'tsc_probe_guest.asm',
                'fexit_fixture_loop_test.c': ROOT / 'firmware' / 'fexit_guest.asm'}
XSTATE_ASM = ROOT / 'lab' / 'tests' / 'stock_xstate_roundtrip.asm'
FORCED_EXIT_ASM = ROOT / 'firmware' / 'stock_forced_exit.asm'
IP_MSR_ACCESS_ASM = ROOT / 'firmware' / 'ip_msr_access.asm'
IP_ASK_CPU_ASM = ROOT / 'firmware' / 'ip_ask_cpu.asm'
OPTICAL_REPLAY_SOURCE = 'optical_read10_replay.c'

# Tests that wait for threads of their own with bounds in milliseconds: other tests beside them make them fail.
ALONE = ('hvbench_wire_test.c',)
# Each test here reads a file that the other one writes, and runs after it.
AFTER = {
    'event_fixture_replay.py': 'event_fixture_test.c',
    'event_fixture_sti_replay.py': 'stock_lazy_shadow_test.c',
    'stock_smp_tramp_disasm_test.py': 'stock_smp_tramp_test.c',
    'stock_smp_tramp_emu_test.py': 'stock_smp_tramp_test.c',
    'ip_start_page_emu_test.py': 'ip_start_page_test.c',
}
# The longest test: started first, so that the others run beside it.
LONGEST = 'smp_fixture_replay.py'

passed = refused = failed = skipped = 0
here = threading.local()  # .result: what the test on this thread reported


TIMEOUT = 600  # seconds for one command


def sh(cmd):
    """Run one command: (exit code, its output, None), or (None, output, why) if it did not start or end."""
    try:
        p = subprocess.Popen(cmd, cwd=ROOT, env=CHILD_ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, errors='replace')
    except OSError as e:
        return None, '', str(e)
    with p:
        try:
            out, _ = p.communicate(timeout=TIMEOUT)
            return p.returncode, out, None
        except subprocess.TimeoutExpired:
            # With its own processes: they hold the pipe open, and reading it would wait for them.
            subprocess.run(['taskkill', '/t', '/f', '/pid', str(p.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            return None, p.communicate()[0], 'timed out'


def ok_run(cmd, what):
    rc, out, err = sh(cmd)
    if err:
        return '%s: %s' % (what, err), out
    if rc != 0:
        return '%s exited %s' % (what, rc), out
    return None, out


def compile_cl(src, exe, extra=(), objs=(), cl=CL):
    obj = exe.with_suffix('.obj')
    cmd = list(cl) + list(extra) + [str(src), '/Fo' + str(obj), '/Fe' + str(exe)]
    if objs:
        cmd += ['/link'] + [str(o) for o in objs]
    return ok_run(cmd, 'build')


def assemble(asm, obj):
    return ok_run(['ml64', '/nologo', '/c', '/Ifirmware', '/Fo' + str(obj), str(asm)], 'assemble')


built = set()


def build_and_run(name, tmp, cl=CL, objs=(), args=()):
    """Build and run lab/tests/<name> plain and in each variant; return (failure, output, plain exe)."""
    stem = name[:-len('_test.c')]
    built.add(stem)
    plain = tmp / (stem + '-0.exe')
    cases = [''] + [flags for case, flags in HOST_CASES if case == stem and flags]
    out = ''
    for i, flags in enumerate(cases):
        exe = tmp / ('%s-%d.exe' % (stem, i))
        msg, out = compile_cl(TESTS / name, exe, extra=flags.split(), objs=objs, cl=cl)
        if msg is None:
            msg, out = ok_run([str(exe), *args], 'run')
        if msg is not None:
            return (msg + ' with ' + flags if flags else msg), out, plain
    return None, out, plain


def last_line(text):
    lines = text.splitlines()
    return lines[-1] if lines else ''


def report(name, status, detail='', output='', cases_skipped=0):
    """Keep the result of the test that runs on this thread. A test calls this
    or finish() once, as its last step."""
    here.result = (name, status, detail, output, cases_skipped)


def finish(name, msg, out):
    if msg is None:
        count = sum(int(n) for n in re.findall(r'^OK \([^)\n]*skipped=(\d+)', out, re.M))
        report(name, 'ok', '%d cases skipped' % count if count else '', cases_skipped=count)
    else:
        report(name, 'FAIL', msg, out)


def show(name, status, detail, output, cases_skipped, to):
    """Count one result and print it to `to`."""
    global passed, refused, failed, skipped
    skipped += cases_skipped
    if status == 'ok':
        passed += 1
        print('%-8s%s' % ('ok', name) + (' (%s)' % detail if detail else ''), file=to, flush=True)
    elif status == 'refused':
        refused += 1
        print('%-8s%s: %s' % ('refused', name, detail), file=to, flush=True)
    else:
        failed += 1
        print('%-8s%s: %s' % ('FAIL', name, detail), file=to, flush=True)
        for line in output.splitlines()[-20:]:
            print('    ' + line, file=to, flush=True)


def run_all(tests, workers):
    """Run `tests`, a list of (name, function, arguments), `workers` at a time and show their results in
    the order of the list. A test in AFTER must stand behind the one it needs: workers take the tests in
    that order, so the one waited for has always been taken before. LONGEST needs none. Those in ALONE are
    taken last, and each waits for all taken before it. A test function that raises has failed; the others
    go on."""
    futures = {}

    def run(before, name, function, args):
        for future in before:
            future.result()
        if name in AFTER:
            futures[AFTER[name]].result()
        here.result = None
        try:
            function(name, *args)
        except BaseException as e:  # SystemExit too: it would end the runner with the test's own code
            return name, 'FAIL', 'raised ' + repr(e), traceback.format_exc(), 0
        return here.result or (name, 'FAIL', 'reported no result', '', 0)

    order = [name for name, _, _ in tests]
    twice = sorted({name for name in order if order.count(name) > 1})
    if twice:
        raise SystemExit('in two lists: ' + ', '.join(twice))
    for name, needed in AFTER.items():
        if name in order and needed not in order[:order.index(name)]:
            raise SystemExit('%s must run after %s' % (name, needed))
        if needed in ALONE and name not in ALONE:
            raise SystemExit('%s cannot run after %s, which runs last' % (name, needed))
    to = sys.stdout  # test_image_strings redirects sys.stdout while others are shown
    with ThreadPoolExecutor(workers) as pool:
        try:
            for test in sorted(tests, key=lambda test: (test[0] in ALONE, test[0] != LONGEST)):
                before = list(futures.values()) if test[0] in ALONE else []
                futures[test[0]] = pool.submit(run, before, *test)
            for name in order:
                show(*futures[name].result(), to)
        except BaseException:  # Ctrl+C: do not start the tests that still wait
            pool.shutdown(wait=False, cancel_futures=True)
            raise


def test_c(name, tmp, cl):
    msg, out, _ = build_and_run(name, tmp, cl)
    finish(name, msg, out)


def test_hv_config(name, tmp):
    msg, out, _ = build_and_run(name, tmp)
    if msg is not None:
        finish(name, msg, out)
        return
    for i, (flags, text) in enumerate(INVALID_CASES):
        rc, out, err = sh(['cl', '/nologo', '/std:c11', '/c', *flags.split(), str(TESTS / name),
                           '/Fo' + str(tmp / ('hv_config-reject-%d.obj' % i))])
        if err or rc == 0 or text not in out:
            report(name, 'FAIL', 'hv_config.h did not refuse ' + flags, out)
            return
    report(name, 'ok')


def test_amd_vi_firmware_flags(name, tmp):
    src = TESTS / name
    for opt in ('/O1', '/O2'):
        obj = tmp / ('amd_vi_firmware_flags-' + opt[1:] + '.obj')
        cmd = ['cl', '/nologo', '/c', '/TC', '/std:c11', opt, '/GS-', '/Zl', '/W4', '/WX',
               str(src), '/Fo' + str(obj)]
        msg, out = ok_run(cmd, 'compile')
        if msg is None:
            msg, out = ok_run(['dumpbin', '/nologo', '/symbols', str(obj)], 'dumpbin')
        if msg is not None:
            report(name, 'FAIL', msg, out)
            return
        if any('UNDEF' in line and 'External' in line and '__ImageBase' not in line
               for line in out.splitlines()):
            report(name, 'FAIL', 'undefined external in ' + opt + ' build', out)
            return
    report(name, 'ok')


def run_event_steps(name, tmp, image):
    src = TESTS / name
    guest_obj = tmp / (Path(name).stem + '-guest.obj')
    msg, out = assemble(EVENT_GUEST, guest_obj)
    if msg is None:
        msg, out, _ = build_and_run(name, tmp)
    if msg is None:
        exe = tmp / (Path(name).stem + '-blob.exe')
        msg, out = compile_cl(src, exe, extra=['/DEVENT_FIXTURE_BLOB'], objs=[guest_obj])
    if msg is None:
        msg, out = ok_run([str(exe)], 'run')
    if msg is None:
        msg, out = ok_run([str(exe), '--image', str(image)], 'run --image')
    finish(name, msg, out)


def test_event_fixture(name, tmp):
    run_event_steps(name, tmp, tmp / 'event_fixture.img')


def test_stock_lazy_shadow(name, tmp):
    run_event_steps(name, tmp, tmp / 'event_fixture_sti.img')


def test_replay(name, tmp, image):
    if not image.exists():
        report(name, 'FAIL', 'no image')
        return
    msg, out = ok_run([sys.executable, '-B', str(TESTS / name), str(image)], 'run')
    finish(name, msg, out)


def test_event_fixture_replay(name, tmp):
    test_replay(name, tmp, tmp / 'event_fixture.img')


def test_event_fixture_sti_replay(name, tmp):
    test_replay(name, tmp, tmp / 'event_fixture_sti.img')


def test_nested_fixture(name, tmp):
    obj = tmp / 'nested_guest.obj'
    msg, out = assemble(NESTED_GUEST, obj)
    if msg is None:
        msg, out, _ = build_and_run(name, tmp, objs=[obj])
    finish(name, msg, out)


def test_forced_exit_gate(name, tmp):
    obj = tmp / 'stock_forced_exit_gate.obj'
    msg, out = assemble(FORCED_EXIT_ASM, obj)
    if msg is None:
        msg, out, _ = build_and_run(name, tmp, objs=[obj])
    finish(name, msg, out)


def test_ip_msr(name, tmp):
    obj = tmp / 'ip_msr_access.obj'
    msg, out = assemble(IP_MSR_ACCESS_ASM, obj)
    if msg is None:
        msg, out, _ = build_and_run(name, tmp, objs=[obj])
    finish(name, msg, out)


def test_ip_ask_cpu_asm(name, tmp):
    obj = tmp / 'ip_ask_cpu_gates.obj'
    msg, out = assemble(IP_ASK_CPU_ASM, obj)
    if msg is None:
        msg, out, _ = build_and_run(name, tmp, objs=[obj])
    finish(name, msg, out)


def test_stock_xstate(name, tmp):
    obj = tmp / 'stock_xstate_roundtrip.obj'
    msg, out = assemble(XSTATE_ASM, obj)
    if msg is None:
        exe = tmp / 'stock_xstate_test.exe'
        msg, out = compile_cl(TESTS / name, exe, objs=[obj])
    if msg is None:
        rc, out, err = sh([str(exe)])
        if err:
            msg = 'run: ' + err
        elif rc == 77:
            report(name, 'refused', last_line(out))
            return
        elif rc != 0:
            msg = 'run exited %s' % rc
    finish(name, msg, out)


def missing_inputs(name):
    return [path for path in STAGED[name][0] if not (ROOT / path).exists()]


def test_staged(name, tmp):
    if name.endswith('.py'):
        test_py_script(name, tmp)
        return
    stem = name[:-len('_test.c')]
    msg, out, objs = None, '', []
    if name in STAGED_GUEST:
        objs = [tmp / (stem + '-guest.obj')]
        msg, out = assemble(STAGED_GUEST[name], objs[0])
    for i, flags in enumerate(STAGED[name][1]):
        if msg is not None:
            break
        exe = tmp / ('%s-%d.exe' % (stem, i))
        msg, out = compile_cl(TESTS / name, exe, extra=flags.split() + STAGED_INCLUDES, objs=objs)
        if msg is None:
            msg, out = ok_run([str(exe)], 'run')
        if msg is not None and flags:
            msg += ' with ' + flags
    finish(name, msg, out)


def test_optical_capacity(name, tmp):
    msg, out, exe = build_and_run(name, tmp)
    if msg is None:
        msg, out = ok_run([str(exe), '--media-bytes', '3839819776'], 'run --media-bytes')
    if msg is None and out.strip() != '001c9bdf00000800':
        msg = 'unexpected --media-bytes output'
    finish(name, msg, out)


def test_check_optical_replay(name, tmp):
    exe = tmp / 'optical_read10_replay.exe'
    msg, out = compile_cl(TESTS / OPTICAL_REPLAY_SOURCE, exe)
    if msg is None:
        msg, out = ok_run([sys.executable, '-B', str(TESTS / name), str(exe)], 'run')
    finish(name, msg, out)


def test_py_script(name, tmp):
    msg, out = ok_run([sys.executable, '-B', str(TESTS / name)], 'run')
    finish(name, msg, out)


def test_py_module(name, tmp):
    msg, out = ok_run([sys.executable, '-B', '-m', 'unittest', 'lab.tests.' + Path(name).stem], 'run')
    finish(name, msg, out)


def test_powershell(name, tmp):
    cmd = ['powershell.exe', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', str(TESTS / name)]
    msg, out = ok_run(cmd, 'run')
    finish(name, msg, out)


def test_image_strings(name, tmp):
    msg, out = ok_run([sys.executable, '-B', str(TESTS / name)], 'run')
    if msg is None:
        (tmp / 'refused').mkdir()
        said = io.StringIO()
        with contextlib.redirect_stdout(said):
            refusals_hold = refused_cases(tmp / 'refused')
        if not refusals_hold:
            msg, out = 'refused_cases() failed', said.getvalue()
    finish(name, msg, out)


def test_hvbench_wire(name, tmp):
    (BUILD / 'sim').mkdir(parents=True, exist_ok=True)
    guest = ROOT / 'lab' / 'guest'
    msg, out, objs = None, '', []
    # hvbench.asm and hvwire.asm are linked for their request routines, which the test executes
    for asm in (guest / 'hvbench_state.asm', guest / 'hvbench.asm', guest / 'hvwire.asm', TESTS / 'hvbench_wire_regs.asm'):
        objs.append(tmp / (asm.stem + '.obj'))
        if msg is None:
            msg, out = assemble(asm, objs[-1])
    if msg is None:
        msg, out, _ = build_and_run(name, tmp, objs=objs, args=[str(Path('build') / 'sim')])
    finish(name, msg, out)


def test_journal_gate(name, tmp):
    cmd = [sys.executable, '-B', '-m', 'unittest', 'discover', '-s', 'lab/tests', '-p', 'test_journal_gate.py']
    msg, out = ok_run(cmd, 'run')
    finish(name, msg, out)


SPECIAL = [
    ('hv_config_test.c', test_hv_config),
    ('amd_vi_firmware_flags.c', test_amd_vi_firmware_flags),
    ('event_fixture_test.c', test_event_fixture),
    ('event_fixture_replay.py', test_event_fixture_replay),
    ('stock_lazy_shadow_test.c', test_stock_lazy_shadow),
    ('event_fixture_sti_replay.py', test_event_fixture_sti_replay),
    ('nested_fixture_test.c', test_nested_fixture),
    ('stock_xstate_test.c', test_stock_xstate),
    ('ip_msr_test.c', test_ip_msr),
    ('ip_ask_cpu_asm_test.c', test_ip_ask_cpu_asm),
    ('stock_forced_exit_gate_test.c', test_forced_exit_gate),
    ('optical_capacity_test.c', test_optical_capacity),
    ('check_optical_replay.py', test_check_optical_replay),
    ('stock_smp_tramp_disasm_test.py', test_py_script),
    ('stock_smp_tramp_emu_test.py', test_py_script),
    ('ip_start_page_emu_test.py', test_py_script),
    ('stock_tsc_probe_guest_test.py', test_py_script),
    ('fexit_guest_test.py', test_py_script),
    ('reset_guest_test.py', test_py_script),
    ('breakpoint_guest_test.py', test_py_script),
    ('hvbench_wire_test.c', test_hvbench_wire),
    ('test_journal_gate.py', test_journal_gate),
    ('stock_image_strings_test.py', test_image_strings),
]


def main():
    global failed
    parser = argparse.ArgumentParser(description='Run the host tests under lab/tests.')
    parser.add_argument('--jobs', type=int, default=min(8, os.cpu_count() or 1), help='tests to run at a time')
    jobs = parser.parse_args().jobs
    if jobs < 1:
        parser.error('--jobs must be at least 1')
    sys.stdout.reconfigure(errors='replace')
    missing_tools = [tool for tool in ('cl', 'ml64', 'dumpbin') if shutil.which(tool) is None]
    if missing_tools:
        print('missing tools: ' + ', '.join(missing_tools))
        return 2
    BUILD.mkdir(parents=True, exist_ok=True)
    (BUILD / 'stock_smp_tramp.bin').unlink(missing_ok=True)
    (BUILD / 'ip_start_page.bin').unlink(missing_ok=True)

    listed = ({t + '_test.c' for t in C_O2 + C_PLAIN}
              | {t + '.py' for t in PY_SCRIPTS + PY_MODULES}
              | {t + '.ps1' for t in POWERSHELL}
              | set(NOT_RUN) | set(STAGED)
              | {name for name, _ in SPECIAL}
              | {OPTICAL_REPLAY_SOURCE})
    present = set()
    for path in TESTS.rglob('*'):
        if not path.is_file():
            continue
        rel = path.relative_to(TESTS)
        if '__pycache__' in rel.parts:
            continue
        if path.suffix.lower() in SUPPORT_SUFFIXES:
            continue
        present.add(rel.as_posix())
    for rel in sorted(present - listed):
        failed += 1
        print('FAIL unlisted: lab/tests/' + rel, flush=True)
    for rel in sorted(listed - present):
        failed += 1
        print('FAIL missing: lab/tests/' + rel, flush=True)

    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        tests = ([(t + '_test.c', test_c, (tmp, CL)) for t in C_O2]
                 + [(name, function, (tmp,)) for name, function in SPECIAL]
                 + [(name, test_staged, (tmp,)) for name in STAGED if not missing_inputs(name)]
                 + [(t + '_test.c', test_c, (tmp, CL_PLAIN)) for t in C_PLAIN]
                 + [(t + '.py', test_py_script, (tmp,)) for t in PY_SCRIPTS]
                 + [(t + '.py', test_py_module, (tmp,)) for t in PY_MODULES]
                 + [(t + '.ps1', test_powershell, (tmp,)) for t in POWERSHELL])
        run_all([test for test in tests if test[0] in present], jobs)

        for stem in sorted({case for case, _ in HOST_CASES} - built):
            failed += 1
            print('FAIL variants not built: lab/tests/%s_test.c' % stem, flush=True)

    unstaged = {name: 'needs ' + ', '.join(missing_inputs(name)) for name in STAGED if missing_inputs(name)}
    for name, reason in {**NOT_RUN, **unstaged}.items():
        print('not run %s: %s' % (name, reason), flush=True)
    for name, reason in PART_NOT_RUN.items():
        print('not run part of %s: %s' % (name, reason), flush=True)
    print('host tests: %d passed, %d refused, %d failed, %d not run, %d cases skipped'
          % (passed, refused, failed, len(NOT_RUN) + len(unstaged), skipped))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
