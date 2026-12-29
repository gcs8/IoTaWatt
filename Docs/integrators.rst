============
Integrators
============

What are integrators?
----------------------

A mains CT can measure both power imported from the grid and surplus solar
power exported to it. Over an hour those flows can cancel. To see each
separately, an integrator keeps two running totals: one for positive
intervals and one for negative intervals.

How they work
-------------

The meter evaluates your formula in watts for each five-second interval
in Current, then multiplies by the hours actually measured. Adding 600 adds
600 W. Multiplying by 2 doubles the reading. A repeated reading with no
new measured time adds nothing. Check any adjustment you made for older
firmware. Updating leaves existing totals unchanged.

A new or rebuilt integrator reads up to the last 24 hours available in
Current. Once it catches up, the meter writes each new reading to Current
first, then to the integration log. If the second write fails, the
integrator retries. With a valid clock you may still see live watts while
the energy total is unavailable.

What the Board theme shows
--------------------------

* **Up to date.** Check the last entry too. On a read-only card the log
  can stop at the last saved reading even with this label.
* **Catching up.** It is reading the Current log.
* **Waiting.** It could not read or write its log and tries again by itself.
  Give it a few minutes.
* **Stuck.** That failed seven times in a row or more. If other logs are fine,
  **Restart this integrator** starts a new log. It needs an admin password, and
  the totals start again.
* **Set aside.** The old log was saved as a copy, and a new one is being built.

The meter knows an integrator by its name. **A new name or a removal deletes its
log with all totals.** Board asks first, then updates the outputs and
uploads that use it. It doesn't save while something still uses a removed
integrator, because the meter would count it as 0. A changed calculation keeps
the log: the old totals stay, and the new calculation counts from then on.

.. _running-energy:

Energy for PVOutput and ``/feed``
----------------------------------

PVOutput and ``/feed`` use running energy totals for outputs.
A constant added to power cancels when the two totals are subtracted.
``abs``, ``min`` and ``max`` applied to combined totals can also give the
wrong energy. Use separate ``.pos`` and ``.neg`` totals. Taking the absolute
value of one direction is fine.

Recovering an integration log
-----------------------------

If an integrated output stays unavailable, check ``/status?integrations=yes``.
``recovering`` means it is catching up or confirming good writes after a
fault. In ``backoff`` the meter is retrying after a log error.
Watch ``failures`` and ``last_error_age_s`` to
see whether the error keeps recurring. A failed read of the Current log
is separate and does not count toward these failures.

Wait for a transient error to clear. After 40 consecutive failed recovery
scans of an open file, the device automatically saves the old log and starts
over. If one integration stays in backoff but Current is recording normally,
you can start that recovery yourself, in Board or as below. **This resets the active totals.**
The rebuild uses the current formula. Older totals stay in the backup.

Set an admin password first. On a trusted network, replace ``Net`` with the
exact integration name and run this command. Curl prompts for the password::

    curl --digest --user admin 'http://iotawatt.local/command?resetintegration=Net'

HTTP 200 means the device saved ``/iotawatt/integrations/Net.log`` as
``Net.log.damaged-<time>`` in the same directory and scheduled the rebuild.
``quarantined`` means the original is safe and the replacement has not yet
caught up. An existing retry timer can delay the start by up to five minutes.
Wait for ``ok``. HTTP 409 means the device is not ready or the log is already
rebuilding or rebuilt. Further requests in the same boot are refused until a
new fault occurs. HTTP 500 means the backup failed. Check the SD card and
message log rather than repeating the reset.

Creating an Integrator
-----------------------

In Board, open **Setup -> Integrators** and choose **Add an integrator**.
In the built-in pages, open **Setup -> Integrators**.

Use the calculator as for :doc:`outputs`. Give each integrator a unique
name using letters, digits and underscores.

Using the data
--------------

In an output, select the integrator name followed by:

* ``.pos`` for the sum of positive intervals.
* ``.neg`` for the sum of negative intervals, with the minus sign.
* ``.net`` for their sum over the time they cover.

Compare the start and end dates of the logs in **Status**. If the period
starts too early, the result can start at the first integration record or
be missing if the meter cannot read the starting value. The first saved total
already includes the first interval. Subtracting it leaves that interval out.
If Current has newer readings, import and export for those readings can be
missing even when inputs show power. Do not count missing readings as zero.

Tracking Grid import/export with solar
--------------------------------------

To track energy import and export to the grid, use an integration
of a Script that calculates the power flow from the grid (+) and
to the grid (-).

Set "allow negative values" in the config for all mains.
Insure that they indicate positive when importing power (at night).
If they indicate negative at night, reverse the CT or check the
"reverse" box in the config.

Solar inverter connects after mains (most common)
""""""""""""""""""""""""""""""""""""""""""""""""""

The most common service has the solar inverter connected to a breaker
in the service panel, or to the mains cable(s) after the mains CT.
With this configuration, the solar reduces the energy flow in the mains
and will drive the mains negative when generation exceeds energy use.  

Create an output that is the sum of all of the mains.
Typically a 230V single-phase service will have one main,
a split-phase North-American servive will have two mains and
a three-phase service will have three:

  (single-phase)
    grid = main_1

  (split-phase) 
    grid = main_1 + main_2 

  (three-phase)
    grid = main_1 + main_2 + main_3 

Solar inverter connects before mains
""""""""""""""""""""""""""""""""""""

In this configuration, the solar inverter is connected to the mains feeder
before (on meter side) the mains CT. Solar generation does not effect the energy measured
by the mains CTs.

You must subtract the solar from the grid total:

  (single-phase)
    grid = main_1 - (solar max 0)

  (split-phase) 
    grid = main_1 + main_2 - (solar max 0)

  (three-phase)
    grid = main_1 + main_2 + main_3 - (solar max 0)

Plot yesterday's grid and solar outputs in :doc:`Board <dataVisualization>`.
Check that grid power falls as solar production rises. Then delete the
grid output and add an integrator named grid with the same formula.

Wait until its last entry matches Current in **Status**. Add import and
export outputs. Choose **Watts** for both so that
``/feed/list.json`` lists power and energy for each. Use ``grid.pos`` for
import and the absolute value of ``grid.neg`` for positive export readings.

Home Assistant Energy
---------------------

Use the two outputs as separate grid import and export sensors in
:doc:`homeAssistant`.
