"""Exercise the normal offline packager and native read-only plan reviewer."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from lab.prepare_windows_campaign import digest, prepare


# Original trial-155 plan's 25 checkpoints plus its observed child. This is
# independent of the preparer's constants and needs no installed source store.
PARENT155 = '1fe1ebba-e245-4e6f-bf23-bc9c1e4786d9'
DVD155 = '06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6'
IDS155 = '''009c7358-17ce-438b-81a0-cd27ca68ca19
0207180f-0daf-4819-a476-c9defea58d9d
1fe1ebba-e245-4e6f-bf23-bc9c1e4786d9
21280e98-fbc9-476c-bf88-a1dee93f81cd
4739bf01-7636-4769-9692-0a093937b8c9
4bdb3b05-c089-4bde-8485-4afdc0cdf748
4d63d1cf-0e01-4815-bc88-b9361456b8aa
55562d4f-b3a0-462f-a0c6-48b48c6bb02f
5a21cf57-912e-497e-9cc8-a8f0bd9a76c5
60fa598d-3424-4bb3-b9ee-1c96d3cab1a5
7102c8c3-4c2b-49f2-8faa-ae795d910448
74170909-a42b-429f-9008-dc9b0ff40aa6
7d366a5e-7727-4fa9-a1e1-a1e2bd7cd644
8312e5e6-56d6-4767-ba83-a016a6c72e72
832df5c0-682d-4529-9236-27119ed80f76
84323afa-d57d-4ba3-8922-2fe2449bb064
8753393d-52d2-4c57-a0e9-0fbcd42b66ab
92c2c656-8364-4eb6-90ec-0170b3a16ae1
b08f185f-4e1e-4f04-a643-ffe747384077
b81fb187-74aa-4c4b-93d0-33dd456bc783
c17bd829-be23-45d4-b2b9-f251fe77ad6f
d3b0fc45-b4ac-4b0b-a461-9bd6f08378c0
e9f3b920-056c-4b07-bad8-23e6e973fe48
f309b97c-6c45-487e-86aa-8f7147bcecbb
f99d1bc6-5030-42ca-ac09-e2c4a33620c6
fb96cd1b-4f79-4fdb-a562-d046f0158f4b'''.splitlines()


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


class Post155PackageTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.board = self.root / 'board.json'
        self.original = b'{"milestone":"windows-10-l2","benches":{"A":{"held":true},"B":{"held":true,"release":"retain"}},"gates":{"W04":"kernel observation","W05":"installed observation"},"admissions":{}}'
        self.board.write_bytes(self.original)
        self.baseline = dict(parent=PARENT155, ids=IDS155, dvdProfile='protected-155', dvd=DVD155)
        self.rows = []
        for i, gate in enumerate(('W04', 'W04', 'W04', 'W05', 'W05'), 1):
            iso = self.root / f'fixture-{i}.iso'
            iso.write_bytes(f'disposable fixture media {i}'.encode('ascii'))
            self.rows.append(dict(trial=155 + i, run=f'{i:032x}', gate=gate, iso=iso.name,
                                  sha256=hashlib.sha256(iso.read_bytes()).hexdigest()))
        self.fifth = self.rows.pop()
        self.inputs = dict(schema='windows-10-l2-post155-campaign-v1', campaign='a' * 32,
                           expires='2026-12-05T00:00:00Z', rows=self.rows, baseline=self.baseline)

    def package(self, stage, **changes):
        spec = self.root / 'spec.json'
        spec.write_text(json.dumps(dict(self.inputs, **changes)), encoding='utf-8')
        return prepare(spec, self.board, stage)

    def test_unsigned_package_binds_original_inventory_and_each_future_row(self):
        scripts = ('Invoke-WindowsBootCampaign.ps1', 'WindowsBootCampaign.ps1', 'HvConsole.ps1', 'Post155Terminal.ps1')
        for count in (1, 4):
            rows = self.rows[:count]
            stage = self.root / str(count)
            plan = self.package(stage, rows=rows)
            manifest = b''.join(f'{digest(Path(__file__).resolve().parents[1] / s)}  {s}\n'.encode('ascii') for s in scripts)
            self.assertEqual((stage / 'code.manifest').read_bytes(), manifest)
            for script in scripts:
                self.assertEqual(digest(stage / script), digest(Path(__file__).resolve().parents[1] / script))
            proposal = stage / 'windows_l2.proposed.json'
            policy = json.loads(proposal.read_bytes())
            self.assertEqual(policy['benches']['A'], dict(held=False, release=f"windows-10-l2 campaign={self.inputs['campaign']} bench=A bounded-post-155"))
            self.assertEqual(policy['benches']['B'], dict(held=True, release='retain'))
            issues = {'W04': 219, 'W05': 263}
            self.assertEqual(policy['admissions'], {str(issues[r['gate']]): dict(gate=r['gate'], observation=policy['gates'][r['gate']]) for r in rows})
            expected = [self.inputs['schema'], f"campaign={self.inputs['campaign']}", 'bench=A',
                        'vm=HV-SVM-L1-A:af1b9ae6-ff90-4d62-9aab-43cb3794bf97', f"expires={self.inputs['expires']}",
                        f'manifest={hashlib.sha256(manifest).hexdigest()}', f'policy={digest(proposal)}',
                        f'parent={PARENT155}', f'ids={",".join(IDS155)}', f'dvd=protected-155 {DVD155}']
            for r in rows:
                expected.append(f"row={r['trial']} {r['run']} {issues[r['gate']]} {r['gate']} {r['sha256']}")
                self.assertEqual(digest(stage / 'media' / (r['sha256'] + '.iso')), r['sha256'])
            self.assertEqual(plan.read_bytes(), ('\n'.join(expected) + '\n').encode('ascii'))
            self.assertEqual(self.board.read_bytes(), self.original)
            for authority in ('grant.id', 'campaign.activation', 'campaign.bound'):
                self.assertFalse((stage / authority).exists())
            if os.name == 'nt' and count == 4:
                cmd = '$ErrorActionPreference="Stop"; (& $env:ENTRY -ReviewPlan $env:PLAN) | ConvertTo-Json -Compress -Depth 5'
                result = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', cmd],
                                        env=dict(os.environ, PLAN=str(plan), ENTRY=str(stage / scripts[0])),
                                        check=True, capture_output=True, text=True)
                review = json.loads(result.stdout)
                self.assertEqual(review['Action'], 'ReviewOnly')
                self.assertEqual(review['PlanSha256'], digest(plan))
                self.assertEqual([r['sha256'] for r in review['Rows']], [r['sha256'] for r in rows])
                self.assertIn(digest(plan), review['OwnerText'])

    def test_rejects_wrong_history_reused_allocations_and_unpinned_media(self):
        stage = self.root / 'not-created'
        first, second = self.rows[:2]
        spent = '2ef7a3337cac0ba2fad458d33150724c'
        old_campaign = 'dc1a45fac6f6940cfc6e05ebbb10da7d'
        for label, changes in (
                ('wrong existing parent', {'baseline': dict(self.baseline, parent=IDS155[0])}),
                ('wrong inventory', {'baseline': dict(self.baseline, ids=IDS155[1:] + ['ffffffff-ffff-ffff-ffff-ffffffffffff'])}),
                ('missing original id', {'baseline': dict(self.baseline, ids=IDS155[1:])}),
                ('wrong retained media', {'baseline': dict(self.baseline, dvd='f' * 64)}),
                ('wrong profile', {'baseline': dict(self.baseline, dvdProfile='protected-154')}),
                ('predicted off', {'baseline': dict(self.baseline, offSha256='f' * 64)}),
                ('missing dvd profile', {'baseline': {k: v for k, v in self.baseline.items() if k != 'dvdProfile'}}),
                ('spent campaign', {'campaign': old_campaign}), ('no rows', {'rows': []}),
                ('five rows', {'rows': [*self.rows, self.fifth]}),
                ('spent trial', {'rows': [dict(first, trial=155)]}),
                ('spent run', {'rows': [dict(first, run=spent)]}),
                ('campaign as run', {'rows': [dict(first, run=self.inputs['campaign'])]}),
                ('duplicate trial', {'rows': [first, dict(second, trial=first['trial'])]}),
                ('duplicate run', {'rows': [first, dict(second, run=first['run'])]}),
                ('duplicate actual image', {'rows': [first, dict(second, iso=first['iso'], sha256=first['sha256'])]}),
                ('pin from different image', {'rows': [dict(first, sha256=second['sha256'])]}),
                ('W05 first', {'rows': [dict(first, gate='W05')]})):
            with self.subTest(label=label):
                with self.assertRaises(ValueError):
                    self.package(stage, **changes)
                self.assertFalse(stage.exists())
                self.assertEqual(self.board.read_bytes(), self.original)


if __name__ == '__main__':
    unittest.main()
