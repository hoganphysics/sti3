.. _libstipy:

=====
STIPy
=====

Introduction
------------

STIPy is the timing interface language for STI.  It is a python library that 
allows timing sequences to be specified as high-level, human-readable scripts 
("timing files").  These timing sequences are submitted to the STI device
network where they are complied into low-level, device-specific commands that 
can then be executed on hardware.


STI timing files specify a sequence of **events** that occur on the 
**channels** that are available on the STI network. Each event is defined by its time, 
target channel, and value, corresponding to when, where, and what.  
The time determines when the event occurs.  The target specifies a 
:ref:`device <devicelib>` and a specific channel on that device where 
the event will occur.  The value parameter determines what the device's channel 
will do when the event occurs (e.g., it is the channel's new output value).

.. _hardtiming:

Hard timing vs Soft timing
++++++++++++++++++++++++++

STIPy supports both hard timing and soft timing devices.  Here *hard timing* 
generally refers to an event sequence that uses **hardware** control, with a 
timing precision better than can 
be realized by typical software control. The timing edges in a hard timing sequence 
are deterministic and are set by hardware or firmware, rather than software.  
One example of this is an FPGA-based 
timing system, which typically supports nanosecond (or better) timing jitter on event 
transitions. To realize hard timing control, the event sequence is precompiled and 
loaded into an event table on the hard timing device (e.g., an FPGA), with the 
appropriate time delays and channel values encoded in the table. Once triggered, 
the events are then played deterministically. In this application, STIPy acts as 
a high-level interface to help create and load event tables onto timing-critical 
systems.

STIPy also allows control of so-called *soft timing* devices. Soft timing refers to 
event transitions that are controlled in **software**, and are therefore limited to the 
typical millisecond-level latency and jitter associated with the computer operating 
system.  This kind of software-control has worse timing precision and is less 
deterministic than hardware- or firmware-based approaches, but is usually easier to 
implement and can be appropriate for some non-critical applications.

The STI network allows for a mixture of both hard- and soft-timing devices in the 
same timing sequence. STIPy provides an abstraction that does not distinguish 
between these two kinds of devices, so timing sequences 
can specify events on any device using the same interface. The different 
behavior for hard- and soft-timing is implemented at the level of the individual 
:ref:`device drivers <devicelib>` in the STI network. A hard-timing device requires 
appropriate hardware to support some kind of a triggerable event table (e.g., FPGA), 
as well as a device driver capable of translating the events specified in STIPy into 
hardware-specific commands. See the :ref:`STI device library <devicelib>` for more 
details on developing hard-timing device drivers.



Setup
-----

Install STIPy with the STI3 conda package:

.. code-block:: bash

    conda create -n sti3 python=3.13
    conda activate sti3
    conda install -c conda-forge hoganlab::stipy

For an existing conda environment:

.. code-block:: bash

    conda activate sti3
    conda install -c conda-forge hoganlab::stipy

The conda package includes the Python package, the C++ STI libraries, public
headers, and examples.  See :doc:`setuptools` for full installation and C++
project setup details.

STIPy can be imported in Python using:

.. code-block:: py

    from stipy import *

STIPy can also be run from a Jupyter notebook. The notebook server must be using
the conda environment where ``stipy`` is installed.  To submit timing sequences
for parsing or playback, the notebook process also needs network access to the
STI device network.

Checking versions
+++++++++++++++++

STIPy exposes the STI package version directly from Python:

.. code-block:: py

    import stipy

    print(stipy.__version__)
    print(stipy.version())
    stipy.printVersion()

``stipy.__version__`` is the package version string.  ``stipy.version()``
returns a summary string with the STI library version, build number, and git
commit information when available.  ``stipy.printVersion()`` prints the same
summary and also returns it.

Connected devices expose their version records through the device
``VersionManager``.  This includes the STI library version used by the device
and any device-specific version records registered by the driver.

.. code-block:: py

    from stipy import *

    server = connect("localhost/0/STI Server", "192.168.1.4:2809")
    versions = server.getVersionManager()

    print(versions.summary())

    library = versions.getLibraryVersion()
    print(library.version, library.buildNumber, library.gitCommit)

    for info in versions.getVersions():
        print(info.component, info.version)


.. _stipytimingseqences:

Basic timing sequences  
----------------------


Targets
+++++++

Timing events must specify a **target**, which is the device and channel number 
where the event will occur.  Any STI device connected to the network is a valid 
target for events. To specify a target device, use the ``dev()`` function:

.. code-block:: py

    dev(name, address, module)


Here ``name``, ``address``, and ``module`` are the elements of the target device's 
:ref:`DeviceID` needed to fully specify the device on the STI network. The ``name``
and ``address`` arguments must be strings, and the ``module`` argument is an integer.
The ``dev()`` function returns a ``TargetDevice`` object which must be used when 
creating events on this device. 

In addition to the target device, the channel number of the event must also be 
specified. This is done with the help of the ``ch()`` function:

.. code-block:: py

    ch(deviceTarget, channel)

Here ``deviceTarget`` is a ``TargetDevice`` instance (created by ``dev()``, for 
example), and ``channel`` is the integer channel number. 
Devices declare their own channel lists when connecting to the network, so ``channel`` 
may be any number supported by the target device. 
The ``ch()`` function returns a ``TargetChannel`` object which contains the 
``TargetDevice`` reference and the channel number.




It is also possible to define *abstract device targets*:

.. code-block:: py

    dev(abstractName)   #abstract device

where ``abstractName`` is the string name of the abstract device. An abstract 
``TargetDevice`` instance does not point to any specific DeviceID on the network, 
but instead stands in as a placeholder. Abstract 
targets allow the logical structure of a timing file to be written without 
reference to specific DeviceIDs. This allows the same timing files to be reused 
on other STI networks with different hardware targets. 
All abstract targets must be replaced with fully specificed concrete target devices 
before they can be run on the network. This is accomplished by specifying a 
dictionary that maps the abstract targets to concrete ``TargetDevice`` instances.

Likewise, *abstract channel targets* are also allowed:

.. code-block:: py

    ch(abstractName)                 #pure abstract channel
    ch(deviceTarget, abstractName)   #abstract channel on deviceTarget

As above, ``abstractName`` a string defining the name of the abstract channel. 
The abstract channel can be defined purely in terms of a name, or it may be 
specified with respect to some ``TargetDevice`` instance ``deviceTarget``, which 
iself can be concrete or abstract.



Events
++++++

The are two basic types of events are **input events** and **output events**.  
An output event is an event that changes the output value of some channel. For example, 
changing the analog voltage of a DAC or the frequency of a DDS are examples of output 
events.  Output events are declared with the ``event()`` function:

.. code-block:: py

    event(channel, time, value, [group])    #output event

Here ``channel`` is a ``TargetChannel`` object, ``time`` is a the floating point time 
of the event (in nanoseconds), and ``value`` is the desired output value of the 
channel.  The ``value`` field can have any basic type (float, string, list, etc), as 
required by the ``TargetChannel`` of the event. The interpretation and use of the 
``value`` field for any given channel is specified in the implementation the
:ref:`device driver <devicelib>` for that channel. The optional ``group`` field 
is a scoping construct that allows events to be grouped together in a hierarchical 
structure for various purposes. See the :ref:`stipygroups` section for more information.


An input events is an event that makes a measurement on an input channel and stores 
the measured value. All data collected during a timing sequence is the result of 
input events.  Examples include measuring an analog voltage with an ADC or taking a 
picture with a CMOS camera. Input events are declared with the ``meas()`` function:

.. code-block:: py

    meas(channel, time, [group])            #input event
    meas(channel, time, value, [group])     #input event with value command

Here ``channel`` is the ``TargetChannel`` of the measurement, ``time`` is the floating 
point time of the measurement. As above, input events can optionally be added to a 
group with the ``group`` field. A second form of ``meas()`` is also available that 
accepts a ``value`` field, similar to the ``event()`` function.  The ``value`` field 
may be used to specify any needed parameters of the measurement, or alternatively to 
realize hybrid input/output channel functionality. As always, the details of how a 
channel interprets the ``value`` field depends on the device's implementation.


Running shots
-------------

Connecting to a parser/player
+++++++++++++++++++++++++++++

Parsing and playing require a device reference with access to an
``EventEngineScheduler``.  Use ``connect()`` to create a local STIPy client
device and connect it to a device on the STI network:

.. code-block:: py

    from stipy import *

    server = connect("localhost/0/STI Server", "192.168.1.4:2809")

The first argument is the target device's ``DeviceID``.  The second argument is
the omniORB name service address.  The target device does not have to be named
``STI Server``.  Any STI device can be connected to, and any connected device
can be used as the parser/player as long as that device has references to all
devices targeted by the shot's event list.  This is useful for small tests, such
as parsing and playing a shot that only targets a single device:

.. code-block:: py

    test_device = connect("localhost/0/TestDevice", "192.168.1.4:2809")

If a configuration file contains the name service address in
``NetworkHub/NameService``, pass the config and omit the second argument:

.. code-block:: py

    config = ConfigFile("stipy.ini")
    server = connect("localhost/0/STI Server", config=config)

If the server device is hosted by a hub whose ``HubID`` is not the default hub
derived from the device ID, pass ``serverHubID``:

.. code-block:: py

    server = connect(
        "localhost/0/STI Server",
        "192.168.1.4:2809",
        serverHubID="localhost/0/STI Server Hub",
    )

Building a shot
+++++++++++++++

The usual pattern is to write a Python function that declares events, then pass
that function to ``makeshot()`` or ``server.makeshot()``:

.. code-block:: py

    camera = dev("Camera", "localhost", 0)
    shutter = ch(camera, 0)
    image = ch(camera, 1)

    def shotmaker():
        event(shutter, 0, True)
        meas(image, 10_000_000)
        event(shutter, 20_000_000, False)

    shot = makeshot(shotmaker)

``makeshot`` executes ``shotmaker`` in a shot-building context.  Global calls
such as ``event()``, ``meas()``, ``setvar()``, ``settag()``, and ``group()`` add
data to the shot currently being built.  These global helpers must be called
inside a ``makeshot`` call.

The global ``makeshot()`` form builds a local shot without requiring a connected
server.  This is useful for constructing or inspecting a shot before deciding
where to parse it.  Parsing and playing still require a connected server:

.. code-block:: py

    shot = makeshot(shotmaker)
    parse_ticket = server.parse(shot)

``server.makeshot()`` accepts the same Python arguments, but creates the shot
through the connected server interface and records server-related shot
configuration such as the submitting host and user.

The first argument is called ``source``.  It may be omitted, a callable, or a
Python filename:

.. code-block:: py

    empty_shot = makeshot()
    function_shot = makeshot(shotmaker)
    file_shot = makeshot("timing_files/mot_load.py")

    server_empty_shot = server.makeshot()
    server_function_shot = server.makeshot(shotmaker)
    server_file_shot = server.makeshot("timing_files/mot_load.py")

``makeshot`` can also take a Python filename.  In this form STIPy loads and
executes the file while the shot-building context is active, so top-level calls
to ``event()``, ``meas()``, ``setvar()``, ``settag()``, and ``group()`` in that
file become part of the shot.

.. code-block:: py

    shot = makeshot("timing_files/mot_load.py")

For example, ``timing_files/mot_load.py`` might contain:

.. code-block:: py

    from stipy import *

    test_device = dev("TestDevice", "localhost", 0)
    output0 = ch(test_device, 0)
    input10 = ch(test_device, 10)

    settag("MOT load")
    setvar("bias", 2.5)
    event(output0, 0, var("bias"))
    meas(input10, 1_000_000)
    event(output0, 2_000_000, 0.0)

This is useful when timing files are maintained as standalone Python scripts.
The file's directory is added to Python's import path before execution, so the
timing file can import helper modules located beside it.

File-backed shots use isolated timing imports.  Each call executes the submitted
file and helper modules under that file's directory from a fresh import state,
then removes those timing modules from ``sys.modules`` when the shot is built.
This lets repeated ``makeshot("timing_files/mot_load.py")`` calls pick up
top-level ``setvar()``, ``settag()``, and event declarations from helper files
without restarting Python.  Stable modules such as ``stipy``, standard-library
modules, and installed packages are shared normally.

If timing helpers live outside the submitted file's directory, pass their
directories with ``import_roots``:

.. code-block:: py

    shot = makeshot(
        "timing_files/mot_load.py",
        import_roots=["timing_files", "shared_timing"],
    )
    shot = server.makeshot(
        "timing_files/mot_load.py",
        import_roots=["timing_files", "shared_timing"],
    )

The submitted file is executed in private module globals, so variables assigned
at top level in the timing file do not become globals in the calling notebook or
script.

Variable overrides can be supplied when making a shot from either a function or
a file.  Pass a dictionary from variable name to value, or a set of
``ParsedVar`` objects:

.. code-block:: py

    shot = makeshot(shotmaker, vars={"bias": 3.0})
    shot = makeshot("timing_files/mot_load.py", vars={"bias": 3.0})

    shot = server.makeshot(shotmaker, vars={"bias": 3.0})
    shot = server.makeshot("timing_files/mot_load.py", vars={"bias": 3.0})

By default, shots are created with ``ShotType.Single``.  Use ``shot_type`` when
building shots for sequence entries or other scheduler-specific contexts:

.. code-block:: py

    shot = makeshot(shotmaker, vars={"bias": 3.0}, shot_type=ShotType.SequenceEntry)
    shot = server.makeshot(shotmaker, vars={"bias": 3.0}, shot_type=ShotType.SequenceEntry)

You can also create an empty shot and add to it directly:

.. code-block:: py

    shot = server.makeshot()
    shot.event(shutter, 0, True)
    shot.meas(image, 10_000_000)

Parsing
+++++++

Parsing validates the target devices and channels, resolves variables and
groups, and asks each target device to convert raw timing events into
device-specific synchronous events.

.. code-block:: py

    parse_ticket = server.parse(shot)
    parse_ticket.wait()

    for message in parse_ticket.messages():
        print(message)

``parse()`` returns a parse ticket immediately.  Call ``wait()`` when the code
needs the final parse status before continuing.

Playing
+++++++

After a shot has parsed successfully, submit the parse ticket to ``play()``:

.. code-block:: py

    result_ticket = server.play(parse_ticket)
    result_ticket.wait()

    print(result_ticket.measurements())

The result ticket can be used to inspect the shot ID, status, and measurement
results.  Shot data is also available later through the connected device's
``PersistenceManager``.

Binary and image measurements
+++++++++++++++++++++++++++++

Remote reads and remote channel state can expose large binary and image
measurements as lazy values.  Direct binary reads return ``BinaryData`` and
direct image reads return ``Image`` so Python code can inspect metadata,
explicitly pull bytes, or save the payload.  Use ``MixedValue.getBinary()`` or
``MixedValue.getImage()`` for cached channel measurements without relying on
implicit conversion through ``MixedValue.getValue()``.  See
:ref:`lazy_payloads` for the full C++ and Python API.

Images generated during a shot may be backed by inline ``BinaryData`` or by a
``FileID`` stored in persistence.  For notebook analysis, use the high-level
``Image`` helpers.  These snippets assume ``import stipy``.

.. code-block:: py

    result = server.play(parse_ticket)
    result.wait()

    measurements = result.measurements()
    measurement = measurements[stipy.DeviceID("sr-gradiometer/0/Lattice Camera")][0]
    image = measurement.data().getImage()

    pil_image = image.to_pil(server)
    payload = image.to_bytes(server)
    image_path = image.to_file("results/lattice-camera.png", server)

If the image already contains local ``BinaryData``, no transfer context is
needed.  If the image is ``FileID``-backed, pass the object that owns the source
file server: usually the connected ``server`` for played shot results, or the
``device`` for a direct ``device.read()`` result.  A ``PersistenceManager`` can
also be passed directly.

``image.to_pil(context)`` transfers FileID-backed images into a Python-owned
``VirtualFileHolder`` by default and decodes the bytes with Pillow.  This keeps
the default analysis path in memory.  To force a local file destination, pass
``storage="file"`` or a path:

.. code-block:: py

    pil_image = image.to_pil(server, storage="file")
    pil_image = image.to_pil(server, path="results/lattice-camera.png")

Plain ``File`` measurements return a ``FileID``.  Use the persistence manager
that owns the ``FileID`` and transfer to either a Python-owned virtual holder or
a local file holder:

.. code-block:: py

    file_id = device.read(20)
    persistence = device.getPersistenceManager()
    source = persistence.getFileServer()

    backing = stipy.VirtualFileHolder("python-download", file_id)
    destination = persistence.makeVirtualFileHolder(backing)

    if not source.transferFile(file_id, destination, stipy.FileTransferType.Binary):
        raise RuntimeError("file transfer failed")

    payload = backing.getBytes()

.. code-block:: py

    from pathlib import Path

    target = Path("results/metadata.json")
    destination = persistence.makeFileHolder(str(target.parent), target.name)

    if not source.transferFile(file_id, destination, stipy.FileTransferType.Binary):
        raise RuntimeError("file transfer failed")

Complete example
++++++++++++++++

.. code-block:: py

    from stipy import *

    server = connect("localhost/0/STI Server", "192.168.1.4:2809")

    test_device = dev("TestDevice", "localhost", 0)
    output0 = ch(test_device, 0)
    input10 = ch(test_device, 10)

    def single_shot():
        settag("Example")
        setvar("bias", 2.5)

        event(output0, 0, var("bias"))
        meas(input10, 1_000_000)
        event(output0, 2_000_000, 0.0)

    shot = server.makeshot(single_shot)
    parse_ticket = server.parse(shot)
    parse_ticket.wait()

    result_ticket = server.play(parse_ticket)
    result_ticket.wait()
    print(result_ticket.measurements())


Variables
---------

Variables name values used while a shot is built.  They are recorded in the
shot's event group data, which makes the shot easier to inspect and allows
sequence entries to override selected values.

.. code-block:: py

    setvar("bias", 2.5)
    event(output0, 0, var("bias"))

Variables can be scoped to a group:

.. code-block:: py

    setvar("detuning", -12.0, "MOT")
    event(output0, 10_000, var("MOT/detuning"))

    mot = group("MOT")
    mot.setvar("duration", 20_000_000)
    event(output0, mot.var("duration"), 0.0, mot)

When a variable is bound, ``var("name")`` returns its value for normal Python
use.  When a variable is declared as an overwritten variable for a sequence,
``var("name")`` can remain symbolic while the sequence entry supplies the value.

.. _stipygroups:

Groups
------

Groups are a scoping construct for timing files.  They provide namespace-like
isolation for events, variables, and tags, which helps reuse code without name
collisions and makes generated event tables easier to inspect.  Grouped events
can be viewed together in the event table, so a timing sequence can be reasoned
about in named pieces such as ``MOT``, ``Imaging``, or ``Cleanup``.

A group can contain:

* events and measurements
* variables
* tags
* subgroups
* metadata such as display color

Creating groups
+++++++++++++++

.. code-block:: py

    mot = group("MOT")
    imaging = group("Imaging", color="blue")

Nested groups use ``/`` in their full names or ``group()`` on an existing group:

.. code-block:: py

    shutter = group("Imaging/Shutter")

    imaging = group("Imaging")
    shutter = imaging.group("Shutter")

Adding events and measurements to groups
++++++++++++++++++++++++++++++++++++++++

There are several equivalent ways to add events to a group.

Pass the group name to the global helper:

.. code-block:: py

    event(output0, 0, True, "MOT")
    meas(input10, 5_000_000, group="MOT")

Use the group object:

.. code-block:: py

    mot = group("MOT")
    mot.event(output0, 0, True)
    meas(input10, 5_000_000, group=mot.getFullName())

Use the shot object when building manually:

.. code-block:: py

    shot = server.makeshot()
    shot.event(output0, 0, True, "MOT")
    shot.meas(input10, 5_000_000, group="MOT")

For measurements with command arguments, pass the value before the group:

.. code-block:: py

    meas(input10, 5_000_000, [0.1, "fast"], "MOT")
    mot.meas(input10, 5_000_000, [0.1, "fast"])

Group variables
+++++++++++++++

Variables inside a group are referenced by their full group path:

.. code-block:: py

    group("MOT").setvar("load_time", 25_000_000)
    event(output0, var("MOT/load_time"), 0.0)

These forms are equivalent:

.. code-block:: py

    mot = group("MOT")
    mot.setvar("load_time", 25_000_000)

    setvar("load_time", 25_000_000, "MOT")
    setvar("MOT/load_time", 25_000_000)

Tags
++++

Tags mark named points or regions in a shot.  They are recorded with stack trace
information and group scope, making timing files easier to inspect and document.
Use tags for labels such as ``MOT load``, ``Probe``, ``Camera exposure``, or
``Cleanup``.

Set a tag in the root group:

.. code-block:: py

    settag("MOT load")

Set a tag in a named group:

.. code-block:: py

    settag("Open shutter", "Imaging")

Use the group object:

.. code-block:: py

    imaging = group("Imaging")
    imaging.settag("Open shutter")

Like variables, tags can also use full group paths:

.. code-block:: py

    settag("Imaging/Open shutter")

Reusable grouped code
+++++++++++++++++++++

Groups are especially useful when a helper function emits a reusable block of
timing events.  The helper can take a group name and keep its variables, tags,
and events isolated from other uses of the same helper.

.. code-block:: py

    def pulse_block(name, target, start, duration, amplitude):
        g = group(name)
        g.settag("start")
        g.setvar("amplitude", amplitude)
        g.event(target, start, g.var("amplitude"))
        g.event(target, start + duration, 0.0)
        g.settag("end")

    def shotmaker():
        pulse_block("MOT/Coils", output0, 0, 10_000_000, 2.5)
        pulse_block("Imaging/Coils", output0, 20_000_000, 2_000_000, 1.0)

Inspecting groups
+++++++++++++++++

After making a shot, inspect the root group and subgroups:

.. code-block:: py

    shot = server.makeshot(shotmaker)
    root = shot.rootgroup()

    print(root.getTotalStats())
    for node in root.flatten():
        print(node.name(), node.startTime(), node.endTime(), node.stats())

Group inspection is useful for checking that a timing helper produced the
expected events, variables, and tags before parsing the shot.

.. _stipypostprocessing:

Post-processing
---------------

Post-processing runs analysis code after a shot finishes playing, without
blocking the parsing or playback of later shots.  A typical use is a lightweight
"analysis" device on the STI network that fits or reduces a shot's measurement
data (for example, counting atoms from an absorption image or fitting a
resonance scan) on a background worker thread, then broadcasts the results so
other clients can subscribe to them.

A post-processing **target** is a named analysis routine registered on a device.
See :ref:`devicepostprocessing` for how a device author registers a target.  A
timing file requests post-processing against a target much like it declares an
event target, but with no ``time`` argument: a ``postProcess()`` request is
deliberately **not** hard-timed.

Post-processing targets
+++++++++++++++++++++++

Name a target with ``postTarget()``:

.. code-block:: py

    postTarget(device, name)

``device`` is the analysis device (a device name string, or a ``TargetDevice``
from ``dev()``) and ``name`` is the registered target name on that device.
``postTarget()`` returns a ``PostProcessTarget`` object.  Like ``dev()`` and
``ch()``, it works with no live connection, so abstract, name-only targets can
be written in a standalone timing file:

.. code-block:: py

    analysis = postTarget("Analysis", "atom number")

Requesting post-processing
++++++++++++++++++++++++++

Use ``postProcess()`` inside a shot to request that a target process the shot
when it finishes playing:

.. code-block:: py

    postProcess(target, options=None, *, key=None)

``target`` is a ``PostProcessTarget``.  ``options`` is an optional dictionary of
named parameters passed to the analysis routine, such as a region of interest or
a fit model.  Note the deliberate absence of a ``time`` argument: this is the
visible signal, right in the call shape, that a ``postProcess()`` request is not
hard-timed, unlike ``event(target, time, value)`` and
``meas(target, time, value)``.

.. code-block:: py

    camera = dev("Camera", "localhost", 0)
    shutter = ch(camera, 0)
    image = ch(camera, 1)

    def shotmaker():
        event(shutter, 0, True)
        meas(image, 10_000_000)
        event(shutter, 20_000_000, False)

        # Run analysis after the shot plays; not hard-timed, so no time argument.
        postProcess(postTarget("Analysis", "atom number"),
                    {"roi": [10, 20, 100, 100], "model": "gaussian"})

    shot = makeshot(shotmaker)

Like ``event()`` and ``meas()``, ``postProcess()`` is a global helper that
applies to the shot currently being built, and there are equivalent forms on the
shot and group objects:

.. code-block:: py

    shot = server.makeshot()
    shot.postProcess(postTarget("Analysis", "atom number"))

    mot = group("MOT")
    mot.postProcess(postTarget("Analysis", "MOT fit"), {"roi": [0, 0, 50, 50]})

Each call requests an independent analysis. The optional string ``key`` labels
the call and is separate from the options dictionary. The callback still receives
``(shotResult, options)``. An option named ``"key"`` passes through unchanged.

.. code-block:: py

    def shotmaker():
        fit = postTarget("AnalysisDevice", "atom number")
        postProcess(fit, {"roi": [0, 0, 50, 50]}, key="upper")
        postProcess(fit, {"roi": [0, 50, 50, 50]}, key="lower")

Repeated labels and identical options also produce independent requests.
``shot.rootgroup().postProcessRequests()`` exposes each declaration's ``key``
(empty for an omitted label) and ``options()``. Before resolution, ``ordinal``
is ``None`` and ``requestId`` is empty. Resolved invocation IDs are available
to C++ listeners on ``PostProcessingCompleteMessage``. The installed Python
message receiver has no ``PostProcessingComplete`` listener. See
``examples/python/postProcess/invocations.py`` for a local example.

A request whose target device cannot be found on the network produces a
non-fatal parse **warning** and is skipped; the shot still parses and plays
normally.  This is different from a missing hard-timed event target, which makes
the shot abstract and blocks playback.

.. note::

   An abstract, name-only ``postTarget("Analysis", ...)`` is convenient for
   authoring a standalone timing file, but post-process targets are only
   dispatched once they are bound to a concrete device.  Concretizing the
   post-process side-list from an abstract-to-concrete target dictionary is still
   in progress, so for now author the target concretely (for example
   ``postTarget(dev("Analysis", "192.168.1.4", 0), "atom number")``) to have it
   dispatched.  A target still abstract at parse time takes the warn-and-skip path
   above.

How results are delivered
+++++++++++++++++++++++++

When the shot finishes playing, the owning server dispatches each resolved
request along the shot's dependency tree to its target device, forwarding through
intermediate servers so a target nested behind a sub-server is still reached.
The target's background worker pulls the shot's ``ShotResult`` from the owning
device and passes it to the registered routine, which returns results that are
broadcast in a ``PostProcessingComplete`` device message (or an error message if
the routine raised, the owning device was unreachable, or the shot result was not
found).  On the device side the callback therefore receives ``(shot_result,
options)`` — already loaded — rather than a ``ShotID`` it must look up itself
(see :ref:`devicepostprocessing`).

Discovering targets
+++++++++++++++++++

A connected device reports its registered targets, each with the options it
understands:

.. code-block:: py

    analysis = connect("localhost/0/Analysis", "192.168.1.4:2809")

    for target in analysis.getPostProcessingTargets():
        print(target.name, "-", target.description)
        for option in target.options:
            print("   ", option.name, "-", option.description)

``getPostProcessingTargets()`` returns a list of ``PostProcessingTargetInfo``
objects, each with ``.name``, ``.description``, and ``.options`` (a list of
``PostProcessingOptionInfo`` with ``.name`` and ``.description``).  The option
list is the author-declared set of parameters a target accepts in its
``postProcess()`` payload; it is documentation only and is not validated.  This is
the live, network-resolved companion to writing ``postTarget(name, ...)`` in a
standalone timing file: a script can be authored against named targets offline,
and an interactive session or frontend can list the targets -- and supported
options -- a device actually offers.

Inspecting requests
+++++++++++++++++++

Post-processing requests are carried alongside the shot's event group as
metadata, not in the hard-timed event table.  Inspect them after building a
shot:

.. code-block:: py

    shot = makeshot(shotmaker)
    for request in shot.rootgroup().postProcessRequests():
        print(request.target().name(), request.options())

``request.options()`` returns the options dictionary supplied at the
``postProcess()`` call site.


End-of-sequence analysis
++++++++++++++++++++++++

Register a separate target on a local device. A sequence can run this callback
without requesting any per-shot analysis. For example, an image mean can be
computed per shot while an independent final callback counts saved points.

.. code-block:: py

    def summary(sequence, options, rows):
        assert rows is None
        saved = sum(row.save == SequenceSave.Saved for row in sequence.outcomes.values())
        return {options["label"]: saved}

    device.addPostProcessingSequenceTarget("summary", summary).addOption("label")
    print(device.getPostProcessingSequenceTargets())

    target = postTarget("Analysis", "summary")
    plan = makesequence("scan.py", [{"x": x} for x in (-1, 0, 1)])
    plan.postProcessSequence(target, {"label": "saved"})

Attach the request before submitting the plan to the local scheduler. This
works even for an empty plan or when every parse fails. Alternatively, include
the following in the timing file. A successful sequence entry parse registers
it for the whole run. A standalone shot ignores it before resolving the target
and runs ordinary ``postProcess`` requests as usual.

.. code-block:: py

    postProcessSequence(postTarget("Analysis", "summary"), {"label": "saved"})

The two declarations together produce one invocation. A unique device
name resolves against the owner and its collection. A concrete device ID can
disambiguate names. Requests with different targets or options run separately.
Options are dictionaries with string keys and values made of strings, booleans,
signed 64-bit integers, finite floats, ``None``, lists and nested dictionaries.
Dictionary order is immaterial. List order and value types matter.

Use ``key="left"`` and ``key="right"`` for two otherwise identical calls.
Identical declarations with the same key collapse. Incompatible reuse in
the submitted plan raises ``ValueError``. If a later parse reveals a conflict,
that key receives one failed completion with the entry index. Playback and
other requests continue.

To show progress, supply the optional keyword-only hook at registration.

.. code-block:: py

    from queue import Queue

    updates = Queue()

    def on_entry(event, options):
        updates.put((event.seqid, event.requestId, event.finished, event.total))

    device.addPostProcessingSequenceTarget("summary", summary, onEntry=on_entry)

Each active request receives one ``onEntry(event, options)`` call per newly
terminal entry in completion order, after the save attempt or a decision to
skip saving. The return value is ignored. A ``SequenceProgress`` event carries
``seqid``, ``requestId``, the full ``index`` (including repeat), ``shotID``
or ``None``, ``entryStatus`` (``SequenceExecution``), and ``saveStatus``
(``SequenceSave``). ``finished`` counts all terminal entries including failures,
skips and cancellations. ``total`` is ``None`` while open and becomes the
plan size after close. Closing alone does not replay events.

Attached requests start at submission. Timing requests start on the first
successful parse that declares them. If entry one fails to parse and entry
two introduces the request, its first update can be 2/3. The final snapshot
still includes all three entries. A conflicting key stops future updates for
that request.

The local device serializes progress on a separate worker. With the first
image mean calculation blocked, progress can reach 3/3 while a collecting
callback still waits. The final callback can also run before the last hook
returns. Synchronize shared data and keep hooks short. A hook exception is
reported to standard error with the sequence, request and index. Later hooks
and final analysis continue. Python callbacks still share the interpreter
lock. Device shutdown discards queued progress and waits for a running hook.

Inside an ordinary shot callback, ``shot.sequenceEntry`` is a
``SequenceEntryID`` with ``seqID`` and ``seqIndex``, or ``None`` for a
standalone shot. Membership remains available after the sequence ends and
does not indicate how many entries have finished. Run
``examples/python/postProcess/sequence.py`` to see three simulated updates
and one final summary.

After a closed sequence settles, including save attempts, each callback gets
its own snapshot of the finalized ``SequenceResult``. Use ``seqid``, ``canceled``,
``sequence.sequenceTable``, ``outcomes`` and ``shots``. Join by ``SequenceIndex``
including the repeat. Canceled and partial runs may lack shot IDs. A shot ID
alone does not guarantee readable files. Use ``sequence.loadShot(index)`` inside
the callback to load a saved shot on demand.

The owner keeps the inputs available while callbacks are queued or running.
Each callback releases its reader on return or exception. Stopping the queue
releases pending readers and lets the running callback finish. If a retention
limit prevents registration, the request receives a failed completion with
the reason from ``inputError``. Acquisition continues. Use a manual reader
only if you need to keep files beyond the callback.

Final callbacks run serially on a separate worker and may overlap arbitrary
per-shot callbacks. Synchronize shared state. Return a dictionary with string keys.
Values can be ``None``, booleans, signed 32-bit integers (−2,147,483,648 through
2,147,483,647), Python floats, strings or lists of these values. Lists may
nest up to 64 levels. Tuples are published as lists. An out-of-range integer,
a nested dictionary or another unsupported value fails that request with an
error and an empty result dictionary. Other requests continue.

Subscribe before submission on the analysis device.

.. code-block:: py

    device.getMessageReceiver().addListener(
        DeviceMessageType.SequencePostProcessingComplete, device.getID(), "summary", handler)

The message includes ``owner``, ``seqid``, ``targetDevice``, ``targetName``, ``key``,
``requestId``, ``status`` and ``results`` or ``errorMessage``. Missing devices are
reported on the owner. Delivery duplicates are suppressed while pending and
for the latest 4,096 completed sequence requests per manager. There are no
automatic retries.

Run ``python examples/python/postProcess/sequence.py`` to simulate three points
locally. The example prints a single dictionary with ``points`` equal to three.

Watching a scan in JupyterLab
+++++++++++++++++++++++++++++

Start with the simulations in ``examples/python/postProcess``. Run the
following commands from the repository root with the matching STIPy build.

.. code-block:: console

    $ python examples/python/postProcess/sequence.py
    $ python examples/python/postProcess/collection.py
    $ python examples/python/postProcess/atomScan.py
    $ python examples/python/postProcess/partners.py

* ``sequence.py`` reports three entries, loads each shot lazily inside
  one final callback and schedules zero per-shot callbacks.
* ``collection.py`` computes image means for two regions per entry.
  ``partners.py`` runs the same analysis on a second simulated device.
* ``atomScan.py`` fits a known profile to simulated pixels in two regions.
  The lower region's last fit waits until the display has observed 3/3.
  One final callback joins the six results to scan coordinates using
  ``sequence.sequence.sequenceTable[row.index]``, including the repeat.
  The three rows contain x, upper count and lower count in that order.

For the GUI, use an existing simulation with the output channel and
targets registered as in ``atomScan.py``. Register ``fit_atoms`` and ``curve``
directly for interactive use. The demonstration's gate belongs only to
the command-line driver. Set the device identity in ``atomTiming.py`` to
match the simulated Analysis device. Select that file as the main timing
file in JupyterLab, open **Sequence Builder**, set a linear scan of
``x`` from −1 to 1 with three points, then **Parse** and **Play**.
The timing file declares the two shot requests and the collecting target
on every entry. For direct submission the equivalent attachment is

.. code-block:: py

    plan = sti.makesequence("atomTiming.py", [{"x": x} for x in (-1, 0, 1)])
    target_device = sti.RawEventTargetDevice(device.getID())
    atoms = sti.postTarget(target_device, "atoms")
    plan.postProcessSequence(sti.postTarget(target_device, "curve"), collect=atoms)
    seqid = server.addSequence(plan)
    server.run_shots(plan, seqid)

Both targets use the same explicit device. For sequence analysis,
``sti.postTarget("Analysis", "curve")`` also works when exactly one device
among the owner and its collection has that name. Missing or ambiguous
names stay unresolved. Use the full device ID for duplicate names and
always address the shot target explicitly. A name-only shot request is
skipped even if the collecting sequence target resolves.

The identical timing and plan declarations merge. Attach before submission
to include early failures in progress. A timing-only request starts at its
first accepted parse. Run the timing file alone to request just the two
shot analyses.

Run ``examples/python/postProcess/partners.py`` to see the image mean on
a separate analysis device. Both devices have the same target names.
Subscribe before submitting work. For a relayed stream use the server ID
in place of the local analysis device ID.

.. code-block:: py

    from queue import Queue

    previews = Queue()
    analysis.getMessageReceiver().addListener(
        sti.DeviceMessageType.AnalysisPreview, analysis.getID(), "preview", previews.put)
    incarnation, floor = owner.getAnalysisCursor()
    # Submit the plan here, then process each notification.
    event = previews.get(timeout=5)
    if not event.diagnostic and event.incarnation == incarnation and event.order > floor:
        kind = "shot" if event.shot is not None else "sequence"
        print(event.targetDevice.getID(), event.targetDevice.getTargetServerID(),
              kind, event.state.targetName, event.key, event.state.analysis)

STIPy exposes ``targetDevice``, ``diagnostic``, ``incarnation`` and ``order``
directly on the preview. Route by raw device name, address, module, target
server and canonical ID together with kind and target name. Keep the
full ``event.state.owner`` separately. A missing cursor, conflicting
server or other diagnostic means the event cannot select a device view.
Use the full shot or sequence ID with ``event.state.requestId`` for
duplicate suppression. Keep both ROI keys even for out-of-order delivery.

The IPython bridge sends version 1 ``AnalysisPreview`` records with order
as decimal text and dictionaries as formatted text. On connect and comm
replacement it samples owner cursors and accepts only newer admissions
from those incarnations. Start a fresh scan after subscribing. Reconnect
after an owner restarts or a new owner joins. Keep order floors separately
from cached results or refresh the subscription before accepting a stream
whose order history was evicted. There is no in-flight recovery.

Open the executing device's **Analysis** tab. Use **Options** to inspect
the target, then **Open preview** in column four for both **atoms** and
**curve**. Repeat the action to focus the same main-area tab. The shot
preview groups both ROI keys for the latest shot. The sequence preview
keeps separate requests for the latest sequence from each owner. Each
group shows the owner and server, job source and timestamp. Close and
reopen a tab during playback to see the latest retained results.

The extension receives live results even with the sidebar closed.
Reconnecting clears previews. Run a fresh scan after connecting.
The shared cache holds up to 128 groups, 1,024 rows and 8 MiB of
accounted data. Under pressure it evicts whole groups, preferring
closed previews. A row exceeding 256 KiB shows an omission notice.
For the three-point scan, check the final points in order, with upper
and lower counts of 100/60, 200/120 and 100/60.

* **Acquisition** counts terminal entries, including failures. An open
  scan shows ``?`` until its size is known. **Run** summarizes playback
  and saves as completed, partial or canceled. The run outcome appears
  even while analysis is pending behind another scan on the same device.
* **Shot results** shows off for end-only analysis. Requested means the
  collection has been declared. Waiting means the consumer still needs
  results. Ready or partial appears when collection settles or its deadline
  expires, even if the final callback is still queued. A failed admission
  or canceled wait may leave it unavailable.
* **Analysis** shows pending, running and finally success with a dictionary
  or failed with the diagnostic. A successful callback may describe partial
  data. Check row outcomes and each match status before using the values.
  ``wait=None`` waits for settlement, zero freezes immediately and a positive
  wait is seconds from finalization. Cancel a pending consumer separately
  from playback. A late result cannot replace that consumer's final display.

Analysis on a partner device
++++++++++++++++++++++++++++

Register the targets on the analysis device. Declare both directions before
connecting the devices to their hubs. The sequence owner needs a direct route
to the analysis device even if the last shot fails. The analysis device needs
the reverse route to pull saved shots.

.. code-block:: py

    owner.addPartner(analysis.getID())
    analysis.addPartner(owner.getID())
    destination = RawEventTargetDevice(analysis.getID())
    source = postTarget(destination, "mean")
    summary = postTarget(destination, "summary")
    plan.postProcessSequence(summary, collect=source, wait=2.0)

Submit to the owner's scheduler. Request each image mean with
``postProcess(source, options)`` in the timing function. For end-only
analysis omit ``collect`` and use ``sequence.loadShot(index)`` inside the
callback. The owner checks the saved files and the full ShotID before
returning shot metadata. Both endpoints check the shot, parse and sequence
timestamps and sources, including the entry index and repeat. Polls and
releases must also match the owner and invocation ID. An unknown release
does nothing. A missing partner, expired file or incomplete save
raises ``ShotUnavailableError``. Read file-backed data before returning.

Both endpoints need sequence protocol V3. An older manager can still accept
ordinary V2 shot requests. Unsupported sequence targets, failed admissions and
lost routes report errors. Subscribe on the owner for remote completions,
including routing failures. The analysis device also publishes its local
completion. Correlate these messages using the owner, sequence ID
(including job source) and request ID. Different owners may use identical
timestamps and request IDs. Use matching builds of V3 on both endpoints
because the receipt, release and reply calls carry the owner explicitly.
Collected callbacks can fetch a live shot over V3 before finalization.
Lazy reads still require a saved entry in the owner's sequence record.

For remote collection the owner coordinates waits and cancellation. The
analysis device retains dictionaries locally. The owner polls for completion
IDs independently of playback and sends the eligible IDs with the frozen
snapshot. A result counts when the owner receives its ID. A callback that
finishes just before the cutoff can therefore time out if its receipt arrives
late. A zero wait includes only receipts already received at finalization.
``wait=None`` has no deadline. A confirmed lost route settles the affected
work. Cancel an outstanding wait on the owner if a partner stops responding.
No callback is automatically retried.

For the same owner, a repeated shot ID and invocation ID refer to the
original target, key, options and ordinal. A retry for a different target
produces no match there. A later retry for the correct target can still
collect the original result. This applies to both V2 and V3 originals
within the retry window. Active reservations retain their results independently.
V3 preserves embedded NUL bytes in typed analysis strings, map keys,
sequence request keys, final dictionary strings and keys, and scan
override string values. Both live V3 fetches and lazy reads preserve
measurement strings, including strings nested in vectors. Image metadata
uses the same typed values as measurements. For example, a double gain
keeps its full precision, and an empty region list stays distinct from
an absent value or the literal string ``"()"``. This also applies inside
nested metadata. Use matching V3 builds for images and streamed arrays.
Older image encodings with text metadata or ambiguous pixel buffers
and streams without an element type are unsupported.

Use concrete values for measurements and metadata. The ``Number`` and
``Any`` type selectors are not payloads. V3 rejects unsupported binary
representations, including C++ ``signed char`` buffers that the legacy
wire format would read as plain ``char``. Use ``unsigned char`` for raw
bytes. Above the ORB transfer limit (2 MiB in the local configuration),
V3 carries the element type separately from the byte stream for both
pixels and numeric arrays. Multibyte streams require matching byte
order and element widths. Incompatible or unknown types are unavailable.

When the owner persists an array as a file, V3 returns its file ID.
An image without cached pixels also retains its file reference. Read
the bytes through the owner's file server using the image transfer
helpers. A missing file or unavailable server can still fail at transfer
time. File bytes alone do not specify a numeric type.

What a partner can load
~~~~~~~~~~~~~~~~~~~~~~~

Both a collected shot callback and a final callback using ``loadShot``
read through the owner. While the owner retains the original inputs,
V3 can return measurement groups, attributes, typed data and nested
image metadata. Plain IDL text fields reject embedded NULs. These
include measurement groups, both keys and values of shot attributes,
device and job source names, scan variable names and groups, and
status details. Length-delimited measurement strings can contain NULs.

After release, an XML reload is more limited. The archive omits
measurement groups, can shorten text and omits inline binary payloads.
Both reads report unavailable measurement context before returning a
shot unless the owner can verify all of the following.

* Every original measurement group was empty. An empty group in the
  reloaded record alone cannot establish this.
* The original plain text was valid and matches the reload, including
  attribute keys and values. Ordinary attributes such as ``roi=left``
  can therefore survive reload.
* Measurements contain no strings or inline binary values at any
  depth. Numeric values, vectors of supported values, file references
  and file-backed images with empty metadata can be read. Image
  metadata keys are strings, including width and height keys.

The owner's XML repository keeps this evidence in memory only. It
records up to 4096 bytes of text per eligible save, counting repeated
fields and one separator byte per field. Each of 16 buckets selected
by the submission timestamp's nanosecond component keeps the 256
latest eligible submission times. No pixels or shot objects are pinned
by these records. A restart, eviction, changed file timestamp, missing
record, oversized context or re-saving an XML reload prevents
verification. This assumes the owner controls its archive files.
Keep the inputs retained when analysis depends on these fields.

The proxy rejects embedded NULs in partner shot names, request IDs,
shot keys and legacy shot metadata strings before dispatch.

Each analysis device applies its configured ``sequenceMaxRuns`` and
``sequenceMaxBytes`` to partner collection. Zero disables that reservation
budget. When a reservation cannot fit, the ordinary scheduler shot request
still goes through admission once. The affected collection match reports
a resource limit. An ambiguous admission failure never triggers a second
submission.

Partner dispatch and receipt polling run on separate workers per destination,
created on demand and joined at shutdown. A slow peer can delay its own
traffic. A failed poll settles that match as failed. The owner attempts
idempotent release up to three times, including during shutdown. If all
attempts fail, the owner logs the failure. A disconnect that loses an
admission reply or prevents cleanup can retain capacity until the analysis
manager stops. Transport calls must return for shutdown to finish.

Run ``python examples/python/postProcess/partners.py`` to simulate the two
roles on one local hub. It collects two image means per point. To distribute
the roles, register each device on its own connected hub with the same
partner declarations.

Collecting local shot results
+++++++++++++++++++++++++++++

Both request sites accept ``collect`` and ``wait``. Select one shot target on
the same local analysis device as the final target. Collection never schedules
shot work. Use a concrete device ID for the shot declaration. As in ordinary
shot analysis, the parser warns and skips a name-only shot target.
A different or unresolved collection device fails that sequence request
and playback continues. Omitting ``collect`` passes ``rows=None`` without waiting.

.. code-block:: py

    target_device = RawEventTargetDevice(device.getID())
    atoms = postTarget(target_device, "atoms")
    curve = postTarget(target_device, "curve")

    # Inside the timing function
    postProcess(atoms, {"roi": "upper"}, key="upper")
    postProcess(atoms, {"roi": "lower"}, key="lower")
    postProcessSequence(curve, collect=atoms)

    # Or on the plan before submission
    plan.postProcessSequence(curve, collect=atoms, wait=None)

    def curve_callback(sequence, options, rows):
        return {"counts": [[m.result["N"] for m in row.matches if m.status == "ok"]
                           for row in rows]}

Matching declarations merge across both sites. Collection source and wait
participate in request equality. Even a declaration in the last accepted
parse can collect earlier results. Three entries with the two calls above
give six shot invocations and one final callback with three pairs.

* Each row has a full ``index`` in repeat/index order, optional ``shotID``,
  ``outcome`` (``execution``, ``save``, ``reason``, ``saveReason``) and
  ``matches``. For empty matches, ``row.reason`` is ``"missing"`` for a
  completed entry or ``"skipped"`` otherwise.
* Each match has ``requestId`` scoped to its shot, optional ``key``, frozen
  ``options``, ``status``, ``result`` and ``error``. Declaration order survives
  out-of-order replies. Duplicate keys and identical unkeyed calls remain
  distinct. Standard Python option types including nested lists and dictionaries
  are preserved. Local Python shot callbacks receive a fresh dictionary from
  the same snapshot, including empty containers, even for standalone shots.
  A legacy field such as a tuple uses its usual conversion
  (a list for a tuple) without changing neighboring fields.
  A successful match has status ``"ok"`` and a dictionary.
  A rejection or callback error gives ``"failed"`` and an explanation.
  Outstanding work at the cutoff gives ``"timeout"``. Both have ``result=None``.
  One failure leaves successful siblings usable.

``wait=None`` waits for all matching invocations to settle. Zero takes a
snapshot at finalization. A positive finite value sets the cutoff in seconds
from finalization, including time spent queued. Each consumer sees one snapshot.
Consumers with the same cutoff see the same matches and options even when a
partner resolves a duplicate while a callback is queued. Local binary results
are copied at completion, so a later callback can reuse its buffer.
A late result still serves longer waits. Neither this timeout nor canceling a
wait stops a running callback. The shot execution watchdog is independent.
Pending waits occupy neither the shot worker nor the final worker.

On the manager coordinating the wait, ``device.pendingCollections()`` lists consumers
with ``seqid``, ``requestId`` and outstanding match count ``pending``.
``device.cancelCollection(seqid, requestId)`` returns true if it canceled a
pending wait, publishes a failed sequence completion and skips that callback.
A ready or running callback cannot be canceled this way. Canceling playback
itself still finalizes known requests with the available entries.

The owner reserves collection data against the local sequence byte and run
limits. Excess options fail collection and excess results fail the affected
match. Use local values in options and results. Mutable images and external
binary streams cannot be frozen. Read images via the saved shot instead.
At seal only registered consumers keep their matching data. While
queued or running, shot IDs paired with invocation IDs are protected against
duplicate delivery. A retry keeps the original target, key and frozen options,
even when routed through a local partner. Nested tuples in shot options
appear as lists. The callback and collected match use the same admission
snapshot, including local binary options. Each manager remembers the latest
4,096 completed requests. For a local partner, this window starts when the
analysis settles. A timed-out callback remains protected until it returns.
An explicit retry after eviction can run again. It cannot replace
an outcome already retained for collection. No automatic retries occur.

Run ``python examples/python/postProcess/collection.py`` for a simulated
three-point scan computing image means in two regions.

Reading a local sequence on demand
++++++++++++++++++++++++++++++++++

Use the full ``SequenceIndex(index, repeat)`` from the final scan table.
A repeated point has its own shot. The table contains scan overrides, and
``shots`` records assigned IDs. Either may exist even when a save failed.
``loadShot`` asks the owner's persistence manager for one ``ShotResult``.
It raises ``stipy.ShotUnavailableError`` with the index, repeat and reason
for an unknown row, missing ID, incomplete save, missing or expired file,
or unreachable owner. Reading never changes the recorded outcome.

For a manual reader, register while the sequence is still live. Fetch the
final snapshot after playback and saves have settled. Keep the reader open
while consuming files, including any image data needed for an image mean.

.. code-block:: py

    manager = device.getPersistenceManager()
    live = manager.getSequenceResult(run.seqid)
    with live.retainInputs():
        # Submit the points and wait for sequence completion here.
        result = manager.getSequenceResult(run.seqid)
        if result.inputError:
            raise RuntimeError(result.inputError)
        for index in sorted(result.sequence.sequenceTable):
            try:
                shot = result.loadShot(index)
            except stipy.ShotUnavailableError as error:
                print(error)
                continue
            print(index, shot.sid, shot.getMeasurements())

See ``examples/python/postProcess/loadSequenceShots.py`` for a complete
seven-point simulation. In C++, keep each non-null handle returned by
``retainInputs()`` in scope until finished. Release it with ``reset()``.
Python readers support ``close()`` and context manager cleanup on exceptions.
A late registration after release fails. Previously saved durable data may
still load. Remote access and replay after restart are outside this contract.

The local scheduler reserves inputs from submission through final dispatch
so a late consumer can read early shots. It releases that reservation even
on cancellation or when no reader registers. The last reader releases the
pins. Files still in the ordinary five-shot transient cache follow its
normal eviction policy. Holding a snapshot or shot object alone does not
reserve files. There is no time limit on an active reader.

The owner keeps admitted plans available for late registration until
finalization. While a reader is active, the final index stays available through
``getSequenceResult`` even after five newer runs. The original submission
view can also call ``loadShot`` after finalization. Each load provides separate
measurement metadata. Files are shared and should be treated as read-only.
A missing file or a change in its saved length raises ``ShotUnavailableError``
without changing the recorded save outcome. Length checks cannot detect
same-size corruption. Saved file lengths stay with local snapshots after
release so later loads can still check cached files. Repositories sharing a
base use separate temporary directories and clean up independently.
After owner shutdown, existing readers keep local
transient files alive for already loaded shots, but new loads fail.

Set ``sequenceMaxRuns`` (default 32) and ``sequenceMaxBytes`` (default
1073741824, one GiB) in the device's ``PersistenceManager`` configuration
before startup. The byte budget charges the shot object, measurement values,
inline payloads, distinct backing file sizes per shot and the collection
slots with their option and result payloads. This estimates
retained inputs. It excludes allocator overhead, auxiliary metadata, normal
repository storage and memory allocated by analysis code. Allow headroom
for these and for overlapping scans. Image pixels stay in their saved files.

``manager.sequenceRetentionUsage()`` reports ``pendingRuns``, ``retainedBytes``,
``maxRuns``, ``maxBytes`` and cumulative ``rejectedRuns``. When inputs exceed a limit,
``inputError`` identifies the rejection, new reader registration fails and
the scan continues saving. A reader registered before byte exhaustion should
check the final error before analysis. Existing runs keep their reservations.
