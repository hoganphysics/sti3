#include <pybind11/embed.h>
#include <pybind11/functional.h>

#include <catch2/catch_test_macros.hpp>

#include "../../src/device/src/LocalPostProcessingManager.h"
#include "../../src/device/src/LocalDeviceMessageDispatcher.h"
#include "../../src/device/src/LocalDeviceMessageHandler.h"

#include <sti/device/DeviceMessage.h>
#include <sti/device/DeviceMessageListener.h>
#include <sti/device/DeviceMessageListenerGroup.h>
#include <sti/device/DeviceID.h>
#include <sti/device/PersistenceManager.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/RawEventTarget.h>
#include <sti/utils/VirtualFileHolder.h>
#include <sti/engine/ShotID.h>
#include <sti/engine/ShotResult.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/BinaryData.h>
#include <sti/utils/Image.h>

#include <atomic>
#include <future>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <vector>

using STI::Device::LocalPostProcessingManager;
using STI::Device::LocalDeviceMessageDispatcher;
using STI::Device::LocalDeviceMessageHandler;
using STI::Device::DeviceMessageListener;
using STI::Device::DeviceMessageListenerGroup;
using STI::Device::AbstractMessageListenerGroup;
using STI::Device::PersistenceManager;
using STI::Device::PostProcessingCompleteMessage;
using STI::Device::PostProcessingStatus;
using STI::Device::DeviceID;
using STI::Engine::ShotID;
using STI::Engine::ShotResult;
using STI::Utils::MetaData;
using STI::Utils::MixedValue;


namespace
{

DeviceID makeDeviceID() { return DeviceID("Analysis", "localhost", 0); }

std::shared_ptr<ShotResult> makeShotResult()
{
    std::set<DeviceID> ownedIDs;
    return std::make_shared<ShotResult>(makeDeviceID(), ownedIDs);
}

//Minimal PersistenceManager test double: getShotResult returns the configured
//result (so the worker can pull it); everything else is an inert stub.
class StubPersistenceManager : public PersistenceManager
{
public:
    std::shared_ptr<ShotResult> shotResult;   //pulled by the worker; null => "not found"

    bool findShot(const ShotID&) override { return shotResult != nullptr; }
    bool getParseResult(const STI::Engine::ParseID&, std::shared_ptr<STI::Engine::ParseResult>&) override { return false; }
    bool getShotResult(const ShotID&, std::shared_ptr<ShotResult>& result) override
    {
        result = shotResult;
        return result != nullptr;
    }
    bool getSequenceResult(const STI::Engine::SequenceID&, std::shared_ptr<STI::Engine::SequenceResult>&) override { return false; }
    bool saveShot(const ShotID&, const std::shared_ptr<STI::Engine::FullShotResult>&, bool) override { return false; }
    STI::Engine::ShotResultRecord transferResults(const std::shared_ptr<STI::Engine::ResultsCollector>&) override { return STI::Engine::ShotResultRecord(); }
    void setResultsCollectorFactory(const std::shared_ptr<STI::Engine::ResultsCollectorFactory>&) override {}
    bool getMeasurements(const ShotID&, std::shared_ptr<STI::Engine::MeasurementMap>&) override { return false; }
    void setFileHolderFactory(const std::shared_ptr<STI::Utils::FileHolderFactory>&) override {}
    void setVirtualFileServerFactory(const std::shared_ptr<STI::Utils::VirtualFileServerFactory>&) override {}
    void setFileServer(const std::shared_ptr<STI::Utils::FileServer>&) override {}
    bool getFileServer(std::shared_ptr<STI::Utils::FileServer>&) override { return false; }
    std::shared_ptr<STI::Utils::VirtualFileServer> makeVirtualFileServer() override { return nullptr; }
    std::shared_ptr<STI::Device::ImportedFile> importFile(
        const STI::Utils::FileID&,
        const std::shared_ptr<STI::Utils::FileServer>&,
        const STI::Device::ImportFileOptions& = STI::Device::ImportFileOptions()) override { return nullptr; }
    bool releaseImportedFile(const std::string&) override { return false; }
    std::string getBasePath() const override { return ""; }
    std::string getTemporaryPath() const override { return ""; }
    void addSequence(const std::shared_ptr<STI::Engine::SequenceResult>&) override {}
    bool updateSequence(const STI::Engine::SequenceEntryID&, const ShotID&, const STI::Engine::EngineJobStatus&, bool) override { return false; }
    bool saveSequence(const std::shared_ptr<STI::Engine::SequenceResult>&, bool) override { return false; }
    std::shared_ptr<STI::Utils::FileHolder> makeFileHolder(const std::string&, const std::string&) override { return nullptr; }
    std::shared_ptr<STI::Utils::FileHolder> makeVirtualFileHolder(const STI::Utils::FileID&) override { return nullptr; }
    std::shared_ptr<STI::Utils::FileHolder> makeVirtualFileHolder(const std::shared_ptr<STI::Utils::VirtualFileHolder>&) override { return nullptr; }
};

std::shared_ptr<StubPersistenceManager> makeStubPersistence(bool withResult = true)
{
    auto pm = std::make_shared<StubPersistenceManager>();
    if (withResult) {
        pm->shotResult = makeShotResult();
    }
    return pm;
}

class CompleteRecorder : public DeviceMessageListener<PostProcessingCompleteMessage>
{
public:
    void handleMessage(const std::shared_ptr<PostProcessingCompleteMessage>& mess) override
    {
        std::unique_lock<std::mutex> lock(mutex);
        received.push_back(mess);
        condition.notify_all();
    }

    bool waitFor(std::size_t count, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, timeout, [&] { return received.size() >= count; });
    }

    std::mutex mutex;
    std::condition_variable condition;
    std::vector<std::shared_ptr<PostProcessingCompleteMessage>> received;
};

//Wire a recorder so it receives messages dispatched by `dispatcher` for `id`.
std::shared_ptr<CompleteRecorder> attachRecorder(
    const std::shared_ptr<LocalDeviceMessageDispatcher>& dispatcher, const DeviceID& id)
{
    auto handler = std::make_shared<LocalDeviceMessageHandler>();
    dispatcher->addMessageHandler(id, handler);

    auto listenerGroup = std::make_shared<DeviceMessageListenerGroup<PostProcessingCompleteMessage>>();
    auto recorder = std::make_shared<CompleteRecorder>();
    listenerGroup->addListener(
        STI::Device::DeviceMessageListenerID(PostProcessingCompleteMessage::getMessageClassType(), "pp-test"),
        std::static_pointer_cast<DeviceMessageListener<PostProcessingCompleteMessage>>(recorder));

    std::shared_ptr<AbstractMessageListenerGroup> abstractGroup = listenerGroup;
    handler->addListenerGroup(PostProcessingCompleteMessage::getMessageClassType(), abstractGroup);

    return recorder;
}

} //namespace


TEST_CASE("LocalPostProcessingManager: requestPostProcessing returns false for unregistered target", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, nullptr);

    CHECK_FALSE(manager.requestPostProcessing("missing", ShotID(), makeDeviceID(), MetaData()));

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: getPostProcessingTargets reports registered targets", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, nullptr);

    manager.addPostProcessingTarget("fit", [](const std::shared_ptr<ShotResult>&, const MetaData&) { return MetaData(); }, "Gaussian fit");

    auto targets = manager.getPostProcessingTargets();
    REQUIRE(targets.size() == 1);
    CHECK(targets.front().name == "fit");
    CHECK(targets.front().description == "Gaussian fit");
    CHECK(targets.front().options.empty());

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: addOption chaining records option hints", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, nullptr);

    manager.addPostProcessingTarget("fit", [](const std::shared_ptr<ShotResult>&, const MetaData&) { return MetaData(); }, "Gaussian fit")
        .addOption("roi", "region of interest")
        .addOption("model");   //description optional

    auto targets = manager.getPostProcessingTargets();
    REQUIRE(targets.size() == 1);
    const auto& info = targets.front();
    CHECK(info.name == "fit");
    REQUIRE(info.options.size() == 2);
    CHECK(info.options[0].name == "roi");
    CHECK(info.options[0].description == "region of interest");
    CHECK(info.options[1].name == "model");
    CHECK(info.options[1].description.empty());   //option order preserved, blank description allowed

    //Re-registering the same name resets its option hints.
    manager.addPostProcessingTarget("fit", [](const std::shared_ptr<ShotResult>&, const MetaData&) { return MetaData(); });
    auto targets2 = manager.getPostProcessingTargets();
    REQUIRE(targets2.size() == 1);
    CHECK(targets2.front().options.empty());

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: success path pulls the ShotResult and broadcasts results", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());

    auto persistence = makeStubPersistence();
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, persistence);

    std::atomic<bool> gotShotResult{false};
    manager.addPostProcessingTarget("fit", [&](const std::shared_ptr<ShotResult>& shotResult, const MetaData& options) {
        gotShotResult = (shotResult != nullptr);
        MetaData result;
        result.addMetaData("amplitude", MixedValue(3.5));
        return result;
    });

    //shotOwnerID == this device, so the worker resolves the local PersistenceManager.
    REQUIRE(manager.requestPostProcessing("fit", ShotID(), makeDeviceID(), MetaData()));
    REQUIRE(recorder->waitFor(1, std::chrono::milliseconds(2000)));

    CHECK(gotShotResult.load());

    auto mess = recorder->received.front();
    CHECK(mess->targetName == "fit");
    CHECK(mess->status == PostProcessingStatus::Success);
    CHECK(mess->errorMessage.empty());
    CHECK(mess->results.contains("amplitude"));
    CHECK(mess->results.getMetaData("amplitude").getDouble() == 3.5);

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: missing shot result aborts with Failed and no callback", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());

    //Owner is reachable (this device) but its PersistenceManager has no result.
    auto persistence = makeStubPersistence(/*withResult=*/false);
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, persistence);

    std::atomic<bool> callbackRan{false};
    manager.addPostProcessingTarget("fit", [&](const std::shared_ptr<ShotResult>&, const MetaData&) {
        callbackRan = true;
        return MetaData();
    });

    REQUIRE(manager.requestPostProcessing("fit", ShotID(), makeDeviceID(), MetaData()));
    REQUIRE(recorder->waitFor(1, std::chrono::milliseconds(2000)));

    CHECK_FALSE(callbackRan.load());

    auto mess = recorder->received.front();
    CHECK(mess->status == PostProcessingStatus::Failed);
    CHECK(mess->errorMessage.find("not found") != std::string::npos);

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: unreachable owner aborts with Failed and no callback", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());

    //No collection and a different owner ID: the owner cannot be resolved.
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, nullptr);

    std::atomic<bool> callbackRan{false};
    manager.addPostProcessingTarget("fit", [&](const std::shared_ptr<ShotResult>&, const MetaData&) {
        callbackRan = true;
        return MetaData();
    });

    DeviceID otherOwner("OtherOwner", "localhost", 1);
    REQUIRE(manager.requestPostProcessing("fit", ShotID(), otherOwner, MetaData()));
    REQUIRE(recorder->waitFor(1, std::chrono::milliseconds(2000)));

    CHECK_FALSE(callbackRan.load());

    auto mess = recorder->received.front();
    CHECK(mess->status == PostProcessingStatus::Failed);
    CHECK(mess->errorMessage.find("partner") != std::string::npos);

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: exception path reports failure", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());

    auto persistence = makeStubPersistence();
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, persistence);

    manager.addPostProcessingTarget("boom", [](const std::shared_ptr<ShotResult>&, const MetaData&) -> MetaData {
        throw std::runtime_error("kaboom");
    });

    REQUIRE(manager.requestPostProcessing("boom", ShotID(), makeDeviceID(), MetaData()));
    REQUIRE(recorder->waitFor(1, std::chrono::milliseconds(2000)));

    auto mess = recorder->received.front();
    CHECK(mess->targetName == "boom");
    CHECK(mess->status == PostProcessingStatus::Failed);
    CHECK(mess->errorMessage == "kaboom");

    manager.stop();
}

TEST_CASE("LocalPostProcessingManager: multiple requests for one target queue independently", "[postprocessing][localdevice]") {
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());

    auto persistence = makeStubPersistence();
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, persistence);

    manager.addPostProcessingTarget("fit", [](const std::shared_ptr<ShotResult>&, const MetaData&) { return MetaData(); });

    REQUIRE(manager.requestPostProcessing("fit", ShotID(), makeDeviceID(), MetaData()));
    REQUIRE(manager.requestPostProcessing("fit", ShotID(), makeDeviceID(), MetaData()));
    REQUIRE(recorder->waitFor(2, std::chrono::milliseconds(2000)));

    CHECK(recorder->received.size() == 2);

    manager.stop();
}

TEST_CASE("Stopped post-processing settles pending work before joining the active fit", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, release;
    auto gate = release.get_future();
    std::atomic<int> calls{0};
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        if (++calls == 1) {
            entered.set_value();
            gate.wait_for(10s);
        }
        return MetaData();
    });

    ShotID shot;
    auto deliver = [&](unsigned index) {
        return manager.admit("fit", shot, makeDeviceID(), {}, {"post/" + std::to_string(index), index, "roi"});
    };
    REQUIRE(deliver(0) == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    CHECK(deliver(0) == Admission::Duplicate);
    CHECK(deliver(1) == Admission::Accepted);
    auto stopping = std::async(std::launch::async, [&] { manager.stop(); });
    CHECK(recorder->waitFor(1, 2s));
    auto canceled = manager.outcome(shot, "post/1");
    CHECK(canceled != nullptr);
    if (canceled) {
        CHECK(canceled->status == PostProcessingStatus::Failed);
        CHECK(canceled->identity.ordinal == 1);
        CHECK(canceled->identity.key == "roi");
    }
    CHECK(deliver(2) == Admission::Rejected);
    release.set_value();
    stopping.get();
    CHECK(deliver(0) == Admission::Duplicate);
    CHECK(deliver(1) == Admission::Duplicate);
    REQUIRE(recorder->waitFor(3, 2s));
    REQUIRE(manager.outcome(shot, "post/0"));
    REQUIRE(manager.outcome(shot, "post/2"));
    CHECK(manager.outcome(shot, "post/0")->status == PostProcessingStatus::Success);
    CHECK(manager.outcome(shot, "post/2")->status == PostProcessingStatus::Failed);
    CHECK(calls == 1);
}

TEST_CASE("Post-processing records failures without a dispatcher", "[postprocessing][localdevice]")
{
    using Admission = STI::Engine::PostProcessAdmission;
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, nullptr);
    ShotID shot;
    CHECK(manager.admit("missing", shot, makeDeviceID(), {}, {"post/0"}) == Admission::Rejected);
    REQUIRE(manager.outcome(shot, "post/0"));
    CHECK(manager.outcome(shot, "post/0")->status == PostProcessingStatus::Failed);
}

TEST_CASE("Slow forwarding leaves local fits independent and shutdown settles queued routes", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, release, fitted;
    auto gate = release.get_future();
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        fitted.set_value();
        return MetaData();
    });
    ShotID id;
    STI::Device::PostProcessWorkItem first{"fit", id, makeDeviceID(), {}, {"post/0", 0}};
    auto next = first;
    next.identity = {"post/1", 1};
    REQUIRE(manager.forward(first, [&](const auto&) {
        entered.set_value();
        gate.wait_for(10s);
        return Admission::Rejected;
    }) == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    CHECK(manager.forward(first, {}) == Admission::Duplicate);
    CHECK(manager.forward(next, [](const auto&) { return Admission::Accepted; }) == Admission::Accepted);
    CHECK(manager.admit("fit", id, makeDeviceID(), {}, {"post/2", 2}) == Admission::Accepted);
    CHECK(fitted.get_future().wait_for(2s) == std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&] { manager.stop(); });
    for (int i = 0; i < 200 && !manager.outcome(id, "post/1"); ++i) std::this_thread::sleep_for(5ms);
    CHECK(manager.outcome(id, "post/1"));
    release.set_value();
    stopping.get();
    CHECK(manager.forwardedAdmission(id, "post/0") == Admission::Rejected);
    CHECK_FALSE(manager.outcome(id, "post/0")); // destination owns the rejection
    CHECK(manager.forwardedAdmission(id, "post/1") == Admission::Unreachable);
    REQUIRE(manager.outcome(id, "post/1"));
    CHECK(manager.outcome(id, "post/1")->status == PostProcessingStatus::Failed);
}

TEST_CASE("Python callback lookup leaves native admission free while the GIL is held", "[postprocessing][stidevicepy]")
{
    namespace py = pybind11;
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::optional<py::scoped_interpreter> interpreter;
    if (!Py_IsInitialized()) interpreter.emplace();
    py::gil_scoped_acquire hold;
    // Use a Python function so its std::function copy really needs the GIL.
    auto callback = py::eval("lambda: None").cast<std::function<void()>>();
    std::promise<void> entered;
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    manager.addPostProcessingTarget("fit", [callback, &entered, &calls](const auto&, const auto&) {
        if (++calls == 1) entered.set_value();
        py::gil_scoped_acquire acquire;
        callback();
        return MetaData();
    });
    ShotID id;
    REQUIRE(manager.admit("fit", id, makeDeviceID(), {}, {"post/0", 0}) == Admission::Accepted);
    auto lookup = entered.get_future().wait_for(2s);
    auto native = std::async(std::launch::async, [&] {
        return manager.admit("fit", id, makeDeviceID(), {}, {"post/1", 1});
    });
    auto admission = native.wait_for(2s);
    // Always release before waiting for the worker, even on a regression.
    {
        py::gil_scoped_release release;
        native.wait();
        manager.stop();
    }
    CHECK(lookup == std::future_status::ready);
    CHECK(admission == std::future_status::ready);
    CHECK(native.get() == Admission::Accepted);
    REQUIRE(manager.outcome(id, "post/0"));
    CHECK(manager.outcome(id, "post/0")->status == PostProcessingStatus::Success);
}

namespace
{
void checkFitShutdown(bool externalFirst)
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, requestStop, stopped, finish;
    auto gate = requestStop.get_future();
    auto returning = finish.get_future();
    std::atomic<int> calls{0};
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        if (++calls == 1) {
            entered.set_value();
            gate.wait_for(5s);
            manager.stop();
            stopped.set_value();
            returning.wait_for(5s);
        }
        return MetaData();
    });

    ShotID shot;
    auto submit = [&](const char* id) {
        return manager.admit("fit", shot, makeDeviceID(), {}, {id});
    };
    REQUIRE(submit("post/0") == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    REQUIRE(submit("post/1") == Admission::Accepted);

    std::future<void> first, second;
    auto stopExternally = [&] {
        first = std::async(std::launch::async, [&] { manager.stop(); });
        second = std::async(std::launch::async, [&] { manager.stop(); });
    };
    if (externalFirst) {
        stopExternally();
        CHECK(recorder->waitFor(1, 2s));
    }
    requestStop.set_value();
    CHECK(stopped.get_future().wait_for(2s) == std::future_status::ready);
    auto canceled = manager.outcome(shot, "post/1");
    CHECK(canceled);
    if (canceled) CHECK(canceled->status == PostProcessingStatus::Failed);
    CHECK(submit("post/2") == Admission::Rejected);
    CHECK_FALSE(manager.outcome(shot, "post/0"));
    if (!externalFirst) stopExternally();
    CHECK(first.wait_for(20ms) == std::future_status::timeout);
    CHECK(second.wait_for(20ms) == std::future_status::timeout);
    finish.set_value();
    first.get();
    second.get();
    CHECK(calls == 1);
    REQUIRE(manager.outcome(shot, "post/0"));
    CHECK(manager.outcome(shot, "post/0")->status == PostProcessingStatus::Success);
    REQUIRE(manager.outcome(shot, "post/2"));
    CHECK(manager.outcome(shot, "post/2")->status == PostProcessingStatus::Failed);
    CHECK(recorder->waitFor(3, 2s));
}
}

TEST_CASE("Fit requests shutdown before external stops", "[postprocessing][localdevice]")
{
    checkFitShutdown(false);
}

TEST_CASE("Fit requests shutdown during concurrent external stops", "[postprocessing][localdevice]")
{
    checkFitShutdown(true);
}

TEST_CASE("Generated direct IDs skip explicit reservations", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        ++calls;
        return MetaData();
    });
    ShotID shot;
    REQUIRE(manager.admit("fit", shot, makeDeviceID(), {}, {"direct/0"}) == Admission::Accepted);
    CHECK(manager.requestPostProcessing("fit", shot, makeDeviceID(), {}));
    CHECK(manager.admit("fit", shot, makeDeviceID(), {}, {"direct/0"}) == Admission::Duplicate);
    CHECK(recorder->waitFor(2, 2s));
    manager.stop();
    CHECK(calls == 2);
    REQUIRE(manager.outcome(shot, "direct/0"));
    CHECK(manager.outcome(shot, "direct/0")->status == PostProcessingStatus::Success);
    std::lock_guard lock(recorder->mutex);
    REQUIRE(recorder->received.size() == 2);
    const auto& generated = recorder->received.back()->identity.requestId;
    CHECK(generated.starts_with("direct/"));
    CHECK(generated != "direct/0");
    REQUIRE(manager.outcome(shot, generated));
    CHECK(manager.outcome(shot, generated)->status == PostProcessingStatus::Success);
}

TEST_CASE("Generated direct IDs distinguish managers for the same shot", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    ShotID shot;
    auto run = [&] {
        auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
        auto recorder = attachRecorder(dispatcher, makeDeviceID());
        LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
        manager.addPostProcessingTarget("fit", [](const auto&, const auto&) { return MetaData(); });
        REQUIRE(manager.requestPostProcessing("fit", shot, makeDeviceID(), {}));
        REQUIRE(recorder->waitFor(1, 2s));
        manager.stop();
        std::lock_guard lock(recorder->mutex);
        const auto& message = recorder->received.front();
        CHECK(message->shotID == shot);
        CHECK(message->status == PostProcessingStatus::Success);
        return message->identity.requestId;
    };
    auto first = run();
    CHECK(first != run());
}

TEST_CASE("Only fresh routes retry a confirmed ID collision", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    STI::Device::PostProcessWorkItem item{"fit", {}, makeDeviceID(), {}, {}};
    std::vector<std::string> attempts;
    std::promise<void> settled;
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, nullptr);
    SECTION("Fresh delivery") {
        REQUIRE(manager.forward(item, [&](const auto& identity) {
            attempts.push_back(identity.requestId);
            if (attempts.size() == 1) return Admission::Duplicate;
            settled.set_value();
            return Admission::Accepted;
        }) == Admission::Accepted);
        REQUIRE(settled.get_future().wait_for(2s) == std::future_status::ready);
        manager.stop();
        REQUIRE(attempts.size() == 2);
        CHECK(attempts.front() != attempts.back());
        CHECK(manager.forwardedAdmission(item.shotID, attempts.front()) == Admission::Duplicate);
        CHECK(manager.forwardedAdmission(item.shotID, attempts.back()) == Admission::Accepted);
    }
    SECTION("Explicit retry") {
        item.identity.requestId = "route/0";
        REQUIRE(manager.forward(item, [&](const auto& identity) {
            attempts.push_back(identity.requestId);
            if (attempts.size() == 1) settled.set_value();
            return Admission::Duplicate;
        }) == Admission::Accepted);
        REQUIRE(settled.get_future().wait_for(2s) == std::future_status::ready);
        manager.stop();
        REQUIRE(attempts.size() == 1);
        CHECK(manager.forwardedAdmission(item.shotID, "route/0") == Admission::Duplicate);
    }
}

TEST_CASE("The default analysis queue rejects excess work while a fit is blocked", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, release;
    auto gate = release.get_future();
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        if (++calls == 1) {
            entered.set_value();
            gate.wait_for(10s);
        }
        return MetaData();
    });
    ShotID shot;
    auto submit = [&](unsigned n) {
        return manager.admit("fit", shot, makeDeviceID(), {}, {std::to_string(n), n});
    };
    REQUIRE(submit(0) == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    for (unsigned n = 1; n <= 64; ++n) REQUIRE(submit(n) == Admission::Accepted);
    auto excess = submit(65);
    release.set_value();
    CHECK(excess == Admission::Rejected);
    manager.stop();
    auto outcome = manager.outcome(shot, "65");
    REQUIRE(outcome);
    CHECK(outcome->errorMessage.find("queue full") != std::string::npos);
}

TEST_CASE("Fetch and fit stalls settle running and waiting analyses once", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    struct HeldFetch : StubPersistenceManager
    {
        std::function<void()> hold;
        bool getShotResult(const ShotID& id, std::shared_ptr<ShotResult>& result) override
        {
            if (hold) hold();
            return StubPersistenceManager::getShotResult(id, result);
        }
    };
    bool fetch = false;
    SECTION("Shot retrieval") { fetch = true; }
    SECTION("Analysis callback") { fetch = false; }

    std::promise<void> entered, release;
    auto gate = release.get_future();
    auto hold = [&] {
        entered.set_value();
        gate.wait_for(10s);
    };
    std::atomic<int> calls{0};
    auto pm = std::make_shared<HeldFetch>();
    pm->shotResult = makeShotResult();
    if (fetch) pm->hold = hold;
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, pm);
    manager.configure(2, fetch ? 300 : 5000, fetch ? 5000 : 300);
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        ++calls;
        if (!fetch) hold();
        return MetaData();
    });
    ShotID shot;
    auto submit = [&](unsigned n) {
        return manager.admit("fit", shot, makeDeviceID(), {}, {std::to_string(n), n, "roi"});
    };
    REQUIRE(submit(0) == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    CHECK(manager.state().phase == (fetch ? "fetch" : "fit"));
    CHECK(submit(1) == Admission::Accepted);
    CHECK(submit(2) == Admission::Accepted);
    CHECK(submit(3) == Admission::Rejected);
    CHECK(submit(3) == Admission::Duplicate);
    CHECK(manager.state().queueDepth == 2);
    CHECK(recorder->waitFor(4, 3s));
    auto state = manager.state();
    CHECK(state.stalled);
    CHECK(state.elapsedMs >= 300);
    CHECK(state.cancellationRequested);
    CHECK(state.queueDepth == 0);
    CHECK(submit(4) == Admission::Rejected);
    CHECK(submit(0) == Admission::Duplicate);
    release.set_value();
    manager.stop();
    CHECK_FALSE(manager.state().stalled);
    CHECK(manager.state().phase == "idle");
    CHECK(calls == (fetch ? 0 : 1));
    REQUIRE(recorder->waitFor(5, 2s));
    std::lock_guard guard(recorder->mutex);
    REQUIRE(recorder->received.size() == 5);
    std::set<std::string> seen;
    for (const auto& msg : recorder->received) {
        CHECK(seen.insert(msg->identity.requestId).second);
        CHECK(msg->identity.key == "roi");
        CHECK(msg->status == PostProcessingStatus::Failed);
        auto expected = msg->identity.ordinal == 0 ? (fetch ? "fetch timeout" : "fit timeout") :
                        msg->identity.ordinal == 3 ? "queue full" : "stalled";
        CHECK(msg->errorMessage.find(expected) != std::string::npos);
    }
}

TEST_CASE("Cooperative cancellation applies only to the observed run", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, observed;
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    REQUIRE_THROWS_AS(manager.configure(0, 1, 1), std::invalid_argument);
    REQUIRE_THROWS_AS(manager.configure(1, 0, 1), std::invalid_argument);
    manager.configure(1, 5000, 5000);
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        if (++calls == 1) {
            entered.set_value();
            for (int i = 0; i < 3000; ++i) {
                if (manager.state().cancellationRequested) {
                    observed.set_value();
                    break;
                }
                std::this_thread::sleep_for(1ms);
            }
        }
        return MetaData();
    });
    ShotID shot;
    REQUIRE(manager.admit("fit", shot, {}, {}, {"first"}) == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    auto run = manager.state().run;
    CHECK_THROWS_AS(manager.configure(2, 100, 100), std::logic_error);
    CHECK_FALSE(manager.cancel(run + 1));
    REQUIRE(manager.admit("fit", shot, {}, {}, {"next"}) == Admission::Accepted);
    CHECK(manager.cancel(run));
    CHECK(observed.get_future().wait_for(2s) == std::future_status::ready);
    for (int i = 0; i < 200 && !manager.outcome(shot, "next"); ++i) std::this_thread::sleep_for(5ms);
    CHECK_FALSE(manager.cancel(run));
    REQUIRE(manager.outcome(shot, "first"));
    REQUIRE(manager.outcome(shot, "next"));
    CHECK(manager.outcome(shot, "first")->errorMessage == "post-processing canceled");
    CHECK(manager.outcome(shot, "next")->status == PostProcessingStatus::Success);
}

TEST_CASE("Rejected work cannot grow manager history or displace live invocations", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, release;
    auto gate = release.get_future();
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    manager.configure(1, 5000, 10000);
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        entered.set_value();
        gate.wait_for(10s);
        return MetaData();
    });
    ShotID shot;
    auto submit = [&](unsigned n) {
        return manager.admit("fit", shot, makeDeviceID(), {}, {std::to_string(n), n});
    };
    REQUIRE(submit(0) == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    REQUIRE(submit(1) == Admission::Accepted);
    for (unsigned i = 2; i < 5000; ++i) REQUIRE(submit(i) == Admission::Rejected);
    CHECK(manager.state().queueDepth == 1);
    CHECK(manager.state().records == 4098);
    CHECK_FALSE(manager.outcome(shot, "2"));
    CHECK(manager.outcome(shot, "4999"));
    CHECK(submit(4999) == Admission::Duplicate);
    CHECK(submit(0) == Admission::Duplicate);
    CHECK(submit(1) == Admission::Duplicate);
    release.set_value();
    manager.stop();
    CHECK(manager.state().records == 4096);
}

TEST_CASE("Routing rejects overflow without waiting for an occupied route", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> entered, release;
    auto gate = release.get_future();
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, nullptr);
    manager.configure(1, 1000, 1000);
    ShotID shot;
    auto send = [&](const std::string& id) {
        return manager.forward({"fit", shot, makeDeviceID(), {}, {id}}, [&](const auto& identity) {
            if (identity.requestId == "running") {
                entered.set_value();
                gate.wait_for(10s);
            }
            return Admission::Accepted;
        });
    };
    REQUIRE(send("running") == Admission::Accepted);
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    CHECK(send("pending") == Admission::Accepted);
    CHECK(send("excess") == Admission::Unreachable);
    CHECK(send("excess") == Admission::Duplicate);
    CHECK(manager.state().outstandingRoutes == 2);
    release.set_value();
    manager.stop();
    REQUIRE(manager.outcome(shot, "excess"));
    CHECK(manager.outcome(shot, "excess")->errorMessage.find("routing queue full") != std::string::npos);
    CHECK(manager.state().outstandingRoutes == 0);
}

TEST_CASE("Late fit return releases an expired ID without overwriting its timeout", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> release;
    auto gate = release.get_future();
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    manager.configure(1, 5000, 200);
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        if (++calls == 1) gate.wait_for(10s);
        return MetaData();
    });
    ShotID shot;
    REQUIRE(manager.admit("fit", shot, {}, {}, {"held"}) == Admission::Accepted);
    for (int i = 0; i < 400 && !manager.outcome(shot, "held"); ++i) std::this_thread::sleep_for(5ms);
    auto timeout = manager.outcome(shot, "held");
    REQUIRE(timeout);
    REQUIRE(manager.state().stalled);
    for (int i = 0; i < 4100; ++i)
        REQUIRE(manager.admit("fit", shot, {}, {}, {std::to_string(i)}) == Admission::Rejected);
    CHECK(manager.admit("fit", shot, {}, {}, {"held"}) == Admission::Duplicate);
    CHECK(manager.outcome(shot, "held") == timeout);
    release.set_value();
    for (int i = 0; i < 400 && manager.state().stalled; ++i) std::this_thread::sleep_for(5ms);
    REQUIRE(manager.admit("fit", shot, {}, {}, {"fresh"}) == Admission::Accepted);
    for (int i = 0; i < 400 && !manager.outcome(shot, "fresh"); ++i) std::this_thread::sleep_for(5ms);
    REQUIRE(manager.outcome(shot, "fresh"));
    CHECK(manager.outcome(shot, "fresh")->status == PostProcessingStatus::Success);
    CHECK_FALSE(manager.outcome(shot, "held"));
    CHECK(timeout->status == PostProcessingStatus::Failed);
    CHECK(timeout->errorMessage == "post-processing fit timeout");
    CHECK(calls == 2);
}

TEST_CASE("A late return cannot evict a newer terminal outcome", "[postprocessing][window]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> release;
    auto gate = release.get_future();
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, makeStubPersistence());
    manager.configure(1, 5000, 100);
    manager.addPostProcessingTarget("fit", [&](const auto&, const auto&) {
        if (++calls == 1) gate.wait_for(15s);
        return MetaData();
    });
    ShotID shot;
    auto submit = [&](const std::string& id) {
        return manager.admit("fit", shot, makeDeviceID(), {}, {id});
    };
    REQUIRE(submit("held") == Admission::Accepted);
    for (int i = 0; i < 2000 && !manager.outcome(shot, "held"); ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE(manager.outcome(shot, "held"));
    REQUIRE(manager.outcome(shot, "held")->errorMessage == "post-processing fit timeout");
    for (int i = 0; i < 4096; ++i)
        REQUIRE(submit(std::to_string(i)) == Admission::Rejected);
    auto first = manager.outcome(shot, "0");
    REQUIRE(first);
    REQUIRE(submit("0") == Admission::Duplicate);
    REQUIRE(submit("held") == Admission::Duplicate);
    release.set_value();
    for (int i = 0; i < 2000 && manager.state().stalled; ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE_FALSE(manager.state().stalled);
    CHECK_FALSE(manager.outcome(shot, "held"));
    CHECK(manager.state().records == 4096);
    // No new terminal message since 4095. All 4096 rejections still count.
    CHECK(manager.outcome(shot, "0") == first);
    CHECK(submit("0") == Admission::Duplicate);
    for (int i = 0; i < 500 && !manager.outcome(shot, "0"); ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE(manager.outcome(shot, "0"));
    CHECK(manager.outcome(shot, "0")->status == PostProcessingStatus::Failed);
    CHECK(calls.load() == 1);
}

TEST_CASE("Ordinary eviction allows explicit retry at the boundary", "[postprocessing][boundary]")
{
    using Admission = STI::Engine::PostProcessAdmission;
    LocalPostProcessingManager manager(makeDeviceID(), nullptr, nullptr, nullptr);
    ShotID shot;
    auto reject = [&](int n) {
        return manager.admit("missing", shot, {}, {}, {std::to_string(n)});
    };
    for (int i = 0; i < 4096; ++i) REQUIRE(reject(i) == Admission::Rejected);
    auto retained = manager.outcome(shot, "0");
    REQUIRE(retained);
    REQUIRE(reject(0) == Admission::Duplicate);
    REQUIRE(reject(4096) == Admission::Rejected);
    REQUIRE_FALSE(manager.outcome(shot, "0"));
    REQUIRE(reject(1) == Admission::Duplicate);
    REQUIRE(reject(0) == Admission::Rejected);
    CHECK(manager.state().records == 4096);
    CHECK(retained->identity.requestId == "0");
}

TEST_CASE("Cancel retrieval then recover from an image mean callback timeout", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    struct HeldFirstFetch : StubPersistenceManager
    {
        std::promise<void> entered, release;
        int fetches = 0;
        bool getShotResult(const ShotID& id, std::shared_ptr<ShotResult>& result) override
        {
            if (++fetches == 1) {
                entered.set_value();
                release.get_future().wait_for(5s);
            }
            return StubPersistenceManager::getShotResult(id, result);
        }
    };
    auto pm = std::make_shared<HeldFirstFetch>();
    pm->shotResult = makeShotResult();
    std::promise<void> releaseCallback;
    std::atomic<int> calls{0};
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, pm);
    manager.configure(2, 2000, 100);
    manager.addPostProcessingTarget("imageMean", [&](const auto&, const auto&) {
        if (++calls == 1) releaseCallback.get_future().wait_for(5s);
        return MetaData();
    });
    ShotID shot;
    auto submit = [&](const std::string& id) {
        return manager.admit("imageMean", shot, {}, {}, {id});
    };
    REQUIRE(submit("fetch") == Admission::Accepted);
    REQUIRE(pm->entered.get_future().wait_for(2s) == std::future_status::ready);
    auto run = manager.state().run;
    REQUIRE(manager.cancel(run));
    REQUIRE(submit("callback") == Admission::Accepted);
    REQUIRE(submit("queued") == Admission::Accepted);
    pm->release.set_value();
    REQUIRE(recorder->waitFor(3, 2s));
    for (auto id : {"fetch", "callback", "queued"}) REQUIRE(manager.outcome(shot, id));
    CHECK(manager.outcome(shot, "fetch")->errorMessage == "post-processing canceled");
    CHECK(manager.outcome(shot, "callback")->errorMessage == "post-processing fit timeout");
    CHECK(manager.outcome(shot, "queued")->errorMessage.find("stalled") != std::string::npos);
    CHECK(submit("callback") == Admission::Duplicate);
    CHECK(calls == 1);
    releaseCallback.set_value();
    for (int i = 0; i < 2000 && manager.state().stalled; ++i) std::this_thread::sleep_for(1ms);
    REQUIRE(submit("fresh") == Admission::Accepted);
    CHECK_FALSE(manager.cancel(run));
    REQUIRE(recorder->waitFor(4, 2s));
    REQUIRE(manager.outcome(shot, "fresh"));
    CHECK(manager.outcome(shot, "fresh")->status == PostProcessingStatus::Success);
    manager.stop();
    CHECK(calls == 2);
    CHECK(pm->fetches == 3);
}

TEST_CASE("Isolated timeout settles once without stalling queued work or retaining shots",
          "[postprocessing][localdevice][isolated]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    std::atomic<int> calls{0};
    bool cleanupRequested = false, lateCancelAccepted = false;
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, nullptr);
    manager.configure(4, 5000, 5);
    manager.addTypedTarget("analysis", [&](const auto&, const auto&, const auto*) {
        if (++calls == 1) {
            std::this_thread::sleep_for(50ms);  // longer than the in-process watchdog
            auto run = manager.state().run;
            manager.recordIsolatedTimeout(run, "execution_timeout");
            cleanupRequested = manager.state().cancellationRequested;
            lateCancelAccepted = manager.cancel(run);
            throw std::runtime_error("late cleanup error");
        }
        return MetaData{};
    }, "", true);

    auto shot = makeShotResult();
    auto id = shot->sid;
    STI::Engine::PostProcessIdentity identity;
    identity.localShot = shot;
    for (auto key : {"upper", "lower", "next"}) {
        identity.requestId = key;
        REQUIRE(manager.admit("analysis", id, makeDeviceID(), {}, identity) == Admission::Accepted);
    }
    shot.reset();
    REQUIRE(recorder->waitFor(3, 3s));
    identity.requestId = "upper";
    CHECK(manager.admit("analysis", id, makeDeviceID(), {}, identity) == Admission::Duplicate);
    manager.stop();
    CHECK(identity.localShot.expired());
    CHECK(calls == 3);
    CHECK(cleanupRequested);
    CHECK_FALSE(lateCancelAccepted);
    std::lock_guard guard(recorder->mutex);
    REQUIRE(recorder->received.size() == 3);
    std::set<std::string> ids;
    for (const auto& message : recorder->received) {
        CHECK(ids.insert(message->identity.requestId).second);
        if (message->identity.requestId == "upper") {
            CHECK(message->status == PostProcessingStatus::Failed);
            CHECK(message->errorMessage == "execution_timeout");
        } else CHECK(message->status == PostProcessingStatus::Success);
    }
}

TEST_CASE("Shot workers isolate same-shot requests and cancel only the selected run", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> release[4], entered[4];
    std::uint64_t runs[4]{};
    std::atomic<int> canceled{0};
    auto pm = makeStubPersistence();
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, pm);
    REQUIRE(manager.state().workers == 1);
    REQUIRE_THROWS_AS(manager.setPostProcessingWorkers(0), std::invalid_argument);
    manager.setPostProcessingWorkers(4);
    manager.configure(1, 5000, 15000);
    manager.addPostProcessingTarget("mean", [&](const auto& result, const MetaData& options) {
        int index = static_cast<int>(options.getMetaData("index").getDouble());
        if (index < 4) {
            runs[index] = manager.state().run;
            result->attributes[makeDeviceID()]["index"] = std::to_string(index);
            entered[index].set_value();
            release[index].get_future().wait_for(8s);
            if (manager.state().cancellationRequested) ++canceled;
            if (result->attributes.at(makeDeviceID()).at("index") != std::to_string(index))
                throw std::runtime_error("shared shot");
        }
        return options;
    });
    REQUIRE_THROWS_AS(manager.setPostProcessingWorkers(2), std::logic_error);
    ShotID shot;
    auto submit = [&](unsigned i) {
        MetaData options;
        options.addMetaData("index", MixedValue(double(i)));
        return manager.admit("mean", shot, makeDeviceID(), options, {std::to_string(i), i, "same"});
    };
    for (unsigned i = 0; i < 4; ++i) {
        REQUIRE(submit(i) == Admission::Accepted);
        REQUIRE(entered[i].get_future().wait_for(2s) == std::future_status::ready);
    }
    CHECK(manager.state().activeRuns.size() == 4);
    CHECK(pm->shotResult->attributes.empty());
    CHECK(submit(4) == Admission::Accepted);
    CHECK(submit(5) == Admission::Rejected);
    CHECK(submit(1) == Admission::Duplicate);
    CHECK(manager.cancel(runs[1]));
    CHECK_FALSE(manager.cancel(runs[1]));
    release[3].set_value();
    REQUIRE(recorder->waitFor(3, 3s)); // overflow, request 3, then queued request 4
    CHECK_FALSE(manager.outcome(shot, "0"));
    CHECK_FALSE(manager.cancel(runs[3]));
    for (int i = 0; i < 3; ++i) release[i].set_value();
    REQUIRE(recorder->waitFor(6, 3s));
    manager.stop();
    CHECK(canceled == 1);
    for (unsigned i = 0; i < 6; ++i) {
        auto result = manager.outcome(shot, std::to_string(i));
        REQUIRE(result);
        CHECK(result->identity.ordinal == i);
        CHECK(result->identity.key == "same");
        if (i == 1 || i == 5) CHECK(result->status == PostProcessingStatus::Failed);
        else {
            CHECK(result->status == PostProcessingStatus::Success);
            CHECK(result->results.getMetaData("index").getDouble() == i);
        }
    }
}

TEST_CASE("Shot pool keeps serving until every worker stalls", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
    manager.setPostProcessingWorkers(2);
    manager.configure(4, 5000, 300);
    manager.addPostProcessingTarget("slow", [&](const auto&, const auto&) {
        gate.wait_for(8s);
        return MetaData();
    });
    manager.addPostProcessingTarget("fast", [](const auto&, const auto&) { return MetaData(); });
    ShotID shot;
    REQUIRE(manager.admit("slow", shot, {}, {}, {"a"}) == Admission::Accepted);
    REQUIRE(recorder->waitFor(1, 2s));
    REQUIRE(manager.admit("fast", shot, {}, {}, {"b"}) == Admission::Accepted);
    REQUIRE(recorder->waitFor(2, 2s));
    CHECK(manager.outcome(shot, "b")->status == PostProcessingStatus::Success);
    REQUIRE(manager.admit("slow", shot, {}, {}, {"c"}) == Admission::Accepted);
    REQUIRE(manager.admit("fast", shot, {}, {}, {"d"}) == Admission::Accepted);
    REQUIRE(recorder->waitFor(4, 2s));
    CHECK(manager.admit("fast", shot, {}, {}, {"e"}) == Admission::Rejected);
    CHECK(manager.admit("slow", shot, {}, {}, {"a"}) == Admission::Duplicate);
    release.set_value();
    manager.stop();
    for (auto id : {"a", "c"}) CHECK(manager.outcome(shot, id)->errorMessage.find("timeout") != std::string::npos);
    for (auto id : {"d", "e"}) CHECK(manager.outcome(shot, id)->errorMessage.find("stalled") != std::string::npos);
    CHECK(manager.state().activeRuns.empty());
}

TEST_CASE("Default shot worker preserves FIFO and parallel workers join after callback stop", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    ShotID shot;
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::atomic<int> calls{0};
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
    auto submit = [&](int index) {
        return manager.admit("mean", shot, {}, {}, {std::to_string(index)});
    };
    SECTION("Default FIFO") {
        manager.addPostProcessingTarget("mean", [&](const auto&, const auto&) {
            ++calls;
            gate.wait_for(5s);
            return MetaData();
        });
        for (int i = 0; i < 8; ++i) REQUIRE(submit(i) == Admission::Accepted);
        release.set_value();
        REQUIRE(recorder->waitFor(8, 3s));
        manager.stop();
        std::lock_guard guard(recorder->mutex);
        for (int i = 0; i < 8; ++i) CHECK(recorder->received[i]->identity.requestId == std::to_string(i));
    }
    SECTION("Concurrent stops from four workers") {
        manager.setPostProcessingWorkers(4);
        manager.addPostProcessingTarget("mean", [&](const auto&, const auto&) {
            ++calls;
            gate.wait_for(5s);
            manager.stop();
            return MetaData();
        });
        for (int i = 0; i < 5; ++i) REQUIRE(submit(i) == Admission::Accepted);
        for (int i = 0; i < 2000 && calls != 4; ++i) std::this_thread::sleep_for(1ms);
        REQUIRE(calls == 4);
        release.set_value();
        REQUIRE(recorder->waitFor(5, 3s));
        manager.stop();
        CHECK(calls == 4);
        CHECK(manager.state().stopped);
        CHECK(manager.state().activeRuns.empty());
        REQUIRE(manager.outcome(shot, "4"));
        CHECK(manager.outcome(shot, "4")->status == PostProcessingStatus::Failed);
        CHECK(submit(5) == Admission::Rejected);
    }
}

TEST_CASE("Parallel shot workers detach cached image bytes from persistence", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    auto pm = makeStubPersistence();
    auto pixels = std::make_shared<STI::Utils::BinaryData>();
    pixels->allocate<char>(1)[0] = 42;
    auto image = std::make_shared<STI::Utils::Image>();
    image->setImageData(pixels);
    auto measurement = std::make_shared<STI::Engine::Measurement>(1.0, 0, makeDeviceID(),
        STI::Utils::GraphPathLabel{}, "image");
    measurement->setMeasurementResult(MixedValue(image));
    (*pm->shotResult->measurements)[makeDeviceID()].push_back(measurement);
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, pm);
    manager.setPostProcessingWorkers(2);
    manager.addPostProcessingTarget("image", [&](const auto& result, const auto&) {
        auto copy = result->measurements->at(makeDeviceID()).at(0)->data().getImage();
        std::shared_ptr<STI::Utils::BinaryData> data;
        char* bytes = nullptr;
        if (!copy || copy == image || !copy->getData(data) || data == pixels ||
            !data->getBytes(bytes) || *bytes != 42) throw std::runtime_error("invalid image copy");
        *bytes = 1;
        return MetaData();
    });
    for (int i = 0; i < 2; ++i) REQUIRE(manager.requestPostProcessing("image", {}, {}, {}));
    REQUIRE(recorder->waitFor(2, 3s));
    manager.stop();
    std::lock_guard guard(recorder->mutex);
    for (const auto& message : recorder->received) CHECK(message->status == PostProcessingStatus::Success);
}

TEST_CASE("Shot workers preserve typed measurements and nested image metadata", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using STI::Utils::BinaryData;
    using STI::Utils::Image;

    bool nested = false;
    SECTION("Typed image and standalone binary") {}
    SECTION("Nested reference image and binary metadata") { nested = true; }

    for (int workers : {1, 4}) {
        CAPTURE(workers);
        auto pm = makeStubPersistence();
        auto pixels = std::make_shared<BinaryData>();
        pixels->allocate<unsigned short>(1)[0] = 1000;
        auto image = std::make_shared<Image>();
        image->setImageData(pixels);
        auto binary = std::make_shared<BinaryData>();
        binary->allocate<float>(1)[0] = 2.5f;
        if (nested) {
            nested = true;
            auto reference = std::make_shared<Image>();
            reference->setImageData(pixels);
            image->setMetaData("reference", MixedValue(reference));
            reference->setMetaData("gain", MixedValue(binary));
        }
        auto add = [&](const MixedValue& data) {
            auto measurement = std::make_shared<STI::Engine::Measurement>(1.0, 0, makeDeviceID(),
                STI::Utils::GraphPathLabel{}, "typed");
            measurement->setMeasurementResult(data);
            (*pm->shotResult->measurements)[makeDeviceID()].push_back(measurement);
        };
        add(MixedValue(image));
        add(MixedValue(binary));

        auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
        auto recorder = attachRecorder(dispatcher, makeDeviceID());
        std::mutex mutex;
        std::vector<std::shared_ptr<ShotResult>> shots;
        LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, pm);
        manager.setPostProcessingWorkers(workers);
        manager.addPostProcessingTarget("read", [&](const auto& shot, const auto&) {
            std::lock_guard guard(mutex);
            shots.push_back(shot);
            return MetaData();
        });
        for (int i = 0; i < 2; ++i) REQUIRE(manager.requestPostProcessing("read", {}, {}, {}));
        REQUIRE(recorder->waitFor(2, 3s));
        manager.stop();
        REQUIRE(shots.size() == 2);

        // Mutate only after joining so even an accidental alias fails without a data race.
        shots.push_back(pm->shotResult);
        for (const auto& shot : shots) {
            const auto& values = shot->measurements->at(makeDeviceID());
            auto sample = values.at(0)->data().getImage();
            REQUIRE(sample);
            auto gain = values.at(1)->data().getBinary();
            if (nested) {
                sample = sample->metaData.getMetaData("reference").getImage();
                REQUIRE(sample);
                gain = sample->metaData.getMetaData("gain").getBinary();
            }
            std::shared_ptr<BinaryData> data;
            REQUIRE(sample->getData(data));
            unsigned short* pixel = nullptr;
            float* factor = nullptr;
            REQUIRE(data->get(pixel));
            REQUIRE(gain);
            REQUIRE(gain->get(factor));
            CHECK(*pixel == 1000);
            CHECK(*factor == 2.5f);
            if (workers == 4 && shot == shots.front()) {
                *pixel = 0;
                *factor = 0;
            }
        }
    }
}

TEST_CASE("Shot workers can read the same measurement attachment concurrently", "[postprocessing][localdevice]")
{
    using namespace std::chrono_literals;
    using namespace STI::Engine;
    using namespace STI::Utils;

    auto pm = makeStubPersistence();
    RawEvent event(RawEventTarget(makeDeviceID(), 0), 1., MixedValue(), 0, RawEventType::Measurement);
    event.attachFileServer(std::make_shared<VirtualFileServer>());
    auto measurement = std::make_shared<Measurement>(event);
    FileID id;
    id.origin = id.persistenceLocation = makeDeviceID().getID();
    id.filename = "input.raw";
    auto file = std::make_shared<VirtualFileHolder>(id.origin, id);
    REQUIRE(file->openFile());
    REQUIRE(file->write("hello", 5));
    file->closeFile();
    REQUIRE(measurement->attachFile(file));
    measurement->setMeasurementResult(MixedValue(file->getID()));
    (*pm->shotResult->measurements)[makeDeviceID()].push_back(measurement);

    // Playback reset must still discard the previous run's result and server.
    Measurement reset(*measurement);
    std::shared_ptr<VirtualFileServer> server;
    CHECK_FALSE(reset.dataReady());
    CHECK_FALSE(reset.getFileServer(server));

    for (int workers : {1, 4}) {
        CAPTURE(workers);
        auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
        auto recorder = attachRecorder(dispatcher, makeDeviceID());
        std::mutex mutex;
        std::condition_variable ready;
        int arrived = 0;
        LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, pm);
        manager.setPostProcessingWorkers(workers);
        manager.addPostProcessingTarget("read", [&](const auto& shot, const MetaData&) {
            auto input = shot->measurements->at(makeDeviceID()).at(0);
            auto dest = std::make_shared<VirtualFileHolder>(id.origin, FileID{});
            std::shared_ptr<VirtualFileServer> source;
            if (!input->getFileServer(source)) throw std::runtime_error("missing file server");
            {
                std::unique_lock lock(mutex);
                ++arrived;
                ready.notify_all();
                if (!ready.wait_for(lock, 3s, [&] { return arrived == workers; }))
                    throw std::runtime_error("readers did not overlap");
            }
            if (!source->transferFile(input->data().getFileID(), dest, FileTransferType::Binary)
                    || dest->getBytes() != "hello")
                throw std::runtime_error("unreadable attachment");
            return MetaData();
        });
        for (int i = 0; i < workers; ++i)
            REQUIRE(manager.requestPostProcessing("read", {}, {}, {}));
        REQUIRE(recorder->waitFor(workers, 5s));
        manager.stop();
        for (const auto& message : recorder->received) {
            INFO(message->errorMessage);
            CHECK(message->status == PostProcessingStatus::Success);
        }
    }
}

TEST_CASE("Isolated cleanup keeps distinct deadlines alongside the ordinary watchdog",
          "[postprocessing][localdevice][isolated]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto dispatcher = std::make_shared<LocalDeviceMessageDispatcher>();
    auto recorder = attachRecorder(dispatcher, makeDeviceID());
    LocalPostProcessingManager manager(makeDeviceID(), dispatcher, nullptr, makeStubPersistence());
    manager.setPostProcessingWorkers(4);
    manager.configure(4, 5000, 250);
    auto shot = makeShotResult();
    STI::Engine::PostProcessIdentity identity;
    identity.localShot = shot;
    for (std::string reason : {"startup_timeout", "execution_timeout"}) {
        auto entered = std::make_shared<std::promise<void>>();
        auto ready = entered->get_future();
        manager.addTypedTarget(reason, [&, reason, entered]
            (const auto&, const auto&, const auto*) {
                manager.recordIsolatedTimeout(manager.state().run, reason);
                entered->set_value();
                gate.wait_for(8s);
                return MetaData{};
            }, "", true);
        identity.requestId = reason;
        REQUIRE(manager.admit(reason, shot->sid, {}, {}, identity) == Admission::Accepted);
        REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    }
    manager.addPostProcessingTarget("slow", [&](const auto&, const auto&) {
        gate.wait_for(8s);
        return MetaData{};
    });
    manager.addPostProcessingTarget("fast", [](const auto&, const auto&) { return MetaData{}; });
    REQUIRE(manager.admit("slow", shot->sid, {}, {}, {"slow"}) == Admission::Accepted);
    REQUIRE(recorder->waitFor(1, 3s));
    REQUIRE(manager.outcome(shot->sid, "slow"));
    CHECK(manager.outcome(shot->sid, "slow")->errorMessage == "post-processing fit timeout");
    const auto state = manager.state();
    REQUIRE(state.activeRuns.size() == 3);
    for (const auto& run : state.activeRuns) {
        CHECK(run.cancellationRequested);
        CHECK(run.stalled == (run.phase == "fit"));
        CHECK_FALSE(manager.cancel(run.run));
    }
    REQUIRE(manager.admit("fast", shot->sid, {}, {}, {"fast"}) == Admission::Accepted);
    REQUIRE(recorder->waitFor(2, 3s));
    REQUIRE(manager.outcome(shot->sid, "fast"));
    CHECK(manager.outcome(shot->sid, "fast")->status == PostProcessingStatus::Success);
    release.set_value();
    REQUIRE(recorder->waitFor(4, 3s));
    manager.stop();
    for (auto reason : {"startup_timeout", "execution_timeout"}) {
        REQUIRE(manager.outcome(shot->sid, reason));
        CHECK(manager.outcome(shot->sid, reason)->errorMessage == reason);
    }
}
