"""Run every host test under lab/tests that needs no staged input.

The hosted checks and local use share this runner. From an x64 MSVC developer
prompt, run `python lab\\host_tests.py`. It needs `cl`, `ml64`, `dumpbin`,
`powershell.exe`, and the packages in firmware/pack-requirements.txt plus
capstone==5.0.7 and unicorn==2.1.4.

It builds each test into a temporary directory, runs it from the repository
root and prints one line per test. Some tests write their own files under
build/.

Every .c, .py, .ps1, .sh, .cmd and .bat file under lab/tests must be in one of
its lists; a file in none, or a listed file that is gone, fails the run. Add a
new test to a list; put it in NOT_RUN with its reason only if it needs input
that a clean checkout lacks.

Exit 77 from stock_xstate_test means this processor was refused admission: it
is reported as refused, not as a pass, and it does not fail the run.

Exit status: 0 if all ran tests passed; 1 if a test failed or did not build,
or the lists and lab/tests disagree; 2 if the MSVC tools are not on PATH.
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TESTS = ROOT / 'lab' / 'tests'
BUILD = ROOT / 'build'

# cl /std:c11 /O2 /W4 /WX, one program, run without arguments.
C_O2 = """amd_vi_dte amd_vi_enable amd_vi_ivrs amd_vi_pt com_pm1_scalar_io exit_budget fp_cold
linux_acpi_layout nested_npt nested_reflect nested_svm nested_vmcb optical_discovery optical_read10
optical_select pit_channel2 pit_quick pit_shared pit_uart_pic platform_clock platform_s5 platform_s5_tx
power_event power_request power_sci power_tables shared_sci_pic stock_clock_fault stock_cpu_exit
stock_diag_scope stock_dram_npt stock_dxe_state stock_event stock_exit_cpuid stock_exit_dispatch
stock_exit_ioio stock_exit_msr stock_exit_policy stock_exit_table stock_hypercall stock_npt_fault
stock_npt_invalidate stock_npt_paths stock_npt_plan stock_pe_store stock_pei_ports stock_port_exit
stock_scanout stock_smp_admit stock_smp_host stock_smp_ipi stock_smp_madt stock_smp_npt stock_smp_tramp
stock_smp_wait stock_xapic uart16450""".split()
# The documented command of these has no /O2.
C_PLAIN = """fetch_walk fixed_npt guest_tx_capture guest_uefi_map legacy_com legacy_elcr ovmf_flash
pic8259 pit_cycle_clock pit_fallback pit_periodic pit_pic q35_low_ram sha256""".split()
# Names above are without the `_test.c` suffix.
PY_SCRIPTS = ['stock_image_strings_test', 'stock_smp_entry_test', 'stock_status_records_test', 'w01_media_test']
PY_MODULES = """guest_tx_evidence_test hv_plan_test inspect_exec_layout_test install_content_witness_test
install_udf_extent_test paired_boot_evidence_test plan_cards_test verify_initramfs_test
win_core_inventory_test winpe_optical_test winpe_storage_test""".split()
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
    'stock_pei_shadow_replay.py': 'needs the staged W01 firmware under build/w01',
    'stock_pei_sizing_replay.py': 'needs the staged W01 firmware under build/w01',
    'stock_sec_entry_replay.py': 'needs the staged W01 firmware under build/w01',
    'reproducible_image_test.py': 'builds images: needs build/tools and the staged inputs',
    'journal_gate.py': 'not a test: the Journal gate workflow runs it on a pull request event',
}

CL = ['cl', '/nologo', '/std:c11', '/O2', '/W4', '/WX', '/TC']
CL_PLAIN = ['cl', '/nologo', '/std:c11', '/W4', '/WX', '/TC']
EVENT_GUEST = ROOT / 'firmware' / 'event_guest.asm'
NESTED_GUEST = ROOT / 'firmware' / 'nested_guest.asm'
XSTATE_ASM = ROOT / 'lab' / 'tests' / 'stock_xstate_roundtrip.asm'
OPTICAL_REPLAY_SOURCE = 'optical_read10_replay.c'

passed = refused = failed = 0


def sh(cmd):
    try:
        p = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, errors='replace', timeout=600)
        return p.returncode, p.stdout, None
    except subprocess.TimeoutExpired as e:
        out = e.output or ''
        if isinstance(out, bytes):
            out = out.decode('utf-8', 'replace')
        return None, out, 'timed out'
    except OSError as e:
        return None, '', str(e)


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


def last_line(text):
    lines = text.splitlines()
    return lines[-1] if lines else ''


def report(name, status, detail='', output=''):
    global passed, refused, failed
    if status == 'ok':
        passed += 1
        print('%-8s%s' % ('ok', name), flush=True)
    elif status == 'refused':
        refused += 1
        print('%-8s%s: %s' % ('refused', name, detail), flush=True)
    else:
        failed += 1
        print('%-8s%s: %s' % ('FAIL', name, detail), flush=True)
        for line in output.splitlines()[-20:]:
            print('    ' + line, flush=True)


def finish(name, msg, out):
    if msg is None:
        report(name, 'ok')
    else:
        report(name, 'FAIL', msg, out)


def test_c(name, tmp, cl):
    exe = tmp / (Path(name).stem + '.exe')
    msg, out = compile_cl(TESTS / name, exe, cl=cl)
    if msg is None:
        msg, out = ok_run([str(exe)], 'run')
    finish(name, msg, out)


def test_stock_exit_profile(name, tmp):
    src = TESTS / name
    for tag, extra in (('plain', []), ('noprofile', ['/DHV_WITH_EXIT_PROFILE=0'])):
        exe = tmp / ('stock_exit_profile-' + tag + '.exe')
        msg, out = compile_cl(src, exe, extra)
        if msg is None:
            msg, out = ok_run([str(exe)], 'run')
        if msg is not None:
            report(name, 'FAIL', msg, out)
            return
    report(name, 'ok')


HV_CONFIG_VARIANTS = (
    (),
    ('/DHV_BUILD_DEBUG=0', '/DEXPECT_MASK=0', '/DEXPECT_DEF=0'),
    ('/DHV_BUILD_DEBUG=0', '/DHV_WITH_EXIT_PROFILE=1', '/DEXPECT_MASK=0x80', '/DEXPECT_DEF=0'),
    ('/DHV_BUILD_DEBUG=0', '/DHV_DBG_NPT=1', '/DHV_DBG_BOOT=1', '/DEXPECT_MASK=0x21', '/DEXPECT_DEF=0'),
    ('/DHV_DBG_CPU=0', '/DHV_DBG_BOOT=0', '/DEXPECT_MASK=0xdb', '/DEXPECT_DEF=0xff'),
)


def test_hv_config(name, tmp):
    src = TESTS / name
    for i, extra in enumerate(HV_CONFIG_VARIANTS):
        exe = tmp / ('hv_config-%d.exe' % i)
        msg, out = compile_cl(src, exe, extra)
        if msg is None:
            msg, out = ok_run([str(exe)], 'run')
        if msg is not None:
            report(name, 'FAIL', msg, out)
            return
    exe = tmp / 'hv_config-reject.exe'
    obj = exe.with_suffix('.obj')
    rc, out, err = sh(CL + ['/DHV_DBG_NPT=2', str(src), '/Fo' + str(obj), '/Fe' + str(exe)])
    if err:
        report(name, 'FAIL', 'build: ' + err, out)
    elif rc == 0:
        report(name, 'FAIL', 'build with /DHV_DBG_NPT=2 succeeded', out)
    elif 'C1189' not in out or 'hv_config.h' not in out:
        report(name, 'FAIL', 'build with /DHV_DBG_NPT=2 lacked C1189 and hv_config.h', out)
    else:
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


def run_event_steps(name, tmp, image, stem):
    src = TESTS / name
    guest_obj = tmp / 'event_guest.obj'
    msg, out = assemble(EVENT_GUEST, guest_obj)
    if msg is None:
        exe = tmp / (stem + '-plain.exe')
        msg, out = compile_cl(src, exe)
    if msg is None:
        msg, out = ok_run([str(exe)], 'run')
    if msg is None:
        exe = tmp / (stem + '-blob.exe')
        msg, out = compile_cl(src, exe, extra=['/DEVENT_FIXTURE_BLOB'], objs=[guest_obj])
    if msg is None:
        msg, out = ok_run([str(exe)], 'run')
    if msg is None:
        msg, out = ok_run([str(exe), '--image', str(image)], 'run --image')
    finish(name, msg, out)


def test_event_fixture(name, tmp):
    run_event_steps(name, tmp, tmp / 'event_fixture.img', 'event_fixture_test')


def test_stock_lazy_shadow(name, tmp):
    run_event_steps(name, tmp, tmp / 'event_fixture_sti.img', 'stock_lazy_shadow_test')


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
        exe = tmp / 'nested_fixture_test.exe'
        msg, out = compile_cl(TESTS / name, exe, objs=[obj])
    if msg is None:
        msg, out = ok_run([str(exe)], 'run')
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


def test_optical_capacity(name, tmp):
    exe = tmp / 'optical_capacity_test.exe'
    msg, out = compile_cl(TESTS / name, exe)
    if msg is None:
        msg, out = ok_run([str(exe)], 'run')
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


def test_hvbench_wire(name, tmp):
    exe = tmp / 'hvbench_wire_test.exe'
    msg, out = compile_cl(TESTS / name, exe)
    if msg is None:
        (BUILD / 'sim').mkdir(parents=True, exist_ok=True)
        msg, out = ok_run([str(exe), str(Path('build') / 'sim')], 'run')
    finish(name, msg, out)


def test_journal_gate(name, tmp):
    cmd = [sys.executable, '-B', '-m', 'unittest', 'discover', '-s', 'lab/tests', '-p', 'test_journal_gate.py']
    msg, out = ok_run(cmd, 'run')
    finish(name, msg, out)


SPECIAL = [
    ('stock_exit_profile_test.c', test_stock_exit_profile),
    ('hv_config_test.c', test_hv_config),
    ('amd_vi_firmware_flags.c', test_amd_vi_firmware_flags),
    ('event_fixture_test.c', test_event_fixture),
    ('event_fixture_replay.py', test_event_fixture_replay),
    ('stock_lazy_shadow_test.c', test_stock_lazy_shadow),
    ('event_fixture_sti_replay.py', test_event_fixture_sti_replay),
    ('nested_fixture_test.c', test_nested_fixture),
    ('stock_xstate_test.c', test_stock_xstate),
    ('optical_capacity_test.c', test_optical_capacity),
    ('check_optical_replay.py', test_check_optical_replay),
    ('stock_smp_tramp_disasm_test.py', test_py_script),
    ('stock_smp_tramp_emu_test.py', test_py_script),
    ('hvbench_wire_test.c', test_hvbench_wire),
    ('test_journal_gate.py', test_journal_gate),
]


def main():
    global failed
    sys.stdout.reconfigure(errors='replace')
    missing_tools = [tool for tool in ('cl', 'ml64', 'dumpbin') if shutil.which(tool) is None]
    if missing_tools:
        print('missing tools: ' + ', '.join(missing_tools))
        return 2
    BUILD.mkdir(parents=True, exist_ok=True)
    (BUILD / 'stock_smp_tramp.bin').unlink(missing_ok=True)

    listed = ({t + '_test.c' for t in C_O2 + C_PLAIN}
              | {t + '.py' for t in PY_SCRIPTS + PY_MODULES}
              | {t + '.ps1' for t in POWERSHELL}
              | set(NOT_RUN)
              | {name for name, _ in SPECIAL}
              | {OPTICAL_REPLAY_SOURCE})
    present = set()
    for path in TESTS.rglob('*'):
        if not path.is_file() or path.suffix not in {'.c', '.py', '.ps1', '.sh', '.cmd', '.bat'}:
            continue
        rel = path.relative_to(TESTS)
        if '__pycache__' not in rel.parts:
            present.add(rel.as_posix())
    for rel in sorted(present - listed):
        failed += 1
        print('FAIL unlisted: lab/tests/' + rel, flush=True)
    for rel in sorted(listed - present):
        failed += 1
        print('FAIL missing: lab/tests/' + rel, flush=True)

    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        for t in C_O2:
            name = t + '_test.c'
            if name in present:
                test_c(name, tmp, CL)
        for name, func in SPECIAL:
            if name in present:
                func(name, tmp)
        for t in C_PLAIN:
            name = t + '_test.c'
            if name in present:
                test_c(name, tmp, CL_PLAIN)
        for t in PY_SCRIPTS:
            name = t + '.py'
            if name in present:
                test_py_script(name, tmp)
        for t in PY_MODULES:
            name = t + '.py'
            if name in present:
                msg, out = ok_run([sys.executable, '-B', '-m', 'unittest', 'lab.tests.' + t], 'run')
                finish(name, msg, out)
        for t in POWERSHELL:
            name = t + '.ps1'
            if name in present:
                cmd = ['powershell.exe', '-NoProfile', '-NonInteractive', '-File', str(TESTS / name)]
                msg, out = ok_run(cmd, 'run')
                finish(name, msg, out)

    for name, reason in NOT_RUN.items():
        print('not run %s: %s' % (name, reason), flush=True)
    print('host tests: %d passed, %d refused, %d failed, %d not run' % (passed, refused, failed, len(NOT_RUN)))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
