"""Render archived, scoped functional checks; a missing record is not an outcome."""
import json
import textwrap
import xml.etree.ElementTree as ET

import cohort
import journal_dashboard as dashboard


COLUMNS = 4
MAX_REPORTS = 128
MAX_CELLS = 512
MAX_REPORT_BYTES = 128 * 1024

# Literal paints keep the light theme usable in static SVG rasterizers too.
_STYLE = """
text { font: 15px -apple-system, BlinkMacSystemFont, "Segoe UI", Helvetica, Arial, sans-serif; fill: #1f2328 }
.mono { font-family: ui-monospace, SFMono-Regular, Consolas, "Liberation Mono", monospace; font-size: 14px }
.heading { font-size: 24px; font-weight: 600 }
.section { font-size: 18px; font-weight: 600 }
.strong { font-weight: 600 }
.muted { fill: #59636e }
.small { font-size: 13px }
.paper { fill: #fff; stroke: #d1d9e0 }
.stripe { fill: #f6f8fa }
.head { fill: #eaeef2 }
.rule { fill: #d1d9e0 }
.focus { fill: #ddf4ff }
.accent { fill: #0969da }
.passed { fill: #1a7f37 }
.failed { fill: #cf222e }
.partial, .held { fill: #805500 }
.skipped, .not-run, .unmeasured { fill: #444c56 }
@media (prefers-color-scheme: dark) {
  text { fill: #e6edf3 }
  .muted { fill: #9198a1 }
  .paper { fill: #0d1117; stroke: #3d444d }
  .stripe { fill: #161b22 }
  .head { fill: #21262d }
  .rule { fill: #3d444d }
  .focus { fill: #0c2d6b }
  .accent { fill: #79c0ff }
  .passed { fill: #3fb950 }
  .failed { fill: #ff7b72 }
  .partial, .held { fill: #e3b341 }
  .skipped, .not-run, .unmeasured { fill: #b1bac4 }
}
"""


def _report(directory, filename):
    name = dashboard.relative(filename)
    cohort.require(name.endswith('.json'), 'archived report must be a .json file')
    path = (directory / name).resolve()
    cohort.require(path.is_relative_to(directory), 'archived report leaves manifest directory')
    cohort.require(path.is_file(), 'archived report is not a regular file')
    with path.open('rb') as stream:
        data = stream.read(MAX_REPORT_BYTES + 1)
    cohort.require(len(data) <= MAX_REPORT_BYTES, 'archived report exceeds 128 KiB')
    report = json.loads(data.decode('utf-8'), object_pairs_hook=cohort.unique_fields)
    cohort.keys(report, ('title', 'records', 'comparisons'))
    dashboard.label(report['title'])
    records = report['records']
    cohort.require(isinstance(records, list) and 1 <= len(records) <= 64, 'expected 1–64 evidence rows')
    # This view consumes functional records only. Never follow a timing arm or a journal citation.
    pairs = report['comparisons']
    cohort.require(isinstance(pairs, list) and len(pairs) <= 16, 'expected 0–16 comparisons')
    return records


def _matrix(files, directory):
    cohort.require(isinstance(files, list) and len(files) <= MAX_REPORTS, f'expected 0–{MAX_REPORTS} archived reports')
    cells, labels = {}, {}
    for filename in files:
        seen = set()
        for record in _report(directory, filename):
            cohort.keys(record, ('label', 'scope', 'status', 'trial', 'commit', 'source'))
            label = dashboard.label(record['label'])
            scope, status = record['scope'], record['status']
            cohort.require(scope in dashboard.SCOPES and isinstance(status, str) and status in dashboard.STATUSES,
                           'unknown scope or status')
            check = (scope, label.casefold())
            cohort.require(check not in seen, 'duplicate evidence row in archived report')
            seen.add(check)
            labels[check] = min(labels.get(check, label), label)
            commit = dashboard.revision(record['commit'])
            trial = dashboard.field(record['trial'], r'[0-9]{3,6}', 'trial')
            source = dashboard.relative(record['source'])
            cell = (*check, commit)
            observation = (status, trial, source)
            cohort.require(cells.setdefault(cell, observation) == observation,
                           f'conflicting outcome or source for {scope}: {label} at {commit}')
            cohort.require(len(cells) <= MAX_CELLS, f'expected at most {MAX_CELLS} distinct outcome cells')
    return cells, labels


def render(manifest, directory):
    cohort.keys(manifest, ('title', 'reports', 'benchmarks'))
    title = dashboard.label(manifest['title'])
    cells, labels = _matrix(manifest['reports'], directory.resolve())
    # Keep the chronological citation keys independent of the newest-first display.
    sources = sorted({(scope, commit, trial, path) for (scope, _, commit), (_, trial, path) in cells.items()},
                     key=lambda s: (dashboard.SCOPES.index(s[0]), int(s[2]), s[1], s[2], s[3]))
    source_ids = {s: f'S{i:03}' for i, s in enumerate(sources, 1)}
    builds_in_order = dict.fromkeys((scope, commit) for scope, commit, _, _ in sources)
    build_ids = {build: f'B{i:03}' for i, build in enumerate(builds_in_order, 1)}
    # Sources are chronological within each scope; preserve the spelling of the newest trial ID.
    newest = {(scope, commit): trial for scope, commit, trial, _ in sources}
    latest = max(newest.values(), key=int, default=None)
    latest_number = int(latest) if latest is not None else -1
    latest_scopes = {scope for (scope, _), trial in newest.items() if int(trial) == latest_number}
    latest_checks = {(scope, name) for (scope, name, _), (_, trial, _) in cells.items() if int(trial) == latest_number}

    svg = ET.Element('svg', xmlns='http://www.w3.org/2000/svg', width='960', role='img',
                     attrib={'aria-labelledby': 'title desc'})
    ET.SubElement(svg, 'title', id='title').text = 'Functional outcome matrix: ' + title
    ET.SubElement(svg, 'desc', id='desc').text = (
        'Checks grouped by execution scope against cited build revisions. Every recorded status has a source key. '
        'Not recorded means no archived record for that check and build; it is not a pass, failure, or not-run result.'
        + (f' Records from the latest cited trial, {latest}, are marked latest.' if latest else ''))
    ET.SubElement(svg, 'style').text = _STYLE

    def box(x, y, width, height, style):
        return ET.SubElement(svg, 'rect', x=str(x), y=str(y), width=str(width), height=str(height),
                             attrib={'class': style})

    def text(x, y, value, style):
        ET.SubElement(svg, 'text', x=str(x), y=str(y), attrib={'class': style}).text = value

    paper = box(0.5, 0.5, 959, 0, 'paper')
    paper.set('rx', '6')
    text(20, 36, 'Functional outcomes by build', 'heading')
    text(20, 61, title, 'muted')
    if latest:
        box(736, 14, 204, 33, 'focus').set('rx', '5')
        text(748, 36, f'Latest cited trial: {latest}', 'strong accent')
    box(20, 77, 920, 1, 'rule')
    text(20, 102, 'Compare builds within each scope, newest evidence first. Match S-keys to the source index below.', 'strong')
    text(20, 125, 'NOT RECORDED means no archived record; NOT-RUN is explicit. Checks absent across a panel are omitted.', 'muted')
    y = 148
    for scope in sorted(dashboard.SCOPES, key=lambda s: s not in latest_scopes):
        builds = sorted((commit for s, commit in build_ids if s == scope), key=lambda c: -int(newest[scope, c]))
        checks = sorted((name for s, name in labels if s == scope), key=lambda name: ((scope, name) not in latest_checks, name))
        for start in range(0, len(builds), COLUMNS):
            panel = builds[start:start + COLUMNS]
            box(20, y, 920, 54, 'head')
            text(32, y + 23, scope.capitalize(), 'section')
            text(32, y + 43, 'CHECK', 'small muted strong')
            for i, commit in enumerate(panel):
                x = 312 + i * 157
                if int(newest[scope, commit]) == latest_number:
                    box(x, y, 157, 54, 'focus')
                    box(x, y, 157, 2, 'accent')
                    text(x + 64, y + 23, 'LATEST', 'small strong accent')
                else:
                    text(x + 64, y + 23, 'Trial ' + newest[scope, commit], 'small muted')
                text(x + 12, y + 23, build_ids[scope, commit], 'mono strong')
                text(x + 12, y + 43, commit[:12], 'mono muted')
            y += 54
            stripe = False
            for name in checks:
                if not any((scope, name, commit) in cells for commit in panel):
                    continue
                lines = textwrap.wrap(labels[scope, name], width=30)
                height = max(54, 20 + 18 * len(lines))
                if stripe:
                    box(20, y, 920, height, 'stripe')
                stripe = not stripe
                baseline = y + (height - 18 * (len(lines) - 1)) // 2 + 5
                for i, line in enumerate(lines):
                    text(32, baseline + i * 18, line, 'mono')
                for i, commit in enumerate(panel):
                    x = 324 + i * 157
                    record = cells.get((scope, name, commit))
                    if record is None:
                        text(x, y + height // 2 + 5, 'NOT RECORDED', 'small muted')
                    else:
                        status, trial, path = record
                        text(x, y + height // 2 - 2, status.upper(), 'strong ' + status)
                        key = source_ids[scope, commit, trial, path]
                        current = int(trial) == latest_number
                        text(x, y + height // 2 + 17, key + (' · latest' if current else ''),
                             'mono accent' if current else 'mono muted')
                y += height
            box(20, y, 920, 1, 'rule')
            y += 20
    if not cells:
        text(20, y + 23, 'No archived functional records.', 'section')
        y += 50
    else:
        text(20, y + 20, 'Source index', 'section')
        text(20, y + 44, 'Repository-relative journal paths, in source-key order.', 'muted')
        y += 57
        for i, s in enumerate(sources):
            scope, commit, trial, path = s
            if i % 2 == 0:
                box(20, y, 920, 54, 'stripe')
            text(32, y + 21, f'{source_ids[s]}   {build_ids[scope, commit]}   {scope}   trial {trial}   commit {commit}',
                 'mono strong')
            text(32, y + 42, path, 'mono muted')
            y += 54
    height = str(y + 16)
    paper.set('height', str(y + 15))
    svg.set('viewBox', '0 0 960 ' + height)
    svg.set('height', height)
    return ET.tostring(svg, encoding='utf-8', xml_declaration=True) + b'\n'
