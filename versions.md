# STI3 Versions

This file records the versioning policy for STI3 and a short release history.
The source of truth for the package version used by CMake, conda, and the
library build is `sti3_version.json`.

## Versioning Policy

STI3 uses versions in the form:

```text
3.feature.patch
```

The leading `3` is the STI generation and compatibility line. It is similar to
the "Python 3" line: normal STI3 releases should keep the `3` prefix unless a
future STI4 generation is intentionally created.

Use the second number for user-visible feature releases:

```text
3.1.0
3.2.0
3.3.0
```

Increment the patch number for fixes that do not add a new public capability:

```text
3.1.1
3.1.2
```

Use the conda `build_number` for packaging rebuilds of the same source version.
When the source version changes, reset `build_number` to `0`.

Examples:

* `3.1.0`, build `0`: first package for a new STI3 feature release.
* `3.1.0`, build `1`: rebuilt package for the same source version, such as a
  packaging metadata fix.
* `3.1.1`, build `0`: source change containing bug fixes only.
* `3.2.0`, build `0`: source change adding another user-facing feature.

Each conda package uploaded to the cloud should have a unique version/build
combination. For source-code changes, prefer changing the version number rather
than only incrementing the conda build number.

## Release History

### 3.8.0 - Sequence analysis and server restart recovery

Features:

* Run a post-processing callback once per sequence after playback and saving
  finish. Collect shot results in sequence order, including playback and
  save outcomes for each entry.
* Track playback progress separately from the status of individual shot
  callbacks and final sequence analysis.
* Route sequence analysis through partner devices and load shot data on
  demand. Keep the inputs available until the last reader finishes.
* Limit the number of queued analysis requests, report stalled data fetches
  and callbacks, and let callbacks respond to cancellation requests.
* Run Python analysis in a separate process when a callback needs an
  enforceable execution timeout.
* Register short-lived clients as transient hubs to avoid accumulating
  persistent naming-service entries. Updated Python clients can reconnect
  after a server restart and submit new work without replaying interrupted jobs.

Fixes:

* Preserve grouped variable overrides when building shots and expanding
  sequence rows.
* Use system time zone data for scheduling without requiring a download
  in the user's home directory.

Documentation, examples, and tests:

* Demonstrate sequence analysis with a three-point atom scan, isolated
  image processing, and transient client registration.
* Add regression tests for cancellation, delayed results, partner devices,
  and recovery after a server restart.

### 3.7.5 - Partner event target availability (in progress)

Fixes:

* Keep shots playable when an event-generating partner is missing but no events
  are generated for that partner during the shot. Continue warning about the
  missing declaration, and mark the shot abstract only when concrete partner
  events cannot be parsed by an available target.
* Propagate unresolved downstream partner events to the owning engine so its
  parse job records the concrete missing target and reliably blocks playback.

Tests:

* Add regression coverage for missing partner declarations both with and
  without generated partner events.

### 3.7.4 - In progress

Features:

* Add context-managed `Device.upload_file()` and `Device.upload_data()` helpers
  that import local files or bytes-like in-memory payloads into a target
  device's persistence storage while hiding the source holder, file server,
  transfer, and `FileID` setup.

Fixes:

* Preserve `Image` results returned by `Device::read()`, including Images nested
  in vectors, by retaining local payloads and transporting file-backed Images
  through lazy binary streams.
* Allow synchronous reads and writes to wait for the engine ticket instead of
  failing after one second, so long camera exposures and image encoding can
  complete normally.
* Report failed device reads and writes, missing measurement results, and
  incorrect measurement types as EventEngine play errors retained in the shot
  result. Keep device logging as a fallback when no engine message is available.

Documentation, examples, and tests:

* Demonstrate file and in-memory uploads in the `fileTransfer` example, including
  converting a NumPy array through `PILImage.fromarray()` into an `STI_Image`
  that is transferred directly as an Image channel argument.
* Add local and remote-device coverage for upload lifecycle, target storage,
  cleanup, argument validation, and bytes-like payload handling.
* Add regression coverage for local and remote Image read results, lazy binary
  transfer, long-running measurements, device read/write failures, and missing
  measurement results.

### 3.7.3 - Consistent legacy sequence XML entries (in progress)

Fixes:

* Keep one legacy sequence `<experiment>` entry per sequence index and count
  unique entries so completed closed sequences report matching `current` and
  `expected` values.
* Include both parse and experiment XML links for completed shots. Record failed
  parses as `Canceled` with their parse XML link and without an experiment XML
  link.

Tests:

* Add regression coverage for completed and canceled sequence entries, their XML
  links, unique-entry updates, and matching closed-sequence counters.

### 3.7.2 - Sequence XML preservation hot fix (in progress)

Fixes:

* Prevent repeated legacy sequence saves from rebuilding and truncating an
  existing sequence XML file after its live XML builder is evicted.
* Retain five live legacy sequence XML builders to match the persistence
  manager's default five-entry sequence buffer.

Tests:

* Add regression coverage that fills the live builder cache, evicts the first
  sequence with a sixth sequence, and verifies that re-saving the first sequence
  leaves its completed-shot XML unchanged.

### 3.7.1 - Remote measurement result collection (in progress)

Fixes:

* Restore collection of measurements from owned and dependent network devices
  when their measurement source uses a `CompositeFileServer`.
* Add a generic, owning network adapter that exposes any device-library
  `FileServer` through the existing CORBA file-server servant without adding
  CORBA dependencies to `stidevice` or introducing an intermediate payload
  copy.

Tests:

* Add network regression coverage that transfers a composite measurement source
  through `RemoteResultsCollector` and resolves a file from its fallback server.

### 3.7.0 - Attribute refresh groups, image transfer, and playback robustness (in progress)

Feature release combining coordinated attribute refresh transactions, STIPy
image-transfer helpers, and event-engine playback and measurement-transfer
robustness improvements.

#### Attribute refresh groups

Features:

* Add `LocalDevice::addAttributeRefreshGroup(...)` so setting or explicitly
  refreshing any member refreshes the transitively connected group once after
  the initiating setter completes.
* Deduplicate overlapping or cyclic group membership, continue through
  individual refresher failures or missing keys, and return aggregate success.
* Preserve changed-only update behavior while batching all changed group members
  into `AttributeUpdateMessage::attributes`.
* Expose refresh-group registration through STIPy
  `LocalDevice.addAttributeRefreshGroup(...)`.

Fixes:

* Preserve the initiating attribute's pre-set cached value during grouped setter
  transactions so a successful changed setter emits its own attribute update
  alongside changed peers.

Documentation and examples:

* Document refresh-group driver usage, transaction semantics, update batching,
  and the distinction from `::` UI grouping.
* Extend the C++ and Python attribute examples with grouped Width, Height, and
  derived PixelCount attributes.

Tests:

* Add LocalAttributeManager coverage for normal groups, cycles and
  deduplication, transitive overlaps, unchanged values, failures, missing keys,
  setters, explicit refreshes, and complete multi-member update messages.
* Add network conversion coverage confirming every batched attribute update
  survives the CORBA round trip.

#### Event engine playback robustness

Playback and measurement-transfer robustness fixes driven by camera-device
commissioning:

* Measurement-aware PlayComplete wait: after the `PlayComplete Grace ms`
  deadline expires, the job owner keeps waiting -- bounded by the new
  `Max Measurement Grace ms` key (default 60000; 0 restores strict behavior),
  polling every `Measurement Poll ms` (default 1000) -- as long as the pending
  owned devices are verifiably still Playing. Devices that die, error, or hang
  are still cancelled promptly; devices legitimately collecting measurement
  data (camera readout/encoding) no longer trip the grace timeout.
* Device play errors now tear down cleanly: when the play loop exits early on
  an error or stop, the engine stops its remaining events before joining the
  measurement thread. Previously an unplayed event left the measurement thread
  blocked forever in `waitForPlayComplete`, wedging the engine in the Error
  state and blocking subsequent play RPCs. Regression test added.
* Flaky test fix: three cancel-path tests used an immediate
  `findCompletedPlayJob` lookup and raced the asynchronous completed-jobs
  update; they now use the bounded-retry wait helper.
* Configuration/documentation: `giopMaxMsgSize` documented and raised to 128 MB
  in the example server ini and the stipy hub defaults (omniORB's 2 MB default
  silently breaks large measurement payloads such as full-frame camera images).
* docs: `docs/notes/test-suite-known-issues.md` records pre-existing
  intermittent test-suite issues (LocalLogManager teardown hang, rapid-async
  write race) with reproduction recipes.

#### STIPy image transfer helpers

Python and examples:

* Add `Image.to_bytes(...)`, `Image.to_file(...)`, and a context-aware
  `Image.to_pil(...)` path that can transfer FileID-backed images through the
  device/server persistence manager before decoding with Pillow.
* Keep `Image.to_pil(...)` memory-backed by default through a Python-owned
  `VirtualFileHolder`, with an explicit disk-backed path available through
  `Image.to_file(...)` or `Image.to_pil(..., storage="file")`.
* Add a minimal `examples/python/readWrite/image_read.ipynb` notebook showing
  the one-line Pillow path and the simple local-file transfer path.

Device file/image results:

* Add `LocalDevice::makeFileResult(...)` and `LocalDevice::makeImageResult(...)`
  helpers, with STIPy bindings, so device implementations can intentionally
  return memory-backed, virtual-file-backed, or local-file-backed file/image
  measurements.
* Default image-result helper storage to BinaryData in memory, while virtual
  file results created during `read()` are tracked per channel so the next
  successful read removes the previous helper-owned virtual payload.
* Let result collection fall back from a measurement-attached virtual file
  server to the device persistence file server, so virtual files returned from
  `readChannel()` can transfer correctly during parse/play collection.
* Clean up file-backed image sources after result transfer and include images
  when deleting files for transient `ShotResult` eviction.

### 3.6.2 - Topology-change cleanup for stale device refs

Patch release for clearing stale non-persistent client device references without
re-enabling periodic device refresh.

Fixes:

* Trigger stale device-reference cleanup after successful hub topology changes,
  including new hub connections and target-hub reconnections, while keeping the
  periodic `localHub->refresh()` path disabled for live debugging sessions.
* Return Python `None` from `DeviceCollection.get(...)` when the collection
  lookup misses or yields a null device, avoiding placeholder `/0/` `DeviceID`
  wrappers and noisy invalid-ID logs.
* Stop the STIPy Python sequence run loop from submitting more parse/play jobs
  after `cancelSequence(...)` makes the scheduler sequence status terminal; the
  loop now checks sequence liveness before each parse and again before play.

Tests:

* Add NetworkDeviceHub coverage for topology-change cleanup and a regression
  that periodic maintenance does not refresh local devices.
* Add Python wrapper coverage for `DeviceCollection.get(...)` returning `None`
  for a missing device.
* Add Python sequence-run regression coverage for cancellation during parse and
  play, including terminal `Canceled` and `Completed` sequence statuses.

### 3.6.1 - NameService maintenance and reconnect hardening

Patch release for long-running network stability testing.

Fixes:

* Make NameService discovery read-only; ordinary scans no longer probe object
  references with `_non_existent()` or prune bindings as a side effect.
* Add periodic self-rebind for hub references so each hub can restore its root
  binding and connected-peer child bindings if another node accidentally removes
  them.
* Add opt-in conservative NameService pruning, intended for server hubs, scoped
  to the owning hub's incoming subtree and gated by repeated failed liveness
  checks over a suspect interval.
* Start the ORB before hub reconnect recovery in `NetworkDeviceHub::run()` so a
  restarting hub can answer peer calls while it reconnects previous children and
  target hubs.

### 3.6.0 - Post-processing, file import, and partner metadata

Feature release bundling several user-facing additions: asynchronous post-shot
post-processing (a device can run analysis code after a shot plays without
blocking the parsing or playback of later shots), caller-owned file import into
device channels that accept `MixedValueType::File` values, declared
partner-device metadata, and tracked task execution with last-run timestamps.

Features:

* Add a `PostProcessingManager` device subsystem, with a
  `LocalPostProcessingManager` that runs registered analysis targets on a single
  per-device background worker thread (started lazily on the first target).
* Add `LocalDevice::addPostProcessingTarget()` for registering named targets and
  their callbacks, and `Device::getPostProcessingManager()` so local and remote
  device references can reach a device's targets.
* Have `addPostProcessingTarget()` return a chainable `PostProcessingTargetBuilder`
  (LocalChannel-style) whose `addOption(name, description)` calls declare the
  options a target accepts; the hints are author-supplied documentation surfaced by
  `getPostProcessingTargets()` (now reported as `PostProcessingTargetInfo` objects
  carrying a `PostProcessingOptionInfo` list, over the network too). Target
  registration is local-only and no longer part of the abstract
  `PostProcessingManager` interface.
* Add the `PostProcessTarget` and `PostProcessRequest` engine types and a
  non-hard-timed post-processing request side-list on `RawEventGroup`, parallel
  to (not part of) the hard-timed event table.
* Resolve post-processing targets during parsing and add them to the shot's
  dependency tree (a second, additive `getDependants` pass over the side-list, on
  the same tree the hard-timed event targets use). A target that cannot be found
  produces a non-fatal "Missing post-processing target" parse warning and is
  skipped, instead of making the shot abstract and blocking playback.
* Store the resolved requests on the job owner's `LocalEventEngine` (not on the
  scheduler) and dispatch them at the end of that engine's play, after the shot
  result is persisted, off the play-critical handshake.
* Route dispatch along the dependency tree (`distributePostProcessing`): requests
  for the owner or its directly-owned devices are delivered immediately; the rest
  are forwarded, as per-branch sublists, to the owned branch that leads to each
  target, repeating at each hop to arbitrary depth. This reaches analysis devices
  nested behind sub-servers, which the original owner-collection-only dispatch
  could not.
* Pull the shot's `ShotResult` on the target's worker thread (resolving the owner
  device's `PersistenceManager`, self or a partner reference) and hand it to the
  callback, whose signature is now `MetaData(const shared_ptr<ShotResult>&, const
  MetaData&)`. Two distinct `Failed` completion messages separate "owner not
  reachable (declare it with `addPartner`)" from "shot result not found on owner".
* Broadcast a `PostProcessingCompleteMessage` with the results, or an error
  message when the routine raises or the result is unavailable, so other devices
  and clients can subscribe to completed analyses.
* Add `PersistenceManager::importFile(...)` and `ImportedFile` handles for
  eagerly copying files from a source `FileServer` into the target device's
  persistence namespace.
* Support temporary disk imports by default, using the target persistence
  manager's temporary directory, and virtual imports backed by the target virtual
  file server.
* Add import collision policies for unique names, fail-if-exists, and replace.
* Add handle-scoped import lifetime cleanup through `ImportedFile::close()`
  and the STIPy context manager.
* Add a target-side import size limit, configured as
  `PersistenceManager.importMaxBytes` and defaulting to 10 MB.
* Extend CORBA, remote persistence managers, and STIPy bindings so remote
  callers can import a file and pass the returned target-side `FileID` to
  `device.read()` or `device.write()`.
* Add `Device::getPartnerDevices()` and Python `device.getPartnerDevices()` to
  expose each device's declared partner list, including partner `DeviceID`,
  aliases registered through `addPartner(...)`, and whether the partner is an
  event target. The same composite partner metadata is available over the
  network API.
* Add tracked task execution through C++ and Python `Task.runNow()`, with
  optional last-run timestamps exposed through `Task.hasLastRunTime()`,
  `Task.getLastRunTime()`, and `TaskManager.getTaskLastRunTime(...)`.
  Last-run state is recorded only after successful task runs and is not persisted
  in local task XML.
* Carry typed optional `TimeStamp` values in task run updates and network task
  snapshots, including optional `TaskUpdateMessage.timestamp` support and live
  remote task last-run lookups.

Network:

* Carry the post-processing request side-list across CORBA in the
  `TRawEventGroup` structure and `Convert_RawEventGroup` conversion.
* Add a `TPostProcessingManager` interface and a
  `TDevice::getPostProcessingManager()` accessor, a `RemotePostProcessingManager`
  proxy, and a `TPostProcessingManager_i` servant.
* Add a `distributePostProcessing` RPC on `TEventEngineScheduler` (with
  `RemoteEventEngineScheduler` marshalling and `TEventEngineScheduler_i` servant)
  so the tree-routed dispatch forwards per-branch request sublists, plus the
  dependency tree, to a branch device's scheduler at each hop.
* Add a `TPostProcessingCompleteMessage` structure and device-message conversion
  so completion messages relay over the network.

Python and examples:

* Add `postTarget()` and `postProcess()` STIPy helpers for declaring
  post-processing requests in timing files, with global, shot, and group forms,
  a dictionary of options, and no time argument.
* Add `LocalDevice.addPostProcessingTarget()` for registering targets backed by a
  Python callable, and `Device.getPostProcessingTargets()` for discovering the
  targets a local or connected device offers. The callable now receives the pulled
  `ShotResult` (`def fit(shot_result, options): ...`) instead of a `ShotID`.
  Registration returns a chainable builder (`.addOption(name, description)`), and
  discovery returns `PostProcessingTargetInfo` objects exposing `.name`,
  `.description`, and `.options`.
* Wrap `PostProcessTarget` and `PostProcessRequest`, and expose
  `RawEventGroup.postProcessRequests()` for inspecting a shot's requests.
* Update the committed C++ and Python `postProcess` example devices to the pulled
  `ShotResult` callback, dropping the manual `getPersistenceManager()`/
  `getShotResult()` lookup (and noting `addPartner(owner)` for cross-device
  analysis).
* Add Python fileTransfer notebooks that demonstrate lazy image reads and
  importing a caller-owned file before passing the imported `FileID` to example
  channels.
* Add C++ and Python fileTransfer example devices with file, binary, image,
  virtual-file, and imported `FileID` channels.

Fixes:

* Fix the templated `MetaData::addMetaData<T>` overload to store the converted
  value instead of reinterpreting the original argument, avoiding a spurious
  "Unsupported type" message and incorrect storage for non-`MixedValue` values.

Documentation:

* Document the post-processing manager and target registration in the device
  library guide, and the `postTarget()`/`postProcess()` and discovery API in the
  STIPy guide.
* Document the file argument import workflow for `device.read()` and
  `device.write()`.

Tests:

* Add C++ coverage for `PostProcessTarget`, `LocalPostProcessingManager` success,
  exception, and the two abort paths (owner unreachable / shot result not found,
  each driven through a backing `PersistenceManager` that returns a `ShotResult`),
  and event-engine integration covering a resolvable target, a two-level hierarchy
  where the analysis device is reachable only via a sub-server, the dependency
  tree extended with post-process-only nodes, a missing target warning that still
  plays, and a regression that a missing hard-timed device still hard-errors.
* Add network conversion round-trip coverage for the post-processing request
  side-list, the completion message, and the target-info option hints.
* Add C++ coverage for the `addOption` builder (chaining, option order, blank
  descriptions, and that re-registering a target name resets its hints).
* Add C++ coverage for disk temporary imports, repeated imports with the same
  source ID, import size limits, and virtual import cleanup.

### 3.5.5 - File-backed makeshot performance

Patch release for a performance regression in file-backed STIPy shot creation.

Fixes:

* Avoid scanning every loaded Python module after every import during
  file-backed `stipy.makeshot(...)` and `server.makeshot(...)` execution.
  Import cleanup now removes stale timing modules at context entry and checks
  only modules added during the shot at context exit.
* Cache protected import roots within each file-backed shot isolation context so
  module path classification avoids repeated environment-root resolution.
* Build STIPy stack traces by walking Python frames directly instead of using
  `inspect.stack()` and `inspect.getframeinfo()` for every variable, event, and
  measurement call in a timing file.
* Avoid resolved path classification for protected Python environment modules
  during file-backed import cleanup, keeping `makeshot()` latency stable in
  Jupyter kernels with many loaded modules.

Tests:

* Add regression coverage that verifies file-backed import tracking does not
  scale as a full `sys.modules` scan per import.
* Add regression coverage that fails if file-backed `makeshot()` returns to the
  expensive `inspect.stack()` path.
* Add regression coverage for protected-module classification without resolved
  path scans.

### 3.5.4 - STIPy makeshot fixes

Patch release for deterministic file-backed shot generation and clearer STIPy
variable declaration errors.

Fixes:

* Isolate imports for file-backed `stipy.makeshot(...)` and
  `server.makeshot(...)` calls so helper timing modules are re-executed for each
  shot instead of being reused from `sys.modules`.
* Pick up edited helper timing files on the next file-backed `makeshot()` call
  without restarting Python.
* Execute submitted timing files under private module names and remove timing
  modules from `sys.modules` after shot creation so timing-file globals do not
  leak into later shots or the caller's namespace.
* Raise a Python `ValueError` when `setvar(...)` declares the same variable name
  more than once in a shot, instead of silently keeping the first value.
* Preserve the intended `makeshot(..., vars={...})` override behavior for the
  first `setvar(...)` declaration of an overridden variable.

Python API:

* Add the optional `import_roots` keyword for file-backed local and server
  `makeshot()` calls so helper timing modules outside the submitted file's
  directory can be refreshed with the shot.

Documentation:

* Document file-backed `makeshot()` import isolation and `import_roots` usage.
* Add design notes for the STIPy file-backed import isolation behavior.

Tests:

* Add STIPy integration coverage for repeated file-backed shots, edited helper
  modules, stale pre-imported helpers, timing-module cleanup, private main-file
  globals, extra import roots, and server-backed file shots.
* Add STIPy regression coverage for duplicate `setvar(...)` declarations and
  preserved variable override behavior.

### 3.5.3 - Python image helpers and Windows build fixes

Patch release for constructing, inspecting, and round-tripping STIPy images from
Python, and for restoring the Windows build after recent scheduler and network
conversion changes.

Python and examples:

* Export `STI_Image` from `stipy` star imports as the preferred Python image
  alias, while avoiding a collision with Pillow's `Image` symbol.
* Add `STI_Image.from_file()`, `STI_Image.from_path()`, and
  `STI_Image.from_pil()` helpers for constructing STIPy images from Python files
  and Pillow images.
* Add `STI_Image.to_pil()` for converting readable STIPy image payloads back to
  Pillow images when Pillow is installed.
* Expose Python image metadata helpers and preserve source, storage, format, and
  encoding metadata on constructed images.
* Extend the Python `readWrite` example and notebooks with STIPy image
  construction and round-trip examples.

Fixes:

* Avoid Windows `min`/`max` macro expansion when clamping CORBA sequence
  lengths in network conversion.
* Keep event-engine implementation headers out of `LocalEventEngineScheduler.h`
  so `STIServer` does not require private Boost.Graph include paths.
* Make `LocalEventEngineFactory.h` include the concrete engine type it
  constructs instead of relying on scheduler-header transitive includes.
* Preserve arbitrary Python bytes exactly when creating `BinaryData` from
  `bytes`, including payloads with embedded null bytes.
* Initialize default image dimensions consistently and preserve the complete
  `FileID` when constructing images from file holders.

Tests:

* Add STIPy integration coverage for `STI_Image` exports, file-backed image
  construction, file-holder-backed image IDs, Pillow construction, and Pillow
  round-trip conversion.

### 3.5.2 - Add-node network refresh

Patch release for pruning stale device references opportunistically when new
devices join a hub.

Fixes:

* Refresh the LocalHub network after a successful `addNode()` distribution so
  dead device references are removed without requiring a manual refresh call or
  a periodic device-ping task.

Tests:

* Add LocalDeviceHub coverage for add-node-triggered network refresh and stale
  reference cleanup across connected hubs.

### 3.5.1 - File-backed payload materialization

Patch release for materializing lazy file-backed payloads from Python clients
and avoiding process-working-directory files for generated read measurements.

Features:

* Expose `PersistenceManager.getFileServer()` through STIPy so Python clients
  can transfer `FileID`-backed payloads through the device file server.
* Add virtual file transfer support to the public file-server path, including
  Python access to virtual file holders and virtual file servers.
* Add `PersistenceManager.getBasePath()` and `getTemporaryPath()` to the C++,
  CORBA, remote persistence, and STIPy APIs.
* Back `getTemporaryPath()` with the transient repository cache directory so
  device read methods can create temporary file-backed measurements without
  polluting the device base path.
* Extend the Python `readWrite` example with file-backed image, plain file,
  plain binary, and virtual-file measurement channels.
* Update the lazy image notebook with file-backed image and virtual file
  transfer examples.

Fixes:

* Materialize FileID-backed images through the exposed file server instead of
  requiring inline image data or a cached `FileHolder`.
* Preserve lazy `BinaryData` stream ownership during network conversion so
  remote binary reads do not crash the server process.
* Return failure from unsupported remote `FileServer.addFile()` calls and make
  file-server add semantics explicit through the abstract interface.

Tests:

* Add C++ coverage for local and virtual file-server registration, transfer,
  image file-server writes, and measurement file handling.
* Add STIPy integration coverage for file-backed image reads, virtual file
  transfer, temporary path access, remote persistence paths, and binary channel
  reads through an STIServer proxy.
* Add network conversion regression coverage for lazy binary and image payload
  ownership.

### 3.5.0 - Lazy channel measurement payloads

Feature release for live channel measurement state, lazy transfer of heavy
channel payloads, Python image access, and scheduler/network reliability
improvements.

Features:

* Add channel `lastMeasurement` state to the C++ channel API, device update
  messages, remote channel snapshots, remote channel caches, and STIPy channel
  wrappers.
* Send heavy `BinaryData` and binary-backed `Image` channel measurements as
  lazy stream-backed references in channel update messages and channel
  snapshots.
* Preserve `BinaryData` metadata for stream-backed payloads, including element
  length, total byte count, and word size, before the bytes are materialized.
* Add public `BinaryData` stream-query and materialization APIs so clients can
  inspect lightweight metadata and explicitly pull binary bytes when needed.
* Return heavy `BinaryData` and binary-backed `Image` read results as lazy
  references so clients can inspect size metadata before pulling bytes.
* Pull lazy binary and image measurements during local shot-result collection so
  completed `ShotResult` measurements reference server-local archived data.
* Add `Normal` and `Interleaved` sequence scheduling modes, including the
  `EventScheduler` `Sequence Mode` server configuration option.

Python and examples:

* Expose explicit STIPy accessors for binary and image mixed values, including
  `getBinary()`, `getImage()`, `BinaryData.pull()`, `BinaryData.getBytes()`,
  and save helpers.
* Return `BinaryData` and `Image` wrapper objects from direct STIPy reads so
  Python clients can inspect lazy metadata before pulling payload bytes.
* Support constructing STIPy `BinaryData` from Python bytes and `Image` from
  bytes, `BinaryData`, `FileHolder`, or `FileID`.
* Add `FileHolder.writeBytes()` for Python device code that creates file-backed
  measurements.
* Extend the C++ and Python `readWrite` examples with 10 by 10 random image
  input channels backed by `BinaryData` and `FileHolder`.
* Add a Python notebook for reading the new image channels and materializing
  lazy image data on demand.

Fixes:

* Fix binary stream conversion so successful eager stream transfer reports
  success and preserves `wordsize`.
* Keep rapid log entries on separate output lines.
* Resynchronize hub nodes when network devices reconnect.
* Remove the unreleased public `ChannelState.h` header in favor of the channel
  API and network-owned conversion details.

Documentation:

* Document lazy binary and image payload behavior for C++ and Python device
  clients.
* Add planning notes for channel `lastMeasurement` state and heavy channel
  measurement streaming.

Tests:

* Add focused C++ coverage for binary stream conversion, lazy binary metadata,
  lazy image writes, channel update and snapshot conversion, remote channel
  cache behavior, and shot-result archival of lazy payloads.
* Add STIPy runtime coverage for explicitly pulling lazy binary channel
  measurements.
* Add scheduler tests for sequence scheduling modes and logger tests for rapid
  log-entry formatting.
* Add partner distribution reconnect integration coverage and mark the covered
  reconnect cases as passing.

### 3.4.2 - Configured device metadata

Patch release for allowing device metadata to be configured without recompiling
device code.

Features:

* Add an optional `Metadata` configuration section for `LocalDevice`.
* Apply configured `Color`, `Description`, and `Help` entries through the
  existing `LocalDevice` metadata helper methods.
* Store arbitrary key-value pairs from the `Metadata` section as device
  metadata.
* Support nested metadata sections when constructing a device from a sectioned
  config, such as `DeviceName.Metadata`.

Tests:

* Add regression coverage for direct and sectioned device metadata config.

### 3.4.1 - Result job ownership

Patch release for recording which device acted as the server for parse and play
jobs without opening a new feature-release line.

Features:

* Add `jobOwner` to `ParseResult` and `ShotResult` so saved and returned
  results identify the `DeviceID` that owned the parse or play job.
* Populate result job ownership from the `EventEngineJob` running in the local
  event engine.
* Transport result job ownership through the CORBA `TParseResult` and
  `TShotResult` API structures.
* Expose `ParseResult.jobOwner` and `ShotResult.jobOwner` through STIPy.
* Include shot job ownership in legacy experiment XML output and reload it when
  reading legacy XML.

Compatibility:

* Keep older serialized parse and shot result XML readable when the `jobOwner`
  field is absent.

Tests:

* Add regression coverage for scheduler-generated result ownership,
  serialized-result round trips, backward-compatible result loading, and network
  conversion round trips.

### 3.4.0 - Device metadata support

Feature release for attaching metadata directly to STI devices.

Features:

* Add `Device::getMetaData()` and keyed `Device::getMetaData()` accessors for
  device-level metadata.
* Store device metadata on `LocalDevice` using the existing `MetaData` utility,
  including helper methods for color, description, and help text.
* Transport device metadata through the CORBA device interface so remote devices
  can expose the same metadata as local devices.
* Expose device metadata access and local-device metadata registration through
  STIPy.

Tests:

* Add regression coverage for `LocalDevice` metadata storage and retrieval.
* Update test device stubs for the expanded `Device` API.

### 3.3.0 - Robust event-engine playback

Feature release for making event-engine playback recover cleanly when required
devices disappear or stop responding after parse.

Features:

* Add configurable playback wait settings in the `EngineManager` config section:
  `PlayReady Timeout ms`, `Trigger Timeout ms`, and `PlayComplete Grace ms`.
* Apply configured playback wait values to local event engines created by the
  scheduler, including engines recreated after a factory replacement.

Fixes:

* Validate owned target engines immediately before play so parsed shots are
  canceled if a required device is missing or no longer parsed.
* Bound server waits for owned-device `PlayReady`, trigger arming, and
  `PlayComplete` messages so playback jobs do not hang indefinitely.
* Report timeout failures as stable play errors with the affected device IDs and
  observed engine states.
* Stop the owned-device subtree when a child times out during playback.

Tests:

* Add regression coverage for missing parsed targets, missing `PlayReady`,
  missing trigger arming, missing `PlayComplete`, and bounded master-trigger
  arm waits.

### 3.2.0 - Event engine last-result access

Feature release for retrieving recent event-engine results and tightening local
hub distribution behavior.

Features:

* Add `EventEngineScheduler::getLastParseResult()` and
  `EventEngineScheduler::getLastShotResult()` so callers can retrieve the most
  recent parse or shot result for a specific engine ID.
* Implement last-result lookup for local event engines and schedulers, including
  access to the newest buffered shot result.
* Expose last-result lookup through the CORBA scheduler interface and remote
  scheduler implementation.
* Add STIPy bindings for the new scheduler last-result APIs.

Fixes:

* Avoid duplicate local collection add events when `LocalHub::addNode()` forwards
  a newly added node to connected hubs.

Tests:

* Add regression coverage for scheduler last-result lookup and duplicate
  `LocalDeviceHub` add-event prevention.

### 3.1.4 - Partner dependency routing fix

Patch release for LocalEventEngine partner-event dependency routing.

Fixes:

* Resolve partner event targets by canonical device identity so partner devices
  can be found even when the raw event target omits `targetServerID` or names a
  different server.
* Allow a device acting as a job owner to route events to its declared partner
  devices without requiring those partners to declare the device as their target
  server.
* Preserve the normal server-owned parse/play path where a shared server owns
  both the source device and partner target devices.
* Add regression coverage for missing partners, direct device-as-server partner
  routing, nested partner routing, and normal server-owned partner routing.

### 3.1.2 - STIPy makeshot API alignment

Patch release for STIPy shot-construction API cleanup.

Fixes:

* Add a package-level `stipy.makeshot()` wrapper that supports the same source
  forms as `STIPyServer.makeshot()`: empty shots, callables, and Python timing
  files.
* Support variable overrides for both callable and filename-based shot creation
  in the global and server-based `makeshot` paths.
* Remove the ambiguous global string-name overload from the low-level pybind
  `makeshot` API so strings consistently mean Python timing filenames in the
  public package-level wrapper.
* Document global and server-based `makeshot` usage, including `vars` and
  `shot_type`.

### 3.1.1 - Shot result and measurement fixes

Patch release for fixes and integration follow-up after the initial
VersionManager support.

Fixes:

* Clear placeholder build strings from CMake-generated version metadata.
* Cancel stopped event-engine play jobs cleanly and persist shot status through
  local, network, XML, and Python result paths.
* Include the date when printing `ShotID` values.
* Transfer file and binary measurement attachments through result collection,
  persistence, XML output, and Python bindings.

Version reporting:

* Register STI library version information in the TestDevice and
  EventCheckingDevice examples.
* Collect per-device version information in `ShotResult` records and legacy XML
  output.

### 3.1.0 - VersionManager support

Planned first release under this versioning policy.

This release was followed by `3.1.1`, which completes the version-reporting
integration and fixes shot-result persistence details without introducing a new
feature-release line.

Features:

* Add a single version source in `sti3_version.json` for CMake, conda, setup.py,
  and the STI library build.
* Add `VersionInfo` and `VersionManager` to the C++ device API.
* Add `Device::getVersionManager()` so local and remote device references can
  report version information.
* Add `LocalDevice::addVersionInfo()` so device implementations can register
  driver-, hardware-, or firmware-specific version records.
* Add network support for querying version information from remote devices.
* Add Python bindings for `VersionInfo`, `VersionManager`, and device version
  queries.
* Add `stipy.__version__`, `stipy.version()`, and `stipy.printVersion()`.
* Add tests and documentation for version reporting.

### 3.0.1 - Historical STI3 baseline

Pre-policy STI3 package version used during recent development. Detailed
release notes were not maintained for this period, so treat this as the
baseline before formal version tracking began.
