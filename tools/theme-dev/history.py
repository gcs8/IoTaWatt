"""Synthetic meter logs for the preview. Only recorded queries are real.

Each series ends near the reading in the scenario. The shapes are made up after
the owner's own meters: a compressor that cycles, an office load that switches
about hourly, kitchen spikes, a rack that moves between levels, idle circuits
with sensor noise and two outages. Every answer carries X-Fixture: synthetic.
This imitates the query grammar that themes use, not its accuracy or timing.
"""
from datetime import datetime, timedelta, timezone
from functools import lru_cache
import math
import re
from zoneinfo import ZoneInfo
import zlib

ZONE = ZoneInfo('America/New_York')  # the captures and dstrule are US Eastern
UNITS = {'watts': 1, 'volts': 1, 'amps': 1, 'va': 1, 'var': 1, 'wh': 0, 'varh': 0, 'hz': 2, 'pf': 1}
BUCKET = 300
OUTAGES = ((52, 3), (910, 26))  # hours before the capture, hours long
LIMIT = 300, 8
SHAPES = dict(Rack_120v='rack', HVAC_Compresser='cycle', Breaker_L3='kitchen', Breaker_L4='idle', Breaker_L5='idle',
              Breaker_L6_Office='office', Breaker_L7='fridge', Breaker_L9='levels', Breaker_L10='off',
              Clothes_Dryer='off', Breaker_R2='off', Breaker_R3='idle', Breaker_R4='idle', Breaker_R5_HVACFan='levels',
              Breaker_R6='fridge', Breaker_R7='office', Breaker_R8='kitchen', Breaker_L6_Rack2='rack')
OTHERS = 'levels', 'rack', 'cycle', 'office', 'levels', 'fridge'


def chance(*seed):
    # CRC alone gives neighbouring buckets related values. Mix the bits.
    n = zlib.crc32(repr(seed).encode())
    for shift, factor in ((15, 0x2c1b3c6d), (12, 0x297a2d39), (15, 1)):
        n = (n ^ n >> shift) * factor & 0xffffffff
    return n / 2 ** 32


def local(epoch):
    return datetime.fromtimestamp(epoch, ZONE)


def instant(text, now):
    if re.fullmatch(r'\d{10}', text):
        return int(text)
    match = re.fullmatch(r'(\d{4})(?:-(\d\d)(?:-(\d\d)(?:T(\d\d)(?::(\d\d)(?::(\d\d)(Z)?)?)?)?)?)?', text)
    if match:
        parts = [int(x) if x else fallback for x, fallback in zip(match.groups()[:6], (0, 1, 1, 0, 0, 0))]
        return int(datetime(*parts, tzinfo=timezone.utc if match[7] else ZONE).timestamp())
    match = re.fullmatch(r'([yMwdhms])((?:[+-]\d*[yMwdhms])*)', text)
    if not match:
        raise ValueError
    t = local(now).replace(microsecond=0)
    base = match[1]
    if base in 'yMwd':
        t = t.replace(hour=0, minute=0, second=0)
        t = t.replace(day=1) if base in 'yM' else t
        t = t.replace(month=1) if base == 'y' else t
        t -= timedelta(days=(t.weekday() + 1) % 7 if base == 'w' else 0)
    elif base in 'hm':
        t = t.replace(second=0, minute=0 if base == 'h' else t.minute)
    else:
        t = t.replace(second=t.second // 5 * 5)
    for sign, count, unit in re.findall(r'([+-])(\d*)([yMwdhms])', match[2]):
        n = int(sign + (count or '1'))
        if unit in 'yM':
            months = t.year * 12 + t.month - 1 + n * (12 if unit == 'y' else 1)
            t = t.replace(year=months // 12, month=months % 12 + 1)
        elif unit in 'wd':
            t += timedelta(days=n * (7 if unit == 'w' else 1))  # wall time, across DST
        else:
            seconds = n * {'h': 3600, 'm': 60, 's': 1}[unit]
            t = datetime.fromtimestamp(t.timestamp() + seconds, ZONE)
    return int(t.timestamp())


class History:
    def __init__(self, routes):
        def body(path):
            row = routes.get(path, [{}])[0]
            return row['body'] if row.get('status') == 200 else {}
        series = body('/query?show=series').get('series', [])
        config = body('/config.txt') or {}
        live = body('/api/v1/live?meta=1') or self.legacy(body('/status?inputs&outputs').get('inputs', []), config)
        scripts = {o['name']: o['script'] for o in config.get('outputs', [])}
        self.captured = body('/status?stats').get('stats', {}).get('currenttime', 0)
        self.first = min((log['firstkey'] for log in body('/status?datalogs').get('datalogs', [])), default=0)
        self.names = {}
        self.inputs = {}
        for item, (ch, value, extra, *_), meta in zip(series, live['in'], live['meta']['in']):
            volts = meta['t'] == 'V'
            self.names[item['name']] = ch
            self.inputs[ch] = dict(volts=volts, value=value or 0, phase=meta['ph'], grid=meta['role'] == 'grid',
                                   shape=SHAPES.get(item['name'], OTHERS[ch % len(OTHERS)]),
                                   pf=min(1, value / extra) if not volts and value and extra else .7)
        for item in series[len(self.inputs):]:
            channels = [int(ch) for ch in re.findall(r'@(\d+)', scripts.get(item['name'], ''))]
            self.names[item['name']] = [ch for ch in channels if ch in self.inputs] or [0]
        # Mains carry the circuits on their line. The rest is unmetered.
        for main in self.inputs.values():
            loads = [(ch, len(i['phase'])) for ch, i in self.inputs.items()
                     if not i['volts'] and not i['grid'] and main['phase'] in i['phase']]
            rest = main['value'] - sum(self.inputs[ch]['value'] / lines for ch, lines in loads)
            main['loads'] = loads if main['grid'] and rest >= 0 else []
            main['rest'] = rest if main['loads'] else main['value']
        self.watts = lru_cache(400000)(self.watts)
        self.mean = lru_cache(400000)(self.mean)

    def add(self, ch, volts):
        """An input set up after the capture. Nothing flows through it."""
        self.inputs.setdefault(ch, dict(volts=volts, value=120 if volts else 0, phase='A', grid=False,
                                        shape=OTHERS[ch % len(OTHERS)], pf=1, loads=[], rest=0))

    @staticmethod
    def legacy(rows, config):
        """Older firmware has no live route. Status and the config say enough."""
        live = {'in': [], 'meta': {'in': []}}
        for row in rows:
            item = config.get('inputs', [])[row['channel']]
            watts = float(row.get('Watts', 0))
            live['in'].append([row['channel'], row.get('Vrms', watts), watts / (row.get('Pf') or 1)])
            live['meta']['in'].append(dict(t='V' if 'Vrms' in row else 'P', role=item.get('role', 'circuit'),
                                           ph=item.get('phase_tag', 'AB' if item.get('double') else 'A')))
        return live

    def logged(self, t):
        return t >= self.first and not any(
            self.captured - before * 3600 <= t < self.captured - (before - hours) * 3600 for before, hours in OUTAGES)

    @staticmethod
    def hour(t):
        return (t - 5 * 3600) % 86400 / 3600

    @classmethod
    def demand(cls, t):
        hour = cls.hour(t)
        season = 1 + .25 * math.cos((t / 86400 - 18) / 365.25 * math.tau)
        return season * (1 + .35 * math.exp(-((hour - 19) / 2.5) ** 2)
                         + .2 * math.exp(-((hour - 7.5) / 1.5) ** 2) - .25 * (hour < 5.5))

    def watts(self, ch, bucket):
        item = self.inputs[ch]
        hour = self.hour(bucket * BUCKET)
        noise = chance(ch, bucket) - .5
        if item['volts']:
            swing = math.sin(hour / 24 * math.tau) - math.sin(self.hour(self.captured) / 24 * math.tau)
            return item['value'] + .6 * swing + .6 * noise
        if item['loads'] or item['grid']:
            # Scaled so that the trend meets the recorded reading.
            daily = self.demand(bucket * BUCKET) / self.demand(self.captured)
            return item['rest'] * daily * (1 + .08 * noise) + sum(
                self.watts(load, bucket) / lines for load, lines in item['loads'])
        return self.shape(item['shape'], item['value'], ch, bucket, noise)

    def shape(self, kind, value, ch, bucket, noise):
        """Watts for five minutes. Every shape passes close to `value` at the capture."""
        age = bucket - self.captured // BUCKET  # buckets, 0 at the capture
        hour = self.hour(bucket * BUCKET)
        if kind == 'off':
            return 0
        if kind == 'idle':
            return (value or .45 + 2.2 * (ch % 2 == 0)) * (1 + .5 * noise)
        if kind == 'rack':
            part = (age + 11) // 27
            return value * (1 + .16 * (chance(ch, part) - chance(ch, 0)) + .012 * math.sin(bucket / 5) + .03 * noise)
        if kind == 'levels':
            level = 1 if (age + 14) // 23 == 0 else (1.2, 2.6, 2.9, 3.3, 2.5)[int(5 * chance(ch, (age + 14) // 23))]
            return value * level / (1 if value < 500 else 3) * (1 + .03 * noise)
        if kind == 'cycle':
            period, place = divmod(age + 3, 29)
            start = 0 if period == 0 else int(16 * chance(ch, 'start', period))
            run = place - start
            busy = 0 <= run < 4 + int(3 * chance(ch, 'run', period)) and (period == 0 or chance(ch, 'skip', period) > .15)
            return value * (1.32 - .07 * run + .03 * noise) if busy else 0
        if kind == 'fridge':
            turn, place = divmod(age + 3, 11)
            return value * (1 + .1 * noise) if place < 5 + int(3 * chance(ch, 'turn', turn)) else min(value, 2)
        if kind == 'office':
            low, high = (value * .35, value) if value >= 500 else (value, value + 370)
            turn, place = divmod(age + 3, 13)
            return (low if place < 5 + int(3 * chance(ch, 'turn', turn)) else high) * (1 + .05 * noise)
        # Kitchen: a few watts, a low plateau now and then, short spikes at meal times.
        plateau = 95 if chance(ch, 'plateau', bucket // 18) < .25 else 0
        meal = 6 <= hour < 9 or 12 <= hour < 13.5 or 17 <= hour < 21
        return value * (1 + .3 * noise) + plateau + (1650 + 150 * noise if age and meal and chance(ch, 'spike', bucket) < .05 else 0)

    def mean(self, ch, start, end):
        """Average over the logged part of a period, and its length in hours."""
        first, last = start // BUCKET, max(start // BUCKET + 1, -(-end // BUCKET))
        if last - first > 12 and (start % 3600 == 0):
            cut = min(end, start + 3600)
            parts = [self.mean(ch, start, cut)]
            parts += [self.mean(ch, t, min(end, t + 3600)) for t in range(cut, end, 3600)]
            hours = sum(h for _, h in parts)
            return (sum(v * h for v, h in parts) / hours, hours) if hours else (0, 0)
        if last - first > 12:
            cut = start + 3600 - start % 3600
            (a, x), (b, y) = self.mean(ch, start, cut), self.mean(ch, cut, end)
            return ((a * x + b * y) / (x + y), x + y) if x + y else (0, 0)
        total = hours = 0
        for bucket in range(first, last):
            length = (min(end, (bucket + 1) * BUCKET) - max(start, bucket * BUCKET)) / 3600
            if self.logged(bucket * BUCKET):
                total += self.watts(ch, bucket) * length
                hours += length
        size = .003 if self.inputs[ch]['volts'] else .03
        wobble = 1 + size * (chance(ch, start) - .5) if end - start < BUCKET else 1
        return (total / hours * wobble, hours) if hours else (0, 0)

    def value(self, ch, method, start, end):
        if isinstance(ch, list):
            parts = [self.value(c, method, start, end) for c in ch]
            return None if None in parts else sum(parts) / (len(parts) if method in ('hz', 'pf', 'volts') else 1)
        item = self.inputs[ch]
        mean, hours = self.mean(ch, start, end)
        if not hours:
            return None
        if method == 'hz':
            return 60 + .03 * (chance('hz', start) - .5)
        if item['volts'] or method == 'volts':
            return mean if item['volts'] else self.value(0, 'volts', start, end)
        va = abs(mean) / item['pf']
        reactive = math.sqrt(max(0, va * va - mean * mean))
        return {'watts': mean, 'wh': mean * hours, 'va': va, 'amps': va / 122.4 / len(item['phase'] if item['phase'] in ('AB', 'BC', 'CA') else 'A'),
                'pf': item['pf'], 'var': reactive, 'varh': reactive * hours}[method]

    def answer(self, query, now, strict=False):
        """Return a /query body, or raise ValueError for what the meter calls a bad request."""
        args = {k: v[0] for k, v in query.items()}
        if args.get('format', 'json') != 'json' or not re.fullmatch(r'\[[^\[\]]+\]', args['select']):
            raise ValueError
        columns = []
        for element in args['select'][1:-1].split(','):
            name, *methods = element.split('.')
            if name != 'time' and name not in self.names:
                raise ValueError
            column = dict(name=name, method='watts', digits=1, utc='utc' in methods, unix='unix' in methods)
            if name != 'time' and self.names[name] == 0:
                column['method'] = 'volts'
            for method in methods:
                if name != 'time' and method in UNITS:
                    column.update(method=method, digits=UNITS[method])
                elif name != 'time' and re.fullmatch(r'd\d', method):
                    column['digits'] = int(method[1])
                elif name != 'time' or method not in ('utc', 'local', 'unix', 'iso'):
                    raise ValueError
            columns.append(column)
        begin, end = instant(args['begin'], now), instant(args['end'], now)
        begin, end = -(-begin // 5) * 5, end // 5 * 5
        if end < begin:
            raise ValueError
        group = re.fullmatch(r'(\d+)([smhd])', args['group'])
        if not group and args['group'] != 'all' or group and group[2] == 's' and int(group[1]) % 5:
            raise ValueError

        def after(t):
            if not group:
                return end
            count = int(group[1])
            if group[2] == 'd':
                midnight = local(t).replace(hour=0, minute=0, second=0) + timedelta(days=count)
                return min(end, int(midnight.timestamp()))
            size = {'s': 1, 'm': 60, 'h': 3600}[group[2]]
            return min(end, t + size * count - (t % size if size > 1 else 0))
        limit = int(args.get('limit', 1000))
        rows, t = [], begin
        while t < end and len(rows) < limit:
            stop = after(t)
            row = []
            for column in columns:
                if column['name'] == 'time':
                    epoch = t if column['utc'] else t + int(local(t).utcoffset().total_seconds())
                    row.append(epoch if column['unix'] else datetime.fromtimestamp(epoch, timezone.utc).strftime('%Y-%m-%dT%H:%M:%S'))
                else:
                    value = None if t >= now else self.value(self.names[column['name']], column['method'], t, min(stop, now))
                    value = value if value is None else round(value, column['digits'])
                    row.append(int(value) if value == value // 1 else value) if value is not None else row.append(None)
            rows.append(row)
            t = stop
        if strict and (len(rows) > LIMIT[0] or len(columns) > LIMIT[1]):
            raise ValueError
        if args.get('header') != 'yes':
            return rows
        labels = ['Time' if c['name'] == 'time' else c['name'] for c in columns]
        return dict(range=[begin, end], labels=labels, data=rows, **({'limit': t} if t < end else {}))
