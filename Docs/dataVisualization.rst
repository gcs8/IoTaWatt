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

Under **Today** and **This month**, Board shows differences of five minutes
or more between elapsed and logged time. Look for **not measured** after a
gap or **extra logged** after a clock setback. **Coverage unknown** means
the meter returned energy without a usable duration. Older firmware gives
no warning. These labels apply only to the two totals. They cannot tell you
whether one input failed. Check :doc:`status` for input faults.

Board prices net energy before rounding the display. If your supplier bills
import and export separately, use :doc:`integrators` to track both.

Upgrading from Graph+
---------------------

This fork removed Graph, Graph+, uPlot, and the saved-graph API to save roughly
50 KB of flash. Old bookmarks, ``/graph*`` routes, and saved-graph asset URLs
return HTTP 404 after authentication, even if stale files remain on the SD
card.

Upgrading does not delete files on the SD card. To retrieve earlier saved graph
definitions, read the ``/graphs`` directory from the card on a computer. Saved
graph files are separate from measurement logs.

If **Use web UI files from SD card** is enabled, an old SD menu can still show
a Graph+ link. Switch back to the embedded UI (or open
``http://<device>/?ui=classic``) or replace the SD UI assets with the matching
``SD/`` files from this repository while keeping your configuration, tables,
and logs.
