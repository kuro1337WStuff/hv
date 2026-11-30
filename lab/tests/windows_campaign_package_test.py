"""Exercise the normal offline packager and native read-only plan reviewer."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from lab.prepare_windows_campaign import digest, prepare


class CampaignPackageTest(unittest.TestCase):
    def test_packaging_leaves_board_untouched_and_native_reader_agrees(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            board = root / 'board.json'
            original = b'{"milestone":"windows-10-l2","benches":{"A":{"held":true},"B":{"held":true,"release":"retain"}},"gates":{"W04":"kernel observation","W05":"installed observation"},"admissions":{}}'
            board.write_bytes(original)
            media = root / 'input.iso'
            media.write_bytes(b'packaging fixture, not boot media')
            parent = 'a19af74c-4d82-4522-ad96-8a8d85a087a1'
            row = {'trial': 150, 'run': '3' * 32, 'gate': 'W04', 'iso': media.name, 'sha256': digest(media)}
            spec = root / 'spec.json'
            spec.write_text(json.dumps({'campaign': '4' * 32, 'expires': '2026-12-02T12:00:00Z', 'baseline': {'parent': parent, 'ids': [parent], 'dvd': '0' * 64}, 'rows': [row]}), encoding='utf-8')
            stage = root / 'offline'
            plan = prepare(spec, board, stage)
            self.assertEqual(board.read_bytes(), original)
            self.assertFalse((stage / 'grant.id').exists())
            self.assertEqual((stage / 'media' / (row['sha256'] + '.iso')).read_bytes(), media.read_bytes())
            proposal = json.loads((stage / 'windows_l2.proposed.json').read_bytes())
            self.assertIs(proposal['benches']['B']['held'], True)
            self.assertEqual(proposal['admissions'], {'219': {'gate': 'W04', 'observation': 'kernel observation'}})
            if os.name == 'nt':
                env = dict(os.environ, REVIEW_PLAN=str(plan), ENTRY=str(stage / 'Invoke-WindowsBootCampaign.ps1'))
                native = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', '$ErrorActionPreference="Stop";$r=& $env:ENTRY -ReviewPlan $env:REVIEW_PLAN;$r|ConvertTo-Json -Compress -Depth 5'], env=env, check=True, capture_output=True, text=True)
                actual = json.loads(native.stdout)
                self.assertEqual(actual['Action'], 'ReviewOnly')
                self.assertEqual(actual['PlanSha256'], hashlib.sha256(plan.read_bytes()).hexdigest())
                self.assertEqual(actual['Rows'][0]['sha256'], row['sha256'])
                self.assertIn(actual['PlanSha256'], actual['OwnerText'])
            with self.assertRaises(FileExistsError):
                prepare(spec, board, stage)
            media.write_bytes(b'different media')
            with self.assertRaisesRegex(ValueError, 'media'):
                prepare(spec, board, root / 'another')
            self.assertFalse((root / 'another').exists())


if __name__ == '__main__':
    unittest.main()
