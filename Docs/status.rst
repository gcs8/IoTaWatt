=====================
Device status display
=====================

Overview
--------

In the built-in pages, select **Status**. Click a section heading to expand
or collapse it. **Inputs/Outputs Status** opens by default. The page checks
every five seconds while visible and pauses in a hidden tab.

Inputs and outputs
------------------

This section lists active input channels on the left and configured outputs on
the right.

* Voltage inputs report ``Vrms``, ``Hz``, and phase angle.
* Power inputs show watts and power factor. A small load can show zero
  here and still count in an output.
* Outputs use their configured units. A live energy reading shows what
  one hour at the present rate would give. For daily totals see
  :doc:`dataVisualization`.

A sampling fault can leave a zero in the log. Check the live fault code
before concluding that a circuit drew no power. ``/status?inputs`` reports
``sample_fault`` only while the fault is active:

* ``2`` (No voltage). Displays zero without counting an ADC fault.
* ``3`` (SPI busy or timeout). Latched on the third faulty visit without a good
  reading.
* ``4`` (Implausible bias). Latched on the third faulty visit without a good
  reading.
* ``5`` (Invalid voltage reference). Rail or inferred supply outside 2.8 to
  3.6 V.
* ``6`` (No valid cycle). Latched after 128 missed visits without a good sample
  or known zero.

Statistics
----------

The Statistics section and ``/status?stats`` report operating and recovery
telemetry:

* **Firmware and build.** ``version`` (for example, ``26_12_00``), ``build``
  (8-character git commit hash, plus ``+`` if built dirty), and ``product``
  (``Steadfast``). The web interface shows ``Steadfast 26.12.00``.
* **Runtime and memory.** ``runseconds``, ``stack`` (free heap in bytes),
  ``uptime_ms``, ``min_heap``, and ``min_block``.
* **Sampling.** ``cyclerate`` (samples per AC cycle), ``chanrate`` (AC cycles
  sampled per second), ``frequency`` (Hz), ``spi_skips`` (SPI bus refusals and
  timeouts), and ``sample_skips`` (confirmed ADC faults).
* **Clock and RTC.** ``time_valid``, ``ntp_synced``, ``time_source`` (``rtc``,
  ``rtc_low``, ``ntp1``, ``ntp2``, or ``none``), ``time_conflict``,
  ``time_step`` (recorded for 7 days after any step over 15 minutes),
  ``log_ahead``, ``rtc_ok``, and ``rtc_lowbat`` (also ``lowbat``).
* **Storage and logging.** ``sd_ok``, ``log_failed``, ``log_pending`` (a write
  awaiting retry), ``log_age_s`` (seconds since last successful log write), and
  ``history_damaged`` (only if the card has a History that was set aside as
  damaged: when that was, in local Unix time. Checked at each start of the
  history log. See :doc:`troubleshooting`).
* **Network.** ``wifi_restarts`` (radio restart attempts since boot).
* **Reset recovery.** ``safe_mode``, ``tier`` (0 Normal, 1 Restricted, 2 Query
  trial, 3 Uploader trial), ``crash_streak``, ``pressure_degraded`` (restart
  limit reached: 0 neither, 1 heap, 2 fragmentation, 3 both), ``reset_reason``,
  ``restart_tag``, ``prior_trace``, and ``previous_boot`` (present after a
  valid warm boot).
* **Update trust.** ``update_mode`` (``signed``, ``pinned``, ``unsigned``, or
  ``locked``) and warnings when signature checks are disabled or locked.

Uploaders
---------

Configured data uploaders (PVOutput, Emoncms, InfluxDB v1/v2; see
:doc:`uploaders`) appear in this section with their state (``running`` or
``stopped``), last posted timestamp, status messages, and a **Start/Stop**
button. Start/Stop runs asynchronously; wait for the state to update before
clicking again.

Data logs
---------

Displays the first entry, last entry, file size, and interval for the Current
Log (5-second resolution, wrapping ring up to roughly one year), the History
Log (60-second resolution), and any configured integration logs.

In Board, an admin can follow the folder links in **Status** to review
:ref:`set-aside-logs`. Board shows **size unknown** if there are more than
60 copies or a size check fails.
