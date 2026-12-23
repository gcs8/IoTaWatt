# Storage model checker

Runs the firmware's real storage code (IotaLog, dataLog, historyLog, integrator, SD recovery, scheduler, boot ledger) over the real SdFat on a card image, for simulated hours, and breaks things at random. A reference model outside the firmware remembers every acknowledged row, every sector write and how long each sector was unreadable. It is a host program: no meter is needed.

## Run

```sh
cd tools/storage-model-check
python3 mcheck.py COMMIT --seeds 1-3000 --plain                 # here, 3 processes
python3 farm.py COMMIT --seeds 1-10000 --pods 4                 # on k3s, from the Hermes VM; COMMIT must be pushed
python3 farm.py COMMIT --ordinary --seeds 1-10000               # without bad sectors
python3 mcheck.py COMMIT --compare f645a3c6 --seeds 1-3000 --plain   # farm.py has --compare too
python3 mcheck.py COMMIT --replay 6516 --ordinary -v            # one seed: firmware log, writes, reads
```

- `COMMIT` can also be a folder with `Firmware/` and `SD/`, and `COMMIT+file.patch` tests a change that isn't committed (local runs; on k3s only patches of this folder).
- Exit status 0: no FAIL. 1: at least one, each shrunk to a minimal sequence. 2: it could not build or run.
- `--plain` leaves out the address and undefined-behaviour checks: same results, about 4 times faster. Run a few hundred seeds without it too.
- Replay a seed with the same `--ordinary`, `--events`, `--family` and `--shapes` as the sweep: they decide what the seed draws. Seeds keep their meaning only while `mc.inc` doesn't change.
- `farm.py` runs this folder at the pushed HEAD of its checkout. It uses `submit_hermes_job.py` of home-prod-platform-gitops (`--submit`), profile `py312`. Six pods exist for everyone.

Needs: Linux, Python 3.9, git, patch, g++ with ASan and UBSan, zlib headers. `MC_WORK` (default `$TMPDIR/iotawatt-mcheck`) holds the builds. The libraries are in `deps/`, unchanged: ESP8266SdFat 2.1.1 from the ESP8266 core 3.1.2, ArduinoJson 7.4.3, Unity 2.6.1 and Crypto 0.4.0 (OperatorFoundation, commit 4a6b190f). All are MIT.

`setup.py` instruments a copy of the tree: a wrapper around `IotaLog::write()`, two hooks in the block device, marks on the operations that rename or make files, and the firmware's own padding. If a tree changes those places it stops with "anchor not found". The tree must have `Firmware/test/test_sdfat_diff` and `Firmware/test/shim/timewarp.h`.

## What a seed is

Files: Current none, linear, ring, padded ring, a full stock year, a year up to 32 rows before its first wrap, and a one-hour log that wraps twice. History and the integration are linear or rings. Then events: sectors that can't be read and heal, stay bad, drop or refuse writes (also in space the file still has to grow into), failed reads, a refused write, a lost reply, power cuts at any sector write, restarts, card pulled, swapped or read-only, clock steps, low memory, slower bus, junk in an integration log, and one failed read of a directory or the FAT while a log is renamed or a file is made. Half of the seeds take a family that aims at one mechanism. One seed in ten takes the family `dirread` instead. With `readCost=300` a failed read takes 300 ms, the library's timeout. It never trips the watchdog: the SPI driver of core 3.1.2 (`SdSpiESP.cpp`) calls `optimistic_yield()` every 100 ms while it waits. The first version (396ba326) reset the meter after 3.2 s, so its `RESTART_LOOP` and `wdt_reset` counts are wrong.

After the events, bad sectors stay for a while in a third of the seeds (two thirds of the family `dead`). Then the card is healthy, the logs get up to 65 minutes, every row is audited, the meter restarts, runs 150 s and is audited again.

## What each FAIL class means

| Class | Contract that was broken |
|---|---|
| `LOST` | From the third row after a power-up on, Current's total is at least the newest landed total (a row that wasn't acknowledged counts once the file reaches it) plus what was metered since, less 75 Wh (one History minute and three rows; 1 Wh a second is metered). If Current was set aside for a good reason, the totals go on from History's newest landed row |
| `COUNTED_TWICE` | and at most 7 Wh above it |
| `TIME_WRONG` | A row doesn't hold energy that was metered more than 12 s after its time (not checked with clock steps) |
| `OVERWRITE`, `REWRITE` | An acknowledged row is replaced only by its own ring's next lap. `REWRITE`: by another version of the same minute. `_FAULTY`: its sector was unreadable at that moment |
| `NEVER_LANDED` | An acknowledged row reaches the card, except up to 75 s (History 140 s) before a cut, remount, refused write or lost reply |
| `ACK_WRONG` | The card's row is the acknowledged one |
| `NEWER_BEYOND_*`, `UNREADABLE_*` | On a healthy card every acknowledged row of the file can be read, and the log doesn't end before it |
| `KEYS_*`, `KEY_ORDER_*`, `DOWN_*`, `HOURS_BACK_*` | Times increase, totals and logHours never fall. `DOWN_BIG`: by more than 340 Wh |
| `HIS_WRONG` | A History row equals Current's row of that minute |
| `NET_SUM_OVER`, `NET_SUM_UNDER` | The integration gains what Current gained (over: 11 Wh, under: 6 Wh tolerance) |
| `INT_LOST_ASIDE` | Since Current was set aside, the integration gained what Current gained, less 75 Wh each time (`--int-loss`). Gaps inside the new Current log are not counted here. No document allows an integration to lose what was metered while the meter waited |
| `SERVED_WRONG` | A query or uploader never gets more energy than was metered |
| `ASIDE_HEALTHY_*`, `ASIDE_EARLY_*` | A log is set aside only for more than 64 unreadable rows, after 10 minutes, or for damaged contents (junk, or writes the card dropped). `HEALTHY`: every sector of the file could be read. A rename that landed before a power cut counts too, though the firmware's message is missing |
| `ASIDE_LOOP` | No log is set aside four times |
| `DEAD_STOPS_LOG`, `_HIS`, `_INT` | With bad sectors that stay, Current goes on within 75 minutes, History and the integration within 120. The firmware may wait 35 minutes for a sector, and up to an hour for its own limit of six remounts an hour (`--dead-minutes`) |
| `NOT_LOGGING`, `HISTORY_STUCK`, `INTEGRATION_STUCK`, `SLOW` | On a healthy card all three are up to date within 65 minutes, and Current has rows within 61, again because of the remount limit |
| `RESTART_LOOP` | At most 3 restarts by the firmware, and fewer than 60 boots |
| `HALFMADE_DIR` | An interrupted `mkdir` doesn't stop logging for good |
| `WRITE_ABSENT`, `WRITE_SWAPPED`, `CRASH`, `HANG` | No write without a card or to one that wasn't identified; no crash, sanitizer report or endless loop |

Names in lower case are notes and don't fail. The allowed loss has its own: `gave_up_10min` and `gave_up_35min` are rows that nobody could read for 10 minutes (at most 64 unreadable rows) or 35 minutes (`--wait` changes the limits), `gave_up_energy` is their energy, `his_filled` a History minute whose Current row couldn't be read for 35 minutes. Others: `aside_*` a log set aside for a good reason, `down_his_cut` and `his_vs_cut` History ahead of Current after a cut, by at most a minute, `net_sum_under` an integration that skipped unreadable Current rows, `int_lost_aside` an integration's loss within the 75 Wh, `slow>2min`.

`unsavedSeconds` adds up what was metered and not stored when the firmware restarted itself. It isn't a rule.

## Does it find faults?

- `validate.py` runs the seeded faults in `mutants/` on f645a3c6 and says which are caught.
- `defects.py` runs the rejected design a84a2acf with one review finding repaired at a time (`defects/`). Seeds that pass only with the repair show that finding.

Dec 23, 2026, seeds 1-1000: all nine seeded faults are caught. Of the six High findings on a84a2acf, 1, 2, 3, 4 and 6 are seen. Finding 5 (a missing rescan after a sector was repaired) is not: the state it describes comes up, but the next write puts the same row in the same place and no rule is broken.

## Counts for f645a3c6 and 7d322f28 (#173)

Dec 23, 2026, checker 56ea0064, seeds that fail out of 3,000 (`farm.py 7d322f28 --compare f645a3c6 --seeds 1-3000`). They replace the counts of the first version, 396ba326.

| Class | f645a3c6 | 7d322f28 |
|---|---|---|
| `DEAD_STOPS_LOG` | 244 | 32 |
| `NOT_LOGGING` | 0 | 4 |
| `HISTORY_STUCK` | 1 | 1 |
| `DEAD_STOPS_HIS` | 114 | 120 |
| `DEAD_STOPS_INT` | 58 | 63 |
| `RESTART_LOOP` | 7 | 0 |
| `REWRITE` | 100 | 0 |
| `OVERWRITE` | 43 | 0 |
| `OVERWRITE_FAULTY` | 0 | 9 |
| `LOST` | 41 | 1 |
| `INT_LOST_ASIDE` | 3 | 43 |
| `ASIDE_HEALTHY_CUR`, `_HIS` | 36, 7 | 4, 0 |
| `ASIDE_EARLY_CUR`, `_HIS` | 35, 18 | 70, 1 |
| `HALFMADE_DIR` | 120 | 118 |
| `DOWN_CUR`, `_BIG_CUR`, `_HIS`, `_BIG_HIS` | 5, 1, 5, 16 | 0 |
| `HOURS_BACK_CUR`, `_HIS` | 6, 21 | 0 |
| `COUNTED_TWICE`, `TIME_WRONG`, `NET_SUM_OVER` | 3, 2, 2 | 0 |
| `HIS_WRONG`, `KEYS_CUR`, `NEWER_BEYOND_CUR`, `UNREADABLE_CUR` | 1 each | 0 |

With `--ordinary`: f645a3c6 `HALFMADE_DIR` 118, `LOST` 3, `ASIDE_HEALTHY_CUR` 2. 7d322f28 only `HALFMADE_DIR` 118.

About 7d322f28:

- `NOT_LOGGING` 318, 915, 2481, 2861 and `HISTORY_STUCK` 1965: one failed directory read while a log is renamed. The firmware reports "quarantine failed (read only)" and that log stops until the next restart.
- `OVERWRITE_FAULTY`: the records are given up after about 555 s, not the documented 600 s. With `--wait 540,2100,64` all nine are gone.
- `LOST` 1225: the card is remounted while the meter waits and meters in RAM. That energy (588 Wh) is dropped, as in seed 2410 below.
- `INT_LOST_ASIDE`: mostly what was metered while the meter waited to set Current aside.
- `ASIDE_EARLY_CUR` contains designed behaviour: #173 sets Current aside about 2.5 minutes after a repair of the next sector failed. `--allow ASIDE_EARLY_CUR` leaves it out.

## Known faults of the release f645a3c6 without a bad sector

Seeds with `--ordinary`. A tree based on it that doesn't touch these places fails them too.

| Seed | Class | Cause |
|---|---|---|
| 157 | `HALFMADE_DIR` | The first write of a new card's `/iotawatt` directory lands and a later one doesn't (cut, refused write, failed read). An empty file of that name stays, and no later boot can log |
| 6516 | `REWRITE` | One failed read of the newest row at boot. The log is taken to end before it, and it is written again with an older total |
| 810 | `ASIDE_HEALTHY_CUR` | Three failed reads in a row among the newest 64 rows at boot or after a remount count as damage: the whole log is set aside. The totals go on from History, less what it lags |
| 3214 | `LOST`, `ASIDE_HEALTHY_HIS` | The same for History while no Current log exists: the totals start again from 0 |
| 2410 | `LOST` | The card is remounted before the first baseline was read. The energy metered until then is dropped |

`farm.py COMMIT --allow HALFMADE_DIR` keeps the first out of the result.

## What it can't see

- Sectors of the FAT or of directories that stay bad (only single failed reads), and a card whose contents change without an error.
- Values wrong in the same way on every channel: one channel with constant power is metered. HTTP, uploads and the web UI are not run.
- Serials near 2^31, and the wrap of a full-size History or integration (they get small rings).
- Watchdog resets and long dispatches. Only `longest=` in the seed lines shows it.
- Loss by a firmware that waits longer than needed: energy in RAM at a power cut isn't a fault, however long the row was waiting.
- Rows of a full-year file outside 3,000 rows around the writer and 1,000 at each end.
