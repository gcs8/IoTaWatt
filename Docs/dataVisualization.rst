==================
Data visualization
==================

In Board, open **Graphs** and choose a period and series. Copy the page
address to reopen that view. A period that reaches back into History uses
rows of at least one minute. If Board cannot tell when Current starts and
a finer plot is empty, it tries again at one minute.

Open **Readings as a table** or choose **CSV** to save the displayed rows.
Each row starts with local time and Unix time. Missing values are blank in
the file. Board asks the meter for **Net energy** separately. Adding rounded
rows can give a different result.

Instrument shows trends. Its **Graphs** page links to the built-in pages.
Use Board for the graph controls above or :doc:`query` for custom exports.

Board totals
------------

Board uses the same period for all circuits in a total. Under **Today** and
**This month**, it flags differences of five minutes or more between elapsed
and logged time. For example, **2 h not measured** means the total covers
two hours less than the period. Board shows short gaps in minutes and
switches to days at 48 hours. A clock setback can cause **extra logged**.

**Coverage unknown** means the meter returned energy without a usable
duration. Older firmware gives no warning. For individual input faults,
check :doc:`status`.

Board prices net energy before rounding the display. If your supplier bills
import and export separately, use :doc:`integrators` to track both.

Upgrading from Graph+
---------------------

Old Graph and Graph+ bookmarks no longer work. To recover saved graph
definitions, read ``/graphs`` from the SD card on a computer. Your
measurement logs are separate. If the menu still offers Graph+, switch
back to the built-in pages (see :doc:`devConfig`).
