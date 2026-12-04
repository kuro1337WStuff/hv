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
from time import time_ns
from uuid import UUID

SCRIPTS = ('Invoke-WindowsBootCampaign.ps1', 'WindowsBootCampaign.ps1', 'HvConsole.ps1')
VM = 'HV-SVM-L1-A:af1b9ae6-ff90-4d62-9aab-43cb3794bf97'
ISSUE = {'W04': 219, 'W05': 263}
SPENT = {'1f0eceeb4492541ab6a0b8bc6b49bd17', '2f7673deb7ef55c7bdab6cb772c3272c', 'e7e42cda4d7a4a81b2b1e765c8c5f1b0'}
DVD_PINS = {
    'loader': 'd4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98',
    'return': 'd4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e',
}
POST153 = 'windows-10-l2-post153-v3'
SOURCE_RUN = 'ef9994a8f9974b129a0cb6e24d8be560'
SOURCE_PLAN = '400eb15e6457c15128d72432856fa4608a421f38d455f48be85545e77090acd9'
SOURCE_BOOT = 'c05e7d4f45846eb45d0698f58b6c54ef143f6152ea92000db21c0fef461de145'
SOURCE_COMPLETE = 'cc75ae3c626c46eaa0c67d51fb6801de6686dd2cdfa1b815fe4f99ed94748b08'
SOURCE_CHILD = 'd3b0fc45-b4ac-4b0b-a461-9bd6f08378c0'
SOURCE_IDS = 'ba4788398507645406515acd3fd65052c65fc252da1f366f6a133834c0da7619'
SAVED_RGB = 'ca546b24719478ff7d7a9eab98412569239944c7a7d0614deb297d288a229a4e'
CALLER = '6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5'
# Withdrawn/unbooted allocations are not fresh identities either.
PRIOR_IDS = SPENT | {SOURCE_RUN, 'b66353aa81bb4d6ea35ef66833c43db7',
                     'bb13f669722e46b9b9fe1f259ccb4a08', '661b66db3cd94b6b890778f3a9f171d4',
                     '48d92b337ade4eeb9fc8ce6e570cbd8f', '2ba3e10b2354459eac669291c3966dca'}

POST154 = 'windows-10-l2-post154-v4'
POST155 = 'windows-10-l2-post155-campaign-v1'
CHILD155 = '1fe1ebba-e245-4e6f-bf23-bc9c1e4786d9'
IDS155 = '9cac51bbc374885346a66d61f5faf5210001cd2d34350f076dca82e0d5baefe4'
RUN155 = '2ef7a3337cac0ba2fad458d33150724c'
CAMPAIGN155 = 'dc1a45fac6f6940cfc6e05ebbb10da7d'
DEVICE = '06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6'
RUN154 = '51b3e55f22a74d97bb48af428e1ca000'
CHILD154 = 'fb96cd1b-4f79-4fdb-a562-d046f0158f4b'
IDS154 = '22371bc56703555ab0e29b24f77d6daa14a09dd74678f69f92d855a368e5ce52'
# Earlier W04 loader runs 145/146 predate the v2 spent list; nil is no allocation.
PRIOR154 = PRIOR_IDS | {RUN154, 'd629e29b8ef241ce9e3653367ccf7250', '6ca10447936e52d8a8ff4f7ba4ac5c58',
                       '3a77382b28295313ba55d492d971ed8f', '0' * 32}
OFF154 = {
    'stage': '154-preserve-v1', 'phase': 'off', 'vm': VM.split(':')[1], 'run': RUN154,
    'source_plan_sha256': '78f481a168565dfccb25d66326bb30169533c2371313d8f55b939e3c452e4643',
    'source_boot_sha256': 'e5eb95c4af19893954c7ba41b9a03187a67edd6576ca960a52377c1149446bc7',
    'source_complete_sha256': '7df393ee8c7c04fa342f92a266efaad957b8c58ec6b54f62449a35f6efc1052a',
    'module_sha256': '84be49614430ffab0bfb62619fe4e59fc7f63ef0f338c47a73cd874697d903ce',
    'inspection_sha256': '710cf4ea95b7219a716a3938f086dcc54a0131b5d37c35dc49672d27a176698c',
    'operation': 'checkpoint-standard-once-verify-saved-turnoff-once', 'saved_parent': CHILD154,
    'live_rgb565_sha256': '306c29ce8de86aa7df3ef8ad7116126d8cd6442d78a48d8d6cc3cfb8ddf5392a',
    'expected_saved_rgb565_sha256': '3043f2c46eb67d5e7806be4f29e4252dcd45b72a6bddf04cb09854cbe62d357c',
    'state': 'Off',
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


def read_off(spec_path, cold):
    """Read the hash-bound copy only. This is not the installed proof or a grant."""
    if (not isinstance(cold, dict) or cold.keys() != {'offReceipt', 'offSha256'} or
            not isinstance(cold['offReceipt'], str) or not cold['offReceipt']):
        raise ValueError('baseline requires only offReceipt and offSha256')
    with (spec_path.parent / cold['offReceipt']).open('rb') as stream:
        raw = stream.read(16385)
    if len(raw) > 16384 or hashlib.sha256(raw).hexdigest() != token(cold['offSha256'], 64):
        raise ValueError('wrong custody Off receipt bytes')
    return raw


def post153_baseline(spec_path, cold):
    off = json.loads(read_off(spec_path, cold), object_pairs_hook=unique_fields)
    expected = {'stage': '153-preserve-v1', 'phase': 'off', 'state': 'Off', 'vm': VM.split(':')[1],
                'run': SOURCE_RUN, 'source_plan_sha256': SOURCE_PLAN, 'source_boot_sha256': SOURCE_BOOT,
                'source_complete_sha256': SOURCE_COMPLETE, 'saved_parent': SOURCE_CHILD,
                'operation': 'checkpoint-standard-once-verify-saved-turnoff-once', 'saved_rgb565_sha256': SAVED_RGB,
                'live_rgb565_sha256': '40c1f0cc15a13fccf3df875c0f540fcf422074c8871c8295381b1d3158df7233'}
    if any(off.get(k) != v for k, v in expected.items()):
        raise ValueError('Off receipt does not identify the preserved 153 terminal')
    for field in ('intent_sha256', 'saved_receipt_sha256', 'poweroff_receipt_sha256', 'inspection_sha256', 'module_sha256'):
        token(off[field], 64)
    if (not isinstance(off['approval_id'], str) or not re.fullmatch(r'[1-9][0-9]{0,18}', off['approval_id']) or
            not 7389430529 < int(off['approval_id']) <= 2**63 - 1 or
            any(type(off[k]) is not int or not 0 < off[k] < 2**31 for k in ('apply_pid', 'verify_pid')) or
            off['apply_pid'] == off['verify_pid']):
        raise ValueError('expected separate custody approval and Off verifier')
    if (not re.fullmatch(r'[1-9][0-9]{17}', off['observed_utc_ticks']) or
            not re.fullmatch(r'[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{7}Z', off['verified_utc'])):
        raise ValueError('missing custody verification time')
    verified = datetime.strptime(off['verified_utc'][:19], '%Y-%m-%dT%H:%M:%S')
    if verified >= datetime.strptime(off['expires'], '%Y-%m-%dT%H:%M:%SZ'):
        raise ValueError('late custody verification')
    parent = guid(off['saved_checkpoint'])
    ids = list(map(guid, off['checkpoint_ids']))
    original = [i for i in ids if i not in (parent, SOURCE_CHILD)]
    if (len(ids) != 23 or ids != sorted(set(ids)) or len(original) != 21 or
            hashlib.sha256((''.join(i + '\n' for i in original)).encode('ascii')).hexdigest() != SOURCE_IDS):
        raise ValueError('wrong preserved terminal inventory')
    return parent, ids, 'protected-153', DVD_PINS['return']


def utc_ticks(value, fractional=False):
    """Compare native DateTime ticks without rounding the 7th fractional digit."""
    stamp = r'[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}'
    if not isinstance(value, str) or not re.fullmatch(stamp + (r'\.[0-9]{7}Z' if fractional else 'Z'), value):
        raise ValueError('invalid custody UTC timestamp')
    t = datetime.strptime(value[:19], '%Y-%m-%dT%H:%M:%S')
    return (((t.toordinal() - 1) * 86400 + t.hour * 3600 + t.minute * 60 + t.second) * 10_000_000
            + (int(value[20:27]) if fractional else 0))


def post154_baseline(spec_path, cold, expires):
    off = json.loads(read_off(spec_path, cold).decode('utf-8'), object_pairs_hook=unique_fields)
    variable = {'approval_id', 'expires', 'saved_checkpoint', 'checkpoint_ids', 'intent_sha256',
                'observed_saved_rgb565_sha256', 'saved_receipt_sha256', 'observed_utc_ticks',
                'apply_pid', 'poweroff_receipt_sha256', 'verified_utc', 'verify_pid'}
    if (not isinstance(off, dict) or off.keys() != OFF154.keys() | variable or
            any(off[k] != value for k, value in OFF154.items()) or
            off['observed_saved_rgb565_sha256'] != OFF154['expected_saved_rgb565_sha256']):
        raise ValueError('expected complete #310 VerifiedOff receipt and observed 154 Saved frame')
    if (not isinstance(off['approval_id'], str) or not re.fullmatch(r'[1-9][0-9]{0,18}', off['approval_id']) or
            not 7392186820 < int(off['approval_id']) <= 2**63 - 1 or
            any(type(off[k]) is not int or not 0 < off[k] < 2**31 for k in ('apply_pid', 'verify_pid')) or
            off['apply_pid'] == off['verify_pid']):
        raise ValueError('expected distinct custody authorization and fresh Off verifier process')
    ticks = off['observed_utc_ticks']
    if not isinstance(ticks, str) or not re.fullmatch(r'[1-9][0-9]{17}', ticks):
        raise ValueError('invalid observed poweroff ticks')
    verified = utc_ticks(off['verified_utc'], fractional=True)
    cutoff = utc_ticks(off['expires'])
    finished = utc_ticks('2026-12-03T21:44:42.2796099Z', fractional=True)
    now = utc_ticks('1970-01-01T00:00:00Z') + time_ns() // 100
    if (not finished < int(ticks) < verified < cutoff or int(ticks) < cutoff - 86400 * 10_000_000 or
            verified > now or verified >= utc_ticks(expires)):
        raise ValueError('154 terminal preservation outside custody or successor window')
    if (not isinstance(off['saved_checkpoint'], str) or not isinstance(off['checkpoint_ids'], list) or
            any(not isinstance(i, str) for i in off['checkpoint_ids'])):
        raise ValueError('invalid Saved checkpoint identities')
    parent = guid(off['saved_checkpoint'])
    ids = list(map(guid, off['checkpoint_ids']))
    old = [i for i in ids if i != parent]
    if (len(ids) != 25 or ids != sorted(set(ids)) or len(old) != 24 or CHILD154 not in old or
            hashlib.sha256(('\n'.join(old) + '\n').encode('ascii')).hexdigest() != IDS154):
        raise ValueError('expected unchanged 24-ID inventory and one new Saved child of 154')

    # #310's off record extends its exact poweroff record, which itself extends
    # saved. Recover both compact ASCII preimages; never trust a loose hash field.
    # Only the installed verifier can authenticate the original intent and grant.
    token(off['intent_sha256'], 64)
    prior = off.copy()
    for phase, field, extra in (
            ('poweroff', 'poweroff_receipt_sha256', ('verified_utc', 'verify_pid')),
            ('saved', 'saved_receipt_sha256', ('state', 'observed_utc_ticks', 'apply_pid'))):
        pin = token(prior.pop(field), 64)
        for k in extra:
            del prior[k]
        prior['phase'] = phase
        if hashlib.sha256(json.dumps(prior, separators=(',', ':')).encode('ascii')).hexdigest() != pin:
            raise ValueError(f'broken #310 {phase} receipt link')
    return parent, ids, 'protected-154', CALLER


def prepare(spec_path, board_path, out):
    """Freeze reviewed input bytes; a failed or partial output is never reused."""
    spec = json.loads(spec_path.read_bytes(), object_pairs_hook=unique_fields)
    if not isinstance(spec, dict):
        raise ValueError('expected a campaign spec object')
    post155 = spec.get('schema') == POST155
    successor = 'schema' in spec and not post155
    if 'schema' in spec and (spec['schema'] not in (POST153, POST154, POST155) or
                            spec.keys() != {'schema', 'baseline', 'campaign', 'expires', 'rows'}):
        raise ValueError('unknown successor spec schema or fields')
    board = json.loads(board_path.read_bytes(), object_pairs_hook=unique_fields)
    if board['milestone'] != 'windows-10-l2' or board['benches']['B']['held'] is not True:
        raise ValueError('expected the Windows board with B held')
    campaign = token(spec['campaign'], 32)
    expires = spec['expires']
    if not isinstance(expires, str):
        raise ValueError('expected UTC expiration to seconds')
    deadline = datetime.strptime(expires, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)
    if deadline.strftime('%Y-%m-%dT%H:%M:%SZ') != expires:
        raise ValueError('expected UTC expiration to seconds')
    cold = spec['baseline']
    post154 = spec.get('schema') == POST154
    if successor:
        prior_ids = PRIOR154 if post154 else PRIOR_IDS
        if campaign in prior_ids or not isinstance(spec['rows'], list) or len(spec['rows']) != 1:
            raise ValueError('successor requires a fresh campaign and exactly one row')
        if post154:
            parent, ids, profile, dvd = post154_baseline(spec_path, cold, expires)
        else:
            parent, ids, profile, dvd = post153_baseline(spec_path, cold)
    elif not isinstance(cold, dict) or cold.keys() != {'parent', 'ids', 'dvdProfile', 'dvd'}:
        raise ValueError('baseline requires exactly parent, ids, dvdProfile and dvd')
    else:
        parent = guid(cold['parent'])
        ids = sorted(map(guid, cold['ids']))
        dvd = token(cold['dvd'], 64)
        profile = cold['dvdProfile']
        if post155:
            prior_ids = PRIOR154 | {RUN155, CAMPAIGN155}
            if (not isinstance(cold['ids'], list) or parent != CHILD155 or len(ids) != 26 or
                    hashlib.sha256(('\n'.join(ids) + '\n').encode('ascii')).hexdigest() != IDS155 or
                    profile != 'protected-155' or dvd != DEVICE or campaign in prior_ids):
                raise ValueError('expected fresh allocation and the exact running 155 terminal inventory and DVD')
        elif not isinstance(profile, str) or profile not in DVD_PINS or dvd != DVD_PINS[profile]:
            raise ValueError('expected released DVD profile and matching SHA-256')
    if not 1 <= len(ids) <= 64 or len(ids) != len(set(ids)) or parent not in ids:
        raise ValueError('baseline must include the current parent exactly once')
    if not isinstance(spec['rows'], list) or not 1 <= len(spec['rows']) <= 4:
        raise ValueError('expected one to four prospective boots')
    last = 155 if post155 else 149
    runs = prior_ids | {campaign} if post155 else set(SPENT)
    images = {dvd, *DVD_PINS.values(), CALLER} if post155 else {dvd}
    rows = []
    for entry in spec['rows']:
        if (successor or post155) and (not isinstance(entry, dict) or entry.keys() != {'trial', 'run', 'gate', 'iso', 'sha256'} or
                          not isinstance(entry['iso'], str) or not entry['iso']):
            raise ValueError('unexpected successor row fields')
        trial, run, gate = entry['trial'], token(entry['run'], 32), entry['gate']
        if successor and (type(trial) is not int or trial <= (154 if post154 else 153) or
                          run in prior_ids or run == campaign or gate != 'W04' or
                          entry['sha256'] != (DEVICE if post154 else CALLER)):
            raise ValueError('expected a fresh #219/W04 row with the ' +
                             ('#307 source-device pin' if post154 else '#285 caller pin'))
        if type(trial) is not int or not last < trial <= 999999999 or run in runs:
            raise ValueError(f'trials must increase above {last}; run IDs must be new')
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
    scripts = SCRIPTS + ('Post155Terminal.ps1',) if post155 else SCRIPTS
    for name in scripts:
        shutil.copyfile(Path(__file__).parent / name, out / name)
    manifest = out / 'code.manifest'
    manifest.write_bytes(''.join(f'{digest(out / name)}  {name}\n' for name in scripts).encode('ascii'))
    scope = ('bounded-post-155' if post155 else 'one-post-154-source-device' if post154
             else 'one-post-153-caller' if successor else 'bounded-post-149')
    board['benches']['A'] = {'held': False, 'release': f'windows-10-l2 campaign={campaign} bench=A {scope}'}
    board['admissions'] = {str(ISSUE[g]): {'gate': g, 'observation': board['gates'][g]} for _, _, g, _, _ in rows}
    proposal = out / 'windows_l2.proposed.json'
    proposal.write_bytes((json.dumps(board, indent=2, ensure_ascii=True) + '\n').encode('ascii'))
    plan = out / 'campaign.plan'
    fields = [spec.get('schema', 'windows-10-l2-campaign-v2'), f'campaign={campaign}', 'bench=A', f'vm={VM}', f'expires={expires}',
              f'manifest={digest(manifest)}', f'policy={digest(proposal)}', f'parent={parent}', f'ids={",".join(ids)}', f'dvd={profile} {dvd}']
    if successor:
        fields.append('off=' + cold['offSha256'])
    fields.extend(f'row={n} {r} {ISSUE[g]} {g} {sha}' for n, r, g, sha, _ in rows)
    plan.write_bytes(('\n'.join(fields) + '\n').encode('ascii'))
    return plan


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('spec', type=Path, help='reviewed JSON input specification')
    parser.add_argument('board', type=Path, help='current board; read only')
    parser.add_argument('output', type=Path, help='new offline directory')
    args = parser.parse_args()
    try:
        result = prepare(args.spec, args.board, args.output)
    except (ValueError, OSError) as exc:
        parser.exit(2, f'{parser.prog}: {exc}\n')
    print(f'Review only: {result} SHA256={digest(result)}; nothing installed or authorized.')
