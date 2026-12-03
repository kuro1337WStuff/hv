"""Disposable USB-sized stand-ins, not released images, custody or a VM trial."""

import hashlib
import json
import os
from datetime import datetime, timedelta, timezone
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from lab import prepare_windows_campaign as pack


def sha(data):
    return hashlib.sha256(data).hexdigest()


def put(path, data):
    path.write_bytes(data.encode('utf-8') if isinstance(data, str) else json.dumps(data).encode('utf-8'))
    return pack.digest(path)


class Post153PackageTest(unittest.TestCase):
    def test_offline_package_and_protected_reader(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            ids = [f'00000000-0000-0000-0000-{i:012d}' for i in range(1, 22)]
            saved = 'eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee'
            inventory = sorted(ids + [pack.SOURCE_CHILD, saved])
            caller = put(root / 'caller.iso', 'disposable caller bytes')
            retained = put(root / 'return.iso', 'disposable return bytes')
            vm = pack.VM.split(':')[1]
            board = root / 'board.json'
            board_hash = put(board, {'milestone': 'windows-10-l2', 'benches': {'A': {'held': True}, 'B': {'held': True, 'release': 'retain'}},
                                     'gates': {'W04': 'Windows kernel starts: a build-identified kernel event from L2 follows the boot loader in the same run, not merely a logo or firmware message.',
                                               'W05': 'Installed Windows 10 reaches user mode: an L2-local process reports the Windows build and installed system volume after a cold boot, correlated with the standalone L1 run. WinPE or Setup alone does not pass.'}})
            spec = root / 'spec.json'
            run = pack.SOURCE_RUN
            original = {'campaign': 'b66353aa81bb4d6ea35ef66833c43db7', 'expires': '2020-01-01T02:00:00Z',
                        'baseline': {'parent': ids[-1], 'ids': ids, 'dvdProfile': 'loader', 'dvd': pack.DVD_PINS['loader']},
                        'rows': [{'run': run, 'trial': 153, 'iso': 'return.iso', 'gate': 'W04', 'sha256': retained}]}
            put(spec, original)
            source = root / 'source'
            source_plan = pack.digest(pack.prepare(spec, board, source))
            grant = 7389430529
            put(source / 'grant.id', str(grant))
            put(source / 'campaign.bound', f'windows-10-l2-bound-v1 {source_plan} {pack.digest(source / "code.manifest")} {grant} {vm}\n')
            intent = put(source / f'{run}.intent', f'windows-10-l2-intent-v1 {source_plan} {grant} 153 {run} 219 W04 {retained} prior=none\n')
            at = '2020-01-01T00:05:00.0000000Z'
            data = {'parent': ids[-1], 'child': pack.SOURCE_CHILD}
            effects = []
            for phase in ('checkpoint', 'mount', 'firmware', 'started', 'boot'):
                if phase == 'started':
                    data.update(state='Running', startUtc=at)
                if phase == 'boot':
                    console = []
                    for s in (1, 5, 15):
                        name = f'{run}.console-{s}.png'
                        console.append({'file': name, 'utc': at, 'sha256': put(source / name, f'fixture frame {s}')})
                    data.update(console=console, iso=f'{retained}.iso')
                effects.append(put(source / f'{run}.{phase}.json', {'phase': phase, 'run': run, 'trial': 153, 'vm': vm, 'media': retained, 'utc': at, 'data': data}))
            boot = effects.pop()
            complete = put(source / f'{run}.complete', f'windows-10-l2-complete-v1 {intent} Observed {boot} {" ".join(effects)}\n')
            custody = root / 'custody'
            custody.mkdir()
            module = put(custody / 'Invoke-Preserve153.ps1', '# fixture input, never executed')
            inspection = '{"source":"fixture only"}'
            now = datetime.now(timezone.utc)
            common = {'stage': '153-preserve-v1', 'vm': vm, 'run': run, 'source_plan_sha256': source_plan,
                      'source_boot_sha256': boot, 'source_complete_sha256': complete, 'saved_parent': pack.SOURCE_CHILD,
                      'module_sha256': module, 'inspection_sha256': sha(inspection.encode()), 'approval_id': str(grant + 1),
                      'expires': (now + timedelta(minutes=30)).strftime('%Y-%m-%dT%H:%M:%SZ'), 'operation': 'checkpoint-standard-once-verify-saved-turnoff-once',
                      'live_rgb565_sha256': '40c1f0cc15a13fccf3df875c0f540fcf422074c8871c8295381b1d3158df7233', 'saved_rgb565_sha256': pack.SAVED_RGB}
            common['intent_sha256'] = put(custody / 'intent.json', dict(common, phase='intent', inspection_json=inspection))
            common.update(saved_checkpoint=saved, checkpoint_ids=inventory)
            common['saved_receipt_sha256'] = put(custody / 'saved.json', dict(common, phase='saved'))
            ticks = 621355968000000000 + int((now - timedelta(minutes=3)).timestamp()) * 10_000_000
            common.update(state='Off', observed_utc_ticks=str(ticks), apply_pid=1)
            common['poweroff_receipt_sha256'] = put(custody / 'poweroff.json', dict(common, phase='poweroff'))
            off = dict(common, phase='off', verified_utc=(now - timedelta(minutes=2)).strftime('%Y-%m-%dT%H:%M:%S.0000000Z'), verify_pid=2)
            off_sha = put(custody / 'off.json', off)
            # Never use an installable production pin/manifest to describe a fixture.
            old_ids = sha(('\n'.join(ids) + '\n').encode())
            trial = 999999990  # disposable, not a reservation
            row = {'trial': trial, 'run': 'a' * 32, 'iso': 'caller.iso', 'gate': 'W04', 'sha256': caller}
            baseline = {'offReceipt': 'custody/off.json', 'offSha256': off_sha}
            inputs = {'schema': pack.POST153, 'campaign': 'b' * 32, 'expires': (now + timedelta(hours=1)).strftime('%Y-%m-%dT%H:%M:%SZ'),
                      'baseline': baseline, 'rows': [row]}
            self.assertEqual(pack.CALLER, '6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5')
            with patch.multiple(pack, SOURCE_IDS=old_ids, SOURCE_PLAN=source_plan, SOURCE_BOOT=boot, SOURCE_COMPLETE=complete), patch.dict(pack.DVD_PINS, {'return': retained}):
                put(spec, inputs)
                with self.assertRaisesRegex(ValueError, 'caller pin'):
                    pack.prepare(spec, board, root / 'rejected')  # real caller pin rejects fixture bytes
                with patch.object(pack, 'CALLER', caller):
                    for bad in (dict(inputs, rows=[row, row]), dict(inputs, rows=[dict(row, gate='W05')]),
                                dict(inputs, rows=[dict(row, trial=153)]), dict(inputs, rows=[dict(row, run=run)]),
                                dict(inputs, baseline=dict(baseline, offSha256='0' * 64)), dict(inputs, baseline=dict(baseline, dvdPath='alias.iso'))):
                        put(spec, bad)
                        with self.assertRaises(ValueError):
                            pack.prepare(spec, board, root / 'rejected')
                    put(spec, inputs)
                    plan = pack.prepare(spec, board, root / 'next')
                    self.assertFalse((root / 'rejected').exists())
            lines = plan.read_bytes().decode('ascii').splitlines()
            self.assertEqual(lines[0], pack.POST153)
            self.assertEqual(lines[-3:], [f'dvd=protected-153 {retained}', f'off={off_sha}', f'row={trial} {row["run"]} 219 W04 {caller}'])
            self.assertEqual(pack.digest(board), board_hash)
            self.assertFalse((plan.parent / 'grant.id').exists())
            self.assertEqual(pack.digest(plan.parent / 'media' / f'{caller}.iso'), caller)
            if os.name == 'nt':
                put(root / 'fixture.json', dict(caller=caller, retained=retained, source_plan=source_plan, boot=boot, complete=complete,
                                               module=module, inspection=common['inspection_sha256'], custody_expires=common['expires'],
                                               custody_issued=(now - timedelta(minutes=5)).strftime('%Y-%m-%dT%H:%M:%SZ'),
                                               old_ids=old_ids, ids=ids, saved=saved, issued=(now - timedelta(seconds=15)).strftime('%Y-%m-%dT%H:%M:%SZ')))
                subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-File', str(Path(__file__).with_name('post153_eligibility.ps1')), str(root)], check=True)


if __name__ == '__main__':
    unittest.main()
