"""Compare fixture routes with actual handleRequest() responses, not mock traffic."""
import argparse
import json
from collections import Counter, defaultdict
from itertools import groupby
import subprocess
from urllib.parse import parse_qsl, urlsplit

from serve import ROOT, SCENARIOS, encode

PROGRAM = ROOT / 'Firmware/.pio/build/native/program'
GOLDEN = SCENARIOS.parent / 'native-deltas.txt'


def replay(scenario, rows):
    routes = {row['path']: row['body'] for row in rows if row['status'] == 200}
    seed = dict(inputs=routes['/status?inputs&outputs']['inputs'],
                restricted=scenario == 'restricted', noSD=scenario == 'no-sd')
    for field in ('config', 'tables'):
        if '/' + field + '.txt' in routes:
            seed[field] = encode(routes['/' + field + '.txt']).decode()
    for path, body in routes.items():
        if path.startswith('/query?select='):
            name = body['labels'][1]
            seed['channel'] = next(i for i, item in enumerate(routes['/config.txt']['inputs'])
                                   if item and item['name'] == name)
            seed['samples'] = body['data']
    requests = [seed]
    for row in rows:
        url = urlsplit(row['path'])
        if row['method'] != 'GET':
            raise ValueError('unsupported fixture method')
        requests.append(dict(path=url.path, args=dict(parse_qsl(url.query, keep_blank_values=True)),
                             challenge=row['status'] == 401))
    result = subprocess.run([PROGRAM], input=''.join(json.dumps(r) + '\n' for r in requests),
                            text=True, stdout=subprocess.PIPE, timeout=30, check=True)
    return [json.loads(line) for line in result.stdout.splitlines()]


def shape(value):
    if isinstance(value, dict):
        return '{' + ','.join(json.dumps(k) + '~' + shape(value[k]) for k in sorted(value)) + '}'
    if isinstance(value, list):
        runs = groupby(map(shape, value))
        return '[' + ','.join(f'{len(list(run))}*{kind}' for kind, run in runs) + ']'
    return {int: 'number', float: 'number', str: 'string', bool: 'bool', type(None): 'null'}[type(value)]


def signature(row, native=False):
    body = row['body']
    if native and body.lstrip().startswith(('{', '[')):
        body = json.loads(body)
    names = {k.lower() for k, v in row['headers'].items() if v}
    headers = sorted(names & {'content-type', 'x-configsha256', 'retry-after', 'www-authenticate'})
    return f"{row['status']} {' '.join(headers)} {shape(body)}"


def capture():
    # These are upstream captures plus *future* API examples. Never silently
    # discard unsupported routes or project away new native fields. Freeze the
    # precise exceptions on both sides until the firmware catches up.
    groups = defaultdict(Counter)
    total = equal = 0
    for folder in sorted(SCENARIOS.iterdir()):
        rows = [json.loads(line) for line in (folder / 'routes.jsonl').read_text().splitlines()]
        for row, actual in zip(rows, replay(folder.name, rows), strict=True):
            total += 1
            expected, got = signature(row), signature(actual, native=True)
            if expected == got:
                equal += 1
                detail = f'match {expected}'
            else:
                detail = f'fixture {expected}\n  native {got}'
            groups[row['path'], detail][folder.name] += 1
    if not equal:
        raise ValueError('no matching fixture responses')
    print(f'C8(a): {total} native responses, {equal} exact shape matches, {total-equal} baseline differences')
    lines = []
    for (path, detail), counts in sorted(groups.items()):
        cases = ' '.join(f'{name}*{n}' for name, n in counts.items())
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
