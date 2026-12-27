"""The meter's logins for the preview: POST /auth, both passwords, who may read and the token.

Follows handlePasswords() in Firmware/IotaWatt/webServer.cpp and auth() in auth.cpp, down to the
texts. Passwords come from --digest or from the page under test, never from a file.
"""
import base64
import hashlib
import json
import secrets

MODES = ('login', 'lan', 'open')
NO_JSON = 400, 'Json parse failed.'


class Access:
    def __init__(self, digest, locked):
        name, _, phrase = (digest or '').partition(':')
        self.known = {name: phrase} if digest else {}
        self.unknown = locked and not digest  # a scenario whose password nobody has
        self.mode = 'open'  # the recorded scenarios let anyone read
        self.issued = None

    @property
    def locked(self):
        return self.unknown or bool(self.known)

    def status(self):
        """The passwords section, which only an admin gets."""
        if not self.locked:
            return dict(admin=False)
        return dict(admin=True, user='user' in self.known, localAccess=self.mode == 'lan', readMode=self.mode,
                    authSource='sd')

    def readable(self):
        """Without a login. The preview is on this computer, which counts as the same network."""
        return not self.locked or self.mode != 'login'

    def change(self, body):
        """Return (status, text). Change nothing unless the status is 200."""
        if len(body) > 1024:
            return 400, 'Request too large.'
        try:
            wish = json.loads(base64.b64decode(body, validate=True))
        except ValueError:
            return NO_JSON
        if not isinstance(wish, dict) or not wish:
            return NO_JSON
        if self.locked:
            if not isinstance(wish.get('oldadmin'), str):
                return 400, 'Current admin password required.'
            if self.known.get('admin') is None or not secrets.compare_digest(wish['oldadmin'].encode(), self.known['admin'].encode()):
                return 400, 'Current admin password invalid.'
        new, reader, mode, action = (wish.get(name) for name in ('newadmin', 'newuser', 'readMode', 'metricsToken'))
        if new is not None and not isinstance(new, str):
            return 400, 'Invalid new admin password.'
        if reader is not None and not isinstance(reader, str):
            return 400, 'Invalid new user password.'
        if new is None and mode is None and action is None:
            return 200, ''
        if mode is not None and mode not in MODES:
            return 400, 'Invalid read mode.'
        if mode is None and new is not None and wish.get('localAccess') is not None:
            mode = 'lan' if wish['localAccess'] in (True, 'true') else 'login'
        enabled = bool(new) if new is not None else self.locked
        fresh = None
        if action in ('generate', 'rotate') and enabled:
            fresh = secrets.token_hex(16)
        elif action is not None and action != 'clear':
            return 400, 'Invalid token action or no admin password.'
        if new is not None:  # without a user password the user login goes
            self.known = {'admin': new, **({'user': reader} if reader else {})} if new else {}
            self.unknown = False
        self.mode = mode or self.mode
        if fresh or action == 'clear' or not enabled:
            self.issued = fresh and hashlib.sha256(fresh.encode()).digest()[:16]
        return 200, fresh or 'Passwords reset.'
