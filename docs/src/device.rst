.. _devicelib:

==============
Device library
==============

For controlling an existing device reference, see :ref:`deviceinterface`.


Creating a device
-----------------

An STI device driver is a standalone program that owns one or more
``LocalDevice`` instances and attaches them to a ``NetworkDeviceHub``.  The
driver defines channels, attributes, monitors, parsing behavior, tasks, logs,
and any partner-device relationships needed by the hardware.

The STI3 examples are organized by feature under ``examples/cpp`` and
``examples/python``.  The snippets below follow the current C++ and Python
interfaces used by those examples.

Minimal device
**************

Every device derives from ``LocalDevice``.  The constructor can take explicit
ID fields or a ``Configuration`` object.  The ID fields are the device name, IP
address string, module number, and target server ``DeviceID``.

.. tabs::

   .. code-tab:: c++

      #include <sti/LocalDevice.h>

      class SimpleDevice : public STI::Device::LocalDevice
      {
      public:
          SimpleDevice(const STI::Utils::Configuration& config)
              : STI::Device::LocalDevice(config)
          {
          }
      };

   .. code-tab:: py

      import stipy
      import stipy.stidevicepy as stidevicepy

      class SimpleDevice(stidevicepy.LocalDevice):
          def __init__(self, config):
              stidevicepy.LocalDevice.__init__(self, config)

Run the device by adding it to a hub:

.. tabs::

   .. code-tab:: c++

      #include <sti/NetworkDeviceHub.h>

      int main()
      {
          STI::Utils::Configuration config({
              {"Device Name", "SimpleDevice"},
              {"IP Address", "localhost"},
              {"Module", "0"},
              {"Target Server", "localhost/0/STI Server"},
          });

          auto device = std::make_shared<SimpleDevice>(config);
          auto hub = std::make_shared<STI::Network::NetworkDeviceHub>("192.168.1.4:2809");

          hub->addDevice(device);
          hub->run();
      }

   .. code-tab:: py

      config = stipy.Configuration({
          "Device Name": "SimpleDevice",
          "IP Address": "localhost",
          "Module": "0",
          "Target Server": "localhost/0/STI Server",
      })

      device = SimpleDevice(config)
      hub = stidevicepy.NetworkDeviceHub("192.168.1.4:2809")
      hub.addDevice(device)
      hub.run()

``NetworkDeviceHub`` needs the omniORB name service address.  ``run()`` blocks
by default; pass ``false`` in C++ or ``False`` in Python to return immediately
after starting the hub.

Configuration files
*******************

Examples in ``examples/cpp/configFile`` and ``examples/python/configFile`` show
how to load device and network settings from an INI-style file.  This keeps
deployment-specific values out of the driver source.

.. tabs::

   .. code-tab:: c++

      STI::Utils::ConfigFile configFile("testDevice.ini");

      auto device = std::make_shared<TestDevice>(configFile);
      auto hub = std::make_shared<STI::Network::NetworkDeviceHub>(configFile);

   .. code-tab:: py

      config = stipy.ConfigFile("testDevice.ini")

      device = TestDevice(config)
      hub = stidevicepy.NetworkDeviceHub(config)

Device-specific version information
***********************************

Every ``LocalDevice`` automatically reports the STI library version it is using.
Device authors can add an additional record for the device driver, hardware
support package, or firmware using ``addVersionInfo``.  Add this during device
construction so clients can query it immediately after connecting.

The short form is enough when the device only needs a component name and a
semantic version string.  The version string is parsed into ``major``,
``minor``, and ``patch`` fields when it has a ``major.minor.patch`` shape.

.. tabs::

   .. code-tab:: c++

      #include <sti/device/VersionInfo.h>

      class SimpleDevice : public STI::Device::LocalDevice
      {
      public:
          SimpleDevice(const STI::Utils::Configuration& config)
              : STI::Device::LocalDevice(config)
          {
              addVersionInfo("SimpleDevice", "1.4.0");
          }
      };

   .. code-tab:: py

      class SimpleDevice(stidevicepy.LocalDevice):
          def __init__(self, config):
              stidevicepy.LocalDevice.__init__(self, config)
              self.addVersionInfo("SimpleDevice", "1.4.0")

Use ``VersionInfo`` directly when the device has richer build metadata.  Entries
with the same component name replace the previous entry, which lets a device
refresh its own record without duplicating it.

.. tabs::

   .. code-tab:: c++

      STI::Device::VersionInfo driver("CameraDriver", "2.1.3");
      driver.buildNumber = 42;
      driver.gitCommit = "8f12c0a";
      driver.gitDirty = false;
      driver.metadata["firmware"] = "5.7.0";
      driver.metadata["board"] = "rev-c";

      addVersionInfo(driver);

   .. code-tab:: py

      driver = stidevicepy.VersionInfo("CameraDriver", "2.1.3")
      driver.buildNumber = 42
      driver.gitCommit = "8f12c0a"
      driver.gitDirty = False
      driver.metadata["firmware"] = "5.7.0"
      driver.metadata["board"] = "rev-c"

      self.addVersionInfo(driver)

Defining channels
*****************

Channels describe what the timing system and clients can read or write.
``MixedValueType`` declares the value type accepted by the channel.

* Output channels receive values through ``write()`` or timing events.
* Input channels produce measurements through ``read()`` or measurement events.
* Input channels can also accept an output argument for parameterized reads.

.. tabs::

   .. code-tab:: c++

      using STI::Utils::MixedValueType;

      addOutputChannel(0, MixedValueType::Double, "coil current");
      addOutputChannel(1, MixedValueType::Int, "temperature setpoint");
      addOutputChannel(3, MixedValueType::Vector, "list output")
          .setVectorFormat({MixedValueType::Number,
                            MixedValueType::String,
                            MixedValueType::Boolean})
          .setUnits("arb")
          .setHelp("Vector format is [frequency, label, enable].");

      addInputChannel(10, MixedValueType::Number, "thermocouple voltage");
      addInputChannel(11, MixedValueType::Number, MixedValueType::Vector, "vector args");

   .. code-tab:: py

      ch = self.addOutputChannel(0, stipy.MixedValueType.Double, "coil current")
      ch.setUnits("A").setMinValue(stipy.MixedValue(-10.0)).setMaxValue(stipy.MixedValue(10.0))

      self.addOutputChannel(1, stipy.MixedValueType.Int, "temperature setpoint")

      ch = self.addOutputChannel(3, stipy.MixedValueType.Vector, "list output")
      ch.setVectorFormat([
          stipy.MixedValueType.Number,
          stipy.MixedValueType.String,
          stipy.MixedValueType.Boolean,
      ]).setValueHint("[Frequency (MHz), name, enable]")

      self.addInputChannel(10, stipy.MixedValueType.Number, "thermocouple voltage")
      self.addInputChannel(11, stipy.MixedValueType.Number, stipy.MixedValueType.Vector, "vector args")

Implementing read and write
***************************

Override ``writeChannel`` and ``readChannel`` for software-controlled channel
I/O.  The public ``write`` and ``read`` methods validate against the channel
definition and then call these hooks.

.. tabs::

   .. code-tab:: c++

      bool TestDevice::writeChannel(short channel, const STI::Utils::MixedValue& value)
      {
          switch (channel) {
          case 0:
              hardware.setCoilCurrent(value.getDouble());
              return true;
          case 3:
              if (!value.isType({STI::Utils::MixedValueType::Number,
                                 STI::Utils::MixedValueType::String,
                                 STI::Utils::MixedValueType::Boolean})) {
                  return false;
              }
              return hardware.sendVectorCommand(value.getVector());
          default:
              return false;
          }
      }

      bool TestDevice::readChannel(short channel,
                                   const STI::Utils::MixedValue& value,
                                   STI::Utils::MixedValue& data)
      {
          if (channel == 10) {
              data.setValue(hardware.readTemperature());
              return true;
          }
          if (channel == 11 && value.isType({STI::Utils::MixedValueType::Number,
                                             STI::Utils::MixedValueType::String})) {
              data.setValue(hardware.readWithArgs(value.getVector()));
              return true;
          }
          return false;
      }

   .. code-tab:: py

      def writeChannel(self, channel, value):
          if channel == 0:
              self.hardware.set_coil_current(value)
              return True
          if channel == 3:
              mval = stipy.MixedValue()
              mval.setValue(value)
              if not mval.isType([
                  stipy.MixedValueType.Number,
                  stipy.MixedValueType.String,
                  stipy.MixedValueType.Boolean,
              ]):
                  return False
              self.hardware.send_vector_command(value)
              return True
          return False

      def readChannel(self, channel, value):
          if channel == 10:
              return self.hardware.read_temperature()
          if channel == 11:
              return self.hardware.read_with_args(value)
          return None

File and image results from reads
*********************************

When a read channel produces file or image bytes, prefer the
``makeFileResult`` and ``makeImageResult`` helpers on ``LocalDevice``.  These
helpers write the payload to the requested storage, return the correct STI
value object, and register virtual file results with the device's file server
so remote callers can transfer them later.

.. tabs::

   .. code-tab:: c++

      #include <sti/LocalDevice.h>
      #include <sti/utils/MixedValue.h>

      bool CameraDevice::readChannel(short channel,
                                     const STI::Utils::MixedValue& value,
                                     STI::Utils::MixedValue& data)
      {
          if (channel == 20) {
              std::string payload = camera.readMetadataJson();
              data.setValue(makeFileResult(payload, "metadata.json"));
              return true;
          }

          if (channel == 21) {
              std::string frame = camera.readPng();
              auto image = makeImageResult(
                  frame,
                  "frame.png",
                  camera.width(),
                  camera.height());
              image->setMetaData("encoding", STI::Utils::MixedValue("PNG"));
              image->setMetaData("format", STI::Utils::MixedValue("PNG"));
              data.setValue(image);
              return true;
          }

          return false;
      }

   .. code-tab:: py

      def readChannel(self, channel, value):
          if channel == 20:
              payload = self.camera.read_metadata_json()
              return self.makeFileResult(payload, "metadata.json")

          if channel == 21:
              frame = self.camera.read_png()
              return self.makeImageResult(
                  frame,
                  "frame.png",
                  width=self.camera.width,
                  height=self.camera.height,
                  encoding="PNG",
                  format="PNG",
              )

          return None

``makeFileResult`` returns a ``FileID`` for ``MixedValueType::File`` channels.
Its default storage is virtual: the bytes are held in a device-owned
``VirtualFileHolder`` and served through the device persistence file server.
Use ``ResultStorage::Local`` in C++ or ``storage="local"`` in Python to write
the result to a device-local file instead.  If the path is omitted for local
storage, the persistence manager's temporary path is used.  File mixed values
carry only a ``FileID``, so memory storage maps to the same virtual-holder path
for file results.

``makeImageResult`` returns an ``Image`` for ``MixedValueType::Image``
channels.  Its default storage is memory: the image payload is stored as
``BinaryData`` inside the ``Image`` and no device-side file is created.  Use
``ResultStorage::Virtual`` / ``storage="virtual"`` when the image should be a
FileID-backed in-memory virtual file, or ``ResultStorage::Local`` /
``storage="local"`` when the device should write a local disk file.  The Python
helper also accepts ``encoding``, ``format``, and ``mode`` metadata, which is
used by STIPy/Pillow helpers when decoding the image.

Virtual file results created during an overridden ``readChannel`` call are
tracked per input channel.  A successful read replaces the previous helper-owned
virtual files for that channel; a failed read discards helper-owned virtual
files created during the failed call.  This keeps repeated ``device.read()``
loops from growing the device virtual file server.  Local disk files remain
caller-managed, and memory-backed images do not create virtual file entries.

FileID arguments for reads and writes
*************************************

``MixedValueType::File`` values carry a ``FileID`` only.  They do not carry the
``FileServer`` that can serve the bytes.  When a caller wants to pass a file to
``device.write()`` or to a parameterized ``device.read()``, import the source
file into the target device's ``PersistenceManager`` first, then pass the
returned target-side ``FileID`` as the channel value.

``PersistenceManager::importFile()`` eagerly copies the file from a source
``FileServer`` into target persistence storage.  ``DiskTemporary`` is the
default storage mode and writes under the target persistence manager's temporary
directory.  ``Virtual`` can be requested when the target should hold the import
in its virtual file server instead.  The returned ``ImportedFile`` handle owns
the imported registration; close it, or use the Python context manager, after
the read or write is complete.

.. tabs::

   .. code-tab:: c++

      #include <sti/device/ImportedFile.h>
      #include <sti/device/PersistenceManager.h>
      #include <sti/utils/FileHolder.h>
      #include <sti/utils/FileServer.h>
      #include <sti/utils/MixedValue.h>

      std::shared_ptr<STI::Device::PersistenceManager> targetPersistence;
      targetDevice->getPersistenceManager(targetPersistence);

      std::shared_ptr<STI::Utils::FileServer> sourceServer;
      sourcePersistence->getFileServer(sourceServer);

      STI::Device::ImportFileOptions options;  // DiskTemporary, Unique, Handle
      auto imported = targetPersistence->importFile(sourceHolder->getID(),
                                                   sourceServer,
                                                   options);
      if (imported != nullptr) {
          STI::Utils::MixedValue fileArg(imported->getFileID());

          targetDevice->write(6, fileArg);

          STI::Utils::MixedValue result;
          targetDevice->read(20, fileArg, result);

          imported->close();
      }

   .. code-tab:: py

      target_persistence = target_device.getPersistenceManager()
      source_server = source_persistence.getFileServer()

      with target_persistence.importFile(source_holder.getID(), source_server) as imported:
          target_device.write(6, imported.fileID)
          size = target_device.read(20, imported.fileID)

For an existing file on the Python client's local filesystem, ``Device``
provides a convenience method that creates the source holder and server, then
imports the file into the target device:

.. code-block:: py

   with target_device.upload_file("payload.bin") as uploaded:
       target_device.write(6, uploaded.fileID)

The returned ``ImportedFile`` owns the target-side file registration, so keep
the context open while the device uses its ``FileID``.

For caller-created bytes-like payloads, ``upload_data()`` creates an in-memory
source holder and performs the same import without writing a source file:

.. code-block:: py

   with target_device.upload_data(payload, "payload.bin") as uploaded:
       target_device.write(6, uploaded.fileID)

Use ``ImportFileOptions`` when the default temporary disk import is not the
right target storage:

.. code-block:: py

   options = stipy.ImportFileOptions(storage=stipy.ImportStorage.Virtual)

   with target_device.upload_data(payload, "payload.bin", options=options) as uploaded:
       target_device.read(20, uploaded.fileID)

Repeated imports default to ``ImportCollisionPolicy.Unique`` so transient files
with the same source name do not overwrite each other.  ``FailIfExists`` and
``Replace`` are available for callers that need stricter name handling.

The import size limit is configured on the target persistence manager.  The
default is 10 MB.

.. code-block:: ini

   [PersistenceManager]
   importMaxBytes = 10485760

This import path is for file arguments passed into ``read()`` and ``write()``.
Files returned by reads, measurements, channel updates, or shot results use the
normal result-transfer and lazy-payload paths described below.

Device attributes
*****************

Attributes are string-valued configuration fields.  Use setter callbacks to
validate and apply a new value to hardware or member state.  Use refresher
callbacks to synchronize the displayed value with current state after a
successful set or an explicit refresh.

.. tabs::

   .. code-tab:: c++

      addAttribute("Downsample", 1)
          .setSetter([this](const std::string& value) {
              int ds = 0;
              if (STI::Utils::stringToValue(value, ds) && ds > 0) {
                  downsample = ds;
                  return true;
              }
              return false;
          })
          .setRefresher([this]() {
              return STI::Utils::valueToString(downsample);
          });

      addAttribute("TriggerSource", "Hardware", {"Hardware", "Software"})
          .setSetter([this](const std::string& value) {
              hardwareTrigger = (value == "Hardware");
              return true;
          })
          .addMetaData("help", "Selects the trigger source.");

   .. code-tab:: py

      self.addAttribute("Downsample", "1") \
          .setSetter(self.set_downsample) \
          .setRefresher(lambda: str(self.downsample))

      self.addAttribute("TriggerSource", "Hardware", ["Hardware", "Software"]) \
          .setSetter(self.set_trigger_source) \
          .addMetadata("help", "Selects the trigger source.")

      def set_downsample(self, value):
          ds = int(value)
          if ds <= 0:
              return False
          self.downsample = ds
          return True

      def set_trigger_source(self, value):
          self.hardware_trigger = (value == "Hardware")
          return True

Refresher callbacks are not automatic watchers on member variables.
``getAttribute`` and ``getValue`` return the cached string.  If member state
changes outside ``setAttribute`` / ``setValue``, refresh the affected attribute
or all attributes explicitly:

.. tabs::

   .. code-tab:: c++

      height = 6.2;
      refreshAttribute("Height");

      downsample = 8;
      refreshAttributes();

   .. code-tab:: py

      self.height = 6.2
      self.refreshAttribute("Height")

      self.downsample = 8
      self.refreshAttributes()

Attribute refresh groups
************************

Use an attribute refresh group when several attributes represent the same
hardware state.  For example, changing an image-region width also changes its
derived pixel count.  Define every attribute with a refresher, then register
their keys after the attributes have been added:

.. tabs::

   .. code-tab:: c++

      addAttribute("Region::Width", regionWidth)
          .setSetter([this](const std::string& value) {
              int width = 0;
              if (!STI::Utils::stringToValue(value, width) || width <= 0) {
                  return false;
              }
              regionWidth = width;
              return true;
          })
          .setRefresher([this]() {
              return STI::Utils::valueToString(regionWidth);
          });

      addAttribute("Region::Height", regionHeight)
          .setSetter([this](const std::string& value) {
              int height = 0;
              if (!STI::Utils::stringToValue(value, height) || height <= 0) {
                  return false;
              }
              regionHeight = height;
              return true;
          })
          .setRefresher([this]() {
              return STI::Utils::valueToString(regionHeight);
          });

      addAttribute("Region::PixelCount", regionWidth * regionHeight)
          .setSetter([](const std::string&) { return false; }) // read-only
          .setRefresher([this]() {
              return STI::Utils::valueToString(regionWidth * regionHeight);
          });

      addAttributeRefreshGroup({
          "Region::Width",
          "Region::Height",
          "Region::PixelCount"
      });

   .. code-tab:: py

      def set_region_width(value):
          width = int(value)
          if width <= 0:
              return False
          self.region_width = width
          return True

      def set_region_height(value):
          height = int(value)
          if height <= 0:
              return False
          self.region_height = height
          return True

      self.addAttribute("Region::Width", str(self.region_width)) \
          .setSetter(set_region_width) \
          .setRefresher(lambda: str(self.region_width))

      self.addAttribute("Region::Height", str(self.region_height)) \
          .setSetter(set_region_height) \
          .setRefresher(lambda: str(self.region_height))

      self.addAttribute(
          "Region::PixelCount",
          str(self.region_width * self.region_height)
      ).setSetter(lambda value: False) \
       .setRefresher(lambda: str(self.region_width * self.region_height))

      self.addAttributeRefreshGroup([
          "Region::Width",
          "Region::Height",
          "Region::PixelCount",
      ])

Call the device-level ``setAttribute`` or ``refreshAttribute`` methods to start
a grouped transaction.  On a set, the selected attribute's setter completes
first.  STI3 then calls each refresher in the group once, including the
attribute that was set.  An explicit refresh of any member follows the same
group-wide refresh path:

.. tabs::

   .. code-tab:: c++

      setAttribute("Region::Width", "800");

      // State changed directly while reading the hardware.
      regionWidth = 1024;
      regionHeight = 768;
      refreshAttribute("Region::PixelCount");

   .. code-tab:: py

      self.setAttribute("Region::Width", "800")

      # State changed directly while reading the hardware.
      self.region_width = 1024
      self.region_height = 768
      self.refreshAttribute("Region::PixelCount")

Overlapping groups are transitive.  Each reachable attribute is refreshed at
most once per transaction, even when groups overlap or contain cycles.  STI3
continues after an individual refresher failure and reports aggregate success
from ``setAttribute`` or ``refreshAttribute``.  Attribute update messages are
emitted only for values that actually changed.  Updates from one transaction
may be batched into a single ``AttributeUpdateMessage``; consumers should
process every key/value entry in its ``attributes`` map.

The ``::`` prefix used to arrange attributes in the interface is independent
of refresh-group membership; only ``addAttributeRefreshGroup`` creates this
behavior.  Avoid calling ``LocalAttribute.setValue`` directly when group
refreshing is required, because that bypasses the device's attribute manager.

Parsing timing events
*********************

Timing files produce ``RawEvent`` objects grouped by event time.  A device
turns those raw events into hardware-specific ``SynchronousEvent`` objects by
overriding ``parseEvents``.

During parsing:

* validate requested channels, values, and hardware constraints
* throw ``EventParsingException`` for invalid single events
* throw ``EventConflictException`` when two events cannot coexist
* call ``addMeasurement(rawEvent)`` on any synchronous event that will produce
  measurement data
* append each generated event to ``synchedEvents``

.. tabs::

   .. code-tab:: c++

      void TestDevice::parseEvents(const STI::Engine::RawEventMap& eventsIn,
                                   STI::Engine::SynchronousEventVector& synchedEvents)
      {
          for (const auto& [time, events] : eventsIn) {
              bool hasInput = false;
              for (const auto& event : events) {
                  hasInput = hasInput || event.isMeasurementEvent();
              }

              if (hasInput && events.size() > 1) {
                  throw STI::Engine::EventConflictException(
                      events.at(0), events.at(1),
                      "Input events must be scheduled by themselves.");
              }

              if (hasInput) {
                  auto input = std::make_shared<InputEvent>(time);
                  input->addMeasurement(events.front());
                  synchedEvents.push_back(input);
              }
              else {
                  auto output = std::make_shared<OutputEvent>(time);
                  for (const auto& event : events) {
                      if (event.value().getNumber() > 10) {
                          throw STI::Engine::EventParsingException(
                              event, "Requested value exceeds hardware limit.");
                      }
                      output->addValue(event.channel(), event.value());
                  }
                  synchedEvents.push_back(output);
              }
          }
      }

   .. code-tab:: py

      def parseEvents(self, eventsIn, synchedEvents):
          for time, events in eventsIn.items():
              has_input = any(evt.isMeasurementEvent() for evt in events)

              if has_input and len(events) > 1:
                  raise stipy.EventConflictException(
                      events[0], events[1],
                      "Input events must be scheduled by themselves.",
                  )

              if has_input:
                  event = InputEvent(time)
                  event.addMeasurement(events[0])
                  synchedEvents.append(event)
              else:
                  event = OutputEvent(time)
                  for raw in events:
                      if raw.value().getValue() > 10:
                          raise stipy.EventParsingException(
                              raw, "Requested value exceeds hardware limit."
                          )
                      event.addValue(raw.channel(), raw.value())
                  synchedEvents.append(event)

Synchronous events
******************

``SynchronousEvent`` is the hardware-level event object played by the engine.
Implement the hook methods that matter for the hardware.  ``loadEvent`` runs
before playback, ``playEvent`` runs at the scheduled time, and
``collectMeasurementData`` runs after playback to attach measurements.

During local playback, ``playEvent`` can read the running jobs and call
``cancelJob`` on its own play or ``cancelSequence`` on the enclosing sequence.
Canceling the play withdraws that entry and leaves the sequence eligible to
continue. Canceling the sequence also cancels its pending entries.

Return promptly after requesting cancellation. The engine calls the current
event's ``stopEvent`` after ``playEvent`` returns, before waking its measurement
collector. Waiting inside ``playEvent`` for that hook or for job completion
would prevent playback from finishing. Collection and saving can still run
for the interrupted shot.

.. tabs::

   .. code-tab:: c++

      class OutputEvent : public STI::Engine::SynchronousEventAdapter
      {
      public:
          explicit OutputEvent(double time)
              : STI::Engine::SynchronousEventAdapter(time)
          {
          }

          void addValue(short channel, const STI::Utils::MixedValue& value)
          {
              values[channel] = value;
          }

          void loadEvent() override
          {
              for (const auto& [channel, value] : values) {
                  hardwareLoad(channel, value);
              }
          }

          void playEvent() override
          {
              hardwareTrigger();
          }

      private:
          std::map<short, STI::Utils::MixedValue> values;
      };

   .. code-tab:: py

      class OutputEvent(stidevicepy.SynchronousEvent):
          def __init__(self, time):
              stidevicepy.SynchronousEvent.__init__(self, time)
              self.values = {}

          def addValue(self, channel, value):
              self.values[channel] = value

          def loadEvent(self):
              for channel, value in self.values.items():
                  hardware_load(channel, value)

          def playEvent(self):
              hardware_trigger()

          def collectMeasurementData(self):
              return

          def stopEvent(self):
              hardware_stop()

          def pauseEvent(self):
              return

          def unpauseEvent(self, retrigger):
              return

For measurement events, set the measurement result during collection:

.. tabs::

   .. code-tab:: c++

      void InputEvent::collectMeasurementData()
      {
          STI::Utils::MixedValue measured;
          measured.setValue(hardwareRead());
          setMeasurementResult(measured);
      }

   .. code-tab:: py

      def collectMeasurementData(self):
          for measurement in self.getMeasurements():
              measurement.setMeasurementResult(hardware_read())

Partner devices and partner events
**********************************

A device can declare partner devices by ``DeviceID``.  A partner can be used
for normal channel and attribute I/O.  If the local device also declares the
partner as an event target, ``parseEvents`` can add timing events for that
partner while parsing local events.

.. tabs::

   .. code-tab:: c++

      STI::Device::DeviceID supplyID("localhost/0/Supply");
      addPartner(supplyID, "supply");
      addEventTarget(supplyID, "supply");

      partner("supply").write(0, 1.2);
      partner("supply").setAttribute("Mode", "Remote");

   .. code-tab:: py

      supply_id = stipy.DeviceID("localhost/0/Supply")
      self.addPartner(supply_id, "supply")
      self.addEventTarget(supply_id, "supply")

      self.partner("supply").write(0, 1.2)
      self.partner("supply").setAttribute("Mode", "Remote")

The declared partner list can be inspected separately from the live device
collection:

.. tabs::

   .. code-tab:: c++

      std::vector<STI::Device::PartnerDeviceInfo> partners;
      device->getPartnerDevices(partners);

      for (const auto& info : partners) {
          std::cout << info.deviceID.getID()
                    << " event target: " << info.eventTarget
                    << std::endl;
      }

   .. code-tab:: py

      for info in device.getPartnerDevices():
          print(info.deviceID.getID(), info.aliases, info.eventTarget)

Device monitors
***************

Use monitors for live status values.  ``addMonitor`` creates a manually updated
monitor.  ``addAutoMonitor`` creates a monitor whose callback runs on an
interval.

.. tabs::

   .. code-tab:: c++

      auto& state = addMonitor("Status/state")
          .addMetaData("help", "Current device state.");
      state.setValue("Idle");

      addAutoMonitor("Status/temperatureC", 1.0, [this]() {
          return STI::Utils::MixedValue(readTemperatureC());
      }).addMetaData("units", "C");

   .. code-tab:: py

      self.stateMonitor = self.addMonitor("Status/state") \
          .addMetadata("help", "Current device state.") \
          .setValue("Idle")

      self.temperatureMonitor = self.addAutoMonitor(
          "Status/temperatureC",
          1.0,
          self.read_temperature_c,
      ).addMetadata("units", "C")

      def read_temperature_c(self):
          return 22.0

Device tasks
************

Tasks are background work owned by the device.  Use ``IntervalTask`` for fixed
period work, ``AppointmentTask`` for a time-of-day task, or derive from
``Task`` for custom scheduling.

Use ``Task.runNow()`` for direct manual execution of a task object.  ``runNow()``
records and returns the run ``TimeStamp`` only after the task callback completes
successfully.  Device clients that access tasks through a ``TaskManager`` should
use ``TaskManager.runTask(taskID)`` and then read the timestamp with
``TaskManager.getTaskLastRunTime(taskID)`` or ``Task.getLastRunTime()``.  Python
custom tasks still override ``run()`` for their callback body; ``runNow()`` is
the public execution method that adds timestamp tracking.

.. tabs::

   .. code-tab:: c++

      auto interval = std::make_shared<STI::Utils::IntervalTask>(
          "field poll",
          "00:00:02",
          [this]() {
              STI::Utils::MixedValue data;
              read(11, data);
              log("tasks") << "field = " << data.print() << std::endl;
          });
      addTask(interval);

      auto appointment = std::make_shared<STI::Utils::AppointmentTask>(
          "daily reset",
          "08:00:00",
          STI::Utils::AppointmentTask::AppointmentRepeatType::Everyday,
          [this]() { write(0, 0.0); });
      addTask(appointment);

      auto manualRunTime = interval->runNow();
      log("tasks") << "manual field poll at "
                   << manualRunTime.toString()
                   << std::endl;

   .. code-tab:: py

      def poll_field():
          self.log("tasks").append(f"field = {self.read(11)}")

      interval = stipy.IntervalTask("field poll", "00:00:02", poll_field)
      self.addTask(interval)

      self.addTask(stipy.AppointmentTask(
          "daily reset",
          "08:00:00",
          stipy.AppointmentRepeatType.Everyday,
          lambda: self.write(0, 0.0),
      ))

      manual_run_time = interval.runNow()
      self.log("tasks").append(f"manual field poll at {manual_run_time}")

.. _devicepostprocessing:

Post-processing targets
***********************

A device can register named **post-processing targets**.  A post-processing
target is an analysis routine that runs after a shot finishes playing, on a
background worker thread, without blocking parsing or playback of later shots.
Typical uses are reducing or fitting a shot's measurement data, such as counting
atoms from an absorption image or fitting a resonance scan.

A common pattern is a small, dedicated "analysis" device on the STI network
whose only job is to host post-processing targets. Any device can host targets.
Each device runs one shot worker by default. Configure additional workers
before registering targets to run callbacks concurrently on the same device.

Register targets during device construction with ``addPostProcessingTarget``.
Each worker resolves the shot's owning device and pulls its ``ShotResult``
before running the callback, so the callback receives the completed shot's
``ShotResult`` (already loaded) and the per-request options, and returns a result
that is broadcast to interested clients.  There is no need to look the shot up by
hand.

.. tabs::

   .. code-tab:: c++

      #include <sti/engine/ShotResult.h>
      #include <sti/utils/MetaData.h>

      #include <memory>

      class AnalysisDevice : public STI::Device::LocalDevice
      {
      public:
          AnalysisDevice(const STI::Utils::Configuration& config)
              : STI::Device::LocalDevice(config)
          {
              addPostProcessingTarget(
                  "atom number",
                  [this](const std::shared_ptr<STI::Engine::ShotResult>& shotResult,
                         const STI::Utils::MetaData& options) {
                      STI::Utils::MetaData results;
                      results.addMetaData("N", STI::Utils::MixedValue(countAtoms(shotResult, options)));
                      return results;
                  },
                  "Counts atoms from an absorption image.")
                  .addOption("roi", "Region of interest [x, y, w, h].")
                  .addOption("model", "Fit model name, e.g. \"gaussian\".");
          }
      };

   .. code-tab:: py

      class AnalysisDevice(stidevicepy.LocalDevice):
          def __init__(self, config):
              stidevicepy.LocalDevice.__init__(self, config)

              self.addPostProcessingTarget(
                  "atom number",
                  self.count_atoms,
                  "Counts atoms from an absorption image.",
              ) \
                  .addOption("roi", "Region of interest [x, y, w, h].") \
                  .addOption("model", "Fit model name, e.g. 'gaussian'.")

          def count_atoms(self, shot_result, options):
              roi = options.get("roi")
              # shot_result is already loaded; analyze shot_result.getMeasurements()
              return {"N": 1.0e6}

``addPostProcessingTarget(name, function, description="")`` takes the target
name, the analysis callback, and an optional human-readable description.  In
Python, the callback receives the ``ShotResult`` and an ``options`` dict and
returns a results dict (or ``None`` for no results).  If the callback raises, the
failure is reported in the completion message instead of crashing the worker.

``addPostProcessingTarget`` returns a ``PostProcessingTargetBuilder`` whose
``addOption(name, description="")`` calls chain to declare the options the target
accepts in its ``postProcess()`` payload.  These hints are author-supplied
documentation only -- they are not validated against the options actually passed
-- and they surface through ``getPostProcessingTargets()`` so callers can discover
what a target understands.

When an analysis device processes shots played by *other* devices, declare each
owner with ``addPartner(ownerID)`` in the analysis device's constructor.  That
puts a direct reference to the owner in the analysis device's collection so the
worker can pull the owner's ``ShotResult`` regardless of where the owner sits in
the server hierarchy.  If the owner is unreachable (typically a missing
``addPartner``) or the shot result cannot be found, no callback runs and the
device broadcasts a ``Failed`` completion message whose error text distinguishes
the two cases.

Each invocation is identified by the pair ``(shotID, identity.requestId)`` on
``PostProcessingCompleteMessage``. The zero-based ``identity.ordinal`` follows
the existing group traversal (the group's own declarations, then each subgroup
recursively). The request ID is ``post/<ordinal>`` within the actual shot.
Skipped declarations leave gaps. Replaying the same parse runs the declarations
again under the new ShotID. Direct manager calls without a declaration receive
a ``direct/`` ID, skipping IDs already used for that shot. For unnumbered
requests forwarded through the scheduler, the owner assigns a distinct
``route/`` ID before delivery. Each unnumbered call requests new work.
Treat both generated IDs as opaque. They include a UUID for the issuing
manager and a counter, so independent managers can issue IDs for the same
shot. The routing worker tries a new ID only when the destination confirms
a duplicate for an unnumbered request. After eight collisions the owner
records a failed completion under a fresh ID. A lost reply never triggers
another attempt.

Use a fresh request ID for a new analysis of the same shot. To retry a
delivery, supply the original explicit ID. Reusing a label,
target or options never merges calls. While the pair is retained, a repeated
delivery of the same ID on the same shot produces no additional completion.
The manager protects pending and running IDs, including stalled calls, and
keeps the latest 4,096 terminal records (including forwarding replies and
rejections). A timeout counts when reported. If it leaves the window while
the call is still running, its record stays protected until the call returns.
A late return never changes completion order. Once protection ends and the
record is evicted, an explicit retry can execute again. The manager does
not retry automatically.

The owner queues forwarding separately from acquisition and analysis. Admission
replies follow input order. ``Accepted`` at the owner for a forwarded request
means queued for routing. Each intermediate hop returns the destination's
admission to the owner's routing worker. The destination records a rejection
for an unknown target name or stopped queue. If the route is lost or the
routing worker fails to start, the owner records a failure. The next routed
invocation can start a new worker. Missing devices at parse time still produce a warning
and are skipped. None of these outcomes changes the shot's ``PlayComplete``.

The responsible manager records the outcome before attempting a
``PostProcessingComplete`` broadcast. It includes the shot, target name,
identity (including the optional ``key``), typed ``options``, status, and
results or an error. Fetch and callback errors fail only that invocation.
Shutdown closes admission and fails queued work. A callback can call ``stop()``
and return its result normally. Keep the manager alive until the callback returns.
An external ``stop()`` or destruction from outside the workers joins all
shot workers, the routing worker and the watchdog. Active callbacks and RPCs
must return for shutdown to finish.

Use matching builds on all peers. The request and completion wire formats
changed and the admission operations use V2. A transport error after remote
acceptance can leave the caller uncertain whether the remote callback ran. There
is no retry, durable recovery or cross-device exactly-once guarantee.

Targets are reached through the abstract ``Device`` interface, so a device's
``PostProcessingManager`` is available to local and remote callers alike:

.. tabs::

   .. code-tab:: c++

      std::shared_ptr<STI::Device::PostProcessingManager> manager;
      if (device->getPostProcessingManager(manager) && manager != nullptr) {
          for (const auto& info : manager->getPostProcessingTargets()) {
              std::cout << info.name << ": " << info.description << std::endl;
              for (const auto& option : info.options) {
                  std::cout << "    " << option.name << ": " << option.description << std::endl;
              }
          }
      }

   .. code-tab:: py

      for target in device.getPostProcessingTargets():
          print(target.name, target.description)
          for option in target.options:
              print("   ", option.name, option.description)

Timing files request post-processing against these targets with
``postTarget()`` and ``postProcess()``.  See :ref:`stipypostprocessing` for the
client-side timing-file API.  A complete runnable device is in
``examples/cpp/postProcess`` and ``examples/python/postProcess``.

Implementation notes for device authors:

* Each device starts its analysis workers and one watchdog lazily on first
  shot target registration. The separate routing worker starts on first use.
* Post-processing requests never enter the hard-timed event table, so a
  post-processing device is never pulled into a shot's parse/play gating.  A
  request whose target cannot be resolved produces a non-fatal parse warning, not
  a play-time error.
* Resolved requests are dispatched at the end of the job owner's play, routed
  along the shot's dependency tree: requests for the owner or its directly-owned
  devices are delivered immediately, and the rest are forwarded per branch to the
  owned device that leads to each target, hop by hop.  This reaches analysis
  devices nested behind sub-servers.  Each delivery only enqueues work and returns,
  so the heavy analysis still runs asynchronously off the play path.
* Target registration is expected during device construction, before the device
  is served.  Register all targets up front.

Parallel shot analysis
^^^^^^^^^^^^^^^^^^^^^^

The default of one worker executes requests in FIFO order. To opt in, call
``setPostProcessingWorkers(n)`` on the local device before registering any
shot or sequence target. C++ and Python accept counts from 1 through 64.
The pool belongs to this device and serves only per-shot callbacks.

.. code-block:: python

   def image_mean(shot, options):
       pixels = options["pixels"]
       return {"mean": sum(pixels) / len(pixels)}

   device.setPostProcessingWorkers(4)
   device.addPostProcessingTarget("mean", image_mean)

See ``examples/python/postProcess/workers.py`` for a simulated shot.
Requests for the same shot and target can overlap and finish out of order.
Correlate outcomes by shot and invocation ID. Labels may repeat. Progress
and final sequence callbacks have separate workers and can overlap even
with a single shot worker.

Use reentrant callbacks. Keep intermediate values local and protect shared
device state with a lock. Use a thread-safe queue for display and logging,
or synchronize complete log entries. Treat input files as read-only and
use distinct output paths per invocation. Serialize access to any shared
file handles or persistence clients used by your own code.

The pool serializes shot retrieval and prepares private measurement data
for parallel callbacks, including typed binary buffers and images nested
in image metadata. Retrieval, including waiting for persistence and
copying buffers, counts toward the fetch deadline. Large images can consume
one copy per worker. Files on disk and measurement file servers remain
shared. Read attachments into a separate destination for each callback.
Additional workers can
overlap I/O and native fits that release Python's GIL. CPU-bound Python
bytecode still shares the GIL on standard CPython builds. Check native
library thread counts (for example, BLAS or OpenMP) before increasing the
pool size. Benchmark with representative data.

Local analysis limits and recovery
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

By default each device accepts 64 waiting invocations in one shared FIFO
in addition to the active workers. A full queue immediately fails
only the excess invocation with ``post-processing queue full``. The independent
routing worker accepts up to capacity plus one outstanding deliveries,
including any in flight. Routing overflow fails at the owner. Neither queue
waits for space. These limits count requests, not bytes. Size options and
results accordingly. Message listeners and their queues are separate.

Configure the local device while idle. Capacity must be 1 through 4096.
Both timeouts must be positive and are measured in milliseconds.

* ``fetchTimeoutMs`` defaults to 30 seconds for owner lookup and shot retrieval.
* ``fitTimeoutMs`` defaults to 5 minutes for **any in-process per-shot callback**.
  The phase name is ``fit`` even when the callback computes an image mean.
  For Python callbacks, time spent waiting for the GIL counts toward this deadline.

Each phase starts its own monotonic clock when the worker enters it.
Time spent waiting in the FIFO is excluded. This example requests cancellation
after 45 seconds if the callback is still running when you check its state.

.. code-block:: python

   device.configurePostProcessing(capacity=8, fetchTimeoutMs=5000, fitTimeoutMs=60000)
   state = device.postProcessingState()
   print(state.phase, state.elapsedMs, state.queueDepth, state.stalled)
   if state.phase == "fit" and state.elapsedMs > 45000:
       device.cancelPostProcessing(state.run)

The runnable example in ``examples/python/postProcess/limits.py`` registers
``imageMean`` and calls the callback directly with simulated pixels. For
``[1, 2, 3]`` it returns ``{"mean": 2.0}``. The callback checks for cancellation
between pixels so it can stop before processing the rest of an image.

In C++, include ``<sti/device/PostProcessingControl.h>`` and use
``std::dynamic_pointer_cast<STI::Device::PostProcessingControl>(manager)``
on a local manager. Use ``setPostProcessingWorkers``, ``configure``, ``state`` and ``cancel``.
These controls are local only. The snapshot also reports the configured
limits, outstandingRoutes, records and stopped state.

The run number identifies one fetch and callback. Inside a shot callback
the state fields above describe its own run. Elsewhere they describe the
first active worker in pool order, or idle when none are active.
``state.workers`` gives the configured count. Inspect ``state.activeRuns`` to
see every active run and choose the specific run number to cancel.

.. code-block:: python

   for run in device.postProcessingState().activeRuns:
       if run.phase == "fit" and run.elapsedMs > 45000:
           device.cancelPostProcessing(run.run)

A stale or idle cancellation returns false. A successful request sets ``cancellationRequested``. Check it
between steps and return or raise promptly. Canceling during retrieval
skips the callback. Canceling during the callback discards its result.
Cancellation cannot interrupt a blocking call. Shutdown also signals cooperation, while a
running callback may still return normally within its deadline.

On an in-process timeout the watchdog marks the worker stalled, requests cancellation
and fails that invocation. Healthy workers continue processing the queue.
When all workers are stalled, waiting invocations fail and new analyses
fail immediately until a worker returns. A late fetch cannot
start a callback and a late result cannot replace a timeout. Once the call
returns, the worker can take fresh work unless stopped. No automatic retry
occurs. The watchdog never kills or detaches a thread. A stuck call can
block joins indefinitely, and a native callback holding the GIL can block
all Python code in that interpreter. For such workloads run analysis in
a separate supervised device process. Stop routing to the affected device,
capture diagnostics, request graceful shutdown and use the supervisor to
restart the device process if it cannot exit. Verify idle state and partner
access before restoring traffic. In-memory history is lost on restart.

Isolating a local Python analysis
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

For callbacks that can hang, register an importable function on the local
analysis device. Run ``python examples/python/postProcess/isolated_mean.py``
with STIPy installed. The simulated camera saves a 2 × 2 image. After one
region stalls, two queued callbacks compute means of 4 and 7. The same
FIFO, invocation IDs, duplicate protection, collection and completion
messages apply.

Ordinary and isolated targets share the configured shot worker pool.
With one worker, the next request waits for child cleanup. With four,
up to four children can run, or ordinary callbacks can run alongside
them. Each supervisor occupies one slot until its child is reaped.
Its timeout neither stalls other workers nor drains the queue.
Use the run number from ``state.activeRuns`` to cancel one invocation.
External shutdown signals all supervisors and waits for each child,
as well as any ordinary callbacks still running.

.. code-block:: python

   device.addIsolatedPostProcessingTarget(
       "mean", "isolated_mean:image_mean",
       executionTimeoutMs=200, startupTimeoutMs=10000, graceMs=50
   )

Put the function in an importable module on the parent's Python path.
Guard application startup with ``if __name__ == "__main__"``. Each invocation
gets a fresh interpreter. Use a top-level function, without a device, bound
method, closure or shared mutable state.

.. code-block:: python

   def image_mean(shot, options, canceled):
       from statistics import mean
       if canceled():
           raise RuntimeError("canceled")
       image = shot["measurements"][0]["data"]
       return {"mean": mean(image["pixels"])}  # 8-bit grayscale

Register the isolated target on the shot owner before playback. Before save
converts local measurements to file references, the owner copies resident
image and binary bytes once per shot. Budget for that memory copy on the
play thread. Queued invocations share the snapshot until the last one
finishes or is dropped. Analysis does no repository or partner I/O.
Missing local input (including RPC delivery) fails that invocation.
The worker copies the shot ID text (``sid``) and
``measurements``, each with ``device``, ``channel``, ``time`` and ``data``.
Inputs and options are read-only mappings, tuples, scalars and bytes.
Resident images expose ``width``, ``height`` and ``pixels`` (raw bytes).
File handles, unloaded images and remote streams are unsupported.
Return a dictionary with string keys and values consisting of strings,
booleans, signed 32-bit integers, finite floats, None or lists of these.
Use trusted modules only. The child runs with the permissions of the parent.
Avoid spawning descendants. Only the immediate child is managed.

* ``fetchTimeoutMs`` guards the worker's initial lookup. Phase ``isolated``
  covers local copying, startup, execution and cleanup. Allow memory and
  local temporary space for the queue and input copies. Parent-side copying,
  OS process creation and filesystem operations require a responsive host.
* ``startupTimeoutMs`` (default 10000) covers launch, input loading and
  imports. A stalled import fails with ``startup_timeout``.
  The required positive ``executionTimeoutMs`` starts at callback entry and
  includes writing the reply. Queue time and startup are excluded.
  The legacy ``fitTimeoutMs`` does not apply. Collection wait starts at
  sequence finalization. A consumer's deadline never stops the child.
* On expiry the parent requests cancellation, waits up to ``graceMs``
  (default 100, range 0 to 5000), then kills and reaps a stuck child.
  The callback may poll ``canceled()``. Late replies are discarded.
  An execution timeout produces one ``execution_timeout`` failure.
  Once the supervisor records a timeout, ``cancellationRequested`` is true
  during cleanup and ``cancelPostProcessing`` returns false for that run.
  A crash, launch error or invalid response also fails just that request.
  Each invocation has one launch attempt and no automatic retries.
* ``cancelPostProcessing(state.run)`` interrupts the active invocation.
  ``stopPostProcessing()`` permanently closes the manager and joins its
  workers when called externally. At normal Python exit STIPy calls this
  for each live device with isolated targets so the supervisor can reap
  its child before interpreter teardown. Abrupt parent termination bypasses
  this cleanup. Legacy callbacks still need to cooperate.
  A collector using ``wait=None`` sees both failed and successful matches.

As a sizing example, 11 local Linux runs per payload with Python 3.13
gave median times to enter a trivial callback of 33 ms (empty), 35 ms
(1 MiB) and 45 ms (8 MiB). Median round trips were 44, 44 and 57 ms.
These measurements start with an in-memory Python byte string, include
temporary file transfer, and exclude STIPy conversion, acquisition and queue
time. Measure with your own import costs and data before choosing limits.

Logging
*******

Use ``log()`` for the default log and ``log(name)`` for a named log.  Logs can
also schedule recurring read, write, and attribute log tasks.

.. tabs::

   .. code-tab:: c++

      log() << "Constructing TestDevice" << std::endl;
      log("testing") << "A log comment" << std::endl;

      log().addAttributeLogTask("x", "00:00:05");
      log().addWriteLogTask(0, "00:00:06", STI::Utils::MixedValue(11.2));

      STI::Utils::MixedValue args;
      args.addValue(5.7);
      args.addValue("example data");
      log("testing").addReadLogTask(11, "00:00:02", args);

   .. code-tab:: py

      self.log().append("Constructing TestDevice")
      self.log("testing").append("A log comment")

      self.log().addAttributeLogTask("x", "00:00:05")
      self.log().addWriteLogTask(0, "00:00:06", 11.2)
      self.log("testing").addReadLogTask(11, "00:00:02", [5.7, "example data"])

Channel cached state
********************

Channels keep two lifetime-scoped cached values.  ``lastValue`` is the
output-side value: the most recent output write, or for input channels with a
non-empty output type, the most recent read argument/configuration value.
Input channels with ``MixedValueType::Empty`` output type intentionally keep
``lastValue`` empty.  ``lastMeasurement`` is the most recent data returned by
an input channel measurement.  Output channels keep ``lastMeasurement`` empty.
Remote ``lastMeasurement`` values and remote read results that contain binary
or image data may be delivered as lazy stream-backed values.  See
:ref:`lazy_payloads` for the C++ and Python APIs used to inspect, pull, and
save those payloads.

Device profiles
***************

Profiles save and restore the current channel and attribute state.  Device
authors usually only need to define the channels and attributes correctly; the
profile manager handles saving and loading.

.. tabs::

   .. code-tab:: c++

      std::shared_ptr<STI::Device::ProfileManager> profiles;
      if (getProfileManager(profiles)) {
          profiles->saveCurrentProfile("safe", STI::Device::ProfileType::All, false);
          profiles->loadProfile("safe", STI::Device::ProfileType::All, false);
      }

   .. code-tab:: py

      profiles = self.getProfileManager()
      profiles.saveCurrentProfile("safe", stidevicepy.ProfileType.All, False)
      profiles.loadProfile("safe", stidevicepy.ProfileType.All, False)

Message listeners
*****************

Local devices can listen to their own messages or to messages from partner
devices.  The C++ API uses typed listeners.  The Python helper dispatches based
on ``DeviceMessageType``.

.. tabs::

   .. code-tab:: c++

      std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
      if (getMessageReceiver(receiver)) {
          receiver->addListener<STI::Device::ChannelUpdateMessage>(
              getID(),
              "channel listener",
              [](const std::shared_ptr<STI::Device::ChannelUpdateMessage>& mess) {
                  for (const auto& update : mess->channelValues) {
                      std::cout << "value " << update.first << " -> "
                                << update.second.print() << std::endl;
                  }
                  for (const auto& update : mess->measurementValues) {
                      std::cout << "measurement " << update.first << " -> "
                                << update.second.print() << std::endl;
                  }
              });
      }

   .. code-tab:: py

      receiver = self.getMessageReceiver()

      def on_channel_update(message):
          for channel, value in message.channelValues().items():
              print("value", channel, value)
          for channel, value in message.measurementValues().items():
              print("measurement", channel, value)

      receiver.addListener(
          stidevicepy.DeviceMessageType.ChannelUpdate,
          self.getID(),
          "channel listener",
          on_channel_update,
      )

File and image measurements
***************************

Measurement events attach scalar data through ``setMeasurementResult``.  For
file- or image-producing hardware, the same ``makeFileResult`` and
``makeImageResult`` helpers can be used from ``collectMeasurementData()`` by
calling them on the owning ``LocalDevice``.  The event then stores the returned
``FileID`` or ``Image`` as the measurement result.

.. tabs::

   .. code-tab:: c++

      void CameraEvent::collectMeasurementData()
      {
          if (getMeasurements().empty()) {
              return;
          }

          auto measurement = getMeasurements().front();
          if (measurement->channel() == 20) {
              std::string payload = camera.readMetadataJson();
              auto fileID = localDevice->makeFileResult(
                  payload,
                  "metadata.json",
                  "camera",
                  STI::Device::ResultStorage::Virtual);

              measurement->setMeasurementResult(STI::Utils::MixedValue(fileID));
              return;
          }

          if (measurement->channel() == 21) {
              std::string frame = camera.readPng();
              auto image = localDevice->makeImageResult(
                  frame,
                  "frame.png",
                  camera.width(),
                  camera.height());
              image->setMetaData("encoding", STI::Utils::MixedValue("PNG"));
              image->setMetaData("format", STI::Utils::MixedValue("PNG"));

              measurement->setMeasurementResult(STI::Utils::MixedValue(image));
          }
      }

   .. code-tab:: py

      def collectMeasurementData(self):
          for measurement in self.getMeasurements():
              if measurement.channel() == 20:
                  file_id = self.device.makeFileResult(
                      self.camera.read_metadata_json(),
                      "metadata.json",
                      path="camera",
                  )
                  measurement.setMeasurementResult(file_id)

              if measurement.channel() == 21:
                  image = self.device.makeImageResult(
                      self.camera.read_png(),
                      "frame.png",
                      width=self.camera.width,
                      height=self.camera.height,
                      encoding="PNG",
                      format="PNG",
                  )
                  measurement.setMeasurementResult(image)

For helper-created virtual file results, do not also call ``attachFile()``.
The helper registers the virtual holder with the device persistence file
server, and result collection can resolve it through the device source file
server.  Continue to use ``attachFile()`` when you create a custom holder
manually or when you intentionally want to attach a holder to the measurement's
own virtual file server.

During parse/play result collection, file, image, and binary measurement
payloads are copied into the shot owner's persistence store.  The collected
``ShotResult`` is rewritten to server-local file references where appropriate,
and successfully transferred helper-owned source virtual files are removed from
the source file server.

.. _lazy_payloads:

Lazy binary and image payloads
******************************

Binary and image measurements can be large enough that copying them into every
remote read response or channel update is wasteful.  For remote clients, STI
keeps the public API value intact but may defer the actual bytes until the
client asks for them.

This applies to heavy values delivered through remote read calls, remote
channel snapshots, and channel update messages:

* ``MixedValueType::Binary`` / ``stipy.MixedValueType.Binary``
* ``MixedValueType::Image`` / ``stipy.MixedValueType.Image`` when the image
  contains inline binary image data

Remote clients receive a lightweight ``BinaryData`` or ``Image`` object for
these values.  Metadata such as total byte count, element length, word size,
image width, image height, and file ID is available before the bytes are
pulled.

Normal device-driver code should use the public utility types from
``include/sti``.  Transport details are internal to the network layer; C++
device, STIPy, and utility code do not need network-specific headers to publish
or consume these payloads.

When data is pulled
+++++++++++++++++++

A lazy ``BinaryData`` has stream metadata but no local byte buffer.  The bytes
are transferred when code explicitly materializes it, saves it, or asks for the
byte buffer through an API that requires local data.

Use the metadata methods first when possible:

* ``length()`` is the element count.
* ``wordsize()`` is the byte size of each element.
* ``bytes()`` is ``length() * wordsize()``.
* ``hasStream()`` means the object can pull from a deferred source.
* ``hasLocalData()`` / ``isMaterialized()`` means the bytes are already local.

Stream-backed payloads are transferred as byte chunks.  The original
``wordsize()`` is preserved so callers can interpret typed payloads, but the
materialized buffer should be treated as byte-addressable data.

Lazy references depend on the source data still being available.  Pull the data
before the producing device exits, disconnects, or replaces the channel's last
measurement if the client needs a durable local copy.

C++ client access
+++++++++++++++++

Use ``MixedValue::getBinary()`` and ``MixedValue::getImage()`` on remote read
results or cached measurements when the caller wants explicit control over the
transfer.

.. code-block:: c++

   #include <sti/device/Channel.h>
   #include <sti/utils/BinaryData.h>
   #include <sti/utils/FileHolder.h>
   #include <sti/utils/Image.h>
   #include <sti/utils/MixedValue.h>

   using STI::Utils::MixedValueType;

   STI::Utils::MixedValue measurement;
   if (!device->read(0, measurement)) {
       return;
   }

   // The same pattern applies to channel->getLastMeasurement().

   if (measurement.getType() == MixedValueType::Binary) {
       auto binary = measurement.getBinary();

       if (binary != nullptr) {
           auto totalBytes = binary->bytes();
           auto wordSize = binary->wordsize();

           if (binary->hasStream() && !binary->isMaterialized()) {
               if (!binary->materialize()) {
                   // The source was not available or the transfer failed.
                   return;
               }
           }

           char* bytes = nullptr;
           if (binary->getBytes(bytes)) {
               processBytes(bytes, totalBytes, wordSize);
           }
       }
   }

For image measurements, inspect the image metadata first.  Inline image data is
available through ``Image::getData()`` as ``BinaryData`` and follows the same
lazy materialization rules.

.. code-block:: c++

   auto measurement = channel->getLastMeasurement();

   if (measurement.getType() == MixedValueType::Image) {
       auto image = measurement.getImage();

       if (image != nullptr) {
           auto width = image->getWidth();
           auto height = image->getHeight();
           auto fileID = image->getFileID();

           std::shared_ptr<STI::Utils::BinaryData> imageData;
           if (image->getData(imageData) && imageData != nullptr) {
               if (imageData->materialize()) {
                   char* bytes = nullptr;
                   if (imageData->getBytes(bytes)) {
                       processImageBytes(bytes, imageData->bytes(), width, height);
                   }
               }
           }

           std::shared_ptr<STI::Utils::FileHolder> imageFile;
           if (image->getFile(imageFile) && imageFile != nullptr) {
               processImageFile(imageFile->getID());
           }
       }
   }

``BinaryData::getBytes()`` also materializes a lazy stream if one is attached,
so existing byte-oriented code continues to work.  Prefer calling
``materialize()`` first when the code needs to distinguish transfer failure from
normal empty data.

Code that wants to copy a payload into another storage target can call
``BinaryData::transferTo()`` with a ``BinaryDataStreamTarget``.  This streams
from either local data or a lazy source without exposing network implementation
details.

C++ device output
+++++++++++++++++

Device authors publish binary and image measurements by setting a
``MixedValue`` to the public utility objects.  No special lazy API is required
on the producing side.  When the device already has a complete file or image
payload in memory, ``makeFileResult`` and ``makeImageResult`` are the preferred
shortcuts because they also select the result storage policy.

.. code-block:: c++

   #include <algorithm>
   #include <memory>
   #include <vector>

   #include <sti/utils/BinaryData.h>
   #include <sti/utils/Image.h>
   #include <sti/utils/MixedValue.h>

   bool CameraDevice::readChannel(short channel,
                                  const STI::Utils::MixedValue& value,
                                  STI::Utils::MixedValue& data)
   {
       if (channel == 0) {
           std::vector<char> frame = camera.readRawFrame();

           auto binary = std::make_shared<STI::Utils::BinaryData>();
           char* bytes = binary->allocate<char>(frame.size());
           std::copy(frame.begin(), frame.end(), bytes);

           data.setValue(binary);
           return true;
       }

       if (channel == 1) {
           std::vector<char> frame = camera.readRawFrame();

           auto image = makeImageResult(
               frame.data(),
               frame.size(),
               "frame.raw",
               camera.width(),
               camera.height());
           if (image == nullptr) {
               return false;
           }
           image->setMetaData("encoding", STI::Utils::MixedValue("raw"));
           image->setMetaData("mode", STI::Utils::MixedValue("L"));

           data.setValue(image);
           return true;
       }

       return false;
   }

When these measurements are returned across the network by ``read()`` or become
remote channel state, the network layer sends them as lazy references.

Python client access
++++++++++++++++++++

Python clients use the same ``MixedValue`` entry points.  ``getBinary()`` and
``getImage()`` return wrapper objects that expose explicit pull and save
methods.

For a direct remote read, binary channels return ``BinaryData`` and image
channels return ``Image``.  The returned object exposes metadata before the
payload is pulled.

.. code-block:: py

   binary = device.read(0)

   print(binary.bytes(), binary.length(), binary.wordsize())
   print(binary.hasStream(), binary.isMaterialized())

   if binary.pull():
       payload = binary.getBytes()
       binary.save("results/frame.bin")

   image = device.read(1)

   print(image.getWidth(), image.getHeight(), image.getFileID())

   if image.hasData():
       data = image.getData()
       print(data.bytes(), data.hasLocalData())
       if data.pull():
           pixels = data.getBytes()

For cached channel measurements, access the ``MixedValue`` first and then pull
the embedded payload explicitly.

.. code-block:: py

   measurement = channel.getLastMeasurement()

   if measurement.getType() == stipy.MixedValueType.Binary:
       binary = measurement.getBinary()

       print(binary.bytes(), binary.length(), binary.wordsize())
       print(binary.hasStream(), binary.isMaterialized())

       if binary.pull():
           payload = binary.getBytes()
           binary.save("results/frame.bin")

For images, use ``getImage()`` and then pull the embedded binary data when the
image contains inline bytes.

.. code-block:: py

   measurement = channel.getLastMeasurement()

   if measurement.getType() == stipy.MixedValueType.Image:
       image = measurement.getImage()

       print(image.getWidth(), image.getHeight(), image.getFileID())

       if image.hasData():
           data = image.getData()
           if data.pull():
               pixels = data.getBytes()

       saved = image.save("results/frame.img")

``BinaryData.getBytes()``, ``BinaryData.save()``, ``Image.pullData()``, and
``Image.save()`` pull inline lazy data as needed.  ``Image.hasFile()`` reports
whether the image already has an accessible file holder; ``Image.getFileID()``
reports file identity metadata.  ``MixedValue.getValue()`` returns Python
``bytes`` for binary mixed values, which materializes the payload implicitly.
Use direct read return objects or ``getBinary()`` when the code needs to
inspect metadata or control when the transfer occurs.

Python device output
++++++++++++++++++++

Python device code can publish binary measurements with ``stipy.BinaryData``,
file measurements with ``makeFileResult``, and image measurements with
``makeImageResult``.

.. code-block:: py

   def readChannel(self, channel, value):
       if channel == 0:
           payload = self.camera.read_raw_frame()
           return stipy.BinaryData(payload)
       if channel == 1:
           payload = self.camera.read_raw_frame()
           return self.makeImageResult(
               payload,
               "frame.raw",
               width=10,
               height=10,
               encoding="raw",
               mode="L",
           )
       if channel == 2:
           payload = self.camera.read_raw_frame()
           return self.makeImageResult(
               payload,
               "frame.raw",
               width=10,
               height=10,
               storage="virtual",
               encoding="raw",
               mode="L",
           )
       if channel == 3:
           payload = self.camera.read_metadata()
           return self.makeFileResult(payload, "metadata.json")
       return None

``stipy.BinaryData`` expects a Python ``bytes`` object and stores it with
``wordsize() == 1``.  ``makeImageResult`` is the preferred shortcut for device
image channels because it records image metadata and chooses memory, virtual,
or local storage in one call.  ``stipy.Image`` can still be constructed from
Python ``bytes``, ``BinaryData``, ``FileHolder``, or ``FileID`` objects when
lower-level control is needed.

Shot results and persistence
++++++++++++++++++++++++++++

Live channel state is allowed to contain lazy remote references.  Completed shot
results are not.  During result collection, the server pulls lazy binary and
image measurement data and rewrites it to server-local file or image
references.  Code that reads archived ``ShotResult`` measurements should not
depend on the original producing device still being online.

For C++ persistence code that needs to copy an image into a durable holder, use
``Image::write(sourceFileServer, destinationFileHolder)``.  It handles both
file-backed images and inline ``BinaryData`` images, including lazy binary data
that must be pulled before writing.

Example map
***********

Use these examples as starting points for specific device features:

.. list-table::
   :header-rows: 1

   * - Example
     - Feature
   * - ``simpleDevice``
     - minimum ``LocalDevice`` and ``NetworkDeviceHub``
   * - ``configFile``
     - loading device and hub configuration from a file
   * - ``readWrite``
     - channel definitions, metadata, ``writeChannel``, and ``readChannel``
   * - ``fileTransfer``
     - file/image channel values, lazy payload reads, and imported ``FileID``
       read/write arguments
   * - ``attributes``
     - attribute setters, refreshers, allowed values, and metadata
   * - ``parseEvents``
     - ``RawEvent`` parsing, custom ``SynchronousEvent`` classes, parse errors
   * - ``partnerEvents``
     - event targets and partner-device timing
   * - ``listeners``
     - message receiver callbacks
   * - ``monitors``
     - manual monitors and automatic monitor updates
   * - ``tasks``
     - interval, appointment, and custom tasks
   * - ``postProcess``
     - registering post-processing targets that run analysis after a shot plays
   * - ``logging``
     - device logs and recurring log tasks
   * - ``profiles``
     - saving and loading channel and attribute state
   * - ``fileMeasurement``
     - storing file-oriented measurement data

Sequence analysis notifications
-------------------------------

Register a shot target for arbitrary per-shot analysis such as an image
mean. Register the final target separately with
``addPostProcessingSequenceTarget``. To collect results, host both targets
on the same analysis device and register the owner and analysis device
with each other using ``addPartner`` before connecting their hubs. The owner
coordinates remote waits. Keep shot reads within the callback or an
explicit retention scope. A display update holds no shot or file lease.

Subscribe before submission. A local device can use its own ID. A Jupyter
client uses the server's ID to receive relayed updates from its devices.

.. code-block:: py

    from queue import Queue
    import stipy as sti

    updates = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequenceAnalysisUpdate, device.getID(),
        "analysis display", updates.put)

Each notification carries ``owner``, ``seqid``, ``requestId``, ``targetName``,
``finished``, ``total``, ``run``, ``collection``, ``analysis``, ``results`` and
``errorMessage``. Use the owner including target server, sequence timestamp
and job source, and stable request ID together. Retain terminal state over
delayed progress and duplicate deliveries. The owner sends acquisition counts
independently of the optional target hook. The coordinating manager reports
waits, final dispatch and the result. A failed or canceled run can still
produce useful analysis. Collection cancellation skips the pending callback
and reports failure. The original ``PostProcessingComplete`` shot messages and
local ``SequencePostProcessingComplete`` listeners continue independently.

For device-specific views subscribe to ``DeviceMessageType.AnalysisPreview``.
The scheduler stamps each admitted sequence and each accepted play at the
owner. All ROI keys for one play share its order. Late declarations retain
the sequence order. Compare orders only within the same owner, manager
incarnation and target kind. Request IDs distinguish invocations within
a run and can repeat in the next run.

``AnalysisPreviewMessage`` contains ``state`` (the display fields above),
``route`` (cursor, destination and diagnostic), optional ``shot`` and
``key``, and the shot request ``ordinal``. Use ``shot`` when present,
including the parse and play sources, both timestamps and the sequence
entry index and repeat if applicable. Ignore the sequence fields in
``state`` for a shot. The executing manager publishes shot completions.
The coordinator checks the remote executor and publishes the final
sequence outcome once. A route error can occur before execution.
Preview validation leaves callback dispatch unchanged.

V5 adds preview messages, admission metadata, owner cursors and executor
confirmation. It preserves earlier shot and sequence record layouts.
An older partner may execute work without a routable preview. Never
reconstruct destinations from legacy messages or the relay trace.

Use matching core builds on the client, server and participating devices.
V4 submissions carry timing-file or attached declarations to the scheduler.
Ordinary shots and plans without declarations use the existing operations.
A legacy scheduler cannot accept a V4 submission. The V3 partner protocol
alone does not provide the Jupyter display. An older STIPy without the new
message type skips the display listener. See the simulated walkthrough in
:doc:`stipy` for waits, partial results and the Jupyter controls.

Local sequence completion
-------------------------

The scheduler that accepts a sequence emits one completed-list job update
when the run is sealed and all accepted parse and play jobs have returned.
Playback includes the owner's synchronous save attempt. Asynchronous shot
analysis may still be running. A sequence status of ``Completed`` means
the run has settled, even if every parse failed. Explicit cancellation
ends with ``Canceled`` after outstanding work drains.

Mixed ``getJobIDs`` sets group parses, plays and sequences in that order,
using each type's ID order within its group. In normal mode the scheduler
selects the next sequence by its oldest queued entry submission, breaking
ties by job ID. Play priority still follows parse ID then play submission
time. Use ``getJob`` for parse and play IDs and ``getSequenceResult`` for
sequence results. While the parse is registered, playback and cancellation
use its stored sequence entry even when given a ``ParseID`` reconstructed
from its string. Reconstructing the ID does not reopen a closed sequence.

Engine conflict policies can query the job lists during conflict and
unload checks. A conflict check may run again if jobs change during the
call. Return promptly so the scheduler can continue assigning work.

* A fixed plan includes every submitted table entry, including repeats.
  ``repeats`` counts extra runs and defaults to zero (one run). It is
  metadata only. Supply each (index, repeat) row explicitly.
  It finishes automatically when every row has a terminal outcome. If the
  producer omits plays, call ``closeSequence`` to mark those rows skipped.
* An open plan accepts additional entries until close or cancellation.
  The first append to an empty plan uses index zero. Submit the intended
  plays before closing. Closing rejects further submissions and lets queued
  work finish. Canceling stops active work and cancels unstarted rows.
* A parse job can be ``Running`` during dependency discovery. If canceled
  before the engine starts parsing, the worker skips the device parser.
  The scheduler waits for the worker to return and records ``Canceled``
  with no shot save attempt. This also applies if you withdraw the parse
  with ``cancelJob`` after the engine reaches ``Parsed`` while the job is
  still ``Running``. Only that row is canceled. Earlier discovery or
  parser errors remain failures. Withdrawing a queued or running parse
  directly on a participating local device cancels the row without a shot
  save, even if that device has already sent a successful parse message.
  The owner waits for local workers to settle before allowing playback.
* For each parse or play, local devices share the first error or cancellation.
  If a target records an error before cancellation, the row keeps
  ``ParseFailed`` or ``PlayFailed`` even when the completion message arrives
  after cancellation. If cancellation comes first, a later target error
  leaves the row ``Canceled``. The save outcome is recorded separately.
* A play job can be ``Running`` while its engine is still ``Parsed``.
  If cancellation wins before playback preparation, the worker returns
  without running events or saving a shot. The row records ``Canceled``
  and ``NotAttempted``, even if it already has a shot ID. Canceling only
  the running play leaves the sequence itself uncanceled.
  If cancellation interrupts playback, the worker waits for local
  measurement collection to return before saving or finalizing. A canceled
  run can still contain a successfully saved shot. The scheduler captures
  shot configuration and root overrides before admission so shot getters
  can query job and sequence status.
  The scheduler delivers job updates in transition order outside the job
  lock. A dispatcher can query job lists during delivery. The live lists
  may already reflect a later transition. Queued and running updates carry
  message counts from admission. Completed and archived updates include
  the worker's final counts. The scheduler releases evicted jobs outside
  its lock, so a shot destructor can query the completed list.
* In the owner's local C++ process, fetch a fresh ``SequenceResult`` with
  ``PersistenceManager::getSequenceResult`` after the update. Check
  ``finalized``. The returned copy is independent of the cached snapshot.
  Iterate ``outcomes`` in repeat then index order. Use that same key for
  ``sequence->sequenceTable`` (scan overrides), ``status`` and optional
  ``shots``. Each outcome records ``execution``, ``reason``, ``save`` and
  ``saveReason``. Use a distinct full index for each play.

If a queued play is canceled while parsing is still in progress, a parse
failure takes precedence over the skipped play. A successful parse in that
case leaves the row skipped. Canceling a sequence while a parse error is
being saved preserves the failed row and its diagnostic. Aborting an
active parse before it fails leaves that row canceled. The scheduler waits
for the diagnostic write to return before finalizing. Saving an earlier
live result cannot replace a cached final snapshot.

For local sequence entries, stopping an engine can leave a target device
parsing or collecting measurements. The owner waits for those local jobs
to settle before saving the shot or publishing the final result. Remote
devices retain their existing message timeouts. A target playback error
can produce ``PlayFailed`` with ``Saved`` when the owner successfully
writes a complete record of the failed shot. Withdrawing a queued or
starting local target play before ``PlayReady`` wakes the owner and
cancels that entry without canceling the sequence. An earlier playback
error still takes precedence.

If a local target cannot buffer its data, the owner still attempts its
write. A successful write then reports ``Partial`` with the first target
save failure in ``saveReason``. A failed owner write reports ``Failed``.
Neither storage failure changes the playback outcome.

The scheduler copies scan overrides at submission and on each final read,
including values nested in vectors. Read local binary coordinates with
``getBytes()``, ``length()`` and ``wordsize()``. The snapshot stores bytes
without the original C++ pointer type. Image overrides and binary inputs
requiring a stream fetch return ``Canceled`` on submission. An open scan
retains its previous entries when an append is rejected.

An assigned shot ID or a legacy sequence XML entry can exist before a shot
write succeeds. ``Saved`` records a successful owner write with a complete
device record. ``Partial`` indicates an incomplete record after a successful
write. ``Failed`` reports a rejected or throwing save. ``NotAttempted``
covers entries without a save. Always check shot retrieval separately.
Repository eviction, missing files or unreachable devices can prevent a
later read. Final snapshots are bounded by the local sequence buffer size.
Legacy XML and remote transport do not carry this additional metadata.

See ``examples/cpp/sequence/finalResult.cpp`` for a simulated canceled scan.
