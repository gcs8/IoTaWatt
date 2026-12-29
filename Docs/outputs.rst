=======
Outputs
=======

An output combines input readings. For example, add the two mains of a
split-phase supply to see total power. In the built-in pages, choose
**Setup -> Outputs**. Use **add** for a new formula or **edit** to change
one. Give each output a unique name.

For a Watts output with an offset, the meter calculates watt-hours from
average power and the time logged in each group. Changing the group size
can change the result of ``abs``, ``min`` or ``max``. Use :doc:`integrators`
to keep import and export separate. For energy formulas sent to a server,
see :ref:`upload-offsets`.

A single input keeps its measured power factor. For combined outputs the
meter divides signed watts by estimated VA. See :doc:`query` for the limits
of that estimate.

Adding a new Output
-------------------

Select inputs with the **input** key. The calculator works from left to
right and evaluates parentheses first::

       1 + 2 x 3 will yield 9
       1 + ( 2 x 3 ) will yield 7

``min`` selects the smaller value and ``max`` the larger::

        3 max 25 will yield 25
        -4 min 0 will yield -4
        -4 max 0 will yield 0

For example, name the output ``total_power``. Select ``main_1``, press
``+``, select ``main_2`` and press **save**. Check the sum in :doc:`status`.

Other examples:

* For solar generation behind the mains CTs, add solar power to signed
  grid power. With 4,500 W of solar and 3,100 W exported, the house uses
  1,400 W.
* To estimate unmonitored loads, subtract the measured circuits from the
  mains total.
