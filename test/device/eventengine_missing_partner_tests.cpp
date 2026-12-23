#include <catch2/catch_test_macros.hpp>

#include <sti/LocalDevice.h>
#include <sti/device/DeviceCollection.h>
#include <sti/device/DeviceID.h>
#include <sti/engine/EngineJobID.h>
#include <sti/engine/EngineID.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/EventEngineJob.h>
#include <sti/engine/EventEngineJobList.h>
#include <sti/engine/AddSequenceStatus.h>
#include <sti/engine/ParseJobStatus.h>
#include <sti/engine/ParseResult.h>
#include <sti/engine/PlayJobStatus.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/RawEventGroup.h>
#include <sti/engine/RawEventTarget.h>
#include <sti/engine/RawEventTargetChannel.h>
#include <sti/engine/Shot.h>
#include <sti/engine/ShotConfig.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/SynchronousEvent.h>
#include <sti/utils/Distributer.h>
#include <sti/utils/Configuration.h>
#include <sti/utils/MixedValue.h>

#include "EventEngine.h"
#include "LocalEventEngineScheduler.h"
#include "MasterTrigger.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <mutex>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

using STI::Device::ChannelType;
using STI::Device::Device;
using STI::Device::DeviceCollection;
using STI::Device::DeviceID;
using STI::Device::LocalDevice;
using STI::Engine::EngineJobID;
using STI::Engine::EngineID;
using STI::Engine::EngineJobStatus;
using STI::Engine::EngineParsingMessage;
using STI::Engine::EnginePlayingMessage;
using STI::Engine::EventEngineScheduler;
using STI::Engine::EventEngineJob;
using STI::Engine::EventEngineJobList;
using STI::Engine::EventEngineJobType;
using STI::Engine::LocalEventEngineScheduler;
using STI::Engine::MasterTrigger;
using STI::Engine::ParseID;
using STI::Engine::ParseResult;
using STI::Engine::PlayingMessageType;
using STI::Engine::RawEvent;
using STI::Engine::RawEventGroup;
using STI::Engine::RawEventMap;
using STI::Engine::RawEventTarget;
using STI::Engine::RawEventTargetChannel;
using STI::Engine::RawEventType;
using STI::Engine::ShotConfig;
using STI::Engine::ShotID;
using STI::Engine::SynchronousEvent;
using STI::Engine::SynchronousEventVector;
using STI::Utils::Configuration;
using STI::Utils::Distributer;
using STI::Utils::MixedValue;
using STI::Utils::MixedValueType;

namespace {

Configuration makeDeviceConfig(const std::string& testName)
{
    static std::atomic<unsigned> counter{0};

    auto root = std::filesystem::temp_directory_path()
        / ("sti3_missing_partner_" + testName + "_" + std::to_string(counter++));

    Configuration config;
    config.set("PersistenceManager", "root path", root.string());
    config.set("PersistenceManager", "device subdirectory", "device");
    config.set("EngineManager", "Engine Count", 1);
    return config;
}

Configuration makeFastPlaybackTimeoutConfig(const std::string& testName)
{
    auto config = makeDeviceConfig(testName);
    config.set("EngineManager", "PlayReady Timeout ms", 50);
    config.set("EngineManager", "Trigger Timeout ms", 50);
    config.set("EngineManager", "PlayComplete Grace ms", 50);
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

class BlockingBeforePlayEvent : public SynchronousEvent
{
public:
    BlockingBeforePlayEvent(double time, int& loadCount, int& playCount)
        : SynchronousEvent(time), loadCount(loadCount), playCount(playCount) {}

    void waitBeforePlay() override
    {
        std::unique_lock<std::mutex> lock(blockMutex);
        blockCondition.wait(lock, [this]() { return stopRequested; });
    }

    void loadEvent() override { ++loadCount; }
    void playEvent() override { ++playCount; }
    void collectMeasurementData() override {}
    void stopEvent() override
    {
        std::unique_lock<std::mutex> lock(blockMutex);
        stopRequested = true;
        blockCondition.notify_all();
    }
    void pauseEvent() override {}
    void unpauseEvent(bool) override {}

private:
    int& loadCount;
    int& playCount;
    bool stopRequested = false;
    std::mutex blockMutex;
    std::condition_variable blockCondition;
};

//Simulates a device whose playback outlives the server's PlayComplete grace
//(e.g., slow measurement collection) but eventually finishes on its own.
class DelayedPlayEvent : public SynchronousEvent
{
public:
    DelayedPlayEvent(double time, int& loadCount, int& playCount, std::chrono::milliseconds delay)
        : SynchronousEvent(time), loadCount(loadCount), playCount(playCount), delay(delay) {}

    void waitBeforePlay() override
    {
        std::unique_lock<std::mutex> lock(blockMutex);
        blockCondition.wait_for(lock, delay, [this]() { return stopRequested; });
    }

    void loadEvent() override { ++loadCount; }
    void playEvent() override { ++playCount; }
    void collectMeasurementData() override {}
    void stopEvent() override
    {
        std::unique_lock<std::mutex> lock(blockMutex);
        stopRequested = true;
        blockCondition.notify_all();
    }
    void pauseEvent() override {}
    void unpauseEvent(bool) override {}

private:
    int& loadCount;
    int& playCount;
    std::chrono::milliseconds delay;
    bool stopRequested = false;
    std::mutex blockMutex;
    std::condition_variable blockCondition;
};

//Simulates a device whose playEvent fails (e.g., hardware error at play time).
class ErroringPlayEvent : public SynchronousEvent
{
public:
    ErroringPlayEvent(double time, int& loadCount, int& playCount)
        : SynchronousEvent(time), loadCount(loadCount), playCount(playCount) {}

    void loadEvent() override { ++loadCount; }
    void playEvent() override
    {
        ++playCount;
        addError("Play error") << "Simulated device play failure.";
    }
    void collectMeasurementData() override {}
    void stopEvent() override {}
    void pauseEvent() override {}
    void unpauseEvent(bool) override {}

private:
    int& loadCount;
    int& playCount;
};

class FakePlayReadyEngine : public STI::Engine::EventEngine
{
public:
    explicit FakePlayReadyEngine(const DeviceID& deviceID)
        : deviceID(deviceID) {}

    void play(EventEngineJob&) override {}
    void play(const EngineJobID&, const std::shared_ptr<STI::Engine::TriggerCallback>&, bool) override {}
    void trigger() override {}
    void trigger(const DeviceID&) override {}
    void stop() override { stopped = true; }
    void pause() override {}
    void unpause(bool) override {}
    void clear() override {}

    DeviceID getDeviceID() const override { return deviceID; }
    STI::Engine::EngineState getState() const override
    {
        return stopped ? STI::Engine::EngineState::Parsed : STI::Engine::EngineState::PlayReady;
    }

    std::shared_ptr<STI::Engine::ParsedDependencyTree> getParsedTree() const override { return {}; }
    bool getParseResult(const ParseID&, std::shared_ptr<ParseResult>& parseResult) const override
    {
        parseResult.reset();
        return false;
    }

private:
    DeviceID deviceID;
    bool stopped = false;
};

//Simulates the successful end of remote playback while holding PlayComplete until
//the server has observed Parsed. This makes the state/message handoff race deterministic.
class ParsedBeforePlayCompleteEngine : public STI::Engine::EventEngine
{
public:
    ParsedBeforePlayCompleteEngine(const DeviceID& deviceID, LocalDevice* device)
        : deviceID(deviceID), device(device) {}

    ~ParsedBeforePlayCompleteEngine() override
    {
        stop();
        if (completionThread.joinable()) {
            completionThread.join();
        }
    }

    void play(EventEngineJob&) override {}

    void play(const EngineJobID& jobID,
              const std::shared_ptr<STI::Engine::TriggerCallback>& callback,
              bool) override
    {
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            activeJobID = jobID;
            triggerCallback = callback;
            state = STI::Engine::EngineState::WaitingForTrigger;
        }

        if (callback != nullptr) {
            callback->ready(deviceID);
        }
    }

    void trigger() override
    {
        std::shared_ptr<STI::Engine::TriggerCallback> callback;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            if (state != STI::Engine::EngineState::WaitingForTrigger || stopped) {
                return;
            }
            state = STI::Engine::EngineState::Playing;
            callback = triggerCallback;
        }

        if (callback != nullptr) {
            callback->triggerFired(deviceID);
        }

        completionThread = std::thread([this]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));

            {
                std::lock_guard<std::mutex> lock(stateMutex);
                if (stopped) {
                    return;
                }
                state = STI::Engine::EngineState::Parsed;
            }

            {
                std::unique_lock<std::mutex> lock(stateMutex);
                parsedObservedCondition.wait_for(lock, std::chrono::seconds(1), [this]() {
                    return parsedObserved || stopped;
                });
                if (stopped) {
                    return;
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(20));

            {
                std::lock_guard<std::mutex> lock(stateMutex);
                if (stopped) {
                    return;
                }
            }

            auto message = std::make_shared<STI::Device::EngineSchedulerMessage>(
                deviceID,
                STI::Device::EngineSchedulerMessage::SchedulerMessageType::PlayComplete);
            message->jobID = activeJobID;
            message->engineState = STI::Engine::EngineState::Parsed;
            device->sendMessage(message);
        });
    }

    void trigger(const DeviceID&) override { trigger(); }

    void stop() override
    {
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            stopped = true;
            state = STI::Engine::EngineState::Parsed;
        }
        parsedObservedCondition.notify_all();
    }

    void pause() override {}
    void unpause(bool) override {}
    void clear() override { stop(); }

    DeviceID getDeviceID() const override { return deviceID; }

    STI::Engine::EngineState getState() const override
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        if (state == STI::Engine::EngineState::Parsed) {
            parsedObserved = true;
            parsedObservedCondition.notify_all();
        }
        return state;
    }

    std::shared_ptr<STI::Engine::ParsedDependencyTree> getParsedTree() const override { return {}; }
    bool getParseResult(const ParseID&, std::shared_ptr<ParseResult>& parseResult) const override
    {
        parseResult.reset();
        return false;
    }

private:
    DeviceID deviceID;
    LocalDevice* device;
    EngineJobID activeJobID;
    std::shared_ptr<STI::Engine::TriggerCallback> triggerCallback;
    mutable std::mutex stateMutex;
    mutable std::condition_variable parsedObservedCondition;
    mutable bool parsedObserved = false;
    STI::Engine::EngineState state = STI::Engine::EngineState::PlayReady;
    bool stopped = false;
    std::thread completionThread;
};

enum class PlayJobInterception
{
    None,
    Drop,
    FakePlayReadyNoArm,
    ParsedBeforePlayComplete
};

class StallingScheduler : public EventEngineScheduler
{
public:
    StallingScheduler(const std::shared_ptr<LocalEventEngineScheduler>& realScheduler, LocalDevice* device)
        : realScheduler(realScheduler), device(device) {}

    STI::Engine::ParseJobStatus parse(const std::shared_ptr<STI::Engine::Shot>& shot) override
    {
        return realScheduler->parse(shot);
    }

    STI::Engine::ParseJobStatus parse(const std::shared_ptr<STI::Engine::Shot>& shot, const STI::Engine::SequenceEntryID& sequenceEntryID) override
    {
        return realScheduler->parse(shot, sequenceEntryID);
    }

    STI::Engine::ParseJobStatus parse(const std::shared_ptr<STI::Engine::Shot>& shot, const STI::Engine::SequenceID& sequenceID) override
    {
        return realScheduler->parse(shot, sequenceID);
    }

    STI::Engine::PlayJobStatus play(const ParseID& parseID, const STI::Engine::EngineJobSourceID& source) override
    {
        return realScheduler->play(parseID, source);
    }

    STI::Engine::AddSequenceStatus addSequence(const std::shared_ptr<STI::Engine::Sequence>& sequence, const STI::Engine::EngineJobSourceID& source) override
    {
        return realScheduler->addSequence(sequence, source);
    }

    void closeSequence(const STI::Engine::SequenceID& seqid) override { realScheduler->closeSequence(seqid); }
    void cancelSequence(const STI::Engine::SequenceID& seqid) override { realScheduler->cancelSequence(seqid); }

    EngineJobStatus getStatus(const ParseID& pid) override { return realScheduler->getStatus(pid); }
    EngineJobStatus getStatus(const ShotID& sid) override { return realScheduler->getStatus(sid); }
    EngineJobStatus getStatus(const STI::Engine::SequenceID& seqID) override { return realScheduler->getStatus(seqID); }

    bool getDependencyParser(std::shared_ptr<STI::Engine::EventEngineDependencyParser>& dependencyParser) override
    {
        return realScheduler->getDependencyParser(dependencyParser);
    }

    bool getJob(const EngineJobID& id, std::shared_ptr<EventEngineJob>& job) const override
    {
        return realScheduler->getJob(id, job);
    }

    void addJob(const std::shared_ptr<EventEngineJob>& newJob) override
    {
        if (newJob != nullptr && newJob->getJobID().type == EventEngineJobType::Play) {
            if (playJobInterception == PlayJobInterception::Drop) {
                stalledJobs.push_back(newJob);
                return;
            }
            if (playJobInterception == PlayJobInterception::FakePlayReadyNoArm
                || playJobInterception == PlayJobInterception::ParsedBeforePlayComplete) {
                sendFakePlayReady(newJob);
                return;
            }
        }

        realScheduler->addJob(newJob);
    }

    std::vector<STI::Engine::PostProcessAdmission> distributePostProcessing(const std::vector<STI::Engine::PostProcessRequest>& requests,
                                  const std::shared_ptr<STI::Engine::EventEngineDependencyTree>& tree,
                                  const ShotID& shotID, const STI::Device::DeviceID& jobOwnerID) override
    {
        return realScheduler->distributePostProcessing(requests, tree, shotID, jobOwnerID);
    }

    void sendFakePlayReady(const std::shared_ptr<EventEngineJob>& newJob)
    {
        if (device == nullptr || newJob == nullptr) {
            return;
        }

        std::shared_ptr<STI::Engine::EventEngine> engine;
        if (playJobInterception == PlayJobInterception::ParsedBeforePlayComplete) {
            if (parsedBeforeCompleteEngine == nullptr) {
                parsedBeforeCompleteEngine = std::make_shared<ParsedBeforePlayCompleteEngine>(device->getID(), device);
            }
            engine = parsedBeforeCompleteEngine;
        }
        else {
            if (fakeEngine == nullptr) {
                fakeEngine = std::make_shared<FakePlayReadyEngine>(device->getID());
            }
            engine = fakeEngine;
        }

        auto playReadyMessage = std::make_shared<STI::Device::EngineSchedulerMessage>(
            device->getID(),
            STI::Device::EngineSchedulerMessage::SchedulerMessageType::PlayReady);
        playReadyMessage->jobID = newJob->getJobID();
        playReadyMessage->engineState = STI::Engine::EngineState::PlayReady;
        playReadyMessage->setEngine(engine);

        device->sendMessage(playReadyMessage);
    }

    void cancelJob(const EngineJobID& jobID) override { realScheduler->cancelJob(jobID); }
    void cancelAll() override { realScheduler->cancelAll(); }

    std::set<EngineJobID> getJobIDs(const EventEngineJobList& jobListType) const override
    {
        return realScheduler->getJobIDs(jobListType);
    }

    std::vector<std::shared_ptr<EventEngineJob>> getJobs(const EventEngineJobList& jobListType) const override
    {
        return realScheduler->getJobs(jobListType);
    }

    std::shared_ptr<STI::Engine::Shot> createShot(const ShotConfig& shotConfig, const std::shared_ptr<RawEventGroup>& eventGroup) override
    {
        return realScheduler->createShot(shotConfig, eventGroup);
    }

    void setEngineFactory(const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory) override
    {
        realScheduler->setEngineFactory(engineFactory);
    }

    void getEngineIDs(std::set<EngineID>& engineIDs) const override { realScheduler->getEngineIDs(engineIDs); }
    STI::Engine::EngineState getEngineState(const EngineID& engineID) const override { return realScheduler->getEngineState(engineID); }
    void getEngineStates(std::map<EngineID, STI::Engine::EngineState>& engineStates) const override { realScheduler->getEngineStates(engineStates); }
    void clearEngine(const EngineID& engineID) override { realScheduler->clearEngine(engineID); }
    void stopEngine(const EngineID& engineID) override { realScheduler->stopEngine(engineID); }

    bool getParseResult(const ParseID& parseID, std::shared_ptr<ParseResult>& parseResult) const override
    {
        return realScheduler->getParseResult(parseID, parseResult);
    }

    bool getShotResult(const ShotID& shotID, std::shared_ptr<STI::Engine::ShotResult>& shotResult) const override
    {
        return realScheduler->getShotResult(shotID, shotResult);
    }

    bool getLastParseResult(const EngineID& engineID, std::shared_ptr<ParseResult>& parseResult) const override
    {
        return realScheduler->getLastParseResult(engineID, parseResult);
    }

    bool getLastShotResult(const EngineID& engineID, std::shared_ptr<STI::Engine::ShotResult>& shotResult) const override
    {
        return realScheduler->getLastShotResult(engineID, shotResult);
    }

    PlayJobInterception playJobInterception = PlayJobInterception::None;
    std::vector<std::shared_ptr<EventEngineJob>> stalledJobs;

private:
    std::shared_ptr<LocalEventEngineScheduler> realScheduler;
    LocalDevice* device;
    std::shared_ptr<FakePlayReadyEngine> fakeEngine;
    std::shared_ptr<ParsedBeforePlayCompleteEngine> parsedBeforeCompleteEngine;
};

class PartnerGeneratingDevice : public LocalDevice
{
public:
    PartnerGeneratingDevice(const std::string& name, unsigned short module, const std::string& targetServer)
        : PartnerGeneratingDevice(name, module, targetServer, makeDeviceConfig(name))
    {
    }

    PartnerGeneratingDevice(const std::string& name, unsigned short module, const std::string& targetServer, const Configuration& config)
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
            if (blockBeforePlay) {
                synchedEvents.push_back(std::make_shared<BlockingBeforePlayEvent>(tuple.first, loadCount, playCount));
            }
            else if (errorOnPlay) {
                synchedEvents.push_back(std::make_shared<ErroringPlayEvent>(tuple.first, loadCount, playCount));
                //A later event that is never played once the error aborts the play loop.
                //Without stop-on-error teardown this wedges the measurement thread in
                //waitForPlayComplete, deadlocking the engine's play thread at the join.
                synchedEvents.push_back(std::make_shared<CountingEvent>(tuple.first + 1000000, loadCount, playCount));
            }
            else if (playDelay.count() > 0) {
                synchedEvents.push_back(std::make_shared<DelayedPlayEvent>(tuple.first, loadCount, playCount, playDelay));
            }
            else {
                synchedEvents.push_back(std::make_shared<CountingEvent>(tuple.first, loadCount, playCount));
            }

            if (generatePartnerEvents && !partnerID.empty()) {
                for (auto& rawEvent : tuple.second) {
                    if (useDirectRawPartnerEvents) {
                        RawEvent partnerEvent(
                            RawEventTarget(partnerID, partnerChannel),
                            tuple.first,
                            rawEvent.value(),
                            0,
                            rawEvent.type());
                        addEvent(partnerEvent, rawEvent);
                    }
                    else {
                        partner(partnerID).addEvent(tuple.first, partnerChannel, rawEvent.value(), rawEvent);
                    }
                }
            }
        }
    }

    DeviceID partnerID;
    bool generatePartnerEvents = true;
    bool useDirectRawPartnerEvents = false;
    bool blockBeforePlay = false;
    bool errorOnPlay = false;
    std::chrono::milliseconds playDelay{0};
    int loadCount = 0;
    int playCount = 0;
};

class PlayReadyStallDevice : public PartnerGeneratingDevice
{
public:
    PlayReadyStallDevice(const std::string& name, unsigned short module, const std::string& targetServer)
        : PartnerGeneratingDevice(name, module, targetServer) {}

    PlayReadyStallDevice(const std::string& name, unsigned short module, const std::string& targetServer, const Configuration& config)
        : PartnerGeneratingDevice(name, module, targetServer, config) {}

    using PartnerGeneratingDevice::getEngineScheduler;

    bool getEngineScheduler(std::shared_ptr<EventEngineScheduler>& scheduler) override
    {
        if (playJobInterception == PlayJobInterception::None) {
            return LocalDevice::getEngineScheduler(scheduler);
        }

        if (stallingScheduler == nullptr) {
            std::shared_ptr<LocalEventEngineScheduler> realScheduler;
            if (!LocalDevice::getEngineScheduler(realScheduler) || realScheduler == nullptr) {
                return false;
            }
            stallingScheduler = std::make_shared<StallingScheduler>(realScheduler, this);
        }

        stallingScheduler->playJobInterception = playJobInterception;
        scheduler = stallingScheduler;
        return true;
    }

    PlayJobInterception playJobInterception = PlayJobInterception::None;
    std::shared_ptr<StallingScheduler> stallingScheduler;
};

std::shared_ptr<LocalEventEngineScheduler> schedulerFor(PartnerGeneratingDevice& device)
{
    std::shared_ptr<LocalEventEngineScheduler> scheduler;
    REQUIRE(device.getEngineScheduler(scheduler));
    REQUIRE(scheduler != nullptr);
    return scheduler;
}

std::shared_ptr<STI::Engine::Shot> makeShot(LocalEventEngineScheduler& scheduler, const DeviceID& targetID)
{
    ShotConfig config;
    config.jobSourceID.user = "missing-partner-test";
    config.jobSourceID.machine = "localhost";

    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(targetID, 0), 10.0, MixedValue(1.0), RawEventType::Play);

    return scheduler.createShot(config, group);
}

std::unique_ptr<Distributer<DeviceID, Device>> distributeDevices(std::initializer_list<std::shared_ptr<PartnerGeneratingDevice>> devices)
{
    // Distribution updates membership synchronously, but scheduler listeners
    // are registered on the collection thread. Wait only for accepted peers.
    struct Registered : STI::Utils::LocalCollectionListenerAdapter<DeviceID> {
        std::mutex mutex;
        std::condition_variable changed;
        std::set<DeviceID> seen;
        void add(const DeviceID& id) override
        {
            std::lock_guard lock(mutex);
            seen.insert(id);
            changed.notify_all();
        }
    };
    std::vector<std::shared_ptr<Registered>> listeners;
    for (auto& device : devices) {
        listeners.push_back(std::make_shared<Registered>());
        device->addCollectionListener(listeners.back());
    }
    auto distributer = std::make_unique<Distributer<DeviceID, Device>>();
    for (auto& device : devices) {
        REQUIRE(distributer->add(device->getID(), device));
    }
    auto listener = listeners.begin();
    for (auto& device : devices) {
        std::shared_ptr<DeviceCollection> collection;
        device->getCollection(collection);
        std::set<DeviceID> accepted;
        collection->getIDs(accepted);
        auto ready = *listener++;
        std::unique_lock lock(ready->mutex);
        REQUIRE(ready->changed.wait_for(lock, std::chrono::seconds(3), [&] {
            return ready->seen == accepted;
        }));
    }
    return distributer;
}

std::unique_ptr<Distributer<DeviceID, Device>> distributeWithDelayedTarget(
    const std::shared_ptr<PartnerGeneratingDevice>& server,
    const std::shared_ptr<PartnerGeneratingDevice>& target)
{
    using namespace std::chrono_literals;
    // The collection notifies listeners in registration order on another
    // thread. The scheduler must be listening before the target can reply.
    struct Ready : STI::Utils::LocalCollectionListenerAdapter<DeviceID> {
        DeviceID target;
        std::promise<void> entered, release, added;
        void add(const DeviceID& id) override
        {
            if (id == target) added.set_value();
            else {
                entered.set_value();
                release.get_future().wait_for(3s);
            }
        }
    };
    auto ready = std::make_shared<Ready>();
    ready->target = target->getID();
    server->addCollectionListener(ready);
    auto added = ready->added.get_future();
    auto earlier = std::make_shared<PartnerGeneratingDevice>("Earlier", 120, server->getID().getID());
    auto distributer = distributeDevices({server});
    SECTION("immediate distribution") {
        REQUIRE(distributer->add(target->getID(), target));
    }
    SECTION("target notification queued behind an earlier device") {
        REQUIRE(distributer->add(earlier->getID(), earlier));
        REQUIRE(ready->entered.get_future().wait_for(3s) == std::future_status::ready);
        REQUIRE(distributer->add(target->getID(), target));
        CHECK(added.wait_for(0s) == std::future_status::timeout);
        ready->release.set_value();
    }
    REQUIRE(added.wait_for(3s) == std::future_status::ready);
    return distributer;
}

template<class ID>
EngineJobStatus waitForTerminal(LocalEventEngineScheduler& scheduler, const ID& id, int polls)
{
    for (int i = 0; i < polls; ++i) {
        auto status = scheduler.getStatus(id);
        if (status == EngineJobStatus::Completed || status == EngineJobStatus::Canceled) {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // Preserve the deadline result, but keep routing and both devices alive
    // until the worker acknowledges cancellation on a failed assertion.
    const auto status = scheduler.getStatus(id);
    if (status == EngineJobStatus::Running || status == EngineJobStatus::New) {
        scheduler.cancelJob(id);
        scheduler.waitForSettlement(id);
    }
    return status;
}

EngineJobStatus waitForParseTerminal(LocalEventEngineScheduler& scheduler, const ParseID& pid)
{
    return waitForTerminal(scheduler, pid, 200);
}

EngineJobStatus waitForShotTerminal(LocalEventEngineScheduler& scheduler, const ShotID& sid)
{
    return waitForTerminal(scheduler, sid, 500);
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

std::shared_ptr<EventEngineJob> waitForCompletedPlayJob(LocalEventEngineScheduler& scheduler, const ShotID& sid)
{
    for (int i = 0; i < 500; ++i) {
        auto job = findCompletedPlayJob(scheduler, sid);
        if (job != nullptr) {
            return job;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return findCompletedPlayJob(scheduler, sid);
}

void requireAbstractParse(LocalEventEngineScheduler& scheduler, const ParseID& pid, const DeviceID& missingID)
{
    std::shared_ptr<ParseResult> parseResult;
    REQUIRE(scheduler.getParseResult(pid, parseResult));
    REQUIRE(parseResult != nullptr);

    CHECK(countParsingMessages(parseResult->messages, "Abstract Shot") == 1);

	std::shared_ptr<EventEngineJob> parseJob;
	REQUIRE(scheduler.getJob(EngineJobID(pid), parseJob));
	REQUIRE(parseJob != nullptr);
	CHECK(countParsingMessages(parseJob->getParsingMessages(), "Abstract Shot") == 1);
	CHECK(parseJob->getMissingTargetIDs().contains(missingID));
}

void requireConcreteParse(LocalEventEngineScheduler& scheduler, const ParseID& pid)
{
    std::shared_ptr<ParseResult> parseResult;
    REQUIRE(scheduler.getParseResult(pid, parseResult));
    REQUIRE(parseResult != nullptr);

    CHECK(countParsingMessages(parseResult->messages, "Abstract Shot") == 0);

	std::shared_ptr<EventEngineJob> parseJob;
	REQUIRE(scheduler.getJob(EngineJobID(pid), parseJob));
	REQUIRE(parseJob != nullptr);
	CHECK(countParsingMessages(parseJob->getParsingMessages(), "Abstract Shot") == 0);
	CHECK(parseJob->getMissingTargetIDs().empty());
}

} // namespace

TEST_CASE("MasterTrigger retains a stop before the arm wait", "[eventengine][sequence][startup]")
{
    DeviceID local("Local", "127.0.0.1", 200, "root");
    MasterTrigger trigger(local);
    std::vector<DeviceID> pending;
    trigger.arm(std::vector<DeviceID>{});
    trigger.arm(local);
    trigger.stop();
    trigger.ready(local);  // A late callback cannot restart the stopped play.
    CHECK_FALSE(trigger.waitForArmFor(std::chrono::milliseconds(20), pending));
    CHECK(pending.empty());

    trigger.arm(std::vector<DeviceID>{local});
    trigger.ready(local);
    CHECK(trigger.waitForArmFor(std::chrono::milliseconds(20), pending));
}

TEST_CASE("MasterTrigger bounded arm wait reports pending devices")
{
    DeviceID triggerID("Trigger", "127.0.0.1", 200, "root");
    DeviceID readyID("Ready", "127.0.0.1", 201, "root");
    DeviceID pendingID("Pending", "127.0.0.1", 202, "root");

    MasterTrigger trigger(triggerID);
    trigger.arm(std::vector<DeviceID>{readyID, pendingID});
    trigger.ready(readyID);

    std::vector<DeviceID> pending;
    CHECK_FALSE(trigger.waitForArmFor(std::chrono::milliseconds(20), pending));
    REQUIRE(pending.size() == 1);
    CHECK(pending.front() == pendingID);

    trigger.stop();
}

TEST_CASE("Declared missing partner keeps its target ID without entering the device collection")
{
    PartnerGeneratingDevice server("Server", 1, "root");
    DeviceID missingPartner("MissingPartner", "127.0.0.1", 2, server.getID().getID());

    server.setPartnerTarget(missingPartner);

    CHECK(server.partner(missingPartner).getID() == missingPartner);

    std::shared_ptr<DeviceCollection> collection;
    server.getCollection(collection);
    REQUIRE(collection != nullptr);

    std::set<DeviceID> ids;
    collection->getIDs(ids);
    CHECK(ids.empty());
}

TEST_CASE("Event target declared without target server is owned by local device")
{
    PartnerGeneratingDevice server("Server", 2, "root");
    DeviceID targetWithoutServer("NoServerTarget", "127.0.0.1", 7);

    server.setPartnerTarget(targetWithoutServer);

    std::set<DeviceID> eventTargets;
    server.getEventTargets(eventTargets);
    REQUIRE(eventTargets.size() == 1);

    auto declaredTarget = *eventTargets.begin();
    CHECK(declaredTarget.getID() == targetWithoutServer.getID());
    CHECK(declaredTarget.getTargetServerID() == server.getID().getID());
    CHECK(server.partner(targetWithoutServer).getID().getTargetServerID() == server.getID().getID());
}

TEST_CASE("Missing partner-generated target makes parse abstract and blocks play")
{
    PartnerGeneratingDevice server("Server", 3, "root");
    DeviceID missingPartner("MissingPartner", "127.0.0.1", 4, server.getID().getID());
    server.setPartnerTarget(missingPartner);

    auto scheduler = schedulerFor(server);
    auto shot = makeShot(*scheduler, server.getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireAbstractParse(*scheduler, parseStatus.pid, missingPartner);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);   //the job lands in the completed list asynchronously after the status turns terminal
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Cannot Play Abstract Shot"));
    CHECK(server.loadCount == 0);
    CHECK(server.playCount == 0);

    std::shared_ptr<STI::Engine::ShotResult> shotResult;
    CHECK_FALSE(scheduler->getShotResult(playStatus.sid, shotResult));
}

TEST_CASE("Missing partner remains abstract when its target server differs from the parsing server")
{
    PartnerGeneratingDevice server("Server", 5, "root");
    DeviceID missingPartner("MissingPartner", "127.0.0.1", 6, "127.0.0.1/99/OtherServer");
    server.setPartnerTarget(missingPartner);

    auto scheduler = schedulerFor(server);
    auto shot = makeShot(*scheduler, server.getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireAbstractParse(*scheduler, parseStatus.pid, missingPartner);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);   //the job lands in the completed list asynchronously after the status turns terminal
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Cannot Play Abstract Shot"));
    CHECK(server.playCount == 0);
}

TEST_CASE("Missing declared partner without generated events warns but remains playable")
{
    auto server = std::make_shared<PartnerGeneratingDevice>("OptionalPartnerServer", 110, "root");
    auto generator = std::make_shared<PartnerGeneratingDevice>("OptionalPartnerGenerator", 111, server->getID().getID());
    DeviceID missingOwner("MissingPartnerOwner", "127.0.0.1", 112, "root");
    DeviceID missingPartner("OptionalMissingPartner", "127.0.0.1", 113, missingOwner.getID());

    generator->setPartnerTarget(missingPartner);
    generator->generatePartnerEvents = false;

    auto distributer = distributeDevices({server, generator});
    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, generator->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    std::shared_ptr<ParseResult> parseResult;
    REQUIRE(scheduler->getParseResult(parseStatus.pid, parseResult));
    REQUIRE(parseResult != nullptr);
    CHECK(countParsingMessages(parseResult->messages, "Event Target Device Missing") > 0);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);
    CHECK(generator->loadCount == 1);
    CHECK(generator->playCount == 1);
}

TEST_CASE("Missing downstream partner with generated events remains abstract")
{
    auto server = std::make_shared<PartnerGeneratingDevice>("RequiredPartnerServer", 114, "root");
    auto generator = std::make_shared<PartnerGeneratingDevice>("RequiredPartnerGenerator", 115, server->getID().getID());
    DeviceID missingOwner("MissingRequiredPartnerOwner", "127.0.0.1", 116, "root");
    DeviceID missingPartner("RequiredMissingPartner", "127.0.0.1", 117, missingOwner.getID());

    generator->setPartnerTarget(missingPartner);

    auto distributer = distributeDevices({server, generator});
    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, generator->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);

    std::shared_ptr<ParseResult> parseResult;
    REQUIRE(scheduler->getParseResult(parseStatus.pid, parseResult));
    REQUIRE(parseResult != nullptr);
    CHECK(countParsingMessages(parseResult->messages, "Event Target Device Missing") > 0);
    requireAbstractParse(*scheduler, parseStatus.pid, missingPartner);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);
    CHECK(generator->loadCount == 0);
    CHECK(generator->playCount == 0);
}

TEST_CASE("Connected partner-generated target resolves when target server differs from parsing device")
{
    DeviceID serverID("Server1", "127.0.0.1", 50, "root");
    auto dev1 = std::make_shared<PartnerGeneratingDevice>("Dev1", 51, serverID.getID());
    auto dev2 = std::make_shared<PartnerGeneratingDevice>("Dev2", 52, serverID.getID());
    dev1->setPartnerTarget(dev2->getID());

    auto distributer = distributeDevices({dev1, dev2});

    std::shared_ptr<DeviceCollection> collection;
    dev1->getCollection(collection);
    REQUIRE(collection != nullptr);
    CHECK(collection->contains(dev2->getID()));

    auto scheduler = schedulerFor(*dev1);
    auto shot = makeShot(*scheduler, dev1->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(dev1->loadCount == 1);
    CHECK(dev1->playCount == 1);
    CHECK(dev2->loadCount == 1);
    CHECK(dev2->playCount == 1);
}

TEST_CASE("Server-owned partner-generated target resolves through normal target server")
{
    auto server = std::make_shared<PartnerGeneratingDevice>("UsualServer1", 70, "root");
    auto dev1 = std::make_shared<PartnerGeneratingDevice>("UsualDev1", 71, server->getID().getID());
    auto dev2 = std::make_shared<PartnerGeneratingDevice>("UsualDev2", 72, server->getID().getID());
    dev1->setPartnerTarget(dev2->getID());

    auto distributer = distributeDevices({server, dev1, dev2});

    std::shared_ptr<DeviceCollection> collection;
    server->getCollection(collection);
    REQUIRE(collection != nullptr);
    CHECK(collection->contains(dev1->getID()));
    CHECK(collection->contains(dev2->getID()));

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, dev1->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(server->loadCount == 0);
    CHECK(server->playCount == 0);
    CHECK(dev1->loadCount == 1);
    CHECK(dev1->playCount == 1);
    CHECK(dev2->loadCount == 1);
    CHECK(dev2->playCount == 1);
}

TEST_CASE("Server cancels play when owned target loses parsed engine before play")
{
    auto server = std::make_shared<PartnerGeneratingDevice>("RobustServer", 80, "root");
    auto target = std::make_shared<PartnerGeneratingDevice>("RobustTarget", 81, server->getID().getID());

    auto distributer = distributeDevices({server, target});

    std::shared_ptr<DeviceCollection> collection;
    server->getCollection(collection);
    REQUIRE(collection != nullptr);
    REQUIRE(collection->contains(target->getID()));

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto targetScheduler = schedulerFor(*target);
    targetScheduler->clearEngine(EngineID(1));

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);   //the job lands in the completed list asynchronously after the status turns terminal
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Owned device state invalid"));
    CHECK(target->loadCount == 0);
    CHECK(target->playCount == 0);
}

TEST_CASE("Server cancels play when owned target never reports PlayReady")
{
    auto serverConfig = makeFastPlaybackTimeoutConfig("PlayReadyTimeoutServer");
    auto server = std::make_shared<PartnerGeneratingDevice>("PlayReadyTimeoutServer", 90, "root", serverConfig);
    auto target = std::make_shared<PlayReadyStallDevice>("PlayReadyTimeoutTarget", 91, server->getID().getID());

    auto distributer = distributeDevices({server, target});

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    target->playJobInterception = PlayJobInterception::Drop;

    auto start = std::chrono::steady_clock::now();
    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Owned device PlayReady timeout"));
    CHECK(target->loadCount == 0);
    CHECK(target->playCount == 0);
}

TEST_CASE("Server cancels play when owned target never reports PlayComplete")
{
    auto serverConfig = makeFastPlaybackTimeoutConfig("PlayCompleteTimeoutServer");
    serverConfig.set("EngineManager", "Max Measurement Grace ms", 0);   //strict grace: no extension while target is Playing
    auto server = std::make_shared<PartnerGeneratingDevice>("PlayCompleteTimeoutServer", 92, "root", serverConfig);
    auto target = std::make_shared<PartnerGeneratingDevice>("PlayCompleteTimeoutTarget", 93, server->getID().getID());
    target->blockBeforePlay = true;

    auto distributer = distributeDevices({server, target});

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto start = std::chrono::steady_clock::now();
    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Owned device PlayComplete timeout"));
    CHECK(target->loadCount == 1);
    CHECK(target->playCount == 0);
}

TEST_CASE("Server extends PlayComplete wait while owned target is verifiably still Playing")
{
    auto serverConfig = makeFastPlaybackTimeoutConfig("MeasurementGraceServer");
    // Leave enough time for the target's Playing state to become observable on
    // slower CI runners while keeping the simulated play longer than the grace.
    serverConfig.set("EngineManager", "PlayComplete Grace ms", 200);
    serverConfig.set("EngineManager", "Max Measurement Grace ms", 10000);
    serverConfig.set("EngineManager", "Measurement Poll ms", 50);
    auto server = std::make_shared<PartnerGeneratingDevice>("MeasurementGraceServer", 96, "root", serverConfig);
    auto target = std::make_shared<PartnerGeneratingDevice>("MeasurementGraceTarget", 97, server->getID().getID());
    target->playDelay = std::chrono::milliseconds(500);     //outlives the 200 ms grace, then completes

    auto distributer = distributeDevices({server, target});

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(!hasPlayError(playJob->getPlayMessages(), "Owned device PlayComplete timeout"));
    CHECK(target->loadCount == 1);
    CHECK(target->playCount == 1);
}

TEST_CASE("Server allows PlayComplete delivery after owned target reports Parsed", "[eventengine][playcomplete]")
{
    auto serverConfig = makeFastPlaybackTimeoutConfig("ParsedBeforePlayCompleteServer");
    serverConfig.set("EngineManager", "PlayComplete Grace ms", 100);
    serverConfig.set("EngineManager", "Max Measurement Grace ms", 2000);
    serverConfig.set("EngineManager", "Measurement Poll ms", 20);
    auto server = std::make_shared<PartnerGeneratingDevice>("ParsedBeforePlayCompleteServer", 118, "root", serverConfig);
    auto target = std::make_shared<PlayReadyStallDevice>("ParsedBeforePlayCompleteTarget", 119, server->getID().getID());

    auto distributer = distributeWithDelayedTarget(server, target);
    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    target->playJobInterception = PlayJobInterception::ParsedBeforePlayComplete;

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(!hasPlayError(playJob->getPlayMessages(), "Owned device PlayComplete timeout"));
}

TEST_CASE("Device play error cancels the shot promptly instead of wedging the engine")
{
    auto server = std::make_shared<PartnerGeneratingDevice>("PlayErrorServer", 100, "root");
    auto target = std::make_shared<PartnerGeneratingDevice>("PlayErrorTarget", 101, server->getID().getID());
    target->errorOnPlay = true;

    auto distributer = distributeDevices({server, target});

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto start = std::chrono::steady_clock::now();
    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);

    //The erroring device must stop its own remaining events, drain measurement collection,
    //and report PlayComplete (with the error) immediately -- the server should not need its
    //PlayComplete grace timeout (2000 ms default) to notice the failure.
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1500));

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Play error"));
}

TEST_CASE("Server cancels a stuck target at the measurement grace bound")
{
    auto serverConfig = makeFastPlaybackTimeoutConfig("MeasurementGraceBoundServer");
    serverConfig.set("EngineManager", "Max Measurement Grace ms", 300);
    serverConfig.set("EngineManager", "Measurement Poll ms", 50);
    auto server = std::make_shared<PartnerGeneratingDevice>("MeasurementGraceBoundServer", 98, "root", serverConfig);
    auto target = std::make_shared<PartnerGeneratingDevice>("MeasurementGraceBoundTarget", 99, server->getID().getID());
    target->blockBeforePlay = true;     //stays in Playing until stopped

    auto distributer = distributeDevices({server, target});

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto start = std::chrono::steady_clock::now();
    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);
    auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed >= std::chrono::milliseconds(300));   //waited through the max measurement grace
    CHECK(elapsed < std::chrono::seconds(5));           //but still cancelled promptly afterwards

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Owned device PlayComplete timeout"));
}

TEST_CASE("Server cancels play when owned target reports PlayReady but never arms")
{
    auto serverConfig = makeFastPlaybackTimeoutConfig("TriggerTimeoutServer");
    auto server = std::make_shared<PartnerGeneratingDevice>("TriggerTimeoutServer", 94, "root", serverConfig);
    auto target = std::make_shared<PlayReadyStallDevice>("TriggerTimeoutTarget", 95, server->getID().getID());

    auto distributer = distributeWithDelayedTarget(server, target);

    auto scheduler = schedulerFor(*server);
    auto shot = makeShot(*scheduler, target->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    target->playJobInterception = PlayJobInterception::FakePlayReadyNoArm;

    auto start = std::chrono::steady_clock::now();
    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Canceled);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

    auto playJob = waitForCompletedPlayJob(*scheduler, playStatus.sid);
    REQUIRE(playJob != nullptr);
    CHECK(hasPlayError(playJob->getPlayMessages(), "Owned device trigger timeout"));
    CHECK(target->loadCount == 0);
    CHECK(target->playCount == 0);
}

TEST_CASE("Connected event target can be declared without target server ID")
{
    DeviceID serverID("Server1", "127.0.0.1", 55, "root");
    auto dev1 = std::make_shared<PartnerGeneratingDevice>("NoServerDev1", 56, serverID.getID());
    auto dev2 = std::make_shared<PartnerGeneratingDevice>("NoServerDev2", 57, serverID.getID());
    DeviceID dev2WithoutServer(dev2->getID().getName(), dev2->getID().getAddress(), dev2->getID().getModule());
    dev1->setPartnerTarget(dev2WithoutServer);

    std::set<DeviceID> eventTargets;
    dev1->getEventTargets(eventTargets);
    REQUIRE(eventTargets.size() == 1);
    CHECK(eventTargets.begin()->getTargetServerID() == dev1->getID().getID());

    auto distributer = distributeDevices({dev1, dev2});

    CHECK(dev1->partner(dev2WithoutServer).getID().getTargetServerID() == serverID.getID());

    auto scheduler = schedulerFor(*dev1);
    auto shot = makeShot(*scheduler, dev1->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(dev1->playCount == 1);
    CHECK(dev2->playCount == 1);
}

TEST_CASE("Direct raw partner events resolve without target server ID")
{
    DeviceID serverID("Server1", "127.0.0.1", 58, "root");
    auto dev1 = std::make_shared<PartnerGeneratingDevice>("DirectRawDev1", 59, serverID.getID());
    auto dev2 = std::make_shared<PartnerGeneratingDevice>("DirectRawDev2", 60, serverID.getID());
    DeviceID dev2WithoutServer(dev2->getID().getName(), dev2->getID().getAddress(), dev2->getID().getModule());
    dev1->setPartnerTarget(dev2WithoutServer);
    dev1->useDirectRawPartnerEvents = true;

    auto distributer = distributeDevices({dev1, dev2});

    auto scheduler = schedulerFor(*dev1);
    auto shot = makeShot(*scheduler, dev1->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(dev1->playCount == 1);
    CHECK(dev2->playCount == 1);
}

TEST_CASE("Nested connected partner-generated targets resolve through acting partner servers")
{
    DeviceID serverID("Server1", "127.0.0.1", 60, "root");
    auto dev1 = std::make_shared<PartnerGeneratingDevice>("NestedDev1", 61, serverID.getID());
    auto dev2 = std::make_shared<PartnerGeneratingDevice>("NestedDev2", 62, serverID.getID());
    auto dev3 = std::make_shared<PartnerGeneratingDevice>("NestedDev3", 63, serverID.getID());
    dev1->setPartnerTarget(dev2->getID());
    dev2->setPartnerTarget(dev3->getID());

    auto distributer = distributeDevices({dev1, dev2, dev3});

    auto scheduler = schedulerFor(*dev1);
    auto shot = makeShot(*scheduler, dev1->getID());

    auto parseStatus = scheduler->parse(shot);
    REQUIRE(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    requireConcreteParse(*scheduler, parseStatus.pid);

    auto playStatus = scheduler->play(parseStatus.pid, shot->getShotConfig().jobSourceID);
    REQUIRE(waitForShotTerminal(*scheduler, playStatus.sid) == EngineJobStatus::Completed);

    CHECK(dev1->playCount == 1);
    CHECK(dev2->playCount == 1);
    CHECK(dev3->playCount == 1);
}
