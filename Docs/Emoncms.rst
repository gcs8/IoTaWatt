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
    For a future date, see :ref:`upload-clock`. If the date is still more
    than ten minutes ahead after confirmation, the meter warns and skips
    to the end of the log or your chosen date, whichever is later. Check
    the server for gaps and correct any wrong dates.

**server URL**
    Use Emoncms.org or enter your own server address, for example
    ``http://192.168.0.112:80/emoncms``. For ``https://`` see :doc:`HTTPSproxy`.

**api key**
    Enter the read-write key from your account (32 hexadecimal characters).

**Emoncms userid**
    Optional. Enter your numeric user ID to encrypt uploads with
    AES-128-CBC and authenticate them with HMAC. Leave it blank to send
    the Emoncms data in plain text.

Save and check the Emoncms service in :doc:`status`.

Customizing input data
----------------------

The list starts with the meter's inputs. Use the calculator as for
:doc:`outputs` to change, remove or add values. The number you enter as
the name is the Emoncms input key. Give each entry a different number:
1 to 29 in the built-in pages or 1 to 99 in Board. Reusing an input key
can replace an entry in the built-in pages. Board rejects duplicates.
See :ref:`upload-offsets` before adding a constant to an energy formula.
