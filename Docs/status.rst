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

A sampling fault can leave a zero in the log. Check for an input fault
while the reading is zero. The fault code disappears when the input
recovers. See :ref:`input-faults`.

Statistics
----------

Check the firmware version and uptime after an update. If readings stop,
check the clock and card status. See :doc:`troubleshooting` for log errors
and :doc:`api` for the full list of fields.

Uploaders
---------

Check the state, last update and messages for each service. If you start
or stop an uploader, wait for its state to change before clicking again.
See :doc:`uploaders` for the status labels and :doc:`PVoutput` for uploads
awaiting confirmation.

Data logs
---------

Displays the first entry, last entry, file size, and interval for the Current
Log (5-second resolution, wrapping ring up to roughly one year), the History
Log (60-second resolution), and any configured integration logs.

In Board, an admin can follow the folder links in **Status** to review
:ref:`set-aside-logs`. Board shows **size unknown** if there are more than
60 copies or a size check fails.
