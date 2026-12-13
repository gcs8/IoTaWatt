# IoTaWatt Reimagined

Firmware for the [IoTaWatt](https://iotawatt.com) energy monitor, version 1.0.0. It is a fork of the
original IoTaWatt firmware by Bob Lemaire ([boblemaire/IoTaWatt](https://github.com/boblemaire/IoTaWatt)).
Its version numbers count its own releases, starting at 1.0.0; they are not comparable with the
original firmware's (02_08_xx).
The fork goes well beyond the original. It modernizes the build, fixes a long list of bugs, adds a test
suite, redesigns the web interface and adds new features. The full list is under
[What's different](#whats-different).

> **Not an official IoTaWatt release.** IoTaWatt Reimagined is not made, endorsed or supported by
> IoTaWatt, Inc. or Bob Lemaire. Please don't ask them for help with it. Use this repository's
> issues instead. "IoTaWatt" is used only to say which hardware this firmware runs on.

## Credit

IoTaWatt is Bob Lemaire's work: the hardware, the measurement and calibration code, the data logs, the
uploaders and the original web interface. This fork builds on years of his work, and on
[IoTaWatt, Inc.](https://stuff.iotawatt.com), which makes and certifies the hardware. If you don't
have an IoTaWatt yet, buy one there. The original project's description is kept in
[UPSTREAM-README.rst](UPSTREAM-README.rst). The original firmware's user documentation is at
[iotawatt.readthedocs.io](https://iotawatt.readthedocs.io). This fork's ([Docs/](Docs/)) describes IoTaWatt
Reimagined and is published for each version at
[johnsoncarlp.github.io/IoTaWatt-Reimagined](https://johnsoncarlp.github.io/IoTaWatt-Reimagined/).

Fixes for bugs that also affect the original firmware are offered back upstream as small, separate
pull requests.

The firmware is licensed under the GNU General Public License v3, as the original ([LICENSE](LICENSE)). The libraries
built into it keep their own licences: see [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## What's different

Compared with the original firmware's last state (02_08_04, master of March 2026):

| Area | IoTaWatt Reimagined |
|---|---|
| Build | PlatformIO with the current ESP8266 Arduino core (3.1.2) and libraries (ArduinoJson 7). The build fails if the firmware gets close to the device's flash or RAM limits. CI on every push. |
| Bugs | About 100 bugs in the original firmware fixed. Among them: time sync stopping for good on 1 Jan 2028, data log errors for logs over 2 GB, memory leaks and crashes in the uploaders, queries that could run until the watchdog restarted the device, and crashes or boot loops from unusual configurations. Each one is recorded with the upstream commit that introduced it. |
| Configuration checks | A value the firmware can't use safely is refused and logged instead of applied: a phase correction beyond ±90° (measurement then uses 0 — no normal CT or VT needs more), an ADC reference channel over 15, a multiplier that isn't a number. |
| Tests | A host test suite (more than 20 programs and 200 test cases, listed in `Firmware/test/README.md`) runs the firmware's own code on a PC under AddressSanitizer and UndefinedBehaviorSanitizer. Covered: the data log, scripts, DST rules, configuration, queries, release files, uploaders, the web server and more. |
| Web interface | Built into the firmware, so it no longer depends on files on the SD card (an SD copy can still override it), and it loads nothing from the internet: Graph+ and the file editor work offline. One menu bar on every page. A refreshed look (a trimmed Bootstrap 5) that adapts to phones, and a dark mode that follows the system. Graph+ is the single graph page (the original Graph page is retired). The status page has a summary line. Pages open in the same tab (only the message log gets its own), and leaving a page with unsaved changes asks first. |
| Backup and restore | Tools → Backup and restore saves the configuration to your computer and restores it: the file is checked, and what it holds (device name, inputs, outputs) is shown for you to confirm before it is written. |
| Files | A rebuilt file manager: folders with sizes, upload into the folder you're in under the file's own name, new files and folders, download and delete. The editor (built in, works offline) has line numbers, colours for JSON, HTML, JavaScript and CSS, a clear Save and Discard changes, a JSON check before `config.txt` is saved, and warns before leaving unsaved text. For heavier editing, download a file, edit it in your own editor and upload it back. Large text files (the message log) open read-only showing their last 10 KB. |
| Time | Time servers can be configured, or taken from DHCP. Sync interval setting. If a time server never answers, the next source is tried. The time zone is picked by name from a list (with its daylight saving rules), UTC by default. |
| Wi-Fi | Moves to a clearly stronger access point of the same network ("roaming"). Tools → Wi-Fi changes the network of a working IoTaWatt, with a scan of the networks in range, without going back to setup mode; if the new network doesn't connect within a minute, it returns to the old one. |
| Web server | Refuses requests with "503, retry" when memory is low or a single caller polls too fast, instead of running out of memory. |
| Updates | Admins install a browser upload or an SD image. Both paths verify staged flash before restart. There is no automatic updater. |
| Code | Dead and duplicated code removed. Long functions split into named steps. |

Every change is tracked with its reason and origin, and every commit builds and passes the tests on
its own. `git log` explains each change.

## Status

IoTaWatt Reimagined runs on IoTaWatt 5.0 hardware. It has been tested on one device so far. More
reports from other devices and setups are very welcome (see [Contributing](#contributing)).

### Red diagnostic flashes

This fork differs from the upstream LED codes. The green LED shares GPIO0 with an ADC chip
select, so the error timer blinks only red. Count flashes between pauses: two means SD card
initialization failed and four means the configuration could not be parsed. The other reserved
patterns are one for missing configuration, three for halt and five for a diagnostic log dump.

## Installing

Your configuration and data logs live on the SD card and are kept. Before you change firmware:

1. **Back up the SD card** (copy everything on it), or at least `config.txt` and the `iotawatt/` folder.
2. **Back up the current firmware** over USB: `esptool --port /dev/ttyUSB0 read-flash 0 0x400000 iotawatt-backup.bin`.
3. Note the firmware version shown on the Status page.

Flash the firmware image over USB:

    esptool --port /dev/ttyUSB0 write-flash 0x0 iotawatt-reimagined-1.0.0.bin

To go back to the original firmware, write your backup (or an official image) the same way.

Use **Tools → Firmware update** for later updates. See [Firmware update](Docs/firmwareUpdate.rst) for signing and installation requirements.

The commands are for [esptool](https://github.com/espressif/esptool) v5; esptool v4 and earlier spell them
`esptool.py … read_flash` and `write_flash`.

To build it yourself, see [Building](#building).

## Update trust

Set an admin password. **Signed** (default) trusts only the built-in release key.
The maintainer holds the private key and signs release builds with it. Default builds embed
[`Firmware/keys/release-public.pem`](Firmware/keys/release-public.pem). From the repository root,
verify the public key by comparing this command's output and the build log with the SHA-256
fingerprint of the DER public key:
`a17e1ea34e1bb203986a69989d5e65e17b4de65ea18c2cdd54aac49b90cfff1e`.

```sh
openssl pkey -pubin -in Firmware/keys/release-public.pem -outform DER | openssl dgst -sha256
```

Forks can set `IOTA_RELEASE_KEY_FILE` to their own public PEM path at build time.
Set `IOTA_RELEASE_KEY_FILE=none` to trust no release signer in Signed mode.

**Pinned** uses the public PEM you upload, optionally alongside the release key. Compare its
SHA-256 fingerprint with the signer's output. **Unsigned** disables signature checks for
15 minutes or until restart. Keeping checks off needs a second confirmation and shows a warning.

**Protect the admin connection and SD card.** The device uses plain HTTP. Digest `qop=auth`
does not authenticate the request body. An attacker on the LAN path could change the mode
or substitute a pin during an admin request. Image signatures do not secure that channel.
The card's trust records have checksums, not protection against physical replacement.

For a fork, generate the RSA key pair once on an offline signing machine, outside this repository:

```sh
umask 077
openssl genrsa -out /offline/release.key 2048
openssl pkey -in /offline/release.key -pubout -out /offline/release.pem
```

Keep the private key in a secret store, never in the repository, firmware,
SD card or CI. Use an isolated offline copy only while signing. Supply the fork’s **public** PEM
on every fork build. With the locked PlatformIO packages already installed:

```sh
cd Firmware
export SOURCE_DATE_EPOCH=$(git log -1 --format=%ct)
IOTA_RELEASE_KEY_FILE=/offline/release.pem pio run -e core3
python3 scripts/sign_release.py --key /offline/release.key
```

Build for **esp12e, flash mode `dio`**. Provision `.pio/build/core3/firmware.bin` over USB
without changing its flash mode. For subsequent installs use **Tools → Firmware update**
to upload `firmware.signed.bin` from the same directory or select its absolute SD path.
The signer checks the signature before publishing and refuses to overwrite an existing file.
Older build timestamps require explicit downgrade permission. Old release bundles are incompatible;
use the embedded UI rather than stale SD overrides.

If `/status` reports `update_mode: locked`, power off and back up the card on a PC.
Restore `iotawatt/trust.a` and `iotawatt/trust.b` together from a trusted backup, or remove
both to reset to **signed** (not the old pin). Leave the auth and config slots untouched.
Reinsert the card, restart, verify `/status?update` and reapply the intended pin if necessary.

## Building

    cd Firmware
    pio run -e core3            # the firmware: .pio/build/core3/firmware.bin
    pio test -e native          # the host tests

The build uses exact versions of everything it downloads: the platform's packages and the libraries are
pinned in `platformio.ini` (git dependencies by commit), and `dependencies.lock` holds the SHA-256 of each
of them and of the vendored web files. Every build checks it first and stops if anything differs.
`scripts/lock_check.py` says how to record a deliberate version change. CI installs PlatformIO from
`requirements-ci.txt` (exact versions, checked hashes) and uses GitHub Actions pinned by commit.

`Firmware/test/README.md` describes the tests.

## Integrations

Data leaves the device in two ways: it **pushes** it to a service on a schedule, or another program
**pulls** it when it wants it. Both can run at once; the device keeps its own logs either way.

**Push (uploaders).** Set up under Setup → Data uploaders. Each uploader remembers the last point it
sent and, after an outage of the network or the service, uploads the backlog from the device's log.

| Uploader | Sends to | Setup |
|---|---|---|
| Emoncms | emoncms.org or your own Emoncms server (optionally encrypted) | [Docs/Emoncms.rst](Docs/Emoncms.rst) |
| InfluxDB v1 | InfluxDB 1.x: database and retention policy, user and password | [Docs/influxDB.rst](Docs/influxDB.rst) |
| InfluxDB v2 | InfluxDB 2.x and InfluxDB Cloud: organization and bucket, API token | [Docs/influxDB.rst](Docs/influxDB.rst) |
| PVOutput | pvoutput.org: solar generation and consumption | [Docs/PVoutput.rst](Docs/PVoutput.rst) |

Overview: [Docs/uploaders.rst](Docs/uploaders.rst). An https server needs an HTTPS proxy
(Setup → HTTPS proxy server, [Docs/HTTPSproxy.rst](Docs/HTTPSproxy.rst)).

**Pull (HTTP API).** Home Assistant, Telegraf, Node-RED, Emoncms-style graph apps and scripts read the
device through its data plane: `/status`, `/query` and `/feed/*`, documented in
[Docs/api.rst](Docs/api.rst) (query parameters in [Docs/query.rst](Docs/query.rst)). Give them a **user**
login: it reads measurements and status, never the configuration, passwords or files. Those are the
control plane: the web interface, with the admin login. The data plane stays compatible: fields are
added, never removed.

## Changing settings from scripts

Scripts with the admin login can still change settings, as in the original firmware (for example post a
configuration to `/edit`, or `GET /command?restart=yes`): that is the control plane, not a stable API. One protection is added: a change that a **browser** sends on behalf of
**another web site** is refused (403). Browsers say where a request comes from (the `Sec-Fetch-Site`
header); a page on some other site that tries to restart your IoTaWatt, delete its logs or upload a file
is turned away, with or without passwords. Requests from the IoTaWatt's own pages, URLs typed into the
address bar, and scripts and curl (which don't send that header) are not affected.

Browsers from before 2023 don't send `Sec-Fetch-Site`, so for them only an admin password protects the
settings. The Status page reminds you when none is set. Setting one is recommended, but not required.

## Recovering settings

Boot imports a valid legacy `config.txt` into `/iotawatt/config.a` and `/iotawatt/config.b`.
Passwords use `/iotawatt/auth.a` and `/iotawatt/auth.b`. The first save seeds both files;
subsequent saves alternate between them. Each file has a 16-byte header with a generation,
payload length and CRC32. Leave room for both pairs. The payload limits are 16 KiB for config
and 1 KiB for credentials. A larger legacy config runs read-only without migration. Upload a
smaller replacement to start using the slots.

**Back up the current configuration through Setup or GET `/config.txt`.** The old files on the
card are migration inputs, not updated copies. Changing them after migration will not override
valid slots. The browser still uploads `config+1.txt` to `/edit`; no pending SD file is needed.
Boot tries the newest valid configuration, its alternate, then the SPIFFS mirror and its previous
generation. The mirror can run directly from flash if the card is full or read-only. Check the
message log for the source. A failed flash mount never triggers a format. Verify the calibration
before trusting readings if the flash burden override was unavailable.

If a startup configuration fails to parse, an administrator can still download the stored bytes
and upload a correction using the `X-configSHA256` returned by GET. Uploads over 16 KiB get HTTP 413.

### Locked credentials

At boot, each auth slot is put in one of these classes:

- **Valid:** a full-size record that passes its CRC.
- **Staging:** a full-size slot whose save was interrupted.
- **Missing or unfinished:** the file is absent, or it is shorter than a slot and holds only the start of a new allocation, or zeros.
- **Damaged:** anything else, including any slot larger than full size, a full-size slot of zeros, a failed CRC, or an unknown header.

The firmware also keeps an "auth configured" marker in the ESP's flash, at bytes 2048–4095 of the sector that holds the factory calibration block. The calibration bytes are left as they are. The marker is set once a password record, or an explicit "no password" record, has been committed to the card. If the last marker record is damaged, or the flash can't be read, the marker counts as set.

Access is decided in this order:

1. Any damaged slot locks access.
2. Otherwise the newest valid slot is used. A valid slot next to a missing or unfinished one also locks. Both files are full size from the first save on, so the other one may have held a newer password.
3. With no valid slot, a set marker locks access: a password existed and its record is gone.
4. Otherwise a legacy `/iotawatt/auth.txt` is imported, or the unit starts open, as a new one does.

A power cut during a save leaves either the old or the new password. During the very first save it leaves the new password or a still-unconfigured unit, never a lock. A unit that boots without a mountable card stays locked if the marker is set. A locked unit logs the reason once. Every request that needs a login is refused, including the password page, so a locked unit cannot save new passwords.

To recover a locked unit you need physical access:

1. Power down and put the card in a computer. Image it first if you may need its data.
2. Delete `/iotawatt/auth.a` and `/iotawatt/auth.b`. Also delete `/iotawatt/auth.txt`, unless you want that old password imported. Put the card back.
3. Connect USB, open a serial terminal at 115200 baud and power up. On a line of its own, type exactly `auth clear` and press Enter (if nothing happens, press Enter once and type it again).
4. The unit answers `auth marker cleared`, logs it, and reloads credentials. With no credential files it is open, as a new unit is. Set a password straight away.

`auth clear` won't clear the marker while a valid record is on the card; it answers `auth marker kept`. It cannot open a unit whose slots are damaged either.

Keep **both slots and the old card files** private: they may contain old password hashes or API keys. Do not downgrade with a migrated card without accounting for the stale legacy settings.

## Contributing

Contributions from the community are expected and welcome. Use the **issues** for bugs, questions about
this firmware and ideas. Send changes as **pull requests**. A good pull request:

- does one thing, and explains why in the commit message;
- includes a test that fails without the change, for a bug fix;
- builds and passes `pio test -e native` at every commit.

For a security problem, don't open a public issue: use GitHub's private vulnerability reporting on
this repository (Security, "Report a vulnerability").
