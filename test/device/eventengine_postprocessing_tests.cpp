#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <sti/LocalDevice.h>
#include <sti/device/DeviceCollection.h>
#include <sti/device/DeviceID.h>
#include <sti/engine/EngineID.h>
#include <sti/engine/AddSequenceStatus.h>
#include <sti/engine/SequenceResult.h>
#include <sti/engine/EngineJobID.h>
#include <sti/engine/EngineJobStatus.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/EventEngineJob.h>
#include <sti/engine/ParseJobStatus.h>
#include <sti/engine/ParseResult.h>
#include <sti/engine/PlayJobStatus.h>
#include <sti/engine/PostProcessTarget.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/RawEventGroup.h>
#include <sti/engine/RawEventTarget.h>
#include <sti/engine/RawEventTargetChannel.h>
#include <sti/engine/Shot.h>
#include <sti/engine/ShotConfig.h>
#include <sti/engine/ShotResult.h>
#include <sti/engine/SynchronousEvent.h>
#include <sti/utils/Distributer.h>
#include <sti/utils/Configuration.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/MixedValue.h>

#include "LocalEventEngineScheduler.h"
#include "LocalPostProcessingManager.h"
#include <sti/device/DeviceMessageReceiver.h>
#include <sti/device/PersistenceManager.h>
#include <future>
#include "EventEngineDependencyTree.h"
#include "StackTrace.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <system_error>

using STI::Device::ChannelType;
using STI::Device::Device;
using STI::Device::DeviceCollection;
using STI::Device::DeviceID;
using STI::Device::LocalDevice;
using STI::Engine::EngineID;
using STI::Engine::EngineJobID;
using STI::Engine::EngineJobStatus;
using STI::Engine::EngineParsingMessage;
using STI::Engine::EnginePlayingMessage;
using STI::Engine::EventEngineJob;
using STI::Engine::EventEngineJobList;
using STI::Engine::EventEngineJobType;
using STI::Engine::LocalEventEngineScheduler;
using STI::Engine::ParseID;
using STI::Engine::ParseResult;
using STI::Engine::PlayingMessageType;
using STI::Engine::PostProcessTarget;
using STI::Engine::RawEvent;
using STI::Engine::RawEventGroup;
using STI::Engine::RawEventMap;
using STI::Engine::RawEventTarget;
using STI::Engine::RawEventTargetChannel;
using STI::Engine::RawEventType;
using STI::Engine::ShotConfig;
using STI::Engine::ShotID;
using STI::Engine::StackTrace;
using STI::Engine::SynchronousEvent;
using STI::Engine::SynchronousEventVector;
using STI::Utils::Configuration;
using STI::Utils::Distributer;
using STI::Utils::MetaData;
using STI::Utils::MixedValue;
using STI::Utils::MixedValueType;

namespace {

Configuration makeDeviceConfig(const std::string& testName)
{
    static std::atomic<unsigned> counter{0};

    auto root = std::filesystem::temp_directory_path()
        / ("sti3_postprocess_" + testName + "_" + std::to_string(counter++));

    Configuration config;
    config.set("PersistenceManager", "root path", root.string());
    config.set("PersistenceManager", "device subdirectory", "device");
    config.set("EngineManager", "Engine Count", 1);
    return config;
}

class CountingEvent : public SynchronousEvent
{
public:
    CountingEvent(double time, int& loadCount, int& playCount)
        : SynchronousEvent(time), loadCount(loadCount), playCount(playCount) {}

    void loadEvent() override { ++loadCount; }
    void playEvent() override { ++playCount; }
    void collectMeasurementData() override {}
    void stopEvent() override {}
    void pauseEvent() override {}
    void unpauseEvent(bool) override {}

private:
    int& loadCount;
    int& playCount;
};

//Minimal playable device: one output channel and a counting event per parsed event.
class PlayingDevice : public LocalDevice
{
public:
    PlayingDevice(const std::string& name, unsigned short module, const std::string& targetServer)
        : PlayingDevice(name, module, targetServer, makeDeviceConfig(name)) {}

    PlayingDevice(const std::string& name, unsigned short module, const std::string& targetServer, const Configuration& config)
        : LocalDevice(name, "127.0.0.1", module, targetServer, config)
    {
        addChannel(0, ChannelType::Output, MixedValueType::Empty, MixedValueType::Double, "out");
    }

    void setPartnerTarget(const DeviceID& id)
    {
        partnerID = id;
        addEventTarget(id);
    }

    void parseEvents(const RawEventMap& eventsIn, SynchronousEventVector& synchedEvents) override
    {
        RawEventTargetChannel partnerChannel(0);

        for (auto& tuple : eventsIn) {
            synchedEvents.push_back(std::make_shared<CountingEvent>(tuple.first, loadCount, playCount));

            if (!partnerID.empty()) {
                for (auto& rawEvent : tuple.second) {
                    partner(partnerID).addEvent(tuple.first, partnerChannel, rawEvent.value(), rawEvent);
                }
            }
        }
    }

    DeviceID partnerID;
    int loadCount = 0;
    int playCount = 0;
};

std::shared_ptr<LocalEventEngineScheduler> schedulerFor(LocalDevice& device)
{
    std::shared_ptr<LocalEventEngineScheduler> scheduler;
    REQUIRE(device.getEngineScheduler(scheduler));
    REQUIRE(scheduler != nullptr);
    return scheduler;
}

std::unique_ptr<Distributer<DeviceID, Device>> distributeDevices(std::initializer_list<std::shared_ptr<LocalDevice>> devices)
{
    auto distributer = std::make_unique<Distributer<DeviceID, Device>>();
    for (auto& device : devices) {
        REQUIRE(distributer->add(device->getID(), device));
    }
    return distributer;
}

//Build a shot that plays one event on `playerID` and (optionally) declares a
//post-processing request against `target`.
std::shared_ptr<STI::Engine::Shot> makeShot(LocalEventEngineScheduler& scheduler, const DeviceID& playerID,
                                            const PostProcessTarget* target)
{
    ShotConfig config;
    config.jobSourceID.user = "postprocess-test";
    config.jobSourceID.machine = "localhost";

    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(playerID, 0), 10.0, MixedValue(1.0), RawEventType::Play);

    if (target != nullptr) {
        group->addPostProcessRequest(*target, MetaData(), StackTrace());
    }

    return scheduler.createShot(config, group);
}

EngineJobStatus waitForParseTerminal(LocalEventEngineScheduler& scheduler, const ParseID& pid)
{
    for (int i = 0; i < 200; ++i) {
        auto status = scheduler.getStatus(pid);
        if (status == EngineJobStatus::Completed || status == EngineJobStatus::Canceled) {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return scheduler.getStatus(pid);
}

EngineJobStatus waitForShotTerminal(LocalEventEngineScheduler& scheduler, const ShotID& sid)
{
    for (int i = 0; i < 500; ++i) {
        auto status = scheduler.getStatus(sid);
        if (status == EngineJobStatus::Completed || status == EngineJobStatus::Canceled) {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return scheduler.getStatus(sid);
}

std::size_t countParsingMessages(const std::vector<EngineParsingMessage>& messages, const std::string& name)
{
    std::size_t count = 0;
    for (auto& message : messages) {
        if (message.getName() == name) {
            ++count;
        }
    }
    return count;
}

bool hasPlayError(const std::vector<EnginePlayingMessage>& messages, const std::string& name)
{
    for (auto& message : messages) {
        if (message.getType() == PlayingMessageType::Error && message.getName() == name) {
            return true;
        }
    }
    return false;
}

std::shared_ptr<EventEngineJob> findCompletedPlayJob(LocalEventEngineScheduler& scheduler, const ShotID& sid)
{
    auto jobs = scheduler.getJobs(EventEngineJobList::Completed);
    for (auto& job : jobs) {
        if (job != nullptr && job->getJobID().type == EventEngineJobType::Play && job->getJobID().sid == sid) {
            return job;
        }
    }
    return {};
}

std::vector<EngineParsingMessage> parseMessagesFor(LocalEventEngineScheduler& scheduler, const ParseID& pid)
{
    std::shared_ptr<ParseResult> parseResult;
    REQUIRE(scheduler.getParseResult(pid, parseResult));
    REQUIRE(parseResult != nullptr);
    return parseResult->messages;
}

} // namespace


TEST_CASE("Resolvable post-processing target plays normally and dispatches the callback", "[postprocessing][eventengine]")
{
    auto player = std::make_shared<PlayingDevice>("PPPlayer", 1, "root");
    auto analysis = std::make_shared<PlayingDevice>("PPAnalysis", 2, player->getID().getID());

    std::atomic<int> ppCalls{0};
    std::atomic<bool> gotShotResult{false};
    analysis->addPostProcessingTarget("fit", [&](const std::shared_ptr<STI::Engine::ShotResult>& shotResult, const MetaData&) {
        gotShotResult = (shotResult != nullptr);
        ++ppCalls;
        return MetaData();
    });
    //The analysis device pulls the shot result from the owner, so declare the owner
    //as a partner (puts a direct reference to the owner in the analysis collection).
    analysis->addPartner(player->getID());

    auto distributer = distributeDevices({player, analysis});

    std::shared_ptr<DeviceCollection> collection;
    player->getCollection(collection);
    REQUIRE(collection != nullptr);
    REQUIRE(collection->contains(analysis->getID()));

    auto scheduler = schedulerFor(*player);

    //Concrete target (resolved device ID). Abstract/name-only targets are not yet
    //concretized (binding is WIP) and take the warning-and-skip path instead.
    PostProcessTarget target(STI::Engine::RawEventTargetDevice(analysis->getID()), "fit");
    auto shot = makeShot(*scheduler, player->getID(), &target);

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    auto messages = parseMessagesFor(*scheduler, parseStatus.pid);
    CHECK(countParsingMessages(messages, "Missing post-processing target") == 0);
    CHECK(countParsingMessages(messages, "Abstract Shot") == 0);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(player->playCount == 1);

    bool dispatched = false;
    for (int i = 0; i < 200 && !dispatched; ++i) {
        dispatched = (ppCalls.load() > 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(dispatched);
    CHECK(ppCalls.load() == 1);
    CHECK(gotShotResult.load());   //worker pulled the owner's ShotResult and handed it to the callback
}

TEST_CASE("Parse extends the dependency tree with post-process-only target nodes", "[postprocessing][eventengine]")
{
    //The post-process target has no events, so it enters the dependency tree only
    //via the second (additive) getDependants pass over the post-process side-list.
    //Verifying the tree carries both the event owner and the analysis device proves
    //the second pass extended the pre-populated tree instead of replacing it.
    auto player = std::make_shared<PlayingDevice>("PPTreePlayer", 20, "root");
    auto analysis = std::make_shared<PlayingDevice>("PPTreeAnalysis", 21, player->getID().getID());
    auto distributer = distributeDevices({player, analysis});

    auto scheduler = schedulerFor(*player);

    PostProcessTarget target(STI::Engine::RawEventTargetDevice(analysis->getID()), "fit");
    auto shot = makeShot(*scheduler, player->getID(), &target);

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    std::shared_ptr<EventEngineJob> parseJob;
    REQUIRE(scheduler->getJob(EngineJobID(parseStatus.pid), parseJob));
    REQUIRE(parseJob != nullptr);

    std::shared_ptr<STI::Engine::EventEngineDependencyTree> tree;
    REQUIRE(parseJob->getDependencies(tree));
    REQUIRE(tree != nullptr);

    CHECK(tree->hasVertex(player->getID()));     //event-target pass (also the tree root)
    CHECK(tree->hasVertex(analysis->getID()));   //post-process pass extended the same tree
}

TEST_CASE("Post-processing request routes through a two-level hierarchy to a nested target", "[postprocessing][eventengine]")
{
    //Topology: player (job owner) -> subServer -> analysis. The analysis device is
    //reachable from the owner only via subServer (it names subServer as its server,
    //and subServer names player). The owner's collection does not contain analysis
    //directly, so the request must be forwarded one hop (player -> subServer) and then
    //delivered (subServer -> analysis). This exercises the recursive forwarding path.
    auto player = std::make_shared<PlayingDevice>("PPHPlayer", 10, "root");
    auto subServer = std::make_shared<PlayingDevice>("PPHServer", 11, player->getID().getID());
    auto analysis = std::make_shared<PlayingDevice>("PPHAnalysis", 12, subServer->getID().getID());

    std::atomic<int> ppCalls{0};
    std::atomic<bool> gotShotResult{false};
    analysis->addPostProcessingTarget("fit", [&](const std::shared_ptr<STI::Engine::ShotResult>& shotResult, const MetaData&) {
        gotShotResult = (shotResult != nullptr);
        ++ppCalls;
        return MetaData();
    });
    //The nested analysis device pulls the shot result directly from the owner, so
    //declare the owner as a partner regardless of the server hierarchy depth.
    analysis->addPartner(player->getID());

    auto distributer = distributeDevices({player, subServer, analysis});

    //The owner owns subServer but not the nested analysis device.
    std::shared_ptr<DeviceCollection> ownerCollection;
    player->getCollection(ownerCollection);
    REQUIRE(ownerCollection != nullptr);
    REQUIRE(ownerCollection->contains(subServer->getID()));
    REQUIRE_FALSE(ownerCollection->contains(analysis->getID()));

    //The sub-server owns the analysis device.
    std::shared_ptr<DeviceCollection> subServerCollection;
    subServer->getCollection(subServerCollection);
    REQUIRE(subServerCollection != nullptr);
    REQUIRE(subServerCollection->contains(analysis->getID()));

    auto scheduler = schedulerFor(*player);

    PostProcessTarget target(STI::Engine::RawEventTargetDevice(analysis->getID()), "fit");
    auto shot = makeShot(*scheduler, player->getID(), &target);

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    auto messages = parseMessagesFor(*scheduler, parseStatus.pid);
    CHECK(countParsingMessages(messages, "Missing post-processing target") == 0);
    CHECK(countParsingMessages(messages, "Abstract Shot") == 0);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(player->playCount == 1);

    //The forwarded request reaches the nested analysis device's worker.
    bool dispatched = false;
    for (int i = 0; i < 200 && !dispatched; ++i) {
        dispatched = (ppCalls.load() > 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(dispatched);
    CHECK(ppCalls.load() == 1);
    CHECK(gotShotResult.load());   //pulled across the hierarchy from the owner (declared as partner)

    using Admission = STI::Engine::PostProcessAdmission;
    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(player->getPostProcessingManager(base));
    auto owner = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(owner);
    std::shared_ptr<EventEngineJob> job;
    REQUIRE(scheduler->getJob(EngineJobID(parseStatus.pid), job));
    std::shared_ptr<STI::Engine::EventEngineDependencyTree> tree;
    REQUIRE(job->getDependencies(tree));
    STI::Engine::PostProcessRequest rejected(
        PostProcessTarget(STI::Engine::RawEventTargetDevice(analysis->getID()), "missing"), {});
    rejected.identity = {"post/1", 1, "upper"};
    auto replies = scheduler->distributePostProcessing({rejected, rejected}, tree, playStatus.sid, player->getID());
    REQUIRE(replies.size() == 2);
    CHECK(replies[0] == Admission::Accepted);
    CHECK(replies[1] == Admission::Duplicate);
    for (int i = 0; i < 200 && !owner->forwardedAdmission(playStatus.sid, "post/1"); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(owner->forwardedAdmission(playStatus.sid, "post/0") == Admission::Accepted);
    CHECK(owner->forwardedAdmission(playStatus.sid, "post/1") == Admission::Rejected);
    REQUIRE(analysis->getPostProcessingManager(base));
    auto destination = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(destination);
    auto failure = destination->outcome(playStatus.sid, "post/1");
    REQUIRE(failure);
    CHECK(failure->identity.key == "upper");
    CHECK(failure->status == STI::Device::PostProcessingStatus::Failed);
    CHECK_FALSE(owner->outcome(playStatus.sid, "post/1"));
}

TEST_CASE("Missing post-processing target warns but the shot still plays", "[postprocessing][eventengine]")
{
    auto player = std::make_shared<PlayingDevice>("PPWarnPlayer", 3, "root");
    auto distributer = distributeDevices({player});

    auto scheduler = schedulerFor(*player);

    PostProcessTarget target("NoSuchAnalysisDevice", "fit");
    auto shot = makeShot(*scheduler, player->getID(), &target);

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    auto messages = parseMessagesFor(*scheduler, parseStatus.pid);
    CHECK(countParsingMessages(messages, "Missing post-processing target") == 1);
    // Must NOT poison the shot via the abstract-shot path.
    CHECK(countParsingMessages(messages, "Abstract Shot") == 0);

    std::shared_ptr<EventEngineJob> parseJob;
    REQUIRE(scheduler->getJob(EngineJobID(parseStatus.pid), parseJob));
    REQUIRE(parseJob != nullptr);
    CHECK(parseJob->getMissingTargetIDs().empty());

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(player->playCount == 1);

    auto playJob = findCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK_FALSE(hasPlayError(playJob->getPlayMessages(), "Cannot Play Abstract Shot"));
}

TEST_CASE("Missing hard-timed device still hard-errors (separate from post-processing path)", "[postprocessing][eventengine]")
{
    auto player = std::make_shared<PlayingDevice>("PPRegressionPlayer", 4, "root");

    // A hard-timed partner target that is not on the network: the existing
    // abstract-shot machinery must still block play (independent of post-processing).
    DeviceID missingDevice("MissingHardTimedDevice", "127.0.0.1", 99, player->getID().getID());
    player->setPartnerTarget(missingDevice);

    auto distributer = distributeDevices({player});

    auto scheduler = schedulerFor(*player);

    auto shot = makeShot(*scheduler, player->getID(), nullptr);

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    auto messages = parseMessagesFor(*scheduler, parseStatus.pid);
    CHECK(countParsingMessages(messages, "Abstract Shot") == 1);
    CHECK(countParsingMessages(messages, "Missing post-processing target") == 0);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);

    auto playJob = findCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Cannot Play Abstract Shot"));
}

TEST_CASE("Repeated fits stay independent while subsequent shots save and signal PlayComplete", "[postprocessing][eventengine]")
{
    using namespace std::chrono_literals;
    using Message = STI::Device::EngineSchedulerMessage;
    auto player = std::make_shared<PlayingDevice>("PPBlocked", 30, "root");
    auto devices = distributeDevices({player});
    auto scheduler = schedulerFor(*player);
    auto release = std::make_shared<std::promise<void>>();
    auto gate = release->get_future().share();
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto plays = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(player->getMessageReceiver(receiver));
    receiver->addListener<Message>(player->getID(), "play-counter", [plays](const std::shared_ptr<Message>& m) {
        if (m->schedulerMessageType == Message::SchedulerMessageType::PlayComplete) ++*plays;
    });
    player->addPostProcessingTarget("fit", [gate, calls](const auto&, const MetaData& options) {
        if (++*calls == 1) gate.wait_for(15s);
        return options;
    });
    std::shared_ptr<STI::Device::PersistenceManager> persistence;
    REQUIRE(player->getPersistenceManager(persistence));
    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(player->getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(manager);
    bool limited = false;
    SECTION("All fits admitted") {}
    SECTION("Two waiting slots") {
        limited = true;
        manager->configure(2, 5000, 15000);
    }

    PostProcessTarget target(STI::Engine::RawEventTargetDevice(player->getID()), "fit");
    std::vector<ShotID> ids;
    for (int i = 0; i < 3; ++i) {
        ShotConfig config;
        config.jobSourceID.user = "postprocess-test";
        config.jobSourceID.machine = "localhost";
        auto group = std::make_shared<RawEventGroup>("root", "");
        group->addEvent(RawEventTarget(player->getID(), 0), 10.0, MixedValue(1.0), RawEventType::Play);
        MetaData options;
        options.addMetaData("scale", MixedValue(0.5));
        group->addPostProcessRequest(target, options, StackTrace(), "roi");
        group->addPostProcessRequest(target, options, StackTrace(), "roi");
        auto parsed = scheduler->parse(scheduler->createShot(config, group));
        REQUIRE(waitForParseTerminal(*scheduler, parsed.pid) == EngineJobStatus::Completed);
        auto played = scheduler->play(parsed.pid, config.jobSourceID);
        REQUIRE(waitForShotTerminal(*scheduler, played.sid) == EngineJobStatus::Completed);
        CHECK(persistence->findShot(played.sid));
        ids.push_back(played.sid);
        for (int j = 0; j < 200 && (*calls == 0 || *plays <= i); ++j) std::this_thread::sleep_for(5ms);
        CHECK(*calls == 1);
        CHECK(*plays == i + 1);
    }
    CHECK(player->playCount == 3);
    if (limited) {
        CHECK(manager->state().queueDepth == 2);
        CHECK(manager->outcome(ids.back(), "post/1"));
    }
    release->set_value();
    auto lastShot = limited ? ids[1] : ids.back();
    auto lastRequest = limited ? "post/0" : "post/1";
    for (int j = 0; j < 200 && !manager->outcome(lastShot, lastRequest); ++j) std::this_thread::sleep_for(5ms);
    CHECK(*calls == (limited ? 3 : 6));
    for (const auto& id : ids) {
        for (unsigned i = 0; i < 2; ++i) {
            auto outcome = manager->outcome(id, "post/" + std::to_string(i));
            REQUIRE(outcome);
            CHECK(outcome->identity.ordinal == i);
            CHECK(outcome->identity.key == "roi");
            if (limited && (id == ids[2] || (id == ids[1] && i == 1))) {
                CHECK(outcome->status == STI::Device::PostProcessingStatus::Failed);
                CHECK(outcome->errorMessage.find("queue full") != std::string::npos);
                continue;
            }
            CHECK(outcome->status == STI::Device::PostProcessingStatus::Success);
            CHECK_FALSE(outcome->results.contains("key"));
            CHECK(outcome->results.getMetaData("scale").getDouble() == 0.5);
        }
    }
}

TEST_CASE("A lost route settles only the unreachable invocation", "[postprocessing][eventengine]")
{
    using Admission = STI::Engine::PostProcessAdmission;
    using Request = STI::Engine::PostProcessRequest;
    auto player = std::make_shared<PlayingDevice>("PPRoute", 31, "root");
    auto scheduler = schedulerFor(*player);
    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(player->getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(manager);
    Request lost(PostProcessTarget(STI::Engine::RawEventTargetDevice(DeviceID("lost", "localhost", 2)), "fit"), {});
    Request local(PostProcessTarget(STI::Engine::RawEventTargetDevice(player->getID()), "missing"), {});
    lost.identity = {"post/4", 4, "roi"};
    local.identity = {"post/5", 5, "roi"};
    ShotID id;
    auto reply = scheduler->distributePostProcessing({lost, local, local}, nullptr, id, player->getID());
    REQUIRE(reply.size() == 3);
    CHECK(reply[0] == Admission::Unreachable);
    CHECK(reply[1] == Admission::Rejected);
    CHECK(reply[2] == Admission::Duplicate);
    REQUIRE(manager->outcome(id, "post/4"));
    REQUIRE(manager->outcome(id, "post/5"));
    CHECK(manager->outcome(id, "post/4")->errorMessage.find("route") != std::string::npos);
    CHECK(manager->outcome(id, "post/5")->errorMessage.find("unregistered") != std::string::npos);
}

TEST_CASE("Routing worker startup failure settles one fit and preserves PlayComplete", "[postprocessing][eventengine]")
{
    using namespace std::chrono_literals;
    using Manager = STI::Device::LocalPostProcessingManager;
    using Admission = STI::Engine::PostProcessAdmission;
    using Message = STI::Device::EngineSchedulerMessage;

    class FailOnceManager : public Manager
    {
    public:
        using Manager::Manager;
        std::thread launchRoutingWorker(std::function<void()> run) override
        {
            if (first) {
                first = false;
                throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
            }
            return std::thread(std::move(run));
        }
        bool first = true;
    };
    class Player : public PlayingDevice
    {
    public:
        using PlayingDevice::PlayingDevice;
        std::shared_ptr<Manager> manager = std::make_shared<FailOnceManager>(getID(), nullptr, nullptr, nullptr);
        bool getPostProcessingManager(std::shared_ptr<STI::Device::PostProcessingManager>& result) override
        {
            result = manager;
            return true;
        }
    };

    auto player = std::make_shared<Player>("PPStart", 32, "root");
    auto analysis = std::make_shared<PlayingDevice>("PPRetry", 33, player->getID().getID());
    analysis->addPartner(player->getID());
    auto calls = std::make_shared<std::atomic<int>>(0);
    analysis->addPostProcessingTarget("fit", [calls](const auto&, const auto&) {
        ++*calls;
        return MetaData();
    });
    auto devices = distributeDevices({player, analysis});
    auto scheduler = schedulerFor(*player);
    auto plays = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(player->getMessageReceiver(receiver));
    receiver->addListener<Message>(player->getID(), "startup", [plays](const std::shared_ptr<Message>& m) {
        if (m->schedulerMessageType == Message::SchedulerMessageType::PlayComplete) ++*plays;
    });

    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(player->getID(), 0), 10.0, MixedValue(1.0), RawEventType::Play);
    PostProcessTarget target(STI::Engine::RawEventTargetDevice(analysis->getID()), "fit");
    group->addPostProcessRequest(target, {}, StackTrace());
    group->addPostProcessRequest(target, {}, StackTrace());
    ShotConfig config;
    config.jobSourceID.user = "startup-test";
    config.jobSourceID.machine = "localhost";
    auto parsed = scheduler->parse(scheduler->createShot(config, group));
    REQUIRE(waitForParseTerminal(*scheduler, parsed.pid) == EngineJobStatus::Completed);
    auto played = scheduler->play(parsed.pid, config.jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, played.sid) == EngineJobStatus::Completed);
    auto manager = player->manager;
    for (int i = 0; i < 400 && (!*plays || !*calls || !manager->forwardedAdmission(played.sid, "post/1")); ++i)
        std::this_thread::sleep_for(5ms);

    CHECK(*plays == 1);
    CHECK(*calls == 1);
    CHECK(manager->forwardedAdmission(played.sid, "post/0") == Admission::Unreachable);
    auto failure = manager->outcome(played.sid, "post/0");
    REQUIRE(failure);
    CHECK(failure->status == STI::Device::PostProcessingStatus::Failed);
    CHECK(failure->errorMessage.find("routing worker") != std::string::npos);
    CHECK(manager->forward({"fit", played.sid, player->getID(), {}, {"post/0", 0}}, {}) == Admission::Duplicate);
    CHECK(manager->forwardedAdmission(played.sid, "post/1") == Admission::Accepted);
}

TEST_CASE("Replaying one parse runs each fit once per ShotID", "[postprocessing][eventengine]")
{
    using namespace std::chrono_literals;
    auto player = std::make_shared<PlayingDevice>("PPReplay", 34, "root");
    auto calls = std::make_shared<std::atomic<int>>(0);
    player->addPostProcessingTarget("fit", [calls](const auto&, const auto&) {
        ++*calls;
        return MetaData();
    });
    auto devices = distributeDevices({player});
    auto scheduler = schedulerFor(*player);
    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(player->getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(manager);
    PostProcessTarget target(STI::Engine::RawEventTargetDevice(player->getID()), "fit");
    auto shot = makeShot(*scheduler, player->getID(), &target);
    auto parsed = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parsed.pid) == EngineJobStatus::Completed);
    std::vector<ShotID> ids;
    for (int i = 0; i < 2; ++i) {
        auto played = scheduler->play(parsed.pid, shot->getShotConfig().jobSourceID);
        REQUIRE(waitForShotTerminal(*scheduler, played.sid) == EngineJobStatus::Completed);
        ids.push_back(played.sid);
        for (int j = 0; j < 400 && !manager->outcome(played.sid, "post/0"); ++j)
            std::this_thread::sleep_for(5ms);
        auto outcome = manager->outcome(played.sid, "post/0");
        REQUIRE(outcome);
        CHECK(outcome->status == STI::Device::PostProcessingStatus::Success);
        CHECK(manager->admit("fit", played.sid, player->getID(), {}, outcome->identity)
              == STI::Engine::PostProcessAdmission::Duplicate);
        CHECK(*calls == i + 1);
    }
    CHECK_FALSE(ids.front() == ids.back());
    CHECK(player->playCount == 2);
}

TEST_CASE("Forwarding assigns separate IDs before routing identical unnumbered requests", "[postprocessing][eventengine]")
{
    using namespace std::chrono_literals;
    using Admission = STI::Engine::PostProcessAdmission;
    using Manager = STI::Device::LocalPostProcessingManager;
    auto player = std::make_shared<PlayingDevice>("PPOwner", 35, "root");
    auto analysis = std::make_shared<PlayingDevice>("PPFit", 36, player->getID().getID());
    analysis->addPartner(player->getID());
    auto calls = std::make_shared<std::atomic<int>>(0);
    analysis->addPostProcessingTarget("fit", [calls](const auto&, const auto&) {
        ++*calls;
        return MetaData();
    });
    auto devices = distributeDevices({player, analysis});
    auto scheduler = schedulerFor(*player);
    PostProcessTarget target(STI::Engine::RawEventTargetDevice(analysis->getID()), "fit");
    auto shot = makeShot(*scheduler, player->getID(), &target);
    auto parsed = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parsed.pid) == EngineJobStatus::Completed);
    std::shared_ptr<EventEngineJob> job;
    REQUIRE(scheduler->getJob(EngineJobID(parsed.pid), job));
    std::shared_ptr<STI::Engine::EventEngineDependencyTree> tree;
    REQUIRE(job->getDependencies(tree));
    auto played = scheduler->play(parsed.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, played.sid) == EngineJobStatus::Completed);

    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(player->getPostProcessingManager(base));
    auto owner = std::dynamic_pointer_cast<Manager>(base);
    REQUIRE(owner);
    REQUIRE(analysis->getPostProcessingManager(base));
    auto destination = std::dynamic_pointer_cast<Manager>(base);
    REQUIRE(destination);
    // A caller at the destination can reserve an ID unknown to the owner.
    const auto ownerID = player->getID();
    REQUIRE(destination->admit("fit", played.sid, ownerID, {}, {"route/0"}) == Admission::Accepted);
    CHECK(destination->admit("fit", played.sid, ownerID, {}, {"route/0"}) == Admission::Duplicate);

    using Message = STI::Device::PostProcessingCompleteMessage;
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(analysis->getMessageReceiver(receiver));
    auto routed = std::make_shared<std::promise<std::vector<std::string>>>();
    auto ready = routed->get_future();
    receiver->addListener<Message>(analysis->getID(), "route-ids",
        [routed, sid = played.sid, ids = std::vector<std::string>{}](const std::shared_ptr<Message>& message) mutable {
            const auto& id = message->identity.requestId;
            if (message->shotID == sid && id.starts_with("route/") && id != "route/0") {
                ids.push_back(id);
                if (ids.size() == 2) routed->set_value(ids);
            }
        });
    STI::Engine::PostProcessRequest request(target, {});
    auto retry = request;
    retry.identity.requestId = "post/0";
    auto replies = scheduler->distributePostProcessing({request, request, retry}, tree, played.sid, player->getID());
    REQUIRE(replies.size() == 3);
    CHECK(replies[0] == Admission::Accepted);
    CHECK(replies[2] == Admission::Duplicate);
    REQUIRE(replies[1] == Admission::Accepted);
    REQUIRE(ready.wait_for(2s) == std::future_status::ready);
    auto ids = ready.get();
    CHECK(ids.front() != ids.back());
    ids.push_back("post/0");
    for (const auto& id : ids) {
        for (int i = 0; i < 400 && (!destination->outcome(played.sid, id) ||
             !owner->forwardedAdmission(played.sid, id)); ++i)
            std::this_thread::sleep_for(5ms);
        CHECK(owner->forwardedAdmission(played.sid, id) == Admission::Accepted);
        auto outcome = destination->outcome(played.sid, id);
        REQUIRE(outcome);
        CHECK(outcome->identity.requestId == id);
        CHECK(outcome->status == STI::Device::PostProcessingStatus::Success);
    }
    REQUIRE(destination->outcome(played.sid, "route/0"));
    CHECK(*calls == 4);
}

TEST_CASE("Standalone playback ignores sequence declarations and final analysis bypasses a busy shot worker",
          "[eventengine][sequenceanalysis]")
{
    using namespace std::chrono_literals;
    using namespace STI::Engine;
    auto owner = std::make_shared<PlayingDevice>("Owner", 54, "root");
    auto device = std::make_shared<PlayingDevice>("Analysis", 55, owner->getID().getID());
    device->addPartner(owner->getID());
    auto distribution = distributeDevices({owner, device});
    auto scheduler = schedulerFor(*owner);
    auto started = std::make_shared<std::promise<void>>();
    auto busy = started->get_future();
    auto release = std::make_shared<std::promise<void>>();
    device->addPostProcessingTarget("mean", [started, gate = release->get_future().share()](auto, const auto&) {
        started->set_value();
        gate.wait_for(6s);
        return MetaData{};
    });
    auto finished = std::make_shared<std::promise<SequenceID>>();
    auto ready = finished->get_future();
    device->addPostProcessingSequenceTarget("mean", [finished](auto result, const auto&) {
        finished->set_value(result->seqid);
        return MetaData{};
    });
    PostProcessTarget target(RawEventTargetDevice(device->getID()), "mean");
    auto shot = makeShot(*scheduler, owner->getID(), &target);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    group->postProcessSequence({target});
    group->postProcessSequence({PostProcessTarget("Unreachable", "missing")});
    auto parse = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    CHECK(countParsingMessages(parseMessagesFor(*scheduler, parse.pid), "Missing post-processing target") == 0);
    auto source = shot->getShotConfig().jobSourceID;
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(waitForShotTerminal(*scheduler, play.sid) == EngineJobStatus::Completed);
    REQUIRE(busy.wait_for(2s) == std::future_status::ready);
    CHECK(ready.wait_for(0s) == std::future_status::timeout);

    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    plan->postProcessSequence({PostProcessTarget("Analysis", "mean")});
    auto id = scheduler->addSequence(plan, source).seqid;
    auto status = ready.wait_for(2s);
    release->set_value();
    REQUIRE(status == std::future_status::ready);
    CHECK(ready.get() == id);
}

TEST_CASE("Local partner collects a successful result beside a failed invocation",
          "[eventengine][postprocessing][collection]")
{
    using namespace std::chrono_literals;
    using namespace STI::Engine;
    auto owner = std::make_shared<PlayingDevice>("Owner", 56, "root");
    auto analysis = std::make_shared<PlayingDevice>("Analysis", 57, owner->getID().getID());
    analysis->addPartner(owner->getID());
    auto distribution = distributeDevices({owner, analysis});
    auto scheduler = schedulerFor(*owner);
    analysis->addPostProcessingTarget("mean", [](auto, const auto& options) {
        if (options.contains("bad")) throw std::runtime_error("bad image");
        MetaData results;
        results.addMetaData("mean", 5.0);
        return results;
    });
    auto complete = std::make_shared<std::promise<std::shared_ptr<SequenceResult>>>();
    auto ready = complete->get_future();
    analysis->addPostProcessingSequenceTarget("summary", [complete](auto result, const auto&) {
        complete->set_value(result);
        return MetaData{};
    });
    PostProcessTarget target(RawEventTargetDevice(analysis->getID()), "mean");
    auto shot = makeShot(*scheduler, owner->getID(), &target);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    MetaData bad;
    bad.addMetaData("bad", true);
    group->addPostProcessRequest(target, bad, StackTrace());
    group->postProcessSequence({PostProcessTarget("Analysis", "summary"), {}, {}, target});
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    SequenceIndex index(0, 0);
    plan->addEntry(index, {});
    auto source = shot->getShotConfig().jobSourceID;
    auto id = scheduler->addSequence(plan, source).seqid;
    auto parse = scheduler->parse(shot, SequenceEntryID(id, index));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(waitForShotTerminal(*scheduler, play.sid) == EngineJobStatus::Completed);
    REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    auto result = ready.get();
    REQUIRE(result->rows);
    REQUIRE(result->rows->size() == 1);
    const auto& row = result->rows->front();
    CHECK(row.shotID == play.sid);
    REQUIRE(row.matches.size() == 2);
    REQUIRE(row.matches[0].result);
    CHECK(row.matches[0].result->getMetaData("mean").getDouble() == 5.0);
    CHECK(row.matches[1].status == "failed");
    CHECK(row.matches[1].error.find("bad image") != std::string::npos);
}

TEST_CASE("Collection settles generated IDs and retries through local and partner dispatch",
          "[eventengine][postprocessing][collection][delivery]")
{
    using namespace std::chrono_literals;
    using namespace STI::Engine;
    auto owner = std::make_shared<PlayingDevice>("Owner", 56, "root");
    const bool routed = GENERATE(false, true);
    CAPTURE(routed);
    auto partner = std::make_shared<PlayingDevice>("Partner", 57, owner->getID().getID());
    partner->addPartner(owner->getID());
    auto distribution = distributeDevices({owner, partner});
    auto tree = std::make_shared<EventEngineDependencyTree>();
    tree->addVertex(owner->getID());
    REQUIRE(tree->addEdge(owner->getID(), partner->getID()));
    auto analysis = routed ? partner : owner;
    auto scheduler = schedulerFor(*owner);
    auto complete = std::make_shared<std::promise<std::shared_ptr<SequenceResult>>>();
    auto ready = complete->get_future();
    analysis->addPostProcessingSequenceTarget("summary", [complete](auto result, const auto&) {
        complete->set_value(result);
        return MetaData{};
    });
    PostProcessTarget target(RawEventTargetDevice(analysis->getID()), "mean");
    auto shot = makeShot(*scheduler, owner->getID(), nullptr);
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    SequenceIndex index(0, 0);
    plan->addEntry(index, {});
    plan->addEntry(SequenceIndex(1, 0), {});
    plan->postProcessSequence({PostProcessTarget(routed ? "Partner" : "Owner", "summary"), {}, {}, target});
    auto source = shot->getShotConfig().jobSourceID;
    auto id = scheduler->addSequence(plan, source).seqid;
    auto parse = scheduler->parse(shot, SequenceEntryID(id, index));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(waitForShotTerminal(*scheduler, play.sid) == EngineJobStatus::Completed);
    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(analysis->getPostProcessingManager(base));
    auto mgr = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(mgr);
    using Admission = PostProcessAdmission;
    PostProcessRequest request(target, {});
    auto send = [&] {
        return scheduler->distributePostProcessing({request}, tree, play.sid, owner->getID()).at(0);
    };
    size_t count = 1;
    bool success = false;
    auto calls = std::make_shared<std::atomic<int>>(0);
    SECTION("two generated IDs") {
        count = 2;
        REQUIRE(send() == (routed ? Admission::Accepted : Admission::Rejected));
        REQUIRE(send() == (routed ? Admission::Accepted : Admission::Rejected));
    }
    SECTION("generated IDs retain declaration order across digit boundaries") {
        count = 12;
        for (size_t i = 0; i < count; ++i) {
            request.identity.key = std::to_string(i);
            REQUIRE(send() == (routed ? Admission::Accepted : Admission::Rejected));
        }
    }
    SECTION("duplicate with settled outcome") {
        request.identity.requestId = "manual";
        REQUIRE(mgr->admit("mean", play.sid, owner->getID(), {}, request.identity) == Admission::Rejected);
        REQUIRE(mgr->outcome(play.sid, "manual"));
        REQUIRE(send() == (routed ? Admission::Accepted : Admission::Duplicate));
        REQUIRE(send() == Admission::Duplicate);
    }
    SECTION("duplicate on a different target creates no match") {
        count = 0;
        request.identity.requestId = "manual";
        REQUIRE(mgr->admit("different", play.sid, owner->getID(), {}, request.identity)
                == Admission::Rejected);
        REQUIRE(send() == (routed ? Admission::Accepted : Admission::Duplicate));
        REQUIRE(send() == Admission::Duplicate);
    }
    SECTION("active and completed duplicates preserve the original key and options") {
        const bool settled = GENERATE(false, true);
        CAPTURE(settled);
        success = true;
        auto started = std::make_shared<std::promise<void>>();
        auto release = std::make_shared<std::promise<void>>();
        auto gate = release->get_future().share();
        analysis->addPostProcessingTarget("mean", [calls, started, gate](auto, const auto&) {
            if (++*calls == 1) started->set_value();
            gate.wait_for(3s);
            MetaData result;
            result.addMetaData("mean", 7.0);
            return result;
        });
        MetaData original, retry;
        original.addMetaData("roi", std::string("upper"));
        retry.addMetaData("roi", std::string("lower"));
        REQUIRE(mgr->admit("mean", play.sid, owner->getID(), original, {"manual", 0, "upper"})
                == Admission::Accepted);
        REQUIRE(started->get_future().wait_for(2s) == std::future_status::ready);
        if (settled) {
            release->set_value();
            for (int i = 0; i < 1000 && !mgr->outcome(play.sid, "manual"); ++i)
                std::this_thread::sleep_for(1ms);
            REQUIRE(mgr->outcome(play.sid, "manual"));
        }
        request = PostProcessRequest(target, retry);
        request.identity = {"manual", 1, "lower"};
        CHECK(send() == (routed ? Admission::Accepted : Admission::Duplicate));
        CHECK(send() == Admission::Duplicate);
        if (!settled) release->set_value();
    }
    SECTION("fresh explicit ID") {
        request.identity.requestId = "manual";
        REQUIRE(send() == (routed ? Admission::Accepted : Admission::Rejected));
    }
    scheduler->cancelSequence(id);
    REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    auto view = ready.get();
    REQUIRE(view->rows);
    const auto& matches = view->rows->at(0).matches;
    REQUIRE(matches.size() == count);
    if (count == 2) CHECK(matches.front().requestId != matches.back().requestId);
    if (count == 12)
        for (size_t i = 0; i < count; ++i) CHECK(matches[i].key == std::to_string(i));
    for (const auto& match : matches) {
        CHECK_FALSE(match.requestId.empty());
        CHECK(mgr->outcome(play.sid, match.requestId));
        if (success) {
            CHECK(*calls == 1);
            CHECK(match.key == "upper");
            CHECK(match.options.getMetaData("roi").getString() == "upper");
            REQUIRE(match.result);
            CHECK(match.result->getMetaData("mean").getDouble() == 7.0);
        } else {
            CHECK(match.status == "failed");
            CHECK(match.error.find("unregistered") != std::string::npos);
        }
    }
    CHECK(mgr->pendingCollections().empty());
}

TEST_CASE("Queued and running partner IDs age only after settlement",
          "[postprocessing][collection][delivery]")
{
    using namespace std::chrono_literals;
    using namespace STI::Engine;
    using Admission = PostProcessAdmission;
    auto owner = std::make_shared<PlayingDevice>("Owner", 56, "root");
    auto partner = std::make_shared<PlayingDevice>("Partner", 57, owner->getID().getID());
    partner->addPartner(owner->getID());
    auto distribution = distributeDevices({owner, partner});
    auto tree = std::make_shared<EventEngineDependencyTree>();
    tree->addVertex(owner->getID());
    REQUIRE(tree->addEdge(owner->getID(), partner->getID()));
    auto scheduler = schedulerFor(*owner);
    auto complete = std::make_shared<std::promise<std::shared_ptr<SequenceResult>>>();
    auto ready = complete->get_future();
    partner->addPostProcessingSequenceTarget("summary", [complete](auto result, const auto&) {
        complete->set_value(result);
        return MetaData{};
    });
    auto started = std::make_shared<std::promise<void>>();
    std::promise<void> release;
    auto gate = release.get_future().share();
    partner->addPostProcessingTarget("mean", [started, gate, first = true](auto, const auto&) mutable {
        if (first) started->set_value();
        first = false;
        gate.wait_for(8s);
        MetaData result;
        result.addMetaData("mean", 7.0);
        return result;
    });
    PostProcessTarget target(RawEventTargetDevice(partner->getID()), "mean");
    auto shot = makeShot(*scheduler, owner->getID(), nullptr);
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    SequenceIndex index(0, 0);
    plan->addEntry(index, {});
    plan->addEntry(SequenceIndex(1, 0), {});
    plan->postProcessSequence({PostProcessTarget("Partner", "summary"), {}, {}, target});
    auto source = shot->getShotConfig().jobSourceID;
    auto id = scheduler->addSequence(plan, source).seqid;
    auto parse = scheduler->parse(shot, SequenceEntryID(id, index));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(waitForShotTerminal(*scheduler, play.sid) == EngineJobStatus::Completed);
    std::shared_ptr<STI::Device::PostProcessingManager> base;
    REQUIRE(owner->getPostProcessingManager(base));
    auto mgr = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);
    REQUIRE(partner->getPostProcessingManager(base));
    auto dest = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(base);

    REQUIRE(mgr);
    REQUIRE(dest);
    PostProcessRequest running(target, {}), queued(target, {});
    running.identity.requestId = "running";
    queued.identity.requestId = "queued";
    queued.identity.ordinal = 1;
    auto send = [&](const auto& request, const auto& route) {
        return scheduler->distributePostProcessing({request}, route, play.sid, owner->getID()).at(0);
    };
    REQUIRE(send(running, tree) == Admission::Accepted);
    REQUIRE(started->get_future().wait_for(2s) == std::future_status::ready);
    REQUIRE(send(queued, tree) == Admission::Accepted);
    for (int i = 0; i < 2000 && mgr->state().outstandingRoutes; ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE(mgr->forwardedAdmission(play.sid, "queued") == Admission::Accepted);
    auto reject = [&](int i) {
        return mgr->admit("missing", play.sid, owner->getID(), {}, {std::to_string(i)});
    };
    for (int i = 0; i < 4096; ++i) REQUIRE(reject(i) == Admission::Rejected);
    CHECK(send(running, nullptr) == Admission::Duplicate);
    CHECK(send(queued, nullptr) == Admission::Duplicate);
    scheduler->cancelSequence(id);
    CHECK(ready.wait_for(100ms) == std::future_status::timeout);
    release.set_value();
    REQUIRE(ready.wait_for(2s) == std::future_status::ready);
    auto result = ready.get();
    REQUIRE(result->rows);
    const auto& matches = result->rows->at(0).matches;
    REQUIRE(matches.size() == 2);
    for (const auto& match : matches) {
        REQUIRE(match.status == "ok");
        REQUIRE(match.result);
        CHECK(match.result->getMetaData("mean").getDouble() == 7.0);
    }

    // The queued callback completed second. Only its ID remains in the
    // owner's window after 4,095 more completions.
    for (int i = 4096; i < 8191; ++i) REQUIRE(reject(i) == Admission::Rejected);
    CHECK(send(queued, nullptr) == Admission::Duplicate);
    CHECK(send(running, nullptr) == Admission::Unreachable);
    CHECK(send(queued, nullptr) == Admission::Unreachable);
    CHECK(mgr->state().records == 4096);
}
