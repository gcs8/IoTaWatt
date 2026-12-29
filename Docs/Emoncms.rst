=======
Emoncms
=======

Setup Emoncms
-------------

Emoncms is an open-source system that stores time-series 
data and has multiple reporting apps developed by the authors 
as well as apps contributed by users in the open community. 

For a nominal fee you can use the managed
enterprise version of Emoncms at Emoncms.org or you can 
install the software on your own machine, including 
a RPi, and run a local instance for free.

Configuring an IoTaWatt to upload to Emoncms is easy. 
First, go to Emoncms.org and establish an account, or 
install the software on your server and setup an account. 
There is a nominal fee to use Emoncms.org that should amount 
to a few dollars per month for a typical IoTaWatt user.

Configure Steadfast
-------------------

After you create an account, open **Setup -> Data uploaders** in Steadfast.

Choose Emoncms.

Here you will specify the URL to use for emoncms, your credentials and
what data to upload.

**Node**
    Grouping that you want to assign to all data upload 
    from this IoTaWatt to distinguish it from data uploaded 
    from any other devices that you may have. 
    It is somewhat arbitrary and defaults to the name of 
    your IoTaWatt device.

**post interval**
    Number of seconds that each data point will represent. 
    The tradeoff is between higher resolution (small interval) 
    and minimizing the storage requirement of the data over 
    time (larger interval). Steadfast accepts any value
    from 5 seconds to 3600 seconds (1 hour), in 5 second increments. 
    Because of the way Emoncms reports, it's best to use a number 
    that is an even factor or multiple of 
    one minute: 5, 10, 15, 20, 30, 60, 120, etc.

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

    Uploads can start on a valid hardware clock. If NTP confirms the clock
    later, Steadfast rechecks a future resume time without a restart. One
    accepted NTP source is enough if there is no time conflict and the log
    is not ahead of the clock. Without confirmation, a bad future position
    can delay uploads until the clock catches up.

**server URL** 
    URL of the Emoncms server. This field defaults to the Emoncms.org
    server. The software is open, 
    so you may maintain your own server (software on GitHub) 
    or you may get one of the OpenEnergyMonitor.org products 
    that run a version of the software on a raspberry-pi. 
    When using a local instance of Emoncms, 
    you can use the IP format with optional port number. 
    An example is ``http://192.168.0.112:80/emoncms``. For ``https://``
    see :doc:`HTTPSproxy`.

**api key**
    A 32 character hexadecimal key to authorize posting to an account. 
    Once you establish your account, 
    locate the read-write api key and copy/paste into this field.

**Emoncms userid**
    By specifying this optional value, you instruct Steadfast to use
    a secure encrypted protocol to send data to Emoncms. 
    There is no downside to doing this, and it is recommended. 
    Your userid is a four or five digit number located 
    in the "My Account" section of the Emoncms.org site.

Save and check the Emoncms service in :doc:`status`.

Steadfast uploads the current voltage or power corresponding
to all of the input channels in each post. 
You can configure Emoncms (follow their instructions on the website) 
to save only what you want to keep in "feeds". 
Setting up and configuring the Emoncms account is 
documented on the Emoncms.org site.

Customizing Input data
----------------------

The Emoncms Inputs list starts with the meter's inputs. Use the calculator
as for :doc:`outputs` to change, remove or add values. Before including a
constant in an energy formula, see :ref:`upload-offsets`.

One distinctive feature of this list vs the outputs list is that the 
names must be numeric values between 1 and 99. 
The name of an entry corresponds to the Emoncms input "key" value. 
When editing the various fields, 
if you add a new entry with the same number as an existing entry, 
or change an entry to the same number as an existing entry, 
it will replace the existing entry. Each time you save an entry, 
the list will be reordered.
