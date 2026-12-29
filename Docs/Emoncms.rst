=======
Emoncms
=======

Configure Steadfast
-------------------

Create an account at Emoncms.org or on your own Emoncms server. In the
built-in pages, open **Setup -> Data uploaders** and choose Emoncms.

**Node**
    Give each meter a different name. The default is the device name.

**post interval**
    Choose 5 to 3600 seconds in steps of five. For reports, use a factor
    or multiple of a minute, such as 10, 30, 60 or 120 seconds.

**bulk send**
    Choose how many intervals to send together. For example, sending three
    ten-second intervals at once updates the dashboard every 30 seconds.
    Larger batches reduce network traffic. See :doc:`uploaders` for limits
    on catching up after an outage.

**upload history from**
    For a new node, choose a date to upload available readings in the
    background. Without a date the meter starts near the end of the log.

    Plaintext uploads ask the node where to resume. Encrypted uploads read
    the saved position on the card and never send a plaintext query.
    If the resume time is more than ten minutes ahead of a confirmed clock,
    Steadfast warns and resumes at the first aligned start at or after the
    end of the log. A later configured start still applies. Skipping this
    backlog can leave gaps. Correct any future point on the server.

    If the clock is still unconfirmed, uploads can wait until it catches
    up. Check network time before restarting the meter.

**server URL**
    Use Emoncms.org or enter your own server address, for example
    ``http://192.168.0.112:80/emoncms``. For ``https://`` see :doc:`HTTPSproxy`.

**api key**
    Enter the 32-character read-write key from your account.

**Emoncms userid**
    Enter your numeric user ID to enable encrypted uploads.

Save and check the Emoncms service in :doc:`status`.

Customizing input data
----------------------

The list starts with the meter's inputs. Use the calculator as for
:doc:`outputs` to change, remove or add values. Give each entry a unique
number from 1 to 99. Reusing a number replaces the previous entry. See
:ref:`upload-offsets` before including a constant in an energy formula.
