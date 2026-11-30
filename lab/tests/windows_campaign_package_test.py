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
            loader = 'd4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98'
            returned = 'd4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e'
            cold = {'parent': parent, 'ids': [parent]}
            inputs = {'campaign': '4' * 32, 'expires': '2026-12-02T12:00:00Z', 'rows': [row]}
            for baseline in ({'dvd': loader}, {'dvdProfile': 'other', 'dvd': returned},
                             {'dvdProfile': '../loader', 'dvd': loader}, {'dvdProfile': 'loader', 'dvd': returned},
                             {'dvdProfile': 'loader', 'dvd': loader, 'DVDProfile': 'return'}):
                with self.subTest(baseline=baseline):
                    spec.write_text(json.dumps(dict(inputs, baseline={**cold, **baseline})), encoding='utf-8')
                    with self.assertRaises(ValueError):
                        prepare(spec, board, root / 'invalid')
                    self.assertFalse((root / 'invalid').exists())
            for profile, pin in (('return', returned), ('loader', loader)):
                inputs['baseline'] = dict(cold, dvdProfile=profile, dvd=pin)
                spec.write_text(json.dumps(inputs), encoding='utf-8')
                stage = root / profile
                plan = prepare(spec, board, stage)
                self.assertTrue(plan.read_bytes().startswith(b'windows-10-l2-campaign-v2\n'))
                self.assertIn(f'\ndvd={profile} {pin}\n'.encode('ascii'), plan.read_bytes())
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
            ambiguous = json.dumps(inputs).replace('"dvdProfile": "loader"', '"dvdProfile": "return", "dvdProfile": "loader"')
            spec.write_text(ambiguous, encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'duplicate'):
                prepare(spec, board, root / 'invalid')


if __name__ == '__main__':
    unittest.main()
