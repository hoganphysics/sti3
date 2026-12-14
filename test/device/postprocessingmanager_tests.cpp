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
#include <sti/engine/ShotID.h>
#include <sti/engine/ShotResult.h>
#include <sti/utils/MetaData.h>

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
