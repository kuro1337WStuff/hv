"""Offline #312 packaging only: temp files, invented child/row, no reservation or VM."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from datetime import date
import tempfile
import unittest
from unittest.mock import patch

from lab import prepare_windows_campaign as pack


def compact(record):
    return json.dumps(record, separators=(',', ':')).encode('ascii')


def sha(data):
    return hashlib.sha256(data).hexdigest()


class Post154PackageTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.spec = self.root / 'spec.json'
        self.board = self.root / 'board.json'
        self.out = self.root / 'output'
        self.gates = {
            'W04': 'Windows kernel starts: a build-identified kernel event from L2 follows the boot loader in the same run, not merely a logo or firmware message.',
            'W05': 'Installed Windows 10 reaches user mode: an L2-local process reports the Windows build and installed system volume after a cold boot, correlated with the standalone L1 run. WinPE or Setup alone does not pass.'}
        self.b = {'held': True, 'release': 'retain'}
        self.board_bytes = compact({'milestone': 'windows-10-l2', 'benches': {'A': {'held': True}, 'B': self.b}, 'gates': self.gates})
        self.board.write_bytes(self.board_bytes)
        self.media = b'ordinary temp data, not a source-device ISO'
        (self.root / 'input.iso').write_bytes(self.media)
        self.device = sha(self.media)
        self.retained = sha(b'ordinary temp data, not a retained DVD')
        self.old = sorted([f'00000000-0000-0000-0000-{n:012x}' for n in range(1, 22)] +
                          [pack.SOURCE_CHILD, '8312e5e6-56d6-4767-ba83-a016a6c72e72', pack.CHILD154])
        self.old_hash = sha(('\n'.join(self.old) + '\n').encode('ascii'))
        self.saved = 'eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee'
        self.ids = sorted([*self.old, self.saved])
        self.row = {'trial': 999999990, 'run': 'a' * 32, 'gate': 'W04', 'iso': 'input.iso', 'sha256': self.device}
        # Match #310's ordered New-153Record/New-153SavedRecord and its real
        # poweroff -> off extension, not the unrelated stdout of -VerifyOff.
        r = dict(stage='154-preserve-v1', phase='intent', vm=pack.VM.split(':')[1], run=pack.RUN154)
        for k in ('source_plan_sha256', 'source_boot_sha256', 'source_complete_sha256', 'module_sha256', 'inspection_sha256'):
            r[k] = pack.OFF154[k]
        r.update(approval_id='9000000000', expires='2026-12-04T01:00:00Z', operation='checkpoint-standard-once-verify-saved-turnoff-once',
                 saved_parent=pack.CHILD154, live_rgb565_sha256=pack.OFF154['live_rgb565_sha256'],
                 expected_saved_rgb565_sha256=pack.OFF154['expected_saved_rgb565_sha256'])
        intent = sha(compact(dict(r, inspection_json='disposable fixture only')))
        r.update(phase='saved', saved_checkpoint=self.saved, checkpoint_ids=self.ids, intent_sha256=intent,
                 observed_saved_rgb565_sha256=r['expected_saved_rgb565_sha256'])
        saved_hash = sha(compact(r))
        # 2026-12-04 00:00:00 UTC. Separate process verified one tick later.
        # Freeze the fixture's wall clock too: not a claim about custody today.
        self.observed = str((date(2026, 12, 4).toordinal() - 1) * 864_000_000_000)
        r.update(phase='poweroff', saved_receipt_sha256=saved_hash, state='Off', observed_utc_ticks=self.observed, apply_pid=17)
        power_hash = sha(compact(r))
        r.update(phase='off', poweroff_receipt_sha256=power_hash, verified_utc='2026-12-04T00:00:00.0000001Z', verify_pid=18)
        self.off = r
        self.inputs = {'schema': pack.POST154, 'campaign': 'b' * 32, 'expires': '2026-12-04T02:00:00Z',
                       'baseline': self.write_off(compact(r)), 'rows': [self.row]}
        clock_ns = (int(self.observed) - 621355968000000000 + 2) * 100
        pins = patch.multiple(pack, IDS154=self.old_hash, DEVICE=self.device, CALLER=self.retained, time_ns=lambda: clock_ns)
        pins.start()
        self.addCleanup(pins.stop)

    def write_off(self, raw):
        (self.root / 'off.json').write_bytes(raw)
        return {'offReceipt': 'off.json', 'offSha256': sha(raw)}

    def prepare(self, inputs):
        self.spec.write_bytes(compact(inputs))
        return pack.prepare(self.spec, self.board, self.out)

    def refuses(self, inputs, reason=None):
        with self.assertRaisesRegex(ValueError, reason or '.'):
            self.prepare(inputs)
        self.assertFalse(self.out.exists())
        self.assertEqual(self.board.read_bytes(), self.board_bytes)

    def test_package_bytes_and_native_reader(self):
        plan = self.prepare(self.inputs)
        manifest = b''.join(f'{sha((plan.parent / s).read_bytes())}  {s}\n'.encode('ascii') for s in pack.SCRIPTS)
        for s in pack.SCRIPTS:
            self.assertEqual((plan.parent / s).read_bytes(), (Path(pack.__file__).parent / s).read_bytes())
        self.assertEqual((plan.parent / 'code.manifest').read_bytes(), manifest)
        policy = plan.parent / 'windows_l2.proposed.json'
        proposal = json.loads(policy.read_bytes())
        self.assertEqual(proposal['benches']['B'], self.b)
        self.assertEqual(proposal['admissions'], {'219': {'gate': 'W04', 'observation': self.gates['W04']}})
        scope = 'one-post-154-source-device'
        campaign = self.inputs['campaign']
        self.assertEqual(proposal['benches']['A'], {'held': False, 'release': f'windows-10-l2 campaign={campaign} bench=A {scope}'})
        self.assertEqual(self.board.read_bytes(), self.board_bytes)
        off_hash = self.inputs['baseline']['offSha256']
        lines = ['windows-10-l2-post154-v4', f'campaign={campaign}', 'bench=A', f'vm={pack.VM}', f'expires={self.inputs["expires"]}',
                 f'manifest={sha(manifest)}', f'policy={pack.digest(policy)}', f'parent={self.saved}', f'ids={",".join(self.ids)}',
                 f'dvd=protected-154 {self.retained}', f'off={off_hash}', f'row={self.row["trial"]} {self.row["run"]} 219 W04 {self.device}']
        self.assertEqual(plan.read_bytes(), ('\n'.join(lines) + '\n').encode('ascii'))
        self.assertEqual({p.name for p in plan.parent.iterdir()}, {*pack.SCRIPTS, 'code.manifest', 'windows_l2.proposed.json', 'campaign.plan', 'media'})
        self.assertEqual(list((plan.parent / 'media').iterdir()), [plan.parent / 'media' / (self.device + '.iso')])
        self.assertEqual((plan.parent / 'media' / (self.device + '.iso')).read_bytes(), self.media)
        if os.name == 'nt':
            # Only call the pure data reader in the disposable package. Do not
            # launch its executor, look up ledger decisions or inspect a machine.
            command = r'''$ErrorActionPreference='Stop'; . (Join-Path $env:FX_ROOT 'WindowsBootCampaign.ps1')
$wcDevice=$env:FX_DEVICE; $wcCaller=$env:FX_CALLER; $wc154Ids=$env:FX_IDS
$p=Get-WindowsCampaignPlan (Join-Path $env:FX_ROOT 'campaign.plan')
Assert-WindowsCampaignBoard $p ([IO.File]::ReadAllText((Join-Path $env:FX_ROOT 'windows_l2.proposed.json')))
$p | ConvertTo-Json -Depth 5 -Compress'''
            # Windows temp paths can use an 8.3 account name. Supply the same
            # canonical on-disk path required of a real offline review.
            env = dict(os.environ, FX_ROOT=str(plan.parent.resolve(strict=True)), FX_DEVICE=self.device,
                       FX_CALLER=self.retained, FX_IDS=self.old_hash)
            native = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', command],
                                    env=env, check=True, stdout=subprocess.PIPE, text=True)
            p = json.loads(native.stdout)
            self.assertIs(p['Post154'], True)
            self.assertIs(p['Post153'], False)
            self.assertEqual((p['PlanSha256'], p['ManifestSha256'], p['PolicySha256']), (pack.digest(plan), sha(manifest), pack.digest(policy)))
            self.assertEqual((p['Scope'], p['Off'], p['MaxAttempts']), (scope, off_hash, 1))
            self.assertEqual((p['Baseline']['savedParent'], p['Baseline']['parent'], p['Baseline']['ids']), (pack.CHILD154, self.saved, self.ids))
            self.assertEqual(p['Rows'], [dict(run=self.row['run'], trial=self.row['trial'], issue=219, gate='W04', sha256=self.device, iso=self.device + '.iso')])
            self.assertIn('source-device=' + self.device + ' commit=dab3a4afcda04973ad8085a3eefbae31da9eec2f', p['OwnerText'])

    def test_cli_rejects_non_spec_without_output(self):
        self.spec.write_bytes(b'false')
        result = subprocess.run([sys.executable, '-B', pack.__file__, self.spec, self.board, self.out], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, '')
        self.assertIn('expected a campaign spec object', result.stderr)
        self.assertNotIn('Traceback', result.stderr)
        self.assertFalse(self.out.exists())
        self.assertEqual(self.board.read_bytes(), self.board_bytes)

    def test_reject_incomplete_or_substituted_off(self):
        for field in self.off:
            with self.subTest(missing=field):
                off = dict(self.off)
                del off[field]
                self.refuses(dict(self.inputs, baseline=self.write_off(compact(off))), 'complete')
        replacements = {
            'phase': 'poweroff', 'stage': '153-preserve-v1', 'state': 'Running', 'vm': self.saved, 'run': pack.SOURCE_RUN,
            'source_plan_sha256': pack.SOURCE_PLAN, 'source_boot_sha256': pack.SOURCE_BOOT, 'source_complete_sha256': pack.SOURCE_COMPLETE,
            'module_sha256': '0' * 64, 'inspection_sha256': '0' * 64, 'operation': 'inspect', 'saved_parent': pack.SOURCE_CHILD,
            'live_rgb565_sha256': self.off['observed_saved_rgb565_sha256'], 'observed_saved_rgb565_sha256': self.off['live_rgb565_sha256'],
            'expected_saved_rgb565_sha256': pack.SAVED_RGB, 'inspected_state': 'Running'}
        for k, value in replacements.items():
            with self.subTest(k=k):
                self.refuses(dict(self.inputs, baseline=self.write_off(compact(dict(self.off, **{k: value})))), 'complete')
        invalid = (
            ({'approval_id': '7392186820'}, 'authorization'), ({'approval_id': 9000000000}, 'authorization'),
            ({'apply_pid': True}, 'process'), ({'verify_pid': self.off['apply_pid']}, 'process'), ({'apply_pid': 0}, 'process'),
            ({'verify_pid': 2**31}, 'process'), ({'observed_utc_ticks': int(self.observed)}, 'ticks'),
            ({'observed_utc_ticks': str(int(self.observed) + 1)}, 'window'), ({'observed_utc_ticks': '600000000000000000'}, 'window'),
            ({'verified_utc': '2026-12-04T01:00:00.0000000Z'}, 'window'), ({'verified_utc': '2026-12-04T00:00:00Z'}, 'timestamp'),
            ({'expires': '2026-12-05T00:00:01Z'}, 'window'), ({'expires': '2026-12-04T99:00:00Z'}, '.'),
            ({'verified_utc': '2026-12-04T00:00:00.0000003Z'}, 'window'),
            ({'saved_checkpoint': pack.CHILD154}, 'inventory'), ({'checkpoint_ids': self.ids[:-1]}, 'inventory'),
            ({'checkpoint_ids': sorted(self.ids[1:] + [self.ids[1]])}, 'inventory'), ({'checkpoint_ids': self.ids[::-1]}, 'inventory'),
            ({'checkpoint_ids': sorted(self.ids[1:] + ['ffffffff-ffff-ffff-ffff-ffffffffffff'])}, 'inventory'),
            ({'intent_sha256': False}, 'hexadecimal'), ({'poweroff_receipt_sha256': 'a' * 64}, 'poweroff receipt'))
        for changes, reason in invalid:
            with self.subTest(changes=changes):
                self.refuses(dict(self.inputs, baseline=self.write_off(compact(dict(self.off, **changes)))), reason)
        # A self-consistent poweroff hash must not hide a substituted saved link.
        off = dict(self.off, saved_receipt_sha256='0' * 64)
        power = {k: v for k, v in off.items() if k not in ('poweroff_receipt_sha256', 'verified_utc', 'verify_pid')}
        off['poweroff_receipt_sha256'] = sha(compact(dict(power, phase='poweroff')))
        self.refuses(dict(self.inputs, baseline=self.write_off(compact(off))), 'saved receipt')
        for raw in (b'false', compact({'Action': 'VerifiedOff', 'Saved': self.saved}), compact({'saved_frame_observed': False}),
                    compact(self.off).replace(b'"verify_pid":18', b'"verify_pid":19,"verify_pid":18'), b' ' * 16385):
            with self.subTest(prefix=raw[:25]):
                self.refuses(dict(self.inputs, baseline=self.write_off(raw)))
        self.write_off(compact(self.off) + b'\n')
        self.refuses(self.inputs, 'receipt bytes')

    def test_reject_other_allocations_profiles_and_images(self):
        for reserved in pack.PRIOR154:
            with self.subTest(reserved=reserved):
                self.refuses(dict(self.inputs, campaign=reserved))
                self.refuses(dict(self.inputs, rows=[dict(self.row, run=reserved)]))
        for changes in ({'gate': 'W05'}, {'trial': 154}, {'trial': '999999990'}, {'run': self.inputs['campaign']},
                        {'sha256': self.retained}, {'sha256': pack.DVD_PINS['return']}, {'sha256': pack.DVD_PINS['loader']},
                        {'issue': 219}, {'source': 'different'}):
            with self.subTest(changes=changes):
                self.refuses(dict(self.inputs, rows=[dict(self.row, **changes)]))
        for changes in ({'rows': []}, {'rows': [self.row, self.row]}, {'schema': pack.POST153},
                        {'expires': '2026-12-04T00:00:00Z'}, {'baseline': dict(self.inputs['baseline'], parent=self.saved)},
                        {'baseline': {'parent': self.saved, 'ids': self.ids, 'dvdProfile': 'protected-154', 'dvd': self.retained}}):
            with self.subTest(changes=changes):
                self.refuses(dict(self.inputs, **changes))
        with patch.object(pack, 'DEVICE', '06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6'):
            self.refuses(self.inputs, '#307 source-device pin')
        (self.root / 'input.iso').write_bytes(b'different bytes under the expected filename')
        self.refuses(self.inputs, 'media')


if __name__ == '__main__':
    unittest.main()
