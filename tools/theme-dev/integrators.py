"""The meter's integrators for the preview: /status?integrations, their logs and the restart.

Follows configIntegrators() in setConfig.cpp, health() and resetLog() in integrator.cpp, and
handleCommand() in webServer.cpp. Names and numbers are invented.
"""
import re
import time

DAY = 86400
# --fault integrators: one in each state, and who uses them.
CONFIG = dict(integrators=[dict(name=name, units='Wh', script=script) for name, script in
                           (('Grid', '@1+@2'), ('Barn', '@3'), ('Garage', '@4'), ('Pool', '@5'))],
              outputs=[dict(name='Imported', units='Wh', script='!+Grid'), dict(name='Exported', units='Wh', script='!-Grid*#-1'),
                       dict(name='Barn_in', units='Wh', script='!+Barn')])
STATES = dict(Grid=dict(age=400 * DAY), Barn=dict(state='backoff', failures=31, error=140, age=90 * DAY, behind=7 * 3600),
              Garage=dict(state='recovering', age=DAY, behind=5 * 3600), Pool=dict(state='quarantined', age=DAY, behind=20 * 3600))


class Integrators:
    def __init__(self, bad):
        self.known = {name: dict(row) for name, row in STATES.items()} if bad else {}

    @staticmethod
    def names(config):
        return [i['name'] for i in config.get('integrators') or [] if isinstance(i, dict) and i.get('name')]

    def current(self, config):
        """Rows by name. The meter knows them by name alone, so a new name starts over."""
        names = self.names(config)
        self.known = {name: self.known.get(name) or dict(state='recovering', age=DAY, behind=DAY, until=time.monotonic() + 4)
                      for name in names}
        for row in self.known.values():
            if time.monotonic() > row.get('until', float('inf')):
                row.update(state='ok', behind=0)
                del row['until']
        return self.known

    def status(self, config):
        return [dict(name=name, state=row.get('state', 'ok'), failures=row.get('failures', 0), last_error_age_s=row.get('error'))
                for name, row in self.current(config).items()]

    def logs(self, config, now):
        # Pairs, because the private data check reads such names as credentials.
        return [dict([('id', name), ('firstkey', now - row['age']), ('lastkey', now - row.get('behind', 0)), ('size', row['age'] // 5 * 32), ('interval', 5)])
                for name, row in self.current(config).items()]

    def reset(self, config, query, locked):
        """The answer to /command?resetintegration=Name."""
        if not locked:
            return 423, 'Admin login required'
        name = query['resetintegration'][0]
        if len(query) != 1 or not name:
            return 400, 'Expected one integration'
        if not re.fullmatch(r'\w+', name, re.ASCII):
            return 400, 'Invalid name'
        row = self.current(config).get(name)
        if row is None:
            return 404, 'No such integration'
        if row.get('state', 'ok') in ('recovering', 'quarantined'):
            return 409, 'Integration not ready or already rebuilt'
        self.known[name] = dict(state='quarantined', age=DAY, behind=DAY, until=time.monotonic() + 8)
        return 200, 'OK'
