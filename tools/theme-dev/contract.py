"""Compare fixture routes with actual handleRequest() responses, not mock traffic."""
import argparse
import json
from collections import Counter, defaultdict
from itertools import groupby
import subprocess
from urllib.parse import parse_qsl, urlsplit

from serve import ROOT, SCENARIOS, digest, encode

PROGRAM = ROOT / 'Firmware/.pio/build/native/program'
GOLDEN = SCENARIOS.parent / 'native-deltas.txt'


def replay(scenario, rows):
    routes = {row['path']: row['body'] for row in rows if row['status'] == 200}
    seed = dict(name=routes['/status?device']['device']['name'],
                inputs=routes['/status?inputs&outputs']['inputs'],
                restricted=scenario == 'restricted', noSD=scenario == 'no-sd',
                fresh=scenario == 'fresh', locked=scenario == 'locked')
    for field in ('config', 'tables'):
        if '/' + field + '.txt' in routes and not (field == 'config' and seed['fresh']):
            seed[field] = encode(routes['/' + field + '.txt']).decode()
    for path, body in routes.items():
        if path.startswith('/query?select='):
            name = body['labels'][1]
            seed['channel'] = next(i for i, item in enumerate(routes['/config.txt']['inputs'])
                                   if item and item['name'] == name)
            seed['samples'] = body['data']
    # A locked preview runs with a separate meter state, not an admin login.
    for locked_viewer in (False, True):
        batch = [row for row in rows if bool(row.get('lockedViewer')) == locked_viewer]
        if batch:
            state = dict(seed, locked=True) if locked_viewer else seed
            yield from zip(batch, requests_for(state, batch), strict=True)


def requests_for(seed, rows):
    requests = [seed]
    for row in rows:
        url = urlsplit(row['path'])
        if row.get('lockedViewer') and row.get('asAdmin'):
            raise ValueError('a viewer cannot also be admin')
        if row['method'] != 'GET':
            raise ValueError('unsupported fixture method')
        requests.append(dict(path=url.path, args=dict(parse_qsl(url.query, keep_blank_values=True)),
                             admin=row.get('asAdmin', False)))
    result = subprocess.run([PROGRAM], input=''.join(json.dumps(r) + '\n' for r in requests),
                            text=True, stdout=subprocess.PIPE, timeout=30, check=True)
    return [json.loads(line) for line in result.stdout.splitlines()]


def shape(value):
    if value == '':
        return 'empty-string'
    if isinstance(value, dict):
        return '{' + ','.join(json.dumps(k) + '~' + shape(value[k]) for k in sorted(value)) + '}'
    if isinstance(value, list):
        runs = groupby(map(shape, value))
        return '[' + ','.join(f'{len(list(run))}*{kind}' for kind, run in runs) + ']'
    return {int: 'number', float: 'number', str: 'string', bool: 'bool', type(None): 'null'}[type(value)]


def signature(row):
    return row['status'], sorted(k.lower() for k in row['headers']), shape(row['body'])


def describe(sig):
    status, headers, body = sig
    return f"{status} {' '.join(headers)} {body}"


def contains(expected, actual):
    """Only new object members are additive. Preserve array lengths and value types."""
    if isinstance(expected, dict):
        return isinstance(actual, dict) and all(
            key in actual and contains(value, actual[key]) for key, value in expected.items())
    if isinstance(expected, list):
        return isinstance(actual, list) and len(expected) == len(actual) and all(
            contains(a, b) for a, b in zip(expected, actual))
    return shape(expected) == shape(actual)


def classify(scenario, row, actual):
    path = row['path']
    if path == '/api/v1/info':
        info = actual['body']
        viewer = (scenario == 'locked' and not row.get('asAdmin')) or row.get('lockedViewer')
        if (actual['status'] != 200 or not isinstance(info, dict)
                or info.get('api') != 1 or info.get('api_min') != 1
                or info.get('caps') != ['themes', 'gz', 'etag', 'remove', 'download-pieces']
                or info.get('level') != ('user' if viewer else 'admin')):
            return None
        if scenario == 'legacy-fw' and row['status'] == 404:
            return 'legacy: only the old preview lacks discovery'
        if any(info.get(k) != row['body'][k] for k in ('name', 'theme', 'tier', 'product')):
            return None
    elif path.startswith('/api/v1/'):
        if actual['status'] == (503 if scenario == 'no-sd' else 404):
            return 'mock-only: v1 not implemented by the native router'
        return None
    # Compare every application header. Challenges and file validators vary
    # per request/card; require their presence, never log their values.
    left, right = ({k.lower(): v for k, v in r['headers'].items()} for r in (row, actual))
    if left.keys() != right.keys():
        return None
    for key in left:
        if not left[key] or not right[key]:
            return None
        if key not in ('www-authenticate', 'etag') and left[key] != right[key]:
            return None
    if path == '/config.txt' and row['status'] == 200:
        if left.get('x-configsha256') != digest(encode(row['body'])):
            return None
        if scenario == 'fresh' and row['body'] != '':
            return None
    expected, got = signature(row), signature(actual)
    if expected == got:
        return 'match'
    if (path in ('/status?stats', '/status?wifi') and expected[0] == got[0]
            and contains(row['body'], actual['body'])):
        return 'additive: current firmware extends upstream status'
    return None


def capture():
    groups = defaultdict(Counter)
    counts = Counter()
    errors = Counter()
    for folder in sorted(SCENARIOS.iterdir()):
        rows = [json.loads(line) for line in (folder / 'routes.jsonl').read_text().splitlines()]
        for row, actual in replay(folder.name, rows):
            if actual['body'].lstrip().startswith(('{', '[')):
                actual['body'] = json.loads(actual['body'])
            reason = classify(folder.name, row, actual)
            if not reason:
                errors[folder.name, urlsplit(row['path']).path] += 1
                continue
            counts[reason.split(':')[0]] += 1
            expected, got = describe(signature(row)), describe(signature(actual))
            detail = (f'match {expected}' if reason == 'match' else
                      f'{reason}\n  fixture {expected}\n  native {got}')
            role = ' (admin)' if row.get('asAdmin') else ' (locked viewer)' if row.get('lockedViewer') else ''
            groups[row['path'] + role, detail][folder.name] += 1
    if errors:
        for (scenario, path), n in errors.items():
            print(f'C8(a): shape drift: {scenario} {path} ({n})')
        raise SystemExit(f'C8(a): {errors.total()} unclassified differences; refusing golden update')
    if not counts['match']:
        raise ValueError('no matching fixture responses')
    print(f"C8(a): {counts.total()} native responses, {counts['match']} exact matches, "
          f"{counts['additive']} additive, {counts['mock-only']} mock-only, {counts['legacy']} legacy")
    lines = []
    for (path, detail), cases_by_scenario in sorted(groups.items()):
        cases = ' '.join(f'{name}*{n}' for name, n in cases_by_scenario.items())
        lines.append(f'{path} {cases}\n  {detail}\n')
    return ''.join(lines)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--update', action='store_true')
    args = parser.parse_args()
    result = capture()
    if args.update:
        GOLDEN.write_text(result)
    elif result != GOLDEN.read_text():
        # No response contents in diagnostics, even on a new firmware key.
        raise SystemExit('C8(a): shape drift. Run make fixtures in tools/theme-dev and review native-deltas.txt')
