=====================
Device status display
=====================

Overview
--------

Select **Status** to inspect current readings and device diagnostics in
expandable sections. The page polls every five seconds while the browser tab is
visible, pauses polling when the tab is hidden, restarts immediately when you
reopen Status, and honors server ``Retry-After`` delays.

The **Inputs/Outputs** section expands by default. Click any section header to
expand or collapse it.

Inputs and outputs
------------------

This section lists active input channels on the left and configured outputs on
the right.

* Voltage inputs report ``Vrms``, ``Hz``, and phase angle.
* Power inputs report damped ``Watts`` and power factor (``Pf``) when power is
  sufficient.
* Outputs report values in their configured units (Volts, Watts, Amps, VA, VAR,
  Hz, PF). Tier 1 (Restricted) keeps reporting output values unless the reset
  trace indicates a script fault. In that case names and units remain present
  with ``null`` values until the query trial.

If an input has an active sampling fault, ``/status?inputs`` includes
``sample_fault`` (omitted when healthy):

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
* **Intentional wait.** ``log_hold`` is normally ``null``. Otherwise it has
  ``reason`` and ``since`` (when first seen this boot, Unix seconds on the
  meter's clock). ``clock`` includes ``last``, the newest Current timestamp
  in Unix seconds. ``history`` means empty Current needs History's totals;
  ``rename`` means damaged History could not be set aside. These take
  precedence over ``gap``: History or an integrator is checking a long gap.
  A wait is logged at its start, at most daily and when it ends. The minimal
  memory-pressure reply and replies without a mounted card omit this field.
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
Log (60-second resolution), and any configured integration logs. Damaged logs
are quarantined by rename rather than deleted; see :doc:`troubleshooting`.
