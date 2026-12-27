"""Firmware updates and the card's own rules for the preview.

Follows updateTrust.h and updateImage.h for the rule and the image, and removePath(),
handleCreate() and handleFileUpload() in webServer.cpp for files. A signature here is only
a block of one letter: R for the release key, O for the owner's.
"""
import binascii
import hashlib
import re
import struct
import time

LIMIT = 1044464 + 516
DASH = '-' * 5
RUNNING = 1700000000  # when the firmware that runs was built
REJECTED = 400, 'Image rejected. Check format, signature and policy.'
REFUSED = 400, 'Policy not saved. Check key, confirmation and SD card.'
FILES = {'/notes.txt': b'first line\r\nsecond line\r\n', '/data/settings.json': b'{"a": 1}\n', '/data/big.csv': b''.join(b'%d,%d\n' % (i, i * i) for i in range(9000)),
         '/data/raw.bin': bytes(range(256)) * 8, '/iotawatt/iotalog.log': b'L' * 5000, '/iotawatt/auth.a': b'x', '/backup/config-1.txt': b'{}',
         '/my.files/a.txt': b'a', '/<b>odd name.txt': b'odd'}


def crc(data):
    """CRC-32 with the highest bit first, as elf2bin writes it, through the reflected one."""
    flip = bytes(int(f'{i:08b}'[::-1], 2) for i in range(256))
    value = binascii.crc32(data.translate(flip)) ^ 0xffffffff
    return int(f'{value:032b}'[::-1], 2)


class Firmware:
    def __init__(self, fault):
        self.saved, self.pem, self.also, self.until = 'signed', '', False, 0
        self.build = None  # as recorded, until an install
        self.fault = fault

    def window(self):
        return time.monotonic() < self.until

    def status(self):
        mode = 'unsigned' if self.window() else self.saved
        out = dict([('update_mode', mode), ('update_release_key', True), ('update_persistent_unsigned', mode == 'unsigned' and not self.window())])
        if mode == 'unsigned':
            out['update_warning'] = 'Firmware signatures not required'
        if self.window():
            out['update_window'] = True
        if self.saved == 'pinned':
            body = re.sub(r'-----[A-Z ]+-----|\s', '', self.pem)
            out.update(update_pin=hashlib.sha256(binascii.a2b_base64(body)).hexdigest(), update_also_release=self.also)
        return out

    def change(self, form):
        mode = form.get('mode')
        if mode == 'signed':
            self.saved, self.pem, self.also = 'signed', '', False
        elif mode == 'pinned':
            pem = form.get('pem', '').strip()
            if len(pem) > 1023 or not re.fullmatch(DASH + 'BEGIN PUBLIC KEY' + DASH + r'[A-Za-z0-9+/=\r\n]+' + DASH + 'END PUBLIC KEY' + DASH, pem):
                return REFUSED
            self.saved, self.pem, self.also = 'pinned', pem, form.get('also_release') == 'yes'
        elif mode == 'unsigned' and form.get('persistent') != 'yes':
            if self.saved == 'unsigned':
                return 409, REFUSED[1]
            self.until = time.monotonic() + 900
            return 200, 'OK'
        elif mode == 'unsigned' and self.window() and form.get('confirm') == 'unsigned':
            self.saved, self.pem, self.also = 'unsigned', '', False
        else:
            return (409 if mode == 'unsigned' else 400), REFUSED[1]
        self.until = 0
        return 200, 'OK'

    def install(self, image, older):
        """Return (status, text, build). A build means that the meter restarts with it."""
        no = (*REJECTED, None)
        if not 0x1020 <= len(image) <= LIMIT or image[0] != 0xe9 or image[0x1000] != 0xe9:
            return no
        size, want = struct.unpack_from('<II', image, 0x1010)
        extra, mode = len(image) - size, self.status()['update_mode']
        if not 0x1020 <= size <= 1044464 or extra and not 260 <= extra <= 516 or crc(image[:0x1010] + bytes(8) + image[0x1018:size]) != want:
            return no
        signer = image[size:size + 1] if extra else b''
        if mode != 'unsigned' and not (signer == b'O' and mode == 'pinned' or signer == b'R' and (mode == 'signed' or self.also)):
            return no
        at = image.find(b'IWT1BID!', 0, size)
        if at < 0:
            if mode != 'unsigned' or not older:
                return no
            return 200, 'Firmware installed, restarting.', hashlib.sha256(image[:size]).hexdigest()[:8]
        epoch, name = struct.unpack_from('<I12s', image, at + 8)
        if not older and epoch < RUNNING:
            return 409, 'Older build. Allow downgrade to install.', None
        return 200, 'Firmware installed, restarting.', name.rstrip(b'\0').decode()


def guard(path):
    """What removePath() and handleFileUpload() refuse, or None."""
    low = path.lower()
    if not path.startswith('/') or re.search(r'[\\~]|//|[. ](?:/|$)', path):
        return 400, 'BAD PATH'
    if re.match(r'/config\.txt|/iotawatt/(?:auth|config|trust|update)\.', low) or low in ('/iotawatt', '/iotawatt/', '/iotawatt/iotalog.log', '/iotawatt/histlog.log'):
        return 423, 'Restricted File'
    return None


def create(path, files, dirs):
    """PUT /edit: any point in the path makes it a file."""
    bad = guard(path)
    if bad:
        return bad
    if path == '/' or path in files or path in dirs:
        return 400, 'BAD PATH'
    if '.' in path:
        files[path] = b''
    else:
        dirs.add(path)
    return 200, 'OK'


def stamp(data):
    """The ETag of a file on the card: size, time, place, boot."""
    return f'W/"{len(data)}-{binascii.crc32(data)}-7-2a"'
