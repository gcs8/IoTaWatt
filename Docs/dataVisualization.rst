=================================
Data Visualization
=================================

Use Status for current readings. For historical charts, connect an external dashboard to
:doc:`the HTTP API <api>` or send measurements to InfluxDB, Emoncms or PVOutput using
:doc:`uploaders`. To download data directly, use :doc:`query` with JSON or CSV output.

Upgrading from Graph+
---------------------

The firmware no longer includes Graph, Graph+ or the saved graph API. Old bookmarks and
requests for saved graphs return 404 after authentication. The upgrade does not delete
files on the card. To recover saved definitions, read the ``graphs`` directory from the
card with a computer. The definitions are separate from your measurement logs.

If you enabled **Use web UI files from SD card**, an old menu can still link to Graph+.
Switch back to the embedded UI or replace the UI files with the matching ``SD/`` assets.
Keep your own configuration, tables and logs.
