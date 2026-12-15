"""Offline packet boundaries for a campaign whose second build need not exist at approval."""
from datetime import datetime, timedelta, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

LAB = Path(__file__).resolve().parents[1]


class InvestigationPacketTest(unittest.TestCase):
    def call(self, *args, success=True):
        result = subprocess.run([sys.executable, '-B', str(LAB / 'prepare_w04_investigation.py'),
                                 *map(str, args)], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0 if success else 2, result.stderr)
        return result

    def test_plan_outlives_builds_and_refuses_a_swapped_iso(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            board = root / 'board.json'
            original = b'{"milestone":"windows-10-l2","benches":{"A":{"held":true},"B":{"held":true,"release":"held"}},"gates":{"W04":"kernel","W05":"installed"},"admissions":{}}'
            board.write_bytes(original)
            expiry = (datetime.now(timezone.utc) + timedelta(days=3)).strftime('%Y-%m-%dT%H:%M:%SZ')
            self.call('plan', board, root/'lease', '--expires', expiry, '--attempts', '32', '--first-trial', '157',
                      '--source-run', 'a'*32, '--source-boot', 'b'*64, '--source-frame', 'c'*64,
                      '--source-media', 'd'*64, '--source-parent', '054023bd-d51d-4385-a013-fb52c58e14ec', '--source-tree', 'e'*64)
            plan, = (root/'lease').glob('*/campaign.plan')
            pin = hashlib.sha256(plan.read_bytes()).hexdigest()
            self.assertFalse(list((plan.parent/'media').iterdir()))
            self.assertFalse((plan.parent/'campaign.activation').exists())
            if os.name == 'nt':
                result = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command',
                    '$ErrorActionPreference="Stop"; & $env:W04_ENTRY -ReviewPlan $env:W04_PLAN | ConvertTo-Json -Compress'],
                    env=dict(os.environ, W04_ENTRY=str(plan.parent/'Invoke-W04Investigation.ps1'), W04_PLAN=str(plan)),
                    capture_output=True, text=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stderr)
                review = json.loads(result.stdout)
                self.assertEqual((review['PlanSha256'], review['Attempts'], review['Version']), (pin, 32, 2))
                self.assertIn(pin, review['OwnerText'])
                self.assertIn('removal of only the working VM saved state', review['OwnerText'])
            image = root/'new.iso'; image.write_bytes(b'guest build one, not a boot fixture')
            old = hashlib.sha256(image.read_bytes()).hexdigest()
            def candidate(slot, digest, prior, success=True):
                return self.call('candidate', image, root/f'packet-{slot}', '--slot', slot, '--trial', 156+slot,
                                 '--commit', '5'*40, '--prior-boot', prior, '--sha256', digest,
                                 '--observation', 'Observe second EFI return', success=success)
            candidate(1, old, 'b'*64)
            image.write_bytes(b'guest build two, created after plan review')
            new = hashlib.sha256(image.read_bytes()).hexdigest()
            candidate(2, old, 'f'*64, False)
            self.assertFalse((root/'packet-2').exists())
            candidate(2, new, 'f'*64)
            self.assertEqual((root/'packet-2/media'/f'{new}.iso').read_bytes(), image.read_bytes())
            self.assertEqual(board.read_bytes(), original)
            self.assertEqual(hashlib.sha256(plan.read_bytes()).hexdigest(), pin)

    def test_goal_cannot_use_another_runs_transcript(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); transcript = root/'guest.txt'
            transcript.write_bytes(b'windows-10-l2-guest-v1\nrun='+b'1'*32+b'\nsource=L2-kernel\n')
            args = ('review', root/'out', '--slot', 1, '--plan', 'a'*64, '--run', '2'*32,
                    '--boot', 'b'*64, '--frame', 'c'*64, '--reviewer', 'manager')
            self.call(*args, '--disposition', 'goal', '--evidence', transcript, success=False)
            self.assertFalse((root/'out').exists())
            self.call(*args, '--disposition', 'iterate')
            self.assertTrue((root/'out/review-1.txt').is_file())
            self.assertFalse((root/'out/evidence-1.txt').exists())
