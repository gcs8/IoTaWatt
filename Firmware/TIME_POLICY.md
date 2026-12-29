# Time policy v2.2

Principle: time acceptance never depends on the data log (log keys follow device time; dataLog already never writes a
key ≤ the last and waits when the clock is behind). Single-source information may only SLEW; STEPS need corroboration.
Power (W) uses real elapsed logHours (CSVquery), so slewing timestamps does not distort watts or Wh.

1. Valid NTP reply: mode 4, LI != 3, stratum 1-15, nonzero transmit, round trip ≤ 1 s, and
   a representable Unix timestamp no earlier than max(2018-01-01, build_utc - 1 d). Build UTC comes from
   the build script, not __DATE__. Unfold the 32-bit NTP seconds from that floor by modular subtraction.
   Only one era fits before unsigned Unix seconds run out in 2106. There is no build-age expiry. At the
   2036-02-07 wrap, seconds zero with any nonzero fraction is valid; an all-zero transmit timestamp is not.
   Use the NTP fraction (ms). Compare sources by OFFSET
   (ntp - millis64 at receipt), never raw times.
2. Sources are distinct by resolved IP. Candidate table ≤ 4 entries keyed by IP, entries expire after 15 min, a
   candidate in a pending decision is never evicted; one IP never blocks or fails another.
3. RTC trusted iff oscillator-stop clear, sane BCD, advancing, and within the rule-1 calendar range. BLF = warning only.
   PCF8523 register 09h is a two-digit BCD year with no century bit (NXP table 21). Interpret as 2000-2099.
   Reject 99 -> 00 as stale, keep an existing clock running, and reacquire from NTP after restart.
   Apply the same two-digit policy to the M41T81. Neither driver writes 2100 or later, even when
   the software clock is valid. The software calendar, DST rules, date conversions and calendar
   query arguments follow the Gregorian calendar through the last unsigned Unix second
   (2106-02-07 06:28:15 UTC). February 2100 has 28 days. This does not extend log or scheduler keys.
4. Sources/labels: rtc | rtc_low (RTC last set from a single source; flag kept in the boot-ledger spare words) |
   ntp2 (≥ 2 distinct IPs agreeing within 2 s) | ntp1 (single IP) | none.
5. Boot: trusted RTC -> valid (rtc or rtc_low). Else invalid until rule 6.
6. Acquire (invalid): ntp2 -> valid, step. Else one IP with 3 replies ≥ 55 s apart whose offsets agree within
   1 s (rejects frozen/stepping clocks) and no other fresh IP disagreeing > 2 s -> valid as ntp1.
7. Discipline (valid). Target = best estimate: ntp2 consensus if present, else the single IP if it has 3 consistent
   replies and no fresh IP dissenting by > 2 s, else none. Slew = monotonic piecewise-linear map on millis64 at ≤ 1% (10 ms/s), target replaced on each
   update, never runs backwards; UTCtime() and millisAtUTCTime() share the map.
   a. |delta| ≤ 15 min, single source (ntp1/rtc_low/rtc + one server): SLEW only (both directions). No steps.
   b. Forward 2 s-15 min with ntp2 or trusted-RTC agreement: step forward allowed (else slew).
   c. Backward > 15 min, or forward > 15 min: needs ntp2; if a trusted RTC disagrees, raise time_conflict and step only
      after conflict persists: ≥ 6 ntp2 confirmations spanning ≥ 6 h, no gap > 90 min (drops don't reset; an
      RTC-agreeing ntp2 reply does). Only a missing or low-confidence RTC waives the RTC veto, not the source label.
   d. A single IP disagreeing > 15 min with current time: raise time_conflict; if it persists 6 h (same definition)
      and RTC is untrusted and source is ntp1 or rtc_low, it replaces that source. Never otherwise.
   e. Any step > 15 min records time_step {when, delta, source}, kept 7 days (RAM + one message-log line).
   f. Upgrade to ntp2 on agreement. Lone polls never downgrade rtc/ntp2. Clear time_conflict on agreeing ntp2 or a
      completed takeover. Offline (no NTP), a trusted RTC may only slew system time (rule 7 rate), never step it back.
8. RTC write-back: compare the RTC to CONFIRMED NTP time projected via millis64 (not slewing system time); write when
   |diff| ≥ 3 s (integer seconds, avoids quantization thrash): from ntp2 at any diff; from a single source only if
   ≤ 15 min, or after 15 min uncontested ntp1 with an untrusted RTC. Mark rtc_low only for a
   single-source write to an untrusted/rtc_low RTC or a single-source correction greater than 60 seconds.
   An agreeing pair clears the marker even without a write. It survives warm restarts in a CRC-covered ledger
   spare, not loss of ESP power. On ntp1, rtc_low or log_ahead, seek one extra pool witness per sync interval at most.
9. log_ahead when max(Current, History lastKey) > UTCtime() + 60 s: /status flag + one log line; dataLog keeps its
   wait. If log_ahead persists 7 days with ntp2 agreeing and a trusted RTC agreeing, rotate the logs automatically
   (quarantine-rename, never delete) and log it. Agreement uses a 5 s tolerance. Missing samples pause authorization
   without resetting the timer; fresh disagreement or the log catching up resets it. An authenticated admin can
   rotate earlier. If an interrupted rename leaves shared chains, refuse deletion and recover the card offline.
   For gaps of 360 days or more, History and integrations wait until Current ends at or before UTC. They also need either
   an accepted NTP update without a current conflict or 24 h of post-gap Current records (17,280 five-second
   slots, or almost one lap of a smaller ring). Records survive restarts; a dispute does not. The 24 h window
   allows time for a late six-hour dispute without letting a lasting conflict stop History indefinitely.
   History resumes at the next available minute. The date can still be wrong if no source confirms it.
10. Missing/corrupt logs never affect time.
11. /status?stats: time_valid, time_source, time_conflict, time_step, log_ahead, rtc_ok, rtc_lowbat.

Accepted visible residuals: dead RTC + one consistently wrong server (ntp1/rtc_low); a lone server consistently
≤ 15 min off (slewed to it, single-source label); an interceptor answering for every IP for ≥ 6 h (time_step).
