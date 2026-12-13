==================
Data visualization
==================

Use :doc:`status` for live readings. For historical charts, connect an external
dashboard (such as Home Assistant or Grafana with InfluxDB) through :doc:`api`
or push measurements with :doc:`uploaders`. To export raw tables directly, use
:doc:`query` in JSON or CSV format.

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
``http://<device>/?ui=embedded``) or replace the SD UI assets with the matching
``SD/`` files from this repository while keeping your configuration, tables,
and logs.
