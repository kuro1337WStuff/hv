"""Prepare an unsigned, offline Windows L2 campaign for independent review.

This command writes to a new directory only. It does not query Hyper-V, write
an active board, install a package, create an approval, or launch a worker.
"""

import argparse
import hashlib
import json
import re
import shutil
from datetime import datetime, timezone
from pathlib import Path
from uuid import UUID

SCRIPTS = ('Invoke-WindowsBootCampaign.ps1', 'WindowsBootCampaign.ps1', 'HvConsole.ps1')
VM = 'HV-SVM-L1-A:af1b9ae6-ff90-4d62-9aab-43cb3794bf97'
ISSUE = {'W04': 219, 'W05': 263}
SPENT = {'1f0eceeb4492541ab6a0b8bc6b49bd17', '2f7673deb7ef55c7bdab6cb772c3272c', 'e7e42cda4d7a4a81b2b1e765c8c5f1b0'}
DVD_PINS = {
    'loader': 'd4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98',
    'return': 'd4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e',
}


def digest(path):
    """Hash exact on-disk bytes, including source script line endings."""
    sha = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            sha.update(block)
    return sha.hexdigest()


def guid(value):
    """Accept a canonical, nonzero checkpoint identifier, never a display name."""
    parsed = UUID(value)
    if not parsed.int or str(parsed) != value:
        raise ValueError('expected lowercase, dashed, nonzero checkpoint ID')
    return value


def token(value, size):
    """Validate the adapter's lowercase identifiers before using them as fields."""
    if not isinstance(value, str) or not re.fullmatch('[0-9a-f]{%d}' % size, value):
        raise ValueError(f'expected {size} lowercase hexadecimal digits')
    return value


def unique_fields(pairs):
    """Reject duplicate spec keys rather than silently selecting the last baseline."""
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError('duplicate spec field')
    return fields


def prepare(spec_path, board_path, out):
    """Freeze reviewed input bytes; a failed or partial output is never reused."""
    spec = json.loads(spec_path.read_bytes(), object_pairs_hook=unique_fields)
    board = json.loads(board_path.read_bytes())
    if board['milestone'] != 'windows-10-l2' or board['benches']['B']['held'] is not True:
        raise ValueError('expected the Windows board with B held')
    campaign = token(spec['campaign'], 32)
    expires = spec['expires']
    deadline = datetime.strptime(expires, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)
    if deadline.strftime('%Y-%m-%dT%H:%M:%SZ') != expires:
        raise ValueError('expected UTC expiration to seconds')
    cold = spec['baseline']
    if not isinstance(cold, dict) or cold.keys() != {'parent', 'ids', 'dvdProfile', 'dvd'}:
        raise ValueError('baseline requires exactly parent, ids, dvdProfile and dvd')
    parent = guid(cold['parent'])
    ids = sorted(map(guid, cold['ids']))
    dvd = token(cold['dvd'], 64)
    profile = cold['dvdProfile']
    if not isinstance(profile, str) or profile not in DVD_PINS or dvd != DVD_PINS[profile]:
        raise ValueError('expected released DVD profile and matching SHA-256')
    if not 1 <= len(ids) <= 64 or len(ids) != len(set(ids)) or parent not in ids:
        raise ValueError('baseline must include the current parent exactly once')
    if not 1 <= len(spec['rows']) <= 4:
        raise ValueError('expected one to four prospective boots')
    last = 149
    runs, images = set(SPENT), {dvd}
    rows = []
    for entry in spec['rows']:
        trial, run, gate = entry['trial'], token(entry['run'], 32), entry['gate']
        if type(trial) is not int or not last < trial <= 999999999 or run in runs:
            raise ValueError('trials must increase above 149; run IDs must be new')
        if gate not in ISSUE or (not rows and gate != 'W04') or (rows and rows[-1][2] > gate):
            raise ValueError('expected W04 before W05')
        source = spec_path.parent / entry['iso']
        sha = token(entry['sha256'], 64)
        if sha in images or digest(source) != sha:
            raise ValueError('media reused or different from the reviewed SHA-256')
        rows.append((trial, run, gate, sha, source))
        last = trial
        runs.add(run)
        images.add(sha)
    out.mkdir(exist_ok=False)
    media = out / 'media'
    media.mkdir()
    for _, _, _, sha, source in rows:
        target = media / (sha + '.iso')
        shutil.copyfile(source, target)
        if digest(target) != sha:
            raise ValueError('media changed during packaging; discard partial output')
    for name in SCRIPTS:
        shutil.copyfile(Path(__file__).parent / name, out / name)
    manifest = out / 'code.manifest'
    manifest.write_bytes(''.join(f'{digest(out / name)}  {name}\n' for name in SCRIPTS).encode('ascii'))
    board['benches']['A'] = {'held': False, 'release': f'windows-10-l2 campaign={campaign} bench=A bounded-post-149'}
    board['admissions'] = {str(ISSUE[g]): {'gate': g, 'observation': board['gates'][g]} for _, _, g, _, _ in rows}
    proposal = out / 'windows_l2.proposed.json'
    proposal.write_bytes((json.dumps(board, indent=2, ensure_ascii=True) + '\n').encode('ascii'))
    plan = out / 'campaign.plan'
    fields = ['windows-10-l2-campaign-v2', f'campaign={campaign}', 'bench=A', f'vm={VM}', f'expires={expires}',
              f'manifest={digest(manifest)}', f'policy={digest(proposal)}', f'parent={parent}', f'ids={",".join(ids)}', f'dvd={profile} {dvd}']
    fields.extend(f'row={n} {r} {ISSUE[g]} {g} {sha}' for n, r, g, sha, _ in rows)
    plan.write_bytes(('\n'.join(fields) + '\n').encode('ascii'))
    return plan


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('spec', type=Path, help='reviewed JSON input specification')
    parser.add_argument('board', type=Path, help='current board; read only')
    parser.add_argument('output', type=Path, help='new offline directory')
    args = parser.parse_args()
    result = prepare(args.spec, args.board, args.output)
    print(f'Review only: {result} SHA256={digest(result)}; nothing installed or authorized.')
