"""The Tools pages' side of the preview: Wi-Fi, the message log and being away. All values are invented."""
import re
import time

LOG = '/iotawatt/iotamsgs.txt'
OLD = '/iotawatt/iotamsgs.old'
LIMIT = 'A network name of 1-32 characters, and a password of 8-63 characters (or none for an open network).'
# Name, dBm, channel, open. Attic gives the meter another address, Basement is out of range.
NETWORKS = [('Workshop', -58, 6, False), ('HomeNet', -52, 11, False), ('Garden guests', -71, 1, True),
            ('Attic', -66, 3, False), ('Basement', -88, 11, False)]
REFUSED = 'wrong-password'  # any other password works


def messages(day, count):
    """Lines as the firmware writes them. Local time is five hours behind."""
    boot = (f'\r\n** Restart **\r\n\n\r\nSD initialized at 20 MHz.\r\n{day} 04:59:43z Real Time Clock is running. Unix time 1797656383\r\n'
            f'{day} 04:59:43z Reset reason: External System\r\n{day} 04:59:44 Local time zone: -5:00\r\n')
    kinds = ('influxDB2: Start posting at {d} {t}', 'WiFi disconnected.', 'dataLog: write failed (5), retrying',
             'WiFi connected. SS' 'ID=HomeNet, IP=192.0.2.72, channel=11, RSSI -52db', 'timeSync: No time update in last 24 hours.',
             'webServer: busy, refused 2 request(s) for low memory (heap 9120) and 0 for coming too fast')
    lines = []
    for i in range(count):
        t = f'{5 + i * 18 // count:02}:{i * 7 % 60:02}:{i * 13 % 60:02}'
        lines.append(f'{day} {t} ' + kinds[i % len(kinds)].format(d=day, t=t))
    return boot + '\r\n'.join(sorted(lines)) + '\r\n'


def files(old):
    """A log of about 24 KB, and the file before it."""
    log = ''.join(messages(f'12/{d}/26', 90) for d in (19, 20, 21, 22))
    return {OLD: messages('12/18/26', 60).encode(), LOG: log.encode() + old}


def tail(data, position):
    """streamFile(): from a position to the end, starting with a whole line."""
    match = re.match(r'\s*[+-]?\d+', position)
    at = int(match[0]) if match else 0
    at = max(0, len(data) + at) if at < 0 else min(at, len(data))
    return data[data.find(b'\n', at) + 1 or len(data):] if at else data


class Radio:
    def __init__(self, fast):
        self.quick = fast
        self.until = 0       # no answer before this moment
        self.scanning = False
        self.name = self.since = self.trial = None

    def away(self, seconds):
        self.until = time.monotonic() + (seconds / 10 if self.quick else seconds)

    def silent(self):
        return time.monotonic() < self.until

    def scan(self):
        # The first request starts the scan and the list is handed out once.
        self.scanning = not self.scanning
        if self.scanning:
            return 202, {'scanning': True}
        return 200, [dict(zip(('ssid', 'rssi', 'channel', 'open'), row)) for row in NETWORKS]

    def change(self, name, phrase, now, current):
        size = len(phrase.encode())
        if not 1 <= len(name.encode()) <= 32 or size and not (8 <= size <= 63 or re.fullmatch('[0-9a-fA-F]{64}', phrase)):
            return 400, LIMIT
        if self.trial and self.silent():
            return 409, 'A network change is already under way.'
        self.trial = name
        found = next((row for row in NETWORKS if row[0] == name), None)
        joins = found and name != 'Basement' and (found[3] or size > 0) and phrase != REFUSED
        self.away(600 if joins and name == 'Attic' else 12 if joins else 63)
        self.name = name if joins else current
        self.since = now + (10 if joins else 62)
        return 202, (f"Switching to {name}. If it can't connect within a minute, it goes back to {current}. "
                     'Then open the IoTaWatt again (its address may change on the new network).')

    def status(self, wifi):
        """What /status?wifi says now, from the captured reply."""
        if self.name:
            wifi = dict(wifi, **dict(zip(('SSID', 'connecttime'), (self.name, self.since))))
        return dict(wifi, setupIP='192.168.4.1')
