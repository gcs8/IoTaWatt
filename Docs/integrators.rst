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

**Renaming or removing an integrator deletes its log and totals.** Board
asks first. It updates references on rename and blocks removal while an
output or uploader still uses the integrator. Changing just the formula
keeps the log and affects new readings only.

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

Give the meter time to retry. After 40 failed checks in a row on an open
log, it saves a copy and starts over with the current formula. Older totals
stay in the copy. For a manual reset, see **Stuck** above or
:ref:`reset-integration`.

Creating an integrator
-----------------------

Open **Setup -> Integrators**. In Board, choose **Add an integrator**.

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

Allow negative readings on each mains input. Check the sign at night when
importing power. If a reading is negative, reverse the CT or change its
reverse setting.

Create a temporary output named ``grid``. Add the mains inputs. If the
inverter connects on the utility side of the mains CTs, subtract its
production as well. For a split-phase supply:

* Inverter on the house side: ``main_1 + main_2``.
* Inverter on the utility side: ``main_1 + main_2 - (solar max 0)``.

For single phase, use one mains input. For three phases, add all three.

Plot yesterday's grid and solar outputs in :doc:`Board <dataVisualization>`.
Check that grid power falls as solar production rises. Then delete the
grid output and add an integrator named grid with the same formula.

Once its last entry matches Current in **Status**, add two **Watts**
outputs. Use ``grid.pos`` for import and the absolute value of ``grid.neg``
for export. This gives you separate power and energy feeds. Use the two
energy sensors in :doc:`homeAssistant`.
