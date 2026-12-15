"""Prepare offline inputs to a one-decision W04 task campaign; never activate or run it.

Plan bytes bind the bench, starting terminal, host runner, time/attempt limits and
board, not future guest ISO bytes. A manager packages each tested guest image and
its evidence question in a new directory without changing the owner-approved plan.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
from uuid import uuid4

from prepare_windows_campaign import VM, digest, guid, token, unique_fields

SCRIPTS = ('Invoke-W04Investigation.ps1', 'W04InvestigationLedger.ps1',
           'W04InvestigationBench.ps1', 'Invoke-WindowsBootCampaign.ps1',
           'WindowsBootCampaign.ps1', 'HvConsole.ps1')


def record(kind, **fields):
    """Serialize canonical ASCII LF records, rejecting accidental field injection."""
    if any(not re.fullmatch(r'[ -~]+', str(v)) for v in fields.values()):
        raise ValueError('empty, multiline or non-ASCII record field')
    return (kind + '\n' + ''.join(f'{k}={v}\n' for k, v in fields.items())).encode('ascii')


def load(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique_fields)


def save_new(path, data):
    with path.open('xb') as f:
        f.write(data)


def prepare(a):
    """Make a prospective installation and separate proposed board; never change the active board."""
    vm = VM.split(':')[1]
    if not 2 <= a.attempts <= 256 or not 157 <= a.first_trial <= 999999999 - a.attempts + 1:
        raise ValueError('invalid task attempt budget or first trial')
    cutoff = datetime.strptime(a.expires, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)
    seconds = (cutoff - datetime.now(timezone.utc)).total_seconds()
    if not 0 < seconds <= 90 * 86400 or cutoff.strftime('%Y-%m-%dT%H:%M:%SZ') != a.expires:
        raise ValueError('select a future UTC campaign cutoff within 90 days')
    campaign = uuid4().hex
    b = load(a.board)
    if b['milestone'] != 'windows-10-l2' or b['benches']['B']['held'] is not True:
        raise ValueError('expected a Windows L2 board with B held')
    b['benches']['A'] = {'held': False, 'release': f'windows-10-l2 campaign={campaign} bench=A w04-investigation'}
    b['admissions'] = {'219': {'gate': 'W04', 'observation': b['gates']['W04']}}
    proposal = (json.dumps(b, indent=2, ensure_ascii=True) + '\n').encode('ascii')
    run = token(a.source_run, 32)
    baseline = dict(sourceRun=run, sourceBoot=token(a.source_boot, 64), sourceFrame=token(a.source_frame, 64),
                    sourceMedia=token(a.source_media, 64), sourceParent=guid(a.source_parent),
                    sourceTree=token(a.source_tree, 64))
    a.out.mkdir(exist_ok=False)
    store = a.out / campaign
    store.mkdir()
    (store / 'media').mkdir()
    for name in SCRIPTS:
        shutil.copyfile(Path(__file__).with_name(name), store / name)
    manifest = ''.join(f'{digest(store / name)}  {name}\n' for name in SCRIPTS).encode('ascii')
    save_new(store / 'code.manifest', manifest)
    save_new(a.out / 'windows_l2.proposed.json', proposal)
    save_new(store / 'campaign.plan', record('w04-investigation-v2', campaign=campaign, bench='A', vm=vm,
             issue=219, gate='W04', expires=a.expires, attempts=a.attempts, firstTrial=a.first_trial, **baseline,
             manifest=hashlib.sha256(manifest).hexdigest(), policy=hashlib.sha256(proposal).hexdigest()))
    print(f'Review only: {store / "campaign.plan"}  SHA256={digest(store / "campaign.plan")}')


def candidate(a):
    """Pin a reviewed guest build, predecessor and guest observation; no host recipe is data."""
    commit = token(a.commit, 40)
    prior = token(a.prior_boot, 64)
    if (not 1 <= a.slot <= 256 or not 157 <= a.trial <= 999999999 or
            not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9 .,():/_+\-]{0,159}', a.observation) or
            not a.iso.is_file() or a.iso.suffix.lower() != '.iso' or not a.iso.stat().st_size):
        raise ValueError('invalid slot, trial, observation or ISO')
    h = token(a.sha256, 64)
    if digest(a.iso) != h:
        raise ValueError('candidate ISO differs from the reviewed build hash')
    a.out.mkdir(exist_ok=False)
    media = a.out / 'media'
    media.mkdir()
    image = media / (h + '.iso')
    shutil.copyfile(a.iso, image)
    if digest(image) != h:
        raise ValueError('source ISO changed during copy; do not stage this packet')
    leaf = a.out / f'candidate-{a.slot}.txt'
    save_new(leaf, record('w04-candidate-v1', slot=a.slot, trial=a.trial, run=uuid4().hex, gate='W04', issue=219,
                          commit=commit, iso=h, priorBoot=prior, observation=a.observation))
    print(f'Candidate packet only: {leaf}; no approval, activation or VM action.')


def review(a):
    """Prepare a manager-reviewed disposition; only an actual guest transcript may claim goal."""
    if not 1 <= a.slot <= 256 or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._-]{0,63}', a.reviewer):
        raise ValueError('invalid slot or reviewer identity')
    if (a.evidence is not None) != (a.disposition == 'goal'):
        raise ValueError('only goal requires a same-run guest transcript')
    run = token(a.run, 32)
    evidence = a.evidence.read_bytes() if a.evidence is not None else None
    if evidence is not None and (not evidence.startswith(f'windows-10-l2-guest-v1\nrun={run}\n'.encode()) or
                                 len(evidence) > 8192):
        raise ValueError('guest transcript is oversized or from a different run')
    data = record('w04-review-v1', plan=token(a.plan, 64), slot=a.slot, run=run, boot=token(a.boot, 64),
                  frame=token(a.frame, 64), reviewer=a.reviewer, disposition=a.disposition,
                  evidence=hashlib.sha256(evidence).hexdigest() if evidence is not None else 'none')
    a.out.mkdir(exist_ok=False)
    if evidence is not None:
        save_new(a.out / f'evidence-{a.slot}.txt', evidence)
    save_new(a.out / f'review-{a.slot}.txt', data)
    print(f'Manager review packet only: {a.out}; not an owner decision.')


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(required=True)
    plan = sub.add_parser('plan', help='prepare a new rollback-first campaign for review')
    plan.add_argument('board', type=Path)
    plan.add_argument('out', type=Path)
    for key in ('expires', 'source-run', 'source-boot', 'source-frame', 'source-media', 'source-parent', 'source-tree'):
        plan.add_argument('--' + key, required=True)
    plan.add_argument('--attempts', type=int, required=True)
    plan.add_argument('--first-trial', type=int, required=True)
    plan.set_defaults(action=prepare)
    row = sub.add_parser('candidate', help='manager: package a tested in-scope build after activation')
    row.add_argument('iso', type=Path)
    row.add_argument('out', type=Path)
    row.add_argument('--slot', type=int, required=True)
    row.add_argument('--trial', type=int, required=True)
    for key in ('commit', 'sha256', 'prior-boot', 'observation'):
        row.add_argument('--' + key, required=True)
    row.set_defaults(action=candidate)
    disposition = sub.add_parser('review', help='manager: record a same-run observation without owner reapproval')
    disposition.add_argument('out', type=Path)
    disposition.add_argument('--slot', type=int, required=True)
    disposition.add_argument('--disposition', choices=('iterate', 'goal', 'hold'), required=True)
    disposition.add_argument('--evidence', type=Path, help='existing same-run guest transcript for goal only')
    for key in ('plan', 'run', 'boot', 'frame', 'reviewer'):
        disposition.add_argument('--' + key, required=True)
    disposition.set_defaults(action=review)
    return parser


if __name__ == '__main__':
    p = arguments()
    args = p.parse_args()
    try:
        args.action(args)
    except (OSError, KeyError, TypeError, ValueError) as exc:
        p.exit(2, f'Not prepared: {exc}\n')
