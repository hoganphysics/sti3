#include "LocalPostProcessingManager.h"
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <sti/LocalDevice.h>
#include <sti/device/DeviceID.h>
#include <sti/engine/AddSequenceStatus.h>
#include <sti/engine/EngineConflictPolicy.h>
#include <sti/engine/EngineJobSourceID.h>
#include <sti/engine/EngineJobStatus.h>
#include <sti/engine/ParsedVar.h>
#include <sti/engine/ParseJobStatus.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/RawEventGroup.h>
#include <sti/engine/RawEventTarget.h>
#include <sti/engine/ResultTicketManager.h>
#include <sti/engine/Sequence.h>
#include <sti/engine/STI_Exception.h>
#include <limits>
#include <sti/engine/SequenceID.h>
#include <sti/engine/Shot.h>
#include <sti/engine/ShotConfig.h>
#include <sti/engine/SynchronousEvent.h>
#include <sti/utils/Configuration.h>
#include <sti/utils/Distributer.h>
#include <sti/utils/BinaryData.h>
#include <sti/utils/Image.h>
#include <sti/utils/MixedValue.h>

#include "LocalEventEngineScheduler.h"
#include "LocalEventEngineJob.h"
#include "LocalEventEngineFactory.h"
#include "LocalDeviceMessageDispatcher.h"
#include "LocalDeviceMessageHandler.h"
#include "EventEngine.h"
#include "LocalFileServer.h"
#include "LocalPersistenceManager.h"
#include "TransientRepository.h"
#include <sti/device/DeviceMessageReceiver.h>
#include <sti/engine/SequenceResult.h>
#include <sti/engine/PlayJobStatus.h>
#include <sti/engine/ShotResult.h>
#include <sti/engine/EngineState.h>
#include <future>
#include <sti/engine/EventEngineJob.h>
#include <vector>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <thread>

using STI::Device::ChannelType;
using STI::Device::DeviceID;
using STI::Device::LocalDevice;
using STI::Engine::AddSequenceStatus;
using STI::Engine::EngineJobSourceID;
using STI::Engine::EngineJobStatus;
using STI::Engine::LocalEventEngineScheduler;
using STI::Engine::ParsedVar;
using STI::Engine::ParseID;
using STI::Engine::RawEventGroup;
using STI::Engine::RawEventMap;
using STI::Engine::RawEventTarget;
using STI::Engine::RawEventType;
using STI::Engine::Sequence;
using STI::Engine::SequenceEntryID;
using STI::Engine::SequenceIndex;
using STI::Engine::SequenceSchedulingMode;
using STI::Engine::SequenceType;
using STI::Engine::ShotConfig;
using STI::Engine::ShotType;
using STI::Engine::SynchronousEvent;
using STI::Engine::SynchronousEventVector;
using STI::Utils::Configuration;
using STI::Utils::MixedValue;
using STI::Utils::MixedValueType;

namespace {

Configuration makeDeviceConfig(const std::string& testName, const std::string& sequenceMode)
{
    static std::atomic<unsigned> counter{0};

    auto root = std::filesystem::temp_directory_path()
        / ("sti3_sequence_mode_" + testName + "_" + std::to_string(counter++));

    Configuration config;
    config.set("PersistenceManager", "root path", root.string());
    config.set("PersistenceManager", "device subdirectory", "device");
    config.set("EngineManager", "Engine Count", 1);
    config.set("EventScheduler", "Sequence Mode", sequenceMode);
    return config;
}

class NoopEvent : public SynchronousEvent
{
public:
    explicit NoopEvent(double time) : SynchronousEvent(time) {}

    void loadEvent() override {}
    void playEvent() override {}
    void collectMeasurementData() override {}
    void stopEvent() override {}
    void pauseEvent() override {}
    void unpauseEvent(bool) override {}
};

class SequenceModeDevice : public LocalDevice
{
public:
    SequenceModeDevice(const std::string& name, unsigned short module, const std::string& sequenceMode)
        : SequenceModeDevice(name, module, makeDeviceConfig(name, sequenceMode)) {}

    SequenceModeDevice(const std::string& name, unsigned short module, const Configuration& config)
        : LocalDevice(name, "127.0.0.1", module, "root", config)
    {
        addChannel(0, ChannelType::Output, MixedValueType::Empty, MixedValueType::Double, "out");
    }

    void parseEvents(const RawEventMap& eventsIn, SynchronousEventVector& synchedEvents) override
    {
        for (auto& tuple : eventsIn) {
            synchedEvents.push_back(std::make_shared<NoopEvent>(tuple.first));
        }
    }
};

std::shared_ptr<LocalEventEngineScheduler> schedulerFor(SequenceModeDevice& device)
{
    std::shared_ptr<LocalEventEngineScheduler> scheduler;
    REQUIRE(device.getEngineScheduler(scheduler));
    REQUIRE(scheduler != nullptr);
    return scheduler;
}

EngineJobSourceID makeSource()
{
    EngineJobSourceID source;
    source.user = "sequence-mode-test";
    source.machine = "localhost";
    return source;
}

std::shared_ptr<Sequence> makeSequence(const EngineJobSourceID& source)
{
    auto sequence = std::make_shared<Sequence>(SequenceType::Closed);
    sequence->shotConfig.jobSourceID = source;
    sequence->shotConfig.shotType = ShotType::Sequence;
    sequence->addEntry(SequenceIndex(0, 0), std::set<ParsedVar>());
    return sequence;
}

std::shared_ptr<STI::Engine::Shot> makeSequenceShot(LocalEventEngineScheduler& scheduler,
                                                    const DeviceID& targetID,
                                                    const EngineJobSourceID& source)
{
    ShotConfig config;
    config.jobSourceID = source;
    config.shotType = ShotType::SequenceEntry;

    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(targetID, 0), 1'000'000.0, MixedValue(1.0), RawEventType::Play);

    return scheduler.createShot(config, group);
}

EngineJobStatus waitForParseTerminal(LocalEventEngineScheduler& scheduler, const ParseID& pid)
{
    for (int i = 0; i < 300; ++i) {
        auto status = scheduler.getStatus(pid);
        if (status == EngineJobStatus::Completed || status == EngineJobStatus::Canceled) {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return scheduler.getStatus(pid);
}

SequenceEntryID firstEntry(const STI::Engine::SequenceID& seqid)
{
    return SequenceEntryID(seqid, SequenceIndex(0, 0));
}

} // namespace

TEST_CASE("SequenceSchedulingMode parses config values", "[eventengine][sequence]")
{
    SequenceSchedulingMode mode = SequenceSchedulingMode::Normal;
    REQUIRE(LocalEventEngineScheduler::parseSequenceSchedulingMode("interleaved", mode));
    CHECK(mode == SequenceSchedulingMode::Interleaved);

    REQUIRE(LocalEventEngineScheduler::parseSequenceSchedulingMode("Normal", mode));
    CHECK(mode == SequenceSchedulingMode::Normal);

    CHECK_FALSE(LocalEventEngineScheduler::parseSequenceSchedulingMode("unknown", mode));
}

TEST_CASE("normal sequence scheduling uses first submitted sequence job for priority", "[eventengine][sequence]")
{
    SequenceModeDevice device("NormalSequenceModeDevice", 31, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();

    auto idleSequence = makeSequence(source);
    auto activeSequence = makeSequence(source);

    auto idleStatus = scheduler->addSequence(idleSequence, source);
    REQUIRE(idleStatus.status == EngineJobStatus::New);

    auto activeStatus = scheduler->addSequence(activeSequence, source);
    REQUIRE(activeStatus.status == EngineJobStatus::New);

    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    auto parseStatus = scheduler->parse(shot, firstEntry(activeStatus.seqid));

    CHECK(waitForParseTerminal(*scheduler, parseStatus.pid) == EngineJobStatus::Completed);
    CHECK(scheduler->getStatus(idleStatus.seqid) == EngineJobStatus::New);
}

TEST_CASE("interleaved sequence scheduling does not block on another active sequence", "[eventengine][sequence]")
{
    SequenceModeDevice device("InterleavedSequenceModeDevice", 32, "Interleaved");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();

    auto firstSequence = makeSequence(source);
    auto secondSequence = makeSequence(source);

    auto firstStatus = scheduler->addSequence(firstSequence, source);
    REQUIRE(firstStatus.status == EngineJobStatus::New);

    auto secondStatus = scheduler->addSequence(secondSequence, source);
    REQUIRE(secondStatus.status == EngineJobStatus::New);

    auto firstShot = makeSequenceShot(*scheduler, device.getID(), source);
    auto firstParse = scheduler->parse(firstShot, firstEntry(firstStatus.seqid));
    REQUIRE(waitForParseTerminal(*scheduler, firstParse.pid) == EngineJobStatus::Completed);

    auto secondShot = makeSequenceShot(*scheduler, device.getID(), source);
    auto secondParse = scheduler->parse(secondShot, firstEntry(secondStatus.seqid));
    CHECK(waitForParseTerminal(*scheduler, secondParse.pid) == EngineJobStatus::Completed);
}

namespace {

using namespace STI::Engine;
using STI::Device::LocalPersistenceManager;

std::shared_ptr<LocalPersistenceManager> persistenceFor(LocalDevice& device)
{
    std::shared_ptr<STI::Device::PersistenceManager> pm;
    REQUIRE(device.getPersistenceManager(pm));
    auto local = std::dynamic_pointer_cast<LocalPersistenceManager>(pm);
    REQUIRE(local);
    return local;
}

class ControlledRepository : public TransientRepository
{
public:
    ControlledRepository()
        : TransientRepository((std::filesystem::temp_directory_path() / "sti3_sequence_save_test").string(), nullptr) {}

    bool saveShot(const ShotID& id, const std::shared_ptr<FullShotResult>& result) override
    {
        entered.set_value();
        if (release.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            throw std::runtime_error("Save barrier timed out");
        }
        if (fail) throw std::runtime_error("Simulated write failure");
        if (partial) result->shotResult->shotResultRecord.recordStatus = RecordStatus::MissingResults;
        return TransientRepository::saveShot(id, result);
    }

    std::promise<void> entered, release;
    bool fail = false;
    bool partial = false;
};

enum class PlayAction { Read, CancelPlay, CancelSequence };

void checkPlayCallback(PlayAction action)
{
    using namespace std::chrono_literals;
    struct Event : NoopEvent {
        using NoopEvent::NoopEvent;
        LocalEventEngineScheduler* scheduler = nullptr;
        SequenceID sequence;
        PlayAction action = PlayAction::Read;
        std::atomic<int> plays{0}, stops{0}, collections{0};
        std::atomic<bool> returned{false}, outOfOrder{false};

        void playEvent() override
        {
            ++plays;
            auto jobs = scheduler->getJobIDs(EventEngineJobList::Running);
            if (!jobs.contains(sequence)) return;
            for (const auto& job : jobs) {
                if (job.type != EventEngineJobType::Play) continue;
                if (action == PlayAction::CancelPlay) scheduler->cancelJob(job);
                if (action == PlayAction::CancelSequence) scheduler->cancelSequence(sequence);
                returned = true;
                return;
            }
        }
        void stopEvent() override
        {
            if (!returned) outOfOrder = true;
            ++stops;
        }
        void collectMeasurementData() override
        {
            if (!returned || (action != PlayAction::Read && !stops)) outOfOrder = true;
            ++collections;
        }
    };
    struct CallbackDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        std::shared_ptr<Event> event;
        void parseEvents(const RawEventMap&, SynchronousEventVector& events) override
        {
            events.push_back(event);
        }
    } device("PlayCallback", 81, "Normal");
    struct Repository : ControlledRepository {
        std::atomic<int> saves{0};
        bool saveShot(const ShotID& id, const std::shared_ptr<FullShotResult>& result) override
        {
            ++saves;
            return TransientRepository::saveShot(id, result);
        }
    };
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<Repository>();
    persistence->setShotRepository(repo);
    struct Counts { std::atomic<int> plays{0}, sequences{0}; };
    auto completed = std::make_shared<Counts>();
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<STI::Device::EngineJobUpdateDeviceMessage>(device.getID(), "callback",
        [completed](const auto& message) {
            if (message->getTargetList() != EventEngineJobList::Completed) return;
            if (message->getJobID().type == EventEngineJobType::Play) ++completed->plays;
            if (message->getJobID().type == EventEngineJobType::Sequence) ++completed->sequences;
        });

    const auto source = makeSource();
    // A fresh shot on the same single engine must still play after cancellation.
    for (int attempt = 1; attempt <= 2; ++attempt) {
        CAPTURE(attempt);
        auto id = scheduler->addSequence(makeSequence(source), source).seqid;
        auto event = std::make_shared<Event>(1'000'000.0);
        event->scheduler = scheduler.get();
        event->sequence = id;
        event->action = attempt == 1 ? action : PlayAction::Read;
        device.event = event;
        auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
        auto play = scheduler->play(parse.pid, source);
        REQUIRE(play.status == EngineJobStatus::New);
        for (int i = 0; i < 200 && !event->returned; ++i) std::this_thread::sleep_for(10ms);
        REQUIRE(event->returned);
        scheduler->waitForSettlement(play.sid);
        for (int i = 0; i < 200 && completed->sequences < attempt; ++i) std::this_thread::sleep_for(10ms);

        const bool canceled = event->action != PlayAction::Read;
        const bool whole = event->action == PlayAction::CancelSequence;
        CHECK(scheduler->getStatus(play.sid) == (canceled ? EngineJobStatus::Canceled : EngineJobStatus::Completed));
        CHECK(scheduler->getStatus(id) == (whole ? EngineJobStatus::Canceled : EngineJobStatus::Completed));
        std::shared_ptr<SequenceResult> result;
        REQUIRE(persistence->getSequenceResult(id, result));
        REQUIRE(result->finalized);
        CHECK(result->canceled == whole);
        const auto& row = result->outcomes.at(SequenceIndex(0, 0));
        CHECK(row.execution == (canceled ? SequenceExecution::Canceled : SequenceExecution::Completed));
        CHECK(row.save == SequenceSave::Saved);
        CHECK(event->plays == 1);
        CHECK(event->collections == 1);
        CHECK_FALSE(event->outOfOrder);
        CHECK(repo->saves == attempt);
        CHECK(completed->plays == attempt);
        CHECK(completed->sequences == attempt);
    }
}

TEST_CASE("playEvent reads running jobs", "[eventengine][sequence][playcallback]")
{
    checkPlayCallback(PlayAction::Read);
}

TEST_CASE("playEvent cancels its active play", "[eventengine][sequence][playcallback]")
{
    checkPlayCallback(PlayAction::CancelPlay);
}

TEST_CASE("playEvent cancels its enclosing sequence", "[eventengine][sequence][playcallback]")
{
    checkPlayCallback(PlayAction::CancelSequence);
}

TEST_CASE("External stop waits for playEvent to return", "[eventengine][playcallback]")
{
    using namespace std::chrono_literals;
    struct Event : NoopEvent {
        using NoopEvent::NoopEvent;
        std::promise<void> entered, release;
        std::atomic<bool> finished{false};
        bool stoppedAfterPlay = false;
        void playEvent() override
        {
            entered.set_value();
            release.get_future().wait_for(3s);
            finished = true;
        }
        void stopEvent() override { stoppedAfterPlay = finished; }
    } event(0);
    auto playing = std::async(std::launch::async, [&] { event.play(); });
    REQUIRE(event.entered.get_future().wait_for(1s) == std::future_status::ready);
    std::promise<void> stopping;
    auto stop = std::async(std::launch::async, [&] {
        stopping.set_value();
        event.stop();
    });
    REQUIRE(stopping.get_future().wait_for(1s) == std::future_status::ready);
    CHECK(stop.wait_for(50ms) == std::future_status::timeout);
    event.release.set_value();
    playing.get();
    stop.get();
    CHECK(event.stoppedAfterPlay);
}

TEST_CASE("Sequence scheduler seals an open scan during a save and publishes once", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceSave", 33, "Interleaved");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<ControlledRepository>();
    persistence->setShotRepository(repo);
    auto source = makeSource();
    auto plan = std::make_shared<Sequence>();
    auto id = scheduler->addSequence(plan, source).seqid;
    auto count = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<STI::Device::EngineJobUpdateDeviceMessage>(device.getID(), "sequence-final",
        [id, count](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed) {
                ++*count;
            }
        });

    bool cancel = false;
    SECTION("successful save") {}
    SECTION("partial record") { repo->partial = true; }
    SECTION("failed save") { repo->fail = true; }
    SECTION("canceled during save") { cancel = true; }

    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    REQUIRE(group->bindVar(ParsedVar("x", group.get(), MixedValue(3.0), {}, {})).success);
    auto child = group->group("nested");
    REQUIRE(child);
    group->addSubgroup(child);
    REQUIRE(child->bindVar(ParsedVar("y", child.get(), MixedValue(4.0), {}, {})).success);
    auto parse = scheduler->parse(shot, id);
    REQUIRE(parse.pid.sequenceEntryID.seqIndex == SequenceIndex(0, 0));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    REQUIRE(repo->entered.get_future().wait_for(std::chrono::seconds(4)) == std::future_status::ready);
    std::shared_ptr<SequenceResult> live;
    REQUIRE(persistence->getSequenceResult(id, live));
    auto reader = live->retainInputs();
    REQUIRE(reader);
    scheduler->closeSequence(id);
    if (cancel) scheduler->cancelSequence(id);
    CHECK(scheduler->parse(shot, id).status != EngineJobStatus::New);
    CHECK(scheduler->getStatus(id) == EngineJobStatus::New);
    CHECK(count->load() == 0);
    repo->release.set_value();
    for (int i = 0; i < 300 && count->load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(count->load() == 1);
    scheduler->closeSequence(id);
    scheduler->cancelSequence(id);
    scheduler->jobComplete(play.sid);
    scheduler->jobCanceled(play.sid);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->canceled == cancel);
    auto index = parse.pid.sequenceEntryID.seqIndex;
    CHECK(result->shots.at(index) == play.sid);
    CHECK(result->outcomes.at(index).execution == SequenceExecution::Completed);
    CHECK(result->outcomes.at(index).save == (repo->fail ? SequenceSave::Failed :
        repo->partial ? SequenceSave::Partial : SequenceSave::Saved));
    if (repo->fail) CHECK(result->outcomes.at(index).saveReason == "Simulated write failure");
    if (repo->fail || repo->partial) {
        CHECK_THROWS_AS(result->loadShot(index), STI::Engine::ShotUnavailableError);
    } else {
        CHECK(result->loadShot(index)->sid == play.sid);
    }
    reader.reset();
    REQUIRE(result->sequence->sequenceTable.at(index).overwritten.size() == 2);
    CHECK(result->sequence->sequenceTable.at(index).overwritten.begin()->value == MixedValue(3.0));
    CHECK(result->sequence->sequenceTable.at(index).overwritten.rbegin()->value == MixedValue(4.0));
    result->sequence->removeEntry(index);
    result->outcomes.clear();
    REQUIRE(persistence->getSequenceResult(id, result));
    CHECK(result->sequence->sequenceTable.contains(index));
    CHECK(result->outcomes.contains(index));
    CHECK(count->load() == 1);
}

TEST_CASE("Delayed tickets discover retained shots after scheduler eviction",
    "[eventengine][sequence][retention]")
{
    using namespace STI::Engine;
    SequenceModeDevice device("DelayedTicket", 39, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    persistence->setShotRepository(std::make_shared<TransientRepository>(
        std::filesystem::temp_directory_path().string(),
        std::make_shared<STI::Utils::LocalFileServer>(device.getID())));
    auto source = makeSource();
    auto id = scheduler->addSequence(std::make_shared<Sequence>(), source).seqid;
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    auto reader = result->retainInputs();
    REQUIRE(reader);

    auto waitForCompletion = [&](const auto& job) {
        for (int i = 0; i < 500 && scheduler->getStatus(job) != EngineJobStatus::Completed; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        REQUIRE(scheduler->getStatus(job) == EngineJobStatus::Completed);
    };
    ShotID first;
    for (int i = 0; i < 7; ++i) {
        auto shot = makeSequenceShot(*scheduler, device.getID(), source);
        auto parse = scheduler->parse(shot, id);
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
        auto play = scheduler->play(parse.pid, source);
        waitForCompletion(play.sid);
        if (i == 0) {
            first = play.sid;
            REQUIRE(persistence->findShot(first));
        }
    }
    scheduler->closeSequence(id);
    waitForCompletion(id);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    REQUIRE(scheduler->getStatus(first) == EngineJobStatus::NotFound);
    REQUIRE(result->loadShot(SequenceIndex(0, 0))->sid == first);
    std::shared_ptr<ShotResult> shot;
    REQUIRE(persistence->getShotResult(first, shot));
    CHECK(persistence->findShot(first));
    ResultTicketManager<> tickets(persistence, scheduler);
    CHECK(tickets.makeTicket(first)->getStatus() == Ticket::TicketStatus::Complete);

    reader.reset();
    for (int i = 0; i < 300 && persistence->sequenceRetentionUsage().pendingRuns; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(persistence->sequenceRetentionUsage().pendingRuns == 0);
    CHECK_FALSE(persistence->findShot(first));
    CHECK_FALSE(persistence->getShotResult(first, shot));
    CHECK(tickets.makeTicket(first)->getStatus() == Ticket::TicketStatus::Canceled);
}

TEST_CASE("Sequence scheduler finalizes empty, skipped and canceled plans without more work", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceEmpty", 34, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto source = makeSource();
    std::shared_ptr<SequenceResult> result;
    auto empty = scheduler->addSequence(std::make_shared<Sequence>(SequenceType::Closed), source).seqid;
    REQUIRE(persistence->getSequenceResult(empty, result));
    CHECK(result->finalized);
    CHECK(result->outcomes.empty());
    auto plan = makeSequence(source);
    plan->addEntry(SequenceIndex(0, 1), {});
    auto id = scheduler->addSequence(plan, source).seqid;
    plan->removeEntry(SequenceIndex(0, 1));
    SECTION("cancel before first parse") {
        scheduler->cancelSequence(id);
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK(result->canceled);
        CHECK(result->outcomes.at(SequenceIndex(0, 1)).execution == SequenceExecution::Canceled);
    }
    SECTION("close before first parse") {
        scheduler->closeSequence(id);
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK(result->outcomes.at(SequenceIndex(0, 1)).execution == SequenceExecution::Skipped);
    }
    CHECK(result->finalized);
    CHECK(result->outcomes.size() == 2);
    CHECK(result->shots.empty());
    for (int i = 0; i < 300 && persistence->sequenceRetentionUsage().pendingRuns; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(persistence->sequenceRetentionUsage().pendingRuns == 0);
    CHECK_FALSE(result->retainInputs());
}

struct RecordingEvent : NoopEvent {
    using NoopEvent::NoopEvent;
    std::atomic<bool> played{false};
    void playEvent() override { played = true; }
};
struct StartupDevice : SequenceModeDevice {
    using SequenceModeDevice::SequenceModeDevice;
    std::shared_ptr<RecordingEvent> event;
    void parseEvents(const RawEventMap& events, SynchronousEventVector& output) override
    {
        event = std::make_shared<RecordingEvent>(events.begin()->first);
        output.push_back(event);
    }
};

TEST_CASE("Sequence cancellation while armed drains playback once", "[eventengine][sequence][startup]")
{
    using namespace std::chrono_literals;
    using namespace STI::Device;
    struct ArmedDevice : StartupDevice {
        using StartupDevice::StartupDevice;
        std::promise<void> armed, resume;
        void requestTrigger(const EngineID&, const ParseID&) override
        {
            armed.set_value();
            resume.get_future().wait_for(5s);
        }
    };
    ArmedDevice device("CancelArmed", 53, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto finals = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<EngineJobUpdateDeviceMessage>(device.getID(), "cancel-armed",
        [id, finals](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed)
                ++*finals;
        });
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    REQUIRE(device.armed.get_future().wait_for(3s) == std::future_status::ready);
    scheduler->cancelSequence(id);
    device.resume.set_value();
    for (int i = 0; i < 300 && !finals->load(); ++i) std::this_thread::sleep_for(10ms);
    REQUIRE(finals->load() == 1);
    CHECK(scheduler->getStatus(play.sid) == EngineJobStatus::Canceled);
    CHECK_FALSE(device.event->played.load());
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    CHECK(result->finalized);
    CHECK(result->canceled);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).execution == SequenceExecution::Canceled);
}

TEST_CASE("Device messages named Play canceled do not withdraw playback", "[eventengine][sequence][diagnostic]")
{
    using namespace std::chrono_literals;
    struct MessageEvent : NoopEvent {
        MessageEvent() : NoopEvent(1.0) {}
        bool warning = false;
        void playEvent() override
        {
            if (warning) addWarning("Play canceled") << "Device warning";
            else addError("Play canceled") << "Device failure";
        }
    };
    struct MessageDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        std::shared_ptr<MessageEvent> event = std::make_shared<MessageEvent>();
        void parseEvents(const RawEventMap&, SynchronousEventVector& output) override { output.push_back(event); }
    };
    MessageDevice device("PlayDiagnostic", 53, "Normal");
    SECTION("warning") { device.event->warning = true; }
    SECTION("error") {}
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    REQUIRE(scheduler->play(parse.pid, source).status == EngineJobStatus::New);
    for (int i = 0; i < 300 && scheduler->getStatus(id) == EngineJobStatus::New; ++i)
        std::this_thread::sleep_for(10ms);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK_FALSE(result->canceled);
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == (device.event->warning ? SequenceExecution::Completed : SequenceExecution::PlayFailed));
    CHECK(row.save == SequenceSave::Saved);
}

TEST_CASE("Withdrawing a parsed job before worker return preserves cancellation", "[eventengine][sequence][withdrawal][parsefinish]")
{
    using namespace std::chrono_literals;
    using namespace STI::Device;
    struct ParseBarrier : LocalDeviceMessageDispatcher {
        std::promise<void> entered, release;
        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineSchedulerMessage>(message);
            if (update && update->schedulerMessageType == EngineSchedulerMessage::SchedulerMessageType::ParseComplete) {
                entered.set_value();
                release.get_future().wait_for(5s);
            }
            LocalDeviceMessageDispatcher::addMessage(message);
        }
    };

    struct SchedulerGate : EngineConflictPolicyDefault {
        mutable std::promise<void> entered, release;
        mutable std::atomic<bool> first{true};
        bool unloadAfterParsing(const EngineID&, const EngineID&) const override
        {
            if (first.exchange(false)) {
                entered.set_value();
                release.get_future().wait_for(5s);
            }
            return false;
        }
    };

    int later = 0;
    bool whole = false;
    SECTION("withdraw only the parse") {}
    SECTION("cancel the sequence") { whole = true; }
    SECTION("queued play with parse in history") { later = 2; }
    SECTION("queued play after parse eviction") { later = 3; }

    StartupDevice device("SequenceParseFinish", 54, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto barrier = std::make_shared<ParseBarrier>();
    std::shared_ptr<ChannelManager> channels;
    std::shared_ptr<AttributeManager> attributes;
    std::shared_ptr<DeviceCollection> collection;
    device.getChannelManager(channels);
    device.getAttributeManager(attributes);
    device.getCollection(collection);
    scheduler->setEngineFactory(std::make_shared<LocalEventEngineFactory>(
        device.getID(), channels, attributes, barrier, collection, persistence));

    auto source = makeSource();
    auto plan = makeSequence(source);
    auto gate = std::make_shared<SchedulerGate>();
    auto repo = std::make_shared<ControlledRepository>();
    auto finals = std::make_shared<std::atomic<int>>(0);
    if (later) {
        for (int i = 1; i <= later; ++i) plan->addEntry(SequenceIndex(i, 0), {});
        scheduler->setEngineConflictPolicy(gate);
        repo->release.set_value();
        persistence->setShotRepository(repo);
    }
    auto id = scheduler->addSequence(plan, source).seqid;
    std::shared_ptr<DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<EngineJobUpdateDeviceMessage>(device.getID(), "parse-withdrawal",
        [id, finals](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed)
                ++*finals;
        });
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(barrier->entered.get_future().wait_for(3s) == std::future_status::ready);
    REQUIRE(scheduler->getStatus(parse.pid) == EngineJobStatus::Running);
    REQUIRE(scheduler->getEngineState(EngineID(1)) == EngineState::Parsed);
    PlayJobStatus play;
    if (later) {
        // Hold assignment until the worker has retired and history has rotated.
        REQUIRE(gate->entered.get_future().wait_for(3s) == std::future_status::ready);
        play = scheduler->play(parse.pid, source);
        REQUIRE(play.status == EngineJobStatus::New);
    }
    if (whole) scheduler->cancelSequence(id);
    else scheduler->cancelJob(parse.pid);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    CHECK_FALSE(result->finalized);
    barrier->release.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    std::shared_ptr<EventEngineJob> job;
    REQUIRE(scheduler->getJob(parse.pid, job));
    CHECK(EngineParsingMessageCount(job->getParsingMessages()).errorCount == 0);
    if (later) {
        for (int i = 1; i <= later; ++i) {
            auto other = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source),
                                          SequenceEntryID(id, SequenceIndex(i, 0)));
            REQUIRE(other.status == EngineJobStatus::New);
            scheduler->cancelJob(other.pid);
        }
        scheduler->closeSequence(id);
        CHECK(scheduler->getStatus(parse.pid) == (later == 3 ? EngineJobStatus::NotFound : EngineJobStatus::Canceled));
        gate->release.set_value();
    }
    for (int i = 0; i < 300 && !finals->load(); ++i) std::this_thread::sleep_for(10ms);
    REQUIRE(finals->load() == 1);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->canceled == whole);
    if (later) {
        CHECK(result->shots.at(SequenceIndex(0, 0)) == play.sid);
        CHECK(scheduler->getStatus(play.sid) == EngineJobStatus::Canceled);
        REQUIRE(device.event);
        CHECK_FALSE(device.event->played.load());
        CHECK(repo->entered.get_future().wait_for(0s) == std::future_status::timeout);
    }
    else CHECK(result->shots.empty());
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == SequenceExecution::Canceled);
    CHECK(row.reason == (whole ? "Sequence canceled" : "Parse withdrawn"));
    CHECK(row.save == SequenceSave::NotAttempted);
}

template<class Engine>
struct StartupEngineFactory : EventEngineFactory {
    LocalDevice& device;
    std::shared_ptr<Engine> engine;
    explicit StartupEngineFactory(LocalDevice& device) : device(device) {}
    std::shared_ptr<LocalEventEngine> createEngine(const EngineID& id, DeviceEventParser* parser,
                                                   EngineTriggerTarget* target) override
    {
        using namespace STI::Device;
        std::shared_ptr<ChannelManager> channels;
        std::shared_ptr<AttributeManager> attributes;
        std::shared_ptr<DeviceCollection> collection;
        device.getChannelManager(channels);
        device.getAttributeManager(attributes);
        device.getCollection(collection);
        std::shared_ptr<STI::Device::DeviceMessageDispatcher> dispatcher;
        static_cast<Device&>(device).getMessageDispatcher(dispatcher);
        engine = std::make_shared<Engine>(id, device.getID(), channels, attributes, parser, target,
            dispatcher, collection, persistenceFor(device));
        return engine;
    }
};

TEST_CASE("Engine startup uses local state without calling device overrides", "[eventengine][sequence][startup]")
{
    struct ObservedEngine : LocalEventEngine {
        using LocalEventEngine::LocalEventEngine;
        mutable std::atomic<unsigned> startupReads{0};
        void observe(EngineState state) const
        {
            // A device override can synchronously withdraw the running job.
            // Count calls instead of deadlocking the test on a regression.
            if (state == EngineState::Parsing || state == EngineState::PreparingPlay) ++startupReads;
        }
        DeviceID getDeviceID() const override
        {
            observe(LocalEventEngine::getState());
            return LocalEventEngine::getDeviceID();
        }
        EngineState getState() const override
        {
            auto state = LocalEventEngine::getState();
            observe(state);
            return state;
        }
    };
    StartupDevice device("EngineStartupReads", 53, "Normal");
    auto scheduler = schedulerFor(device);
    auto factory = std::make_shared<StartupEngineFactory<ObservedEngine>>(device);
    scheduler->setEngineFactory(factory);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    CHECK(factory->engine->startupReads.load() == 0);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    for (int i = 0; i < 300 && scheduler->getStatus(id) == EngineJobStatus::New; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(scheduler->getStatus(id) == EngineJobStatus::Completed);
    CHECK(factory->engine->startupReads.load() == 0);
}

struct PausedEngine : LocalEventEngine {
    using LocalEventEngine::LocalEventEngine;
    std::promise<void> entered, release;
    void play(EventEngineJob& job) override
    {
        entered.set_value();
        release.get_future().wait_for(std::chrono::seconds(5));
        LocalEventEngine::play(job);
    }
};

TEST_CASE("Running play canceled before preparation settles as canceled", "[eventengine][sequence][withdrawal]")
{
    using namespace std::chrono_literals;
    StartupDevice device("SequenceWithdrawal", 53, "Normal");
    auto scheduler = schedulerFor(device);
    auto factory = std::make_shared<StartupEngineFactory<PausedEngine>>(device);
    scheduler->setEngineFactory(factory);
    auto persistence = persistenceFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    REQUIRE(factory->engine->entered.get_future().wait_for(3s) == std::future_status::ready);
    REQUIRE(scheduler->getStatus(play.sid) == EngineJobStatus::Running);
    REQUIRE(factory->engine->getState() == EngineState::Parsed);
    bool whole = false;
    SECTION("withdraw the play") { scheduler->cancelJob(play.sid); }
    SECTION("cancel the sequence") {
        whole = true;
        scheduler->cancelSequence(id);
    }
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    CHECK_FALSE(result->finalized);
    factory->engine->release.set_value();
    for (int i = 0; i < 300 && scheduler->getStatus(id) == EngineJobStatus::New; ++i)
        std::this_thread::sleep_for(10ms);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->canceled == whole);
    CHECK(scheduler->getStatus(play.sid) == EngineJobStatus::Canceled);
    REQUIRE(device.event);
    CHECK_FALSE(device.event->played.load());
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == SequenceExecution::Canceled);
    CHECK(row.reason.find("canceled") != std::string::npos);
    CHECK(row.save == SequenceSave::NotAttempted);
}

TEST_CASE("Sequence cancellation after worker dispatch preserves the startup outcome", "[eventengine][sequence]")
{
    // Pause inside play(), either before PreparingPlay or just before sending PlayReady.
    struct PausedPlay : LocalEventEngineJob {
        using LocalEventEngineJob::LocalEventEngineJob;
        mutable std::promise<void> entered, release;
        bool pauseAtReady = false;
        void pauseWorker() const
        {
            entered.set_value();
            release.get_future().wait_for(std::chrono::seconds(5));
        }
        bool getShot(std::shared_ptr<Shot>& shot) const override
        {
            if (!pauseAtReady) pauseWorker();
            return LocalEventEngineJob::getShot(shot);
        }
        bool getEngine(std::shared_ptr<EventEngine>& engine) const override
        {
            if (pauseAtReady) pauseWorker();
            return LocalEventEngineJob::getEngine(engine);
        }
    };

    StartupDevice device("SequenceStartup", 53, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    auto parse = scheduler->parse(shot, firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    std::shared_ptr<EventEngineJob> parsed;
    REQUIRE(scheduler->getJob(parse.pid, parsed));
    std::shared_ptr<EventEngine> engine;
    REQUIRE(parsed->getEngine(engine));

    const auto sid = ShotID::generateUniqueID(parse.pid, source);
    PausedPlay job(EngineJobID(sid), shot, device.getID());
    SECTION("before preparation") { job.pauseAtReady = false; }
    SECTION("after preparation") { job.pauseAtReady = true; }
    job.markRunning(parsed->getEngineID());
    job.setEventEngine(engine);
    auto worker = std::async(std::launch::async, [&] { engine->play(job); });
    REQUIRE(job.entered.get_future().wait_for(std::chrono::seconds(3)) == std::future_status::ready);
    REQUIRE(engine->getState() == (job.pauseAtReady ? EngineState::PlayReady : EngineState::Parsed));
    // Reproduce EventEngineManager::abortJob while the worker is paused.
    job.markCancelled();
    engine->stop();
    job.release.set_value();
    worker.get();
    REQUIRE(device.event);
    CHECK_FALSE(device.event->played.load());
    CHECK(engine->getState() == EngineState::Parsed);
    std::shared_ptr<ShotResult> result;
    if (job.pauseAtReady) {
        REQUIRE(persistenceFor(device)->getShotResult(sid, result));
        REQUIRE(result);
        CHECK(result->status == ShotResultStatus::CanceledByUser);
    } else {
        CHECK_FALSE(persistenceFor(device)->getShotResult(sid, result));
    }
    scheduler->cancelSequence(id);
}

TEST_CASE("Sequence cancellation during playback keeps the stopped shot and cancels unstarted repeats", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceStop", 35, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    plan->addEntry(SequenceIndex(0, 1), {});
    auto id = scheduler->addSequence(plan, source).seqid;
    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(device.getID(), 0), 500'000'000.0, MixedValue(1.0), RawEventType::Play);
    auto shot = scheduler->createShot(plan->shotConfig, group);
    auto parse = scheduler->parse(shot, firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    EngineID engine(1);
    for (int i = 0; i < 300 && scheduler->getEngineState(engine) != EngineState::Playing; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(scheduler->getEngineState(engine) == EngineState::Playing);
    scheduler->cancelSequence(id);
    for (int i = 0; i < 300 && scheduler->getStatus(id) == EngineJobStatus::New; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(scheduler->getStatus(id) == EngineJobStatus::Canceled);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->shots.at(SequenceIndex(0, 0)) == play.sid);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).execution == SequenceExecution::Canceled);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).save == SequenceSave::Saved);
    CHECK(result->outcomes.at(SequenceIndex(0, 1)).execution == SequenceExecution::Canceled);
    CHECK_FALSE(result->shots.contains(SequenceIndex(0, 1)));
}

TEST_CASE("Sequence scheduler finalizes when every parse fails", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceParseFailure", 36, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    auto id = scheduler->addSequence(plan, source).seqid;
    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(device.getID(), 99), 1'000'000.0, MixedValue(1.0), RawEventType::Play);
    auto parse = scheduler->parse(scheduler->createShot(plan->shotConfig, group), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    REQUIRE(scheduler->getStatus(id) == EngineJobStatus::Completed);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->shots.empty());
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).execution == SequenceExecution::ParseFailed);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).save == SequenceSave::NotAttempted);
}

TEST_CASE("Open scans retain appended rows when a parse expires before play", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceAppends", 37, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(std::make_shared<Sequence>(), source).seqid;
    ParseID first;
    for (int i = 0; i < 4; ++i) {
        auto shot = makeSequenceShot(*scheduler, device.getID(), source);
        auto parse = scheduler->parse(shot, id);
        REQUIRE(parse.pid.sequenceEntryID.seqIndex == SequenceIndex(i, 0));
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
        if (i == 0) first = parse.pid;
    }
    REQUIRE(scheduler->play(first, source).status == EngineJobStatus::NotFound);
    scheduler->closeSequence(id);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    REQUIRE(result->outcomes.size() == 4);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).reason == "Parse no longer available");
    CHECK(result->shots.empty());
}

TEST_CASE("Sequence cancellation preserves parse failures across diagnostic writes", "[eventengine][sequence]")
{
    struct DiagnosticRepository : ControlledRepository {
        enum class Write { Success, Failure, Exception };
        Write write = Write::Success;
        std::atomic<int> calls{0};
        bool saveSequenceParseResult(const SequenceEntryID&, const std::shared_ptr<ParseResult>&,
                                     const EngineJobStatus&) override
        {
            entered.set_value();
            ++calls;
            if (release.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready) return false;
            if (write == Write::Exception) throw std::runtime_error("Diagnostic write failed");
            return write == Write::Success;
        }
    };
    SequenceModeDevice device("SequenceDiagnostic", 45, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<DiagnosticRepository>();
    using Write = DiagnosticRepository::Write;
    repo->write = GENERATE(Write::Success, Write::Failure, Write::Exception);
    persistence->setShotRepository(repo);
    auto source = makeSource();
    auto plan = makeSequence(source);
    const SequenceIndex first(0, 0), second(0, 1);
    plan->addEntry(second, {});
    auto id = scheduler->addSequence(plan, source).seqid;
    auto finals = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<STI::Device::EngineJobUpdateDeviceMessage>(device.getID(), "diagnostic-final",
        [id, finals](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed)
                ++*finals;
        });
    auto checkFinal = [&] {
        for (int i = 0; i < 300 && !*finals; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(*finals == 1);
        CHECK(repo->calls == 1);
    };
    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(device.getID(), 99), 1'000'000.0, MixedValue(1.0), RawEventType::Play);
    const bool missingRoot = GENERATE(false, true);
    enum class Cancel { Job, Sequence, All, After };
    const auto cancel = GENERATE(Cancel::Job, Cancel::Sequence, Cancel::All, Cancel::After);
    CAPTURE(missingRoot, cancel, repo->write);
    const auto expected = missingRoot ? "Missing Root Group" : "Missing Channel";
    if (missingRoot) group.reset();
    auto parse = scheduler->parse(scheduler->createShot(plan->shotConfig, group), firstEntry(id));
    REQUIRE(repo->entered.get_future().wait_for(std::chrono::seconds(4)) == std::future_status::ready);
    std::shared_ptr<SequenceResult> result;
    if (cancel != Cancel::After) {
        if (cancel == Cancel::Job) {
            scheduler->cancelJob(parse.pid);
            scheduler->closeSequence(id);
        }
        else if (cancel == Cancel::All) scheduler->cancelAll();
        else scheduler->cancelSequence(id);
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK_FALSE(result->finalized);
    }
    repo->release.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    if (cancel == Cancel::After) scheduler->cancelSequence(id);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    checkFinal();
    CHECK(result->canceled == (cancel != Cancel::Job));
    CHECK(result->outcomes.at(first).execution == SequenceExecution::ParseFailed);
    CHECK(result->outcomes.at(first).reason == expected);
    CHECK(result->outcomes.at(first).save == SequenceSave::NotAttempted);
    CHECK(result->outcomes.at(second).execution ==
          (cancel == Cancel::Job ? SequenceExecution::Skipped : SequenceExecution::Canceled));
}

TEST_CASE("Sequence cancellation during discovery prevents parser startup", "[eventengine][sequence]")
{
    // Submission reads the root on the caller. Job updates read config first.
    // Only the discovery worker starts with a root lookup on a new thread.
    static thread_local bool readConfig = false;
    struct DiscoveryShot : Shot {
        std::shared_ptr<Shot> inner;
        const std::thread::id submitter = std::this_thread::get_id();
        std::promise<void> entered;
        std::promise<bool> returnGroup;

        const ShotConfig& getShotConfig() const override
        {
            readConfig = true;
            return inner->getShotConfig();
        }

        void getRootEventGroup(std::shared_ptr<RawEventGroup>& root) override
        {
            if (std::this_thread::get_id() != submitter && !readConfig) {
                entered.set_value();
                auto ready = returnGroup.get_future();
                if (ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready || !ready.get()) return;
            }
            inner->getRootEventGroup(root);
        }
    };
    struct FailingDevice : SequenceModeDevice {
        FailingDevice() : SequenceModeDevice("SequenceDiscovery", 54, "Normal") {}
        std::atomic<int> calls{0};

        void parseEvents(const RawEventMap&, SynchronousEventVector&) override
        {
            ++calls;
            throw std::runtime_error("Simulated parse failure");
        }
    } device;

    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto shot = std::make_shared<DiscoveryShot>();
    shot->inner = makeSequenceShot(*scheduler, device.getID(), source);
    auto parse = scheduler->parse(shot, firstEntry(id));
    REQUIRE(shot->entered.get_future().wait_for(std::chrono::seconds(4)) == std::future_status::ready);
    CHECK(scheduler->getStatus(parse.pid) == EngineJobStatus::Running);
    CHECK(scheduler->getEngineState(EngineID(1)) != EngineState::Parsing);
    std::shared_ptr<SequenceResult> result;
    auto persistence = persistenceFor(device);
    enum class Cancel { None, Sequence, Parse };
    auto cancel = Cancel::None;
    bool returnGroup = true;
    SECTION("cancel before the engine starts") {
        cancel = Cancel::Sequence;
        SECTION("valid lookup") {}
        SECTION("lookup returns no group after cancellation") { returnGroup = false; }
        scheduler->cancelSequence(id);
    }
    SECTION("withdraw just the running parse") {
        cancel = Cancel::Parse;
        scheduler->cancelJob(parse.pid);
    }
    SECTION("let the parser fail") {}
    const bool canceled = cancel != Cancel::None;
    if (canceled) {
        CHECK(scheduler->getStatus(parse.pid) == EngineJobStatus::Running);
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK_FALSE(result->finalized);
    }
    CHECK(device.calls == 0);
    shot->returnGroup.set_value(returnGroup);
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->canceled == (cancel == Cancel::Sequence));
    REQUIRE(result->outcomes.size() == 1);
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.save == SequenceSave::NotAttempted);
    CHECK(device.calls == (canceled ? 0 : 1));
    CHECK(row.execution == (canceled ? SequenceExecution::Canceled : SequenceExecution::ParseFailed));
    CHECK(row.reason == (canceled ? "Parsing Aborted" : "Unhandled Parsing Exception"));
}

TEST_CASE("Sequence cancellation interrupts a running parse before any failure", "[eventengine][sequence]")
{
    struct PausedParser : SequenceModeDevice {
        PausedParser() : SequenceModeDevice("SequenceAbort", 46, "Normal") {}
        std::promise<void> entered, resume;

        void parseEvents(const RawEventMap& events, SynchronousEventVector& output) override
        {
            entered.set_value();
            resume.get_future().wait_for(std::chrono::seconds(5));
            SequenceModeDevice::parseEvents(events, output);
        }
    } device;
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(device.entered.get_future().wait_for(std::chrono::seconds(4)) == std::future_status::ready);
    scheduler->cancelSequence(id);
    device.resume.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->canceled);
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == SequenceExecution::Canceled);
    CHECK(row.reason == "Parsing Aborted");
}

TEST_CASE("Sequence scheduler keeps a late parse error after queued play cancellation", "[eventengine][sequence]")
{
    struct DelayedFailure : SequenceModeDevice {
        DelayedFailure() : SequenceModeDevice("SequenceDelayedFailure", 38, "Normal") {}
        std::promise<void> entered, resume;

        void parseEvents(const RawEventMap&, SynchronousEventVector&) override
        {
            entered.set_value();
            resume.get_future().wait_for(std::chrono::seconds(5));
            throw std::runtime_error("Simulated parse failure");
        }
    } device;
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(device.entered.get_future().wait_for(std::chrono::seconds(4)) == std::future_status::ready);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    scheduler->cancelJob(play.sid);
    device.resume.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == SequenceExecution::ParseFailed);
    CHECK(row.reason == "Unhandled Parsing Exception");
    CHECK(row.save == SequenceSave::NotAttempted);
}

TEST_CASE("Sequence snapshots detach nested binary coordinates on submission and read", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceCoordinates", 39, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    auto data = std::make_shared<STI::Utils::BinaryData>();
    data->allocate<unsigned char>(3)[0] = 42;
    MixedValue nested;
    nested.addValue(MixedValue(data));
    const SequenceIndex index(0, 0);
    plan->addEntry(index, {ParsedVar("mask", nullptr, nested, {}, {})});
    auto id = scheduler->addSequence(plan, source).seqid;
    data->clear();
    scheduler->cancelSequence(id);
    for (int read = 0; read < 2; ++read) {
        std::shared_ptr<SequenceResult> result;
        REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
        REQUIRE(result->finalized);
        const auto& vars = result->sequence->sequenceTable.at(index).overwritten;
        REQUIRE(vars.size() == 1);
        auto binary = vars.begin()->value.getVector().at(0).getBinary();
        REQUIRE(binary);
        REQUIRE(binary->length() == 3);
        char* bytes = nullptr;
        REQUIRE(binary->getBytes(bytes));
        CHECK(bytes[0] == 42);
        binary->clear();
    }
}

TEST_CASE("Sequence scheduler rejects unsupported overrides before adding a row", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceUnsupported", 40, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    MixedValue nested;
    nested.addValue(MixedValue(std::make_shared<STI::Utils::Image>()));
    plan->addEntry(SequenceIndex(0, 0), {ParsedVar("image", nullptr, nested, {}, {})});
    CHECK(scheduler->addSequence(plan, source).status == EngineJobStatus::Canceled);

    auto id = scheduler->addSequence(std::make_shared<Sequence>(), source).seqid;
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    auto missing = std::make_shared<STI::Utils::BinaryData>();
    missing->setMetadata(3, 1);
    REQUIRE(group->bindVar(ParsedVar("mask", group.get(), MixedValue(missing), {}, {})).success);
    CHECK(scheduler->parse(shot, id).status == EngineJobStatus::Canceled);
    scheduler->closeSequence(id);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->sequence->sequenceTable.empty());
}

TEST_CASE("Late sequence saves cannot mask a finalized snapshot", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceLateSave", 41, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    std::shared_ptr<SequenceResult> live, result;
    REQUIRE(persistence->getSequenceResult(id, live));
    REQUIRE_FALSE(live->finalized);
    scheduler->cancelSequence(id);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    REQUIRE(persistence->saveSequence(live, false));
    REQUIRE(persistence->getSequenceResult(id, result));
    CHECK(result != live);
    CHECK(result->finalized);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).execution == SequenceExecution::Canceled);
}

TEST_CASE("Sequence promotion uses submission time independently of registry order", "[eventengine][sequence]")
{
    const auto source = makeSource();
    const STI::Utils::TimeStamp start(2026, 1, 1, 0, 0, 0, 0, 0, 0);
    auto later = start;
    later.add_sec(1);
    const SequenceID id(start, source);
    const ParseID first(start, source, firstEntry(id));
    const ParseID repeat(later, source, SequenceEntryID(id, SequenceIndex(0, 1)));
    const ShotID early(first, source, start);
    const ShotID late(first, source, later);
    const ShotID other(repeat, source, later);
    const std::set<EngineJobID> ids{first, repeat, early, late, other, id, early};
    const std::vector<EngineJobID> expected{first, repeat, early, late, other, id};
    CHECK(std::vector<EngineJobID>(ids.begin(), ids.end()) == expected);
    CHECK(detail::earlierSequenceEntry(early, repeat));
    CHECK_FALSE(detail::earlierSequenceEntry(repeat, early));
    CHECK(detail::earlierSequenceEntry(first, early));
    CHECK_FALSE(detail::earlierSequenceEntry(early, first));
    CHECK(detail::earlierSequenceEntry(late, other));
    CHECK_FALSE(detail::earlierSequenceEntry(other, late));

    auto last = later;
    last.add_sec(1);
    const ShotID delayed(first, source, last);
    CHECK(EngineJobID(delayed) < EngineJobID(other));
    CHECK(detail::earlierSequenceEntry(other, delayed));
}

TEST_CASE("Sequence withdrawals drain mixed queues behind an active sequence", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceWithdrawals", 51, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    const auto source = makeSource();
    const auto gate = scheduler->addSequence(makeSequence(source), source).seqid;
    const auto first = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(gate));
    REQUIRE(waitForParseTerminal(*scheduler, first.pid) == EngineJobStatus::Completed);

    auto plan = makeSequence(source);
    plan->addEntry(SequenceIndex(1, 0), {});
    plan->addEntry(SequenceIndex(2, 0), {});
    const auto id = scheduler->addSequence(plan, source).seqid;
    const auto parse = [&](int index) {
        auto result = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source),
            SequenceEntryID(id, SequenceIndex(index, 0)));
        REQUIRE(result.status == EngineJobStatus::New);
        return result.pid;
    };
    const auto p0 = parse(0);
    const auto p1 = parse(1);
    const auto s1 = scheduler->play(p1, source);
    const auto p2 = parse(2);
    const auto s0 = scheduler->play(p0, source);
    const auto s2 = scheduler->play(p2, source);
    const std::vector<EngineJobID> jobs{p0, p1, s1.sid, p2, s0.sid, s2.sid};
    const auto checkList = [&](EventEngineJobList list) {
        auto ids = scheduler->getJobIDs(list);
        CHECK(ids.contains(id));
        for (const auto& key : jobs) {
            REQUIRE(ids.contains(key));
            std::shared_ptr<EventEngineJob> job;
            REQUIRE(scheduler->getJob(key, job));
            CHECK(job->getJobID() == key);
        }
    };
    checkList(EventEngineJobList::Queued);
    SECTION("withdraw each job") {
        for (const auto& key : jobs) {
            scheduler->cancelJob(key);
            CHECK_FALSE(scheduler->getJobIDs(EventEngineJobList::Queued).contains(key));
        }
    }
    SECTION("withdraw by equivalent IDs without sequence metadata") {
        for (const auto& key : jobs) {
            const auto pid = ParseID::fromString(key.pid.toString());
            const EngineJobID lookup = key.type == EventEngineJobType::Parse
                ? EngineJobID(pid) : EngineJobID(ShotID(pid, source, key.sid.submissionTime));
            REQUIRE(lookup == key);
            scheduler->cancelJob(lookup);
            const auto completed = scheduler->getJobIDs(EventEngineJobList::Completed);
            const auto stored = completed.find(key);
            REQUIRE(stored != completed.end());
            CHECK(stored->pid.shotType == ShotType::SequenceEntry);
            CHECK(stored->pid.sequenceEntryID == key.pid.sequenceEntryID);
        }
    }
    SECTION("cancel the whole sequence") {}
    scheduler->cancelSequence(id);
    scheduler->cancelSequence(gate);
    CHECK(scheduler->getJobIDs(EventEngineJobList::Queued).empty());
    checkList(EventEngineJobList::Completed);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->outcomes.size() == 3);
}

TEST_CASE("Sequence playback uses the stored parse after an ID string round trip", "[eventengine][sequence]")
{
    SequenceModeDevice device("SequenceRoundTrip", 52, "Interleaved");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    const auto source = makeSource();
    const auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    const auto entry = firstEntry(id);
    const auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), entry);
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    const auto key = ParseID::fromString(parse.pid.toString());
    REQUIRE(key == parse.pid);

    std::shared_ptr<SequenceResult> result;
    SECTION("play and save the entry") {
        const auto play = scheduler->play(key, source);
        REQUIRE(play.status == EngineJobStatus::New);
        CHECK(play.sid.parseID.shotType == ShotType::SequenceEntry);
        CHECK(play.sid.parseID.sequenceEntryID == entry);
        for (int i = 0; i < 300 && scheduler->getStatus(play.sid) != EngineJobStatus::Completed; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        REQUIRE(scheduler->getStatus(play.sid) == EngineJobStatus::Completed);
        scheduler->closeSequence(id);
        REQUIRE(persistence->getSequenceResult(id, result));
        REQUIRE(result->finalized);
        CHECK(result->outcomes.at(entry.seqIndex).execution == SequenceExecution::Completed);
        CHECK(result->outcomes.at(entry.seqIndex).save == SequenceSave::Saved);
        CHECK(result->shots.at(entry.seqIndex) == play.sid);
    }
    SECTION("closure rejects a late play") {
        scheduler->closeSequence(id);
        CHECK(scheduler->play(key, source).status == EngineJobStatus::Canceled);
        REQUIRE(persistence->getSequenceResult(id, result));
        REQUIRE(result->finalized);
        CHECK(result->shots.empty());
        CHECK(result->outcomes.at(entry.seqIndex).execution == SequenceExecution::Skipped);
    }
}

TEST_CASE("Sequence cancellation drains measurements before saving or notifying", "[eventengine][sequence][drain]")
{
    using namespace std::chrono_literals;
    struct CollectingEvent : NoopEvent {
        using NoopEvent::NoopEvent;
        std::promise<void> collecting, release;
        void collectMeasurementData() override
        {
            collecting.set_value();
            release.get_future().wait_for(5s);
        }
    };
    struct CollectingDevice : SequenceModeDevice {
        CollectingDevice() : SequenceModeDevice("SequenceDrain", 55, "Normal") {}
        std::shared_ptr<CollectingEvent> first = std::make_shared<CollectingEvent>(1'000'000.0);
        void parseEvents(const RawEventMap&, SynchronousEventVector& events) override
        {
            events.push_back(first);
            events.push_back(std::make_shared<NoopEvent>(2'000'000'000.0));
        }
    } device;
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<ControlledRepository>();
    repo->release.set_value();
    auto writing = repo->entered.get_future();
    persistence->setShotRepository(repo);
    const auto source = makeSource();
    const auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto count = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<STI::Device::EngineJobUpdateDeviceMessage>(device.getID(), "drained",
        [id, count](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed)
                ++*count;
        });

    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    auto parse = scheduler->parse(shot, firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    REQUIRE(device.first->collecting.get_future().wait_for(3s) == std::future_status::ready);
    scheduler->cancelSequence(id);
    CHECK(writing.wait_for(150ms) == std::future_status::timeout);
    CHECK(count->load() == 0);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    CHECK_FALSE(result->finalized);

    device.first->release.set_value();
    REQUIRE(writing.wait_for(3s) == std::future_status::ready);
    for (int i = 0; i < 300 && count->load() == 0; ++i) std::this_thread::sleep_for(10ms);
    CHECK(count->load() == 1);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->canceled);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).save == SequenceSave::Saved);
}

TEST_CASE("Sequence shot getters permit scheduler lookups during parse and play", "[eventengine][sequence][reentry]")
{
    struct InspectingShot : Shot {
        std::shared_ptr<Shot> inner;
        LocalEventEngineScheduler* scheduler;
        SequenceID id;
        ParseID pid;
        std::atomic<bool> playing{false};
        mutable std::atomic<int> reads{0}, blocked{0};
        mutable std::mutex mutex;
        mutable std::vector<std::future<bool>> pending;

        void inspect() const
        {
            // Run the lookup on a separate thread so a lock regression can
            // time out, release the getter and finish the lookup safely.
            auto lookup = std::async(std::launch::async, [this, play = playing.load()] {
                if (!play) return scheduler->getStatus(id) != EngineJobStatus::NotFound;
                std::shared_ptr<EventEngineJob> job;
                return scheduler->getJob(EngineJobID(pid), job);
            });
            ++reads;
            if (lookup.wait_for(std::chrono::seconds(1)) != std::future_status::ready) {
                ++blocked;
                std::lock_guard lock(mutex);
                pending.push_back(std::move(lookup));
            } else if (!lookup.get()) {
                ++blocked;
            }
        }
        const ShotConfig& getShotConfig() const override
        {
            inspect();
            return inner->getShotConfig();
        }
        void getRootEventGroup(std::shared_ptr<RawEventGroup>& root) override
        {
            inspect();
            inner->getRootEventGroup(root);
        }
    };
    SequenceModeDevice device("SequenceInspect", 56, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto shot = std::make_shared<InspectingShot>();
    shot->inner = makeSequenceShot(*scheduler, device.getID(), source);
    shot->scheduler = scheduler.get();
    shot->id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(shot, firstEntry(shot->id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    CHECK(shot->reads.load() > 0);
    shot->pid = parse.pid;
    shot->playing = true;
    shot->reads = 0;
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    CHECK(shot->reads.load() > 0);
    for (int i = 0; i < 300 && scheduler->getStatus(shot->id) == EngineJobStatus::New; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(scheduler->getStatus(shot->id) == EngineJobStatus::Completed);
    CHECK(shot->blocked.load() == 0);
    for (auto& lookup : shot->pending) CHECK(lookup.get());
}

struct PolicyGateShot : Shot {
    ShotConfig config;
    std::promise<void> entered, release;
    const std::thread::id caller = std::this_thread::get_id();
    std::atomic<bool> paused{false};
    const ShotConfig& getShotConfig() const override { return config; }
    void getRootEventGroup(std::shared_ptr<RawEventGroup>& group) override
    {
        if (std::this_thread::get_id() != caller && !paused.exchange(true)) {
            entered.set_value();
            release.get_future().wait_for(std::chrono::seconds(10));
        }
        group = std::make_shared<RawEventGroup>("root", "");
    }
};

TEST_CASE("Conflict policies can inspect running jobs while a sequence drains", "[eventengine][sequence][reentry][policy]")
{
    using namespace std::chrono_literals;
    struct Policy : EngineConflictPolicyDefault {
        LocalEventEngineScheduler* scheduler;
        SequenceID sequence;
        bool withdraw = false;
        mutable std::atomic<unsigned> observed{0};
        mutable std::atomic<bool> blocked{false};
        mutable std::future<void> pending;

        void inspect(unsigned bit) const
        {
            // A bounded cross-thread query also detects recursive locking.
            if (blocked || (observed.load() & bit)) return;
            pending = std::async(std::launch::async, [owner = scheduler, id = sequence, cancel = bit == 4 && withdraw] {
                owner->getJobIDs(EventEngineJobList::Running);
                if (cancel) owner->cancelSequence(id);
            });
            if (pending.wait_for(1s) != std::future_status::ready) blocked = true;
            else observed |= bit;
        }
        bool unloadAfterParsing(const EngineID&, const EngineID&) const override { inspect(1); return false; }
        bool unloadAfterPlaying(const EngineID&, const EngineID&) const override { inspect(2); return false; }
        bool parseWhenParsing(const EngineID&, const EngineID&) const override { inspect(4); return true; }
        bool playWhenParsing(const EngineID&, const EngineID&) const override { inspect(8); return true; }
        bool parseWhenPlaying(const EngineID&, const EngineID&) const override { inspect(16); return true; }
    };
    SequenceModeDevice device("SequencePolicy", 57, "Interleaved");
    auto scheduler = schedulerFor(device);
    auto policy = std::make_shared<Policy>();
    policy->scheduler = scheduler.get();
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<ControlledRepository>();
    persistence->setShotRepository(repo);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto count = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    receiver->addListener<STI::Device::EngineJobUpdateDeviceMessage>(device.getID(), "policy-final",
        [id, count](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed)
                ++*count;
        });

    SECTION("inspect every policy method") {}
    SECTION("cancel during a conflict check") { policy->withdraw = true; }
    policy->sequence = id;
    scheduler->setEngineConflictPolicy(policy);

    // Hold the async engine in discovery across both sequence assignments.
    auto gate = std::make_shared<PolicyGateShot>();
    gate->config.targetEnginePool = 0;
    gate->config.jobSourceID = source;
    auto first = scheduler->parse(gate);
    REQUIRE(gate->entered.get_future().wait_for(3s) == std::future_status::ready);
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    if (policy->withdraw) {
        // A positive policy answer must not start a job withdrawn during the call.
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
        gate->release.set_value();
        REQUIRE(waitForParseTerminal(*scheduler, first.pid) == EngineJobStatus::Completed);
        for (int i = 0; i < 300 && count->load() == 0; ++i) std::this_thread::sleep_for(10ms);
        CHECK(count->load() == 1);
        CHECK_FALSE(policy->blocked.load());
        CHECK_FALSE(scheduler->getJobIDs(EventEngineJobList::Running).contains(EngineJobID(parse.pid)));
        return;
    }
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    REQUIRE(scheduler->play(parse.pid, source).status == EngineJobStatus::New);
    REQUIRE(repo->entered.get_future().wait_for(3s) == std::future_status::ready);
    scheduler->closeSequence(id);
    gate->release.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, first.pid) == EngineJobStatus::Completed);

    // The play is still saving when the async engine parses again.
    auto second = scheduler->parse(gate);
    REQUIRE(waitForParseTerminal(*scheduler, second.pid) == EngineJobStatus::Completed);
    CHECK(count->load() == 0);
    repo->release.set_value();
    for (int i = 0; i < 300 && count->load() == 0; ++i) std::this_thread::sleep_for(10ms);
    CHECK(count->load() == 1);
    CHECK_FALSE(policy->blocked.load());
    CHECK(policy->observed.load() == 31);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).save == SequenceSave::Saved);
}

} // namespace

TEST_CASE("Job dispatch permits registry lookups and preserves sequence order", "[eventengine][sequence][dispatch]")
{
    using namespace STI::Device;
    using namespace std::chrono_literals;
    using List = EventEngineJobList;
    using Type = EventEngineJobType;
    using Transition = std::pair<Type, List>;

    struct InspectingDispatcher : LocalDeviceMessageDispatcher {
        LocalEventEngineScheduler* scheduler = nullptr;
        std::vector<Transition> updates;
        std::vector<std::future<bool>> blocked;
        std::promise<void> queued, completed;
        bool found = true;

        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineJobUpdateDeviceMessage>(message);
            if (!update) return;
            const auto list = update->getTargetList();
            const auto id = update->getJobID();
            // Keep timed-out futures alive so a regression can release jobMutex
            // on return from this callback instead of hanging in ~future.
            auto lookup = std::async(std::launch::async, [this, list, id] {
                return scheduler->getJobIDs(list).contains(id);
            });
            if (lookup.wait_for(500ms) == std::future_status::ready) found &= lookup.get();
            else blocked.push_back(std::move(lookup));

            updates.emplace_back(id.type, list);
            if (id.type == Type::Parse && list == List::Queued) queued.set_value();
            if (id.type == Type::Sequence && list == List::Completed &&
                std::count(updates.begin(), updates.end(), updates.back()) == 1) completed.set_value();
        }
    };

    SequenceModeDevice device("SequenceDispatch", 57, "Normal");
    auto persistence = persistenceFor(device);
    auto dispatcher = std::make_shared<InspectingDispatcher>();
    {
        // No engines, so the row stays queued until explicitly canceled.
        LocalEventEngineScheduler scheduler(&device, nullptr, dispatcher, persistence);
        dispatcher->scheduler = &scheduler;
        auto source = makeSource();
        auto id = scheduler.addSequence(makeSequence(source), source).seqid;
        auto parse = scheduler.parse(makeSequenceShot(scheduler, device.getID(), source), firstEntry(id));
        REQUIRE(parse.status == EngineJobStatus::New);
        REQUIRE(dispatcher->queued.get_future().wait_for(3s) == std::future_status::ready);
        scheduler.cancelSequence(id);
        scheduler.cancelSequence(id);
        REQUIRE(dispatcher->completed.get_future().wait_for(3s) == std::future_status::ready);
        for (auto& lookup : dispatcher->blocked) lookup.wait();
        std::shared_ptr<SequenceResult> result;
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK(result->finalized);
        CHECK(result->canceled);
    }
    const std::vector<Transition> expected{
        {Type::Sequence, List::Queued}, {Type::Parse, List::Queued},
        {Type::Parse, List::Completed}, {Type::Sequence, List::Completed}
    };
    CHECK(dispatcher->updates == expected);
    CHECK(dispatcher->blocked.empty());
    CHECK(dispatcher->found);
}

namespace {

// Let the callback return on timeout so a lock regression fails the test
// instead of wedging the scheduler. Join delayed lookups before teardown.
struct RegistryRead {
    std::vector<std::future<void>> delayed;
    void inspect(LocalEventEngineScheduler& scheduler, EventEngineJobList list)
    {
        auto read = std::async(std::launch::async, [&scheduler, list] { scheduler.getJobIDs(list); });
        if (read.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready) read.get();
        else delayed.push_back(std::move(read));
    }
    void check()
    {
        for (auto& read : delayed) read.get();
        CHECK(delayed.empty());
    }
};

} // namespace

TEST_CASE("Releasing a live sequence plan permits completed job reads", "[eventengine][sequence][eviction]")
{
    using namespace std::chrono_literals;
    struct Repository : ControlledRepository {
        bool saveSequence(const SequenceID&, const std::shared_ptr<SequenceResult>&) override { return true; }
    };
    struct ObservedPlan : Sequence {
        LocalEventEngineScheduler& scheduler;
        RegistryRead& read;
        std::promise<void> released;
        ObservedPlan(LocalEventEngineScheduler& owner, RegistryRead& probe)
            : Sequence(SequenceType::Closed), scheduler(owner), read(probe) { addEntry(SequenceIndex(0, 0), {}); }
        ~ObservedPlan()
        {
            read.inspect(scheduler, EventEngineJobList::Completed);
            released.set_value();
        }
    };
    RegistryRead read;
    SequenceModeDevice device("LivePlan", 58, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    persistence->setShotRepository(std::make_shared<Repository>());
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    auto plan = std::make_shared<ObservedPlan>(*scheduler, read);
    auto released = plan->released.get_future();
    result->sequence = std::move(plan);
    SECTION("last reader released before cancellation") { result.reset(); }
    SECTION("reader retained through cancellation") {}
    scheduler->cancelSequence(id);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(released.wait_for(3s) == std::future_status::ready);
    read.check();
    CHECK(result->finalized);
    CHECK(result->canceled);
}

TEST_CASE("Evicted shots can read completed jobs during sequence withdrawal", "[eventengine][sequence][eviction]")
{
    using namespace STI::Device;
    using namespace std::chrono_literals;
    struct ObservingShot : Shot {
        LocalEventEngineScheduler* scheduler = nullptr;
        RegistryRead* read = nullptr;
        std::promise<void> released;
        ShotConfig config;
        const ShotConfig& getShotConfig() const override { return config; }
        void getRootEventGroup(std::shared_ptr<RawEventGroup>& group) override
        {
            group = std::make_shared<RawEventGroup>("root", "");
        }
        ~ObservingShot() override
        {
            if (!scheduler) return;
            read->inspect(*scheduler, EventEngineJobList::Completed);
            released.set_value();
        }
    };
    struct Counter : LocalDeviceMessageDispatcher {
        std::promise<void> completed;
        unsigned finals = 0;
        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineJobUpdateDeviceMessage>(message);
            if (update && update->jobID.type == EventEngineJobType::Sequence &&
                update->getTargetList() == EventEngineJobList::Completed && ++finals == 1) completed.set_value();
        }
    };

    SequenceModeDevice device("SequenceEviction", 58, "Normal");
    auto persistence = persistenceFor(device);
    auto dispatcher = std::make_shared<Counter>();
    RegistryRead read;
    {
        LocalEventEngineScheduler scheduler(&device, nullptr, dispatcher, persistence);
        auto source = makeSource();
        auto plan = makeSequence(source);
        for (int i = 1; i < 4; ++i) plan->addEntry(SequenceIndex(i, 0), {});
        auto id = scheduler.addSequence(plan, source).seqid;
        std::vector<ParseID> parses;
        std::future<void> released;
        for (int i = 0; i < 4; ++i) {
            auto shot = std::make_shared<ObservingShot>();
            shot->config.shotType = ShotType::SequenceEntry;
            shot->config.jobSourceID = source;
            if (i == 0) {
                shot->scheduler = &scheduler;
                shot->read = &read;
                released = shot->released.get_future();
            }
            auto parse = scheduler.parse(shot, SequenceEntryID(id, SequenceIndex(i, 0)));
            REQUIRE(parse.status == EngineJobStatus::New);
            parses.push_back(parse.pid);
        }
        SECTION("whole sequence") { scheduler.cancelSequence(id); }
        SECTION("individual jobs") { for (auto& pid : parses) scheduler.cancelJob(pid); }
        REQUIRE(released.wait_for(3s) == std::future_status::ready);
        read.check();
        REQUIRE(dispatcher->completed.get_future().wait_for(3s) == std::future_status::ready);
        std::shared_ptr<SequenceResult> result;
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK(result->finalized);
        CHECK(result->outcomes.size() == 4);
        CHECK(scheduler.getStatus(parses.front()) == EngineJobStatus::NotFound);
    }
    CHECK(dispatcher->finals == 1);
}

TEST_CASE("Custom job callbacks can read the queue at admission and withdrawal", "[eventengine][sequence][jobread]")
{
    using namespace STI::Device;
    using namespace std::chrono_literals;
    struct InspectingJob : LocalEventEngineJob {
        using LocalEventEngineJob::LocalEventEngineJob;
        LocalEventEngineScheduler* scheduler = nullptr;
        mutable RegistryRead read;
        std::promise<void> canceled;
        EngineJobStatus getStatus() const override
        {
            if (scheduler) read.inspect(*scheduler, EventEngineJobList::Queued);
            return LocalEventEngineJob::getStatus();
        }
        void markCancelled() override
        {
            read.inspect(*scheduler, EventEngineJobList::Queued);
            LocalEventEngineJob::markCancelled();
            canceled.set_value();
        }
    };
    SequenceModeDevice device("SequenceJobRead", 59, "Normal");
    LocalEventEngineScheduler scheduler(&device, nullptr, std::make_shared<LocalDeviceMessageDispatcher>(),
                                        persistenceFor(device));
    auto source = makeSource();
    auto pid = ParseID::generateUniqueID(source);
    auto job = std::make_shared<InspectingJob>(pid, makeSequenceShot(scheduler, device.getID(), source), device.getID());
    SECTION("from admission") { job->scheduler = &scheduler; }
    SECTION("only on withdrawal") {}
    scheduler.addJob(job);
    job->scheduler = &scheduler;
    CHECK(scheduler.getStatus(pid) == EngineJobStatus::New);
    scheduler.cancelJob(pid);
    CHECK(scheduler.getStatus(pid) == EngineJobStatus::Canceled);
    REQUIRE(job->canceled.get_future().wait_for(3s) == std::future_status::ready);
    job->read.check();
}

TEST_CASE("Running updates retain admission counts while completion includes later messages",
          "[eventengine][sequence][jobread]")
{
    using namespace STI::Device;
    using namespace std::chrono_literals;
    struct ReportingJob : LocalEventEngineJob {
        using LocalEventEngineJob::LocalEventEngineJob;
        LocalEventEngineScheduler* scheduler = nullptr;
        RegistryRead read;
        void markRunning(const EngineID& engine) override
        {
            read.inspect(*scheduler, EventEngineJobList::Running);
            LocalEventEngineJob::markRunning(engine);
            addMessage(ParsingMessageType::Warning, 2, "After admission");
        }
    };
    struct Counts : LocalDeviceMessageDispatcher {
        std::vector<unsigned> warnings;
        std::promise<void> done;
        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineJobUpdateDeviceMessage>(message);
            if (!update) return;
            warnings.push_back(update->parsingMessageCount.warningCount);
            if (update->getTargetList() == EventEngineJobList::Completed) done.set_value();
        }
    };
    SequenceModeDevice device("SequenceCounts", 60, "Normal");
    auto dispatcher = std::make_shared<Counts>();
    auto persistence = persistenceFor(device);
    std::shared_ptr<ChannelManager> channels;
    std::shared_ptr<AttributeManager> attributes;
    std::shared_ptr<DeviceCollection> collection;
    device.getChannelManager(channels);
    device.getAttributeManager(attributes);
    device.getCollection(collection);
    auto factory = std::make_shared<LocalEventEngineFactory>(
        device.getID(), channels, attributes, dispatcher, collection, persistence);
    LocalEventEngineScheduler scheduler(&device, factory, dispatcher, persistence);
    scheduler.addEngine(EngineID(1), &device, &device);
    auto source = makeSource();
    auto pid = ParseID::generateUniqueID(source);
    auto job = std::make_shared<ReportingJob>(pid, makeSequenceShot(scheduler, device.getID(), source), device.getID());
    job->scheduler = &scheduler;
    job->addMessage(ParsingMessageType::Warning, 1, "At admission");
    scheduler.addJob(job);
    REQUIRE(dispatcher->done.get_future().wait_for(5s) == std::future_status::ready);
    job->read.check();
    REQUIRE(dispatcher->warnings.size() == 3);
    CHECK(dispatcher->warnings[0] == 1);
    CHECK(dispatcher->warnings[1] == 1);
    CHECK(dispatcher->warnings[2] >= 2);
}

TEST_CASE("Startup status callbacks can read parse results or withdraw their job",
          "[eventengine][sequence][jobread][startup]")
{
    using namespace std::chrono_literals;
    struct StartupJob : LocalEventEngineJob {
        using LocalEventEngineJob::LocalEventEngineJob;
        LocalEventEngineScheduler* scheduler = nullptr;
        bool withdraw = false;
        mutable std::atomic<bool> entered{false};
        mutable std::promise<bool> returned;
        mutable std::future<void> operation;

        EngineJobStatus getStatus() const override
        {
            const auto before = LocalEventEngineJob::getStatus();
            std::shared_ptr<EventEngine> engine;
            if (getEngine(engine) && !entered.exchange(true)) {
                // Bound the wait so a lock regression can unwind and report a failure.
                operation = std::async(std::launch::async, [this] {
                    if (withdraw) scheduler->cancelJob(getJobID());
                    else {
                        std::shared_ptr<ParseResult> result;
                        scheduler->getLastParseResult(getEngineID(), result);
                    }
                });
                returned.set_value(operation.wait_for(1s) == std::future_status::ready);
            }
            return before; // Deliberately stale when cancellation won during this call.
        }
    };
    struct CountingDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        std::atomic<int> parses{0}, plays{0};
        struct Event : NoopEvent {
            std::atomic<int>& plays;
            Event(double time, std::atomic<int>& count) : NoopEvent(time), plays(count) {}
            void playEvent() override { ++plays; }
        };
        void parseEvents(const RawEventMap& events, SynchronousEventVector& output) override
        {
            ++parses;
            for (const auto& event : events)
                output.push_back(std::make_shared<Event>(event.first, plays));
        }
    };

    bool play = false, withdraw = false;
    SECTION("read the previous parse result") {}
    SECTION("withdraw parse") { withdraw = true; }
    SECTION("withdraw play") { play = withdraw = true; }

    CountingDevice device("StartupRead", 53, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    EngineJobID key(ParseID::generateUniqueID(source));
    if (play) {
        auto parse = scheduler->parse(shot);
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
        key = EngineJobID(ShotID::generateUniqueID(parse.pid, source));
    }
    auto job = std::make_shared<StartupJob>(key, shot, device.getID());
    job->scheduler = scheduler.get();
    job->withdraw = withdraw;
    auto returned = job->returned.get_future();
    scheduler->addJob(job);
    REQUIRE(returned.wait_for(3s) == std::future_status::ready);
    CHECK(returned.get());
    job->operation.get();
    const auto expected = withdraw ? EngineJobStatus::Canceled : EngineJobStatus::Completed;
    auto status = [&] { return play ? scheduler->getStatus(key.sid) : scheduler->getStatus(key.pid); };
    for (int i = 0; i < 300 && status() != expected; ++i) std::this_thread::sleep_for(10ms);
    CHECK(status() == expected);
    CHECK(device.parses == (withdraw && !play ? 0 : 1));
    CHECK(device.plays == 0);
}

TEST_CASE("Sequence owner waits for local target work and preserves target errors",
          "[eventengine][sequence][owned]")
{
    using namespace std::chrono_literals;
    using namespace STI::Device;
    enum class Phase { Queued, Parse, Dispatch, Collect, Fail, PlayQueued, PlayStarting, SaveError };
    int later = 0;
    bool delivered = false, parseError = false, cancelOwner = false, queuePlay = false;
    bool delayedPlay = false, lateError = false;
    Phase phase = Phase::Collect;
    bool individual = false;
    SECTION("withdraw queued play directly on target") { phase = Phase::PlayQueued; individual = true; }
    SECTION("withdraw target play before preparation") { phase = Phase::PlayStarting; individual = true; }
    SECTION("target repository throws before buffering") { phase = Phase::SaveError; }
    SECTION("withdraw queued parse directly on target") { phase = Phase::Queued; individual = true; }
    SECTION("withdraw target during successful parse dispatch") { phase = Phase::Dispatch; }
    SECTION("withdraw target after owner receives success") { phase = Phase::Dispatch; delivered = true; }
    SECTION("target parse failure survives delayed delivery") { phase = Phase::Dispatch; parseError = true; }
    SECTION("withdraw target before history eviction with queued play") { phase = Phase::Dispatch; later = 3; }
    SECTION("withdraw target with retained history and queued play") { phase = Phase::Dispatch; later = 2; }
    SECTION("cancel sequence during target parse") { phase = Phase::Parse; }
    SECTION("withdraw parse during target parse") { phase = Phase::Parse; individual = true; }
    SECTION("cancel sequence during target collection") {}
    SECTION("withdraw play during target collection") { individual = true; }
    bool cancellationLabel = false;
    SECTION("target error named Play canceled") { phase = Phase::Fail; cancellationLabel = true; }
    SECTION("target play error without cancellation") { phase = Phase::Fail; }

    SECTION("owner cancels sequence after target parse error") { parseError = cancelOwner = true; }
    SECTION("owner withdraws failed target parse") { parseError = cancelOwner = individual = true; }
    SECTION("owner cancels after target parse error with pending play") { parseError = cancelOwner = queuePlay = true; }
    SECTION("owner cancels sequence after target play error") { delayedPlay = true; }
    SECTION("owner withdraws failed target play") { delayedPlay = individual = true; }
    SECTION("owner cancels before target parser throws") { phase = Phase::Parse; lateError = true; }
    SECTION("owner withdraws before target collection fails") { lateError = individual = true; }
    if (cancelOwner) phase = Phase::Dispatch;
    if (delayedPlay) phase = Phase::Fail;

    struct Ready : STI::Utils::LocalCollectionListenerAdapter<DeviceID> {
        std::promise<DeviceID> added;
        void add(const DeviceID& id) override { added.set_value(id); }
    };
    struct HoldCompletion : LocalDeviceMessageDispatcher {
        std::shared_ptr<DeviceMessageDispatcher> downstream;
        std::shared_ptr<EngineSchedulerMessage> held;
        bool play = false, forward = false;
        std::promise<void> entered, release;
        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineSchedulerMessage>(message);
            if (update && update->schedulerMessageType ==
                    (play ? EngineSchedulerMessage::SchedulerMessageType::PlayComplete
                          : EngineSchedulerMessage::SchedulerMessageType::ParseComplete)
                && update->jobID.pid.shotType == ShotType::SequenceEntry) {
                held = update;
                entered.set_value();
                release.get_future().wait_for(5s);
                if (play || forward) downstream->addMessage(message);
                return;
            }
            downstream->addMessage(message);
        }
    };
    struct TargetEvent : NoopEvent {
        explicit TargetEvent(Phase phase) : NoopEvent(50'000'000.0), phase(phase) {}
        Phase phase;
        bool failCollect = false;
        bool cancellationLabel = false;
        std::atomic<int> plays{0};
        std::promise<void> entered, release;
        void pauseWork()
        {
            entered.set_value();
            release.get_future().wait_for(5s);
        }
        void playEvent() override
        {
            ++plays;
            if (phase == Phase::Fail) addError(cancellationLabel ? "Play canceled" : "Play error") << "Simulated target failure";
        }
        void collectMeasurementData() override
        {
            if (phase == Phase::Collect) pauseWork();
            if (failCollect) addError("Play error") << "Late collection failure";
        }
    };
    struct Target : LocalDevice {
        Target(const DeviceID& owner, Phase phase)
            : LocalDevice("OwnedTarget", "127.0.0.1", 97, owner.getID(), makeDeviceConfig("OwnedTarget", "Normal")),
              event(std::make_shared<TargetEvent>(phase))
        {
            addChannel(0, ChannelType::Output, MixedValueType::Empty, MixedValueType::Double, "out");
        }
        std::shared_ptr<TargetEvent> event;
        bool failParse = false;
        void parseEvents(const RawEventMap&, SynchronousEventVector& out) override
        {
            if (event->phase == Phase::Parse) event->pauseWork();
            if (failParse) throw std::runtime_error("Simulated target parse error");
            out.push_back(event);
        }
    };
    auto owner = std::make_shared<SequenceModeDevice>("SequenceOwner", 96, "Normal");
    auto target = std::make_shared<Target>(owner->getID(), phase);
    target->event->cancellationLabel = cancellationLabel;
    // Collection notifications are asynchronous. Register last so both
    // scheduler listeners and message handlers are installed before parsing.
    auto ownerReady = std::make_shared<Ready>();
    owner->addCollectionListener(ownerReady);
    STI::Utils::Distributer<DeviceID, STI::Device::Device> devices;
    REQUIRE(devices.add(owner->getID(), owner));
    REQUIRE(devices.add(target->getID(), target));
    auto added = ownerReady->added.get_future();
    REQUIRE(added.wait_for(3s) == std::future_status::ready);
    REQUIRE(added.get() == target->getID());
    auto scheduler = schedulerFor(*owner);
    auto persistence = persistenceFor(*owner);
    auto repo = std::make_shared<ControlledRepository>();
    repo->release.set_value();
    auto writing = repo->entered.get_future();
    persistence->setShotRepository(repo);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto finals = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<STI::Device::DeviceMessageReceiver> receiver;
    REQUIRE(owner->getMessageReceiver(receiver));
    receiver->addListener<STI::Device::EngineJobUpdateDeviceMessage>(owner->getID(), "owned",
        [id, finals](const auto& message) {
            if (message->getJobID() == EngineJobID(id) && message->getTargetList() == EventEngineJobList::Completed)
                ++*finals;
        });

    std::shared_ptr<LocalEventEngineScheduler> child;
    REQUIRE(target->getEngineScheduler(child));
    auto startup = std::make_shared<StartupEngineFactory<PausedEngine>>(*target);
    if (phase == Phase::PlayStarting) child->setEngineFactory(startup);
    if (phase == Phase::SaveError) {
        struct ThrowPaths : ControlledRepository {
            ResultsPaths preparePaths(const ShotID&) override { throw std::runtime_error("Target path failure"); }
        };
        persistenceFor(*target)->setShotRepository(std::make_shared<ThrowPaths>());
    }
    std::shared_ptr<HoldCompletion> barrier;
    target->failParse = parseError || (lateError && phase == Phase::Parse);
    target->event->failCollect = lateError && phase == Phase::Collect;
    if (phase == Phase::Dispatch || delayedPlay) {
        if (!cancelOwner && !delayedPlay) individual = true;
        barrier = std::make_shared<HoldCompletion>();
        barrier->play = delayedPlay;
        barrier->forward = cancelOwner;
        static_cast<Device&>(*target).getMessageDispatcher(barrier->downstream);
        std::shared_ptr<ChannelManager> channels;
        std::shared_ptr<AttributeManager> attributes;
        std::shared_ptr<DeviceCollection> collection;
        std::shared_ptr<PersistenceManager> storage;
        target->getChannelManager(channels);
        target->getAttributeManager(attributes);
        target->getCollection(collection);
        target->getPersistenceManager(storage);
        child->setEngineFactory(std::make_shared<LocalEventEngineFactory>(
            target->getID(), channels, attributes, barrier, collection, storage));
    }
    STI::Engine::SequenceID gate;
    if (phase == Phase::Queued) {
        // An unfinished sequence holds normal scheduling priority on the target.
        gate = child->addSequence(makeSequence(source), source).seqid;
        auto first = child->parse(makeSequenceShot(*child, target->getID(), source), firstEntry(gate));
        REQUIRE(waitForParseTerminal(*child, first.pid) == EngineJobStatus::Completed);
    }

    auto parse = scheduler->parse(makeSequenceShot(*scheduler, target->getID(), source), firstEntry(id));
    EngineJobID job(parse.pid);
    const bool parsing = phase == Phase::Parse || phase == Phase::Queued || phase == Phase::Dispatch;
    if (!parsing) {
        auto status = waitForParseTerminal(*scheduler, parse.pid);
        if (status == EngineJobStatus::Running) {
            scheduler->cancelSequence(id);
            scheduler->waitForSettlement(job);
        }
        REQUIRE(status == EngineJobStatus::Completed);
        if (phase == Phase::PlayQueued) {
            ShotConfig config;
            config.shotType = ShotType::SequenceEntry;
            config.targetEnginePool = 0;
            gate = child->addSequence(makeSequence(source), source).seqid;
            auto shot = child->createShot(config, std::make_shared<RawEventGroup>("root", ""));
            auto first = child->parse(shot, firstEntry(gate));
            REQUIRE(waitForParseTerminal(*child, first.pid) == EngineJobStatus::Completed);
        }
        job = EngineJobID(scheduler->play(parse.pid, source).sid);
    }
    std::shared_ptr<SequenceResult> result;
    if (phase == Phase::PlayStarting) {
        REQUIRE(startup->engine->entered.get_future().wait_for(3s) == std::future_status::ready);
        CHECK(child->getStatus(job.sid) == EngineJobStatus::Running);
        child->cancelJob(job);
        CHECK(writing.wait_for(100ms) == std::future_status::timeout);
        CHECK(finals->load() == 0);
        startup->engine->release.set_value();
    }
    else if (phase == Phase::Queued || phase == Phase::PlayQueued) {
        for (int i = 0; i < 300 && !child->getJobIDs(EventEngineJobList::Queued).contains(job); ++i)
            std::this_thread::sleep_for(10ms);
        REQUIRE(child->getJobIDs(EventEngineJobList::Queued).contains(job));
        scheduler->closeSequence(id);
        child->cancelJob(job);
        child->cancelJob(job);
        child->cancelSequence(gate);
        CHECK((parsing ? child->getStatus(job.pid) : child->getStatus(job.sid)) == EngineJobStatus::Canceled);
    }
    else if (barrier) {
        auto entered = barrier->entered.get_future().wait_for(3s);
        if (entered != std::future_status::ready) {
            barrier->release.set_value();
            scheduler->cancelSequence(id);
            scheduler->waitForSettlement(job);
        }
        REQUIRE(entered == std::future_status::ready);
        if (cancelOwner || delayedPlay) {
            if (delayedPlay) CHECK(EnginePlayingMessageCount(barrier->held->playMessages).errorCount > 0);
            else CHECK(EngineParsingMessageCount(barrier->held->messages).errorCount > 0);
            if (queuePlay) scheduler->play(parse.pid, source);
            scheduler->closeSequence(id);
            if (individual) scheduler->cancelJob(job);
            else scheduler->cancelSequence(id);
            CHECK(writing.wait_for(100ms) == std::future_status::timeout);
            CHECK(finals->load() == 0);
            barrier->release.set_value();
        }
        else {
            if (!parseError) CHECK(barrier->held->engineState == EngineState::Parsed);
            if (delivered) scheduler->getMessageListener()->handleMessage(barrier->held);
            CHECK(child->getStatus(parse.pid) == EngineJobStatus::Running);
            if (later) scheduler->play(parse.pid, source);
            scheduler->closeSequence(id);
            if (!parseError) child->cancelJob(job);
            CHECK(finals->load() == 0);
            barrier->release.set_value();
            CHECK(waitForParseTerminal(*child, parse.pid) == EngineJobStatus::Canceled);
            ShotConfig extra;
            extra.targetEnginePool = 0;
            for (int i = 0; i < later; ++i) {
                auto next = child->parse(child->createShot(extra, std::make_shared<RawEventGroup>("root", "")));
                CHECK(waitForParseTerminal(*child, next.pid) == EngineJobStatus::Completed);
            }
            CHECK(child->getStatus(parse.pid) == (later == 3 ? EngineJobStatus::NotFound : EngineJobStatus::Canceled));
            if (!delivered) barrier->downstream->addMessage(barrier->held);
            barrier->held.reset();
            CHECK(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
            CHECK(target->event->plays == 0);
        }
    }
    else if (phase != Phase::Fail && phase != Phase::SaveError) {
        REQUIRE(target->event->entered.get_future().wait_for(3s) == std::future_status::ready);
        if (individual) scheduler->cancelJob(job);
        else scheduler->cancelSequence(id);
        CHECK(writing.wait_for(200ms) == std::future_status::timeout);
        CHECK(finals->load() == 0);
        REQUIRE(persistence->getSequenceResult(id, result));
        CHECK_FALSE(result->finalized);
        target->event->release.set_value();
    }
    const bool withdrawnPlay = phase == Phase::PlayQueued || phase == Phase::PlayStarting;
    if (withdrawnPlay) CHECK(writing.wait_for(1s) == std::future_status::ready);
    for (int i = 0; i < 300 && finals->load() == 0; ++i) std::this_thread::sleep_for(10ms);
    if (!finals->load()) scheduler->cancelSequence(id); // release a stalled worker on failure
    REQUIRE(finals->load() == 1);
    REQUIRE(persistence->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    if (withdrawnPlay || phase == Phase::SaveError) {
        CHECK_FALSE(result->canceled);
        const auto& row = result->outcomes.at(SequenceIndex(0, 0));
        CHECK(writing.wait_for(0ms) == std::future_status::ready);
        CHECK(row.save == SequenceSave::Partial);
        CHECK_FALSE(row.saveReason.empty());
        if (!withdrawnPlay) CHECK(row.saveReason.find("Target path failure") != std::string::npos);
        CHECK(row.execution == (withdrawnPlay ? SequenceExecution::Canceled : SequenceExecution::Completed));
        CHECK(target->event->plays == (withdrawnPlay ? 0 : 1));
        return;
    }
    CHECK(result->canceled == (!individual && (phase != Phase::Fail || delayedPlay)));
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    if (parseError) {
        CHECK(row.execution == SequenceExecution::ParseFailed);
        CHECK(row.reason == "Unhandled Parsing Exception");
        CHECK(target->event->plays == 0);
    }
    else CHECK(row.execution == (phase == Phase::Fail ? SequenceExecution::PlayFailed : SequenceExecution::Canceled));
    CHECK(row.save == (parsing ? SequenceSave::NotAttempted : SequenceSave::Saved));
    CHECK((writing.wait_for(0ms) == std::future_status::ready) == !parsing);
    CHECK_FALSE(row.reason.empty());
    if (phase == Phase::Fail) CHECK(row.reason != "CanceledByUser");
}

TEST_CASE("Device error named Parsing Aborted remains a parse failure", "[eventengine][sequence][diagnostic]")
{
    struct FailingDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        void parseEvents(const RawEventMap&, SynchronousEventVector&) override
        {
            throw STI_Exception("Parsing Aborted", "Rejected by device");
        }
    } device("NamedParseError", 71, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(makeSequence(source), source).seqid;
    auto parse = scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK_FALSE(result->canceled);
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == SequenceExecution::ParseFailed);
    CHECK(row.reason == "Parsing Aborted");
}

TEST_CASE("Open sequence appends follow sparse repeats and reject overflow", "[eventengine][sequence][append]")
{
    SequenceModeDevice device("SparseScan", 72, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto id = scheduler->addSequence(std::make_shared<Sequence>(), source).seqid;
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    REQUIRE(group->bindVar(ParsedVar("x", group.get(), MixedValue(7.0), {}, {})).success);
    auto plain = makeSequenceShot(*scheduler, device.getID(), source);
    const SequenceIndex sparse(5, 2), lower(90, 1), limit(std::numeric_limits<int>::max(), 2);
    auto accept = [&](SequenceIndex expected, bool append) {
        auto parse = append ? scheduler->parse(shot, id) : scheduler->parse(shot, SequenceEntryID(id, expected));
        REQUIRE(parse.status == EngineJobStatus::New);
        REQUIRE(parse.pid.sequenceEntryID.seqIndex == expected);
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    };
    accept(SequenceIndex(0, 0), true);
    accept(sparse, false);
    CHECK(scheduler->parse(plain, SequenceEntryID(id, sparse)).status == EngineJobStatus::Canceled);
    accept(lower, false);
    accept(SequenceIndex(6, 2), true);
    accept(limit, false);
    CHECK(scheduler->parse(plain, id).status == EngineJobStatus::Canceled);
    scheduler->closeSequence(id);
    CHECK(scheduler->parse(plain, SequenceEntryID(id, SequenceIndex(0, 3))).status != EngineJobStatus::New);
    CHECK(scheduler->parse(plain, id).status != EngineJobStatus::New);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistenceFor(device)->getSequenceResult(id, result));
    REQUIRE(result->finalized);
    CHECK(result->outcomes.size() == 5);
    CHECK(result->sequence->sequenceTable.size() == 5);
    for (auto index : {SequenceIndex(0, 0), sparse, lower, SequenceIndex(6, 2), limit}) {
        const auto& vars = result->sequence->sequenceTable.at(index).overwritten;
        REQUIRE(vars.size() == 1);
        CHECK(vars.begin()->value == MixedValue(7.0));
        CHECK(result->outcomes.at(index).execution == SequenceExecution::Skipped);
    }
}

TEST_CASE("Mixed cancelAll and device shutdown drain the active sequence once", "[eventengine][sequence][shutdown]")
{
    using namespace std::chrono_literals;
    using namespace STI::Device;
    const bool shutdown = GENERATE(false, true);
    const bool collecting = GENERATE(false, true);
    CAPTURE(shutdown, collecting);
    struct Event : NoopEvent {
        using NoopEvent::NoopEvent;
        std::atomic<int> plays{0};
        std::promise<void> entered, resume;
        void playEvent() override { ++plays; }
        void collectMeasurementData() override
        {
            entered.set_value();
            resume.get_future().wait_for(8s);
        }
    };
    struct PendingEvent : NoopEvent {
        using NoopEvent::NoopEvent;
        std::atomic<int> plays{0};
        void playEvent() override { ++plays; }
    };
    struct DrainDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        std::shared_ptr<Event> event = std::make_shared<Event>(1'000'000.0);
        std::shared_ptr<PendingEvent> pending;
        std::atomic<int> parses{0};
        void parseEvents(const RawEventMap&, SynchronousEventVector& events) override
        {
            ++parses;
            events.push_back(event);
            if (pending) events.push_back(pending);
        }
    } device("MixedShutdown", 73, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<ControlledRepository>();
    persistence->setShotRepository(repo);
    auto source = makeSource();
    auto active = scheduler->addSequence(makeSequence(source), source).seqid;
    auto queued = scheduler->addSequence(makeSequence(source), source).seqid;

    // disable() removes local listeners. Observe dispatch from a separate subscriber.
    struct Observer : LocalDeviceMessageHandler {
        SequenceID active, queued;
        std::atomic<int> activeFinals{0}, queuedFinals{0};
        bool hasListeners(const std::shared_ptr<DeviceMessage>&) override { return true; }
        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineJobUpdateDeviceMessage>(message);
            if (!update || update->getTargetList() != EventEngineJobList::Completed) return;
            if (update->getJobID() == EngineJobID(active)) ++activeFinals;
            if (update->getJobID() == EngineJobID(queued)) ++queuedFinals;
        }
    };
    auto observer = std::make_shared<Observer>();
    observer->active = active;
    observer->queued = queued;
    std::shared_ptr<STI::Device::DeviceMessageDispatcher> dispatcher;
    static_cast<Device&>(device).getMessageDispatcher(dispatcher);
    dispatcher->addMessageHandler(DeviceID("Observer", "127.0.0.1", 1, "root"), observer);

    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    if (collecting) {
        constexpr double later = 2'000'000'000.0;
        device.pending = std::make_shared<PendingEvent>(later);
        group->addEvent(RawEventTarget(device.getID(), 0), later, MixedValue(2.0), RawEventType::Play);
    }
    auto p = scheduler->parse(shot, firstEntry(active));
    REQUIRE(waitForParseTerminal(*scheduler, p.pid) == EngineJobStatus::Completed);
    if (!collecting) device.event->resume.set_value();
    auto play = scheduler->play(p.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    auto writing = repo->entered.get_future();
    REQUIRE(device.event->entered.get_future().wait_for(3s) == std::future_status::ready);
    if (!collecting) REQUIRE(writing.wait_for(3s) == std::future_status::ready);
    auto next = scheduler->parse(shot, firstEntry(queued));
    auto nextPlay = scheduler->play(next.pid, source);
    ShotConfig config;
    config.jobSourceID = source;
    auto single = scheduler->parse(scheduler->createShot(config, group));
    auto singlePlay = scheduler->play(single.pid, source);
    REQUIRE(nextPlay.status == EngineJobStatus::New);
    REQUIRE(singlePlay.status == EngineJobStatus::New);
    auto stopping = std::async(std::launch::async, [&] {
        if (shutdown) device.disable();
        else scheduler->cancelAll();
    });
    for (int i = 0; i < 200 && !observer->queuedFinals; ++i) std::this_thread::sleep_for(10ms);
    CHECK(observer->queuedFinals == 1);
    CHECK(observer->activeFinals == 0);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(active, result));
    CHECK_FALSE(result->finalized);
    if (collecting) {
        CHECK(writing.wait_for(0ms) == std::future_status::timeout);
        device.event->resume.set_value();
    }
    repo->release.set_value();
    REQUIRE(stopping.wait_for(4s) == std::future_status::ready);
    stopping.get();
    for (int i = 0; i < 300 && !observer->activeFinals; ++i) std::this_thread::sleep_for(10ms);
    CHECK(observer->activeFinals == 1);
    CHECK(observer->queuedFinals == 1);
    CHECK(device.parses == 1);
    CHECK(device.event->plays == 1);
    if (collecting) CHECK(device.pending->plays == 0);
    CHECK(scheduler->getStatus(single.pid) == EngineJobStatus::Canceled);
    CHECK(scheduler->getStatus(singlePlay.sid) == EngineJobStatus::Canceled);
    CHECK(scheduler->getStatus(nextPlay.sid) == EngineJobStatus::Canceled);
    REQUIRE(persistence->getSequenceResult(active, result));
    CHECK(result->finalized);
    CHECK(result->canceled);
    const auto& row = result->outcomes.at(SequenceIndex(0, 0));
    CHECK(row.execution == (collecting ? SequenceExecution::Canceled : SequenceExecution::Completed));
    CHECK(row.save == SequenceSave::Saved);
}

TEST_CASE("Sequence mode changes retry paused policy checks after enqueue", "[eventengine][sequence][policy]")
{
    using namespace std::chrono_literals;
    struct Barrier : EngineConflictPolicyDefault {
        mutable std::atomic<int> checks{0};
        mutable std::promise<void> entered, resume;
        bool parseWhenParsing(const EngineID&, const EngineID&) const override
        {
            if (++checks == 1) {
                entered.set_value();
                return resume.get_future().wait_for(5s) == std::future_status::ready;
            }
            return true;
        }
    };
    struct CountingDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        std::atomic<int> starts{0};
        void parseEvents(const RawEventMap& events, SynchronousEventVector& output) override
        {
            if (!events.empty()) ++starts;
            SequenceModeDevice::parseEvents(events, output);
        }
    };
    const bool toNormal = GENERATE(true, false);
    CAPTURE(toNormal);
    CountingDevice device("ModeChange", 74, toNormal ? "Interleaved" : "Normal");
    auto scheduler = schedulerFor(device);
    auto barrier = std::make_shared<Barrier>();
    scheduler->setEngineConflictPolicy(barrier);
    const auto source = makeSource();
    auto gate = std::make_shared<PolicyGateShot>();
    gate->config.targetEnginePool = 0;
    gate->config.jobSourceID = source;
    auto async = scheduler->parse(gate);
    REQUIRE(gate->entered.get_future().wait_for(3s) == std::future_status::ready);

    const auto older = scheduler->addSequence(makeSequence(source), source).seqid;
    const auto newer = scheduler->addSequence(makeSequence(source), source).seqid;
    auto submit = [&](const SequenceID& id) {
        return scheduler->parse(makeSequenceShot(*scheduler, device.getID(), source), firstEntry(id));
    };
    auto first = submit(older);
    REQUIRE(barrier->entered.get_future().wait_for(3s) == std::future_status::ready);
    scheduler->setSequenceSchedulingMode(toNormal ? SequenceSchedulingMode::Normal : SequenceSchedulingMode::Interleaved);
    auto second = submit(newer);
    barrier->resume.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, first.pid) == EngineJobStatus::Completed);
    if (toNormal) {
        CHECK(device.starts == 1);
        CHECK(scheduler->getJobIDs(EventEngineJobList::Queued).contains(second.pid));
        scheduler->closeSequence(older);
    }
    REQUIRE(waitForParseTerminal(*scheduler, second.pid) == EngineJobStatus::Completed);
    CHECK(device.starts == 2);
    CHECK(barrier->checks >= 3);
    scheduler->closeSequence(older);
    scheduler->closeSequence(newer);
    gate->release.set_value();
    REQUIRE(waitForParseTerminal(*scheduler, async.pid) == EngineJobStatus::Completed);
}

TEST_CASE("Mixed cancellation retires queued playback before releasing idle sequence priority",
          "[eventengine][sequence][shutdown]")
{
    using namespace std::chrono_literals;
    using namespace STI::Device;
    const bool shutdown = GENERATE(false, true);
    CAPTURE(shutdown);
    struct CountedEvent : NoopEvent {
        using NoopEvent::NoopEvent;
        std::atomic<int> plays{0};
        void playEvent() override { ++plays; }
    };
    struct CountedDevice : SequenceModeDevice {
        using SequenceModeDevice::SequenceModeDevice;
        std::shared_ptr<CountedEvent> event = std::make_shared<CountedEvent>(1'000'000.0);
        void parseEvents(const RawEventMap&, SynchronousEventVector& out) override
        {
            out.push_back(event);
        }
    } device("IdlePriority", 74, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    ShotConfig config;
    config.jobSourceID = source;
    config.targetEnginePool = 0;
    auto single = scheduler->parse(scheduler->createShot(config, group));
    REQUIRE(waitForParseTerminal(*scheduler, single.pid) == EngineJobStatus::Completed);
    auto gate = scheduler->addSequence(makeSequence(source), source).seqid;
    auto entry = scheduler->parse(shot, firstEntry(gate));
    REQUIRE(waitForParseTerminal(*scheduler, entry.pid) == EngineJobStatus::Completed);

    // FIFO dispatch exposes the order of the two transitions even if the
    // assignment thread never gets CPU time between them.
    struct Observer : LocalDeviceMessageHandler {
        SequenceID gate;
        std::atomic<int> finals{0}, canceled{0}, starts{0};
        std::promise<int> canceledAtFinal;
        bool hasListeners(const std::shared_ptr<DeviceMessage>&) override { return true; }
        void addMessage(const std::shared_ptr<DeviceMessage>& message) override
        {
            auto update = std::dynamic_pointer_cast<EngineJobUpdateDeviceMessage>(message);
            if (!update) return;
            auto list = update->getTargetList();
            if (update->getJobID().type == EventEngineJobType::Play) {
                if (list == EventEngineJobList::Running) ++starts;
                if (list == EventEngineJobList::Completed && update->getStatus() == EngineJobStatus::Canceled)
                    ++canceled;
            }
            if (list == EventEngineJobList::Completed && update->getJobID() == EngineJobID(gate)
                && ++finals == 1) canceledAtFinal.set_value(canceled.load());
        }
    };
    auto observer = std::make_shared<Observer>();
    observer->gate = gate;
    auto final = observer->canceledAtFinal.get_future();
    std::shared_ptr<STI::Device::DeviceMessageDispatcher> dispatcher;
    static_cast<Device&>(device).getMessageDispatcher(dispatcher);
    dispatcher->addMessageHandler(DeviceID("Observer", "127.0.0.1", 1, "root"), observer);
    auto play = scheduler->play(single.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    REQUIRE(scheduler->getJobIDs(EventEngineJobList::Queued).contains(play.sid));
    if (shutdown) device.disable();
    else scheduler->cancelAll();
    REQUIRE(final.wait_for(3s) == std::future_status::ready);
    CHECK(final.get() == 1);
    CHECK(observer->starts == 0);
    CHECK(device.event->plays == 0);
    CHECK(scheduler->getStatus(play.sid) == EngineJobStatus::Canceled);
    CHECK(scheduler->getStatus(gate) == EngineJobStatus::Canceled);
    if (!shutdown) {
        auto next = scheduler->parse(scheduler->createShot(config, group));
        REQUIRE(waitForParseTerminal(*scheduler, next.pid) == EngineJobStatus::Completed);
        auto replay = scheduler->play(next.pid, source);
        for (int i = 0; i < 300 && scheduler->getStatus(replay.sid) != EngineJobStatus::Completed; ++i)
            std::this_thread::sleep_for(10ms);
        CHECK(scheduler->getStatus(replay.sid) == EngineJobStatus::Completed);
        CHECK(device.event->plays == 1);
    }
    CHECK(observer->finals == 1);
}

// Local sequence analysis shares the simulated scheduler and shot fixtures above.
TEST_CASE("Sequence analysis merges accepted parses and submission once after saves", "[eventengine][sequenceanalysis]")
{
    using namespace STI::Engine;
    using namespace STI::Device;
    using namespace std::chrono_literals;
    auto count = std::make_shared<std::atomic<int>>(0);
    auto shots = std::make_shared<std::atomic<int>>(0);
    SequenceModeDevice device("Summary", 51, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    plan->addEntry(SequenceIndex(1, 0), {});
    plan->addEntry(SequenceIndex(0, 1), {});
    SequenceAnalysis request{PostProcessTarget("Summary", "sum")};
    plan->postProcessSequence(request);
    auto result = std::make_shared<std::promise<std::shared_ptr<SequenceResult>>>();
    auto ready = result->get_future();
    device.addPostProcessingTarget("sum", [shots](auto, const auto&) {
        ++*shots;
        return STI::Utils::MetaData{};
    });
    device.addPostProcessingSequenceTarget("sum", [count, result](auto snapshot, const auto&) {
        if (++*count == 1) result->set_value(snapshot);
        STI::Utils::MetaData data;
        data.addMetaData("points", 3);
        return data;
    });
    std::shared_ptr<DeviceMessageReceiver> receiver;
    REQUIRE(device.getMessageReceiver(receiver));
    using Message = SequencePostProcessingCompleteMessage;
    auto completion = std::make_shared<std::promise<std::shared_ptr<Message>>>();
    auto delivered = completion->get_future();
    receiver->addListener<Message>(device.getID(), "final", [completion](const std::shared_ptr<Message>& msg) {
        completion->set_value(msg);
    });

    auto id = scheduler->addSequence(plan, source).seqid;
    request.target = PostProcessTarget(RawEventTargetDevice(device.getID()), "sum");
    for (auto& [index, row] : plan->sequenceTable) {
        CHECK(*count == 0);
        auto shot = makeSequenceShot(*scheduler, device.getID(), source);
        std::shared_ptr<RawEventGroup> group;
        shot->getRootEventGroup(group);
        group->postProcessSequence(request);
        auto parse = scheduler->parse(shot, SequenceEntryID(id, index));
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
        auto play = scheduler->play(parse.pid, source);
        REQUIRE(play.status == EngineJobStatus::New);
        scheduler->waitForSettlement(play.sid);
    }
    REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    auto snapshot = ready.get();
    CHECK(snapshot->finalized);
    CHECK(snapshot->seqid == id);
    CHECK(snapshot->shots.size() == 3);
    for (auto& [index, row] : snapshot->outcomes) {
        CHECK(row.execution == SequenceExecution::Completed);
        CHECK(row.save == SequenceSave::Saved);
    }
    REQUIRE(delivered.wait_for(3s) == std::future_status::ready);
    auto message = delivered.get();
    CHECK(message->seqid == id);
    CHECK(message->owner == device.getID());
    CHECK(message->targetName == "sum");
    CHECK(message->status == PostProcessingStatus::Success);
    CHECK(message->results.contains("points"));
    std::shared_ptr<PostProcessingManager> base;
    REQUIRE(device.getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<LocalPostProcessingManager>(base);
    REQUIRE(manager);
    manager->enqueueSequence(snapshot, device.getID(), {request, message->requestId});
    scheduler->closeSequence(id);
    manager->stop();
    CHECK(*count == 1);
    CHECK(*shots == 0);
}

TEST_CASE("Sequence analysis isolates late conflicts and callback exceptions", "[eventengine][sequenceanalysis]")
{
    using namespace STI::Engine;
    using namespace STI::Device;
    using namespace std::chrono_literals;
    SequenceModeDevice device("Late", 52, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    SequenceAnalysis request{PostProcessTarget("Late", "sum"), {}, "same"};
    plan->postProcessSequence(request);
    auto done = std::make_shared<std::promise<void>>();
    auto ready = done->get_future();
    device.addPostProcessingSequenceTarget("sum", [done](auto, const auto&) {
        done->set_value();
        return STI::Utils::MetaData{};
    });
    device.addPostProcessingSequenceTarget("broken", [](auto, const auto&) -> STI::Utils::MetaData {
        throw std::runtime_error("bad data");
    });
    auto id = scheduler->addSequence(plan, source).seqid;
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    std::shared_ptr<RawEventGroup> group;
    shot->getRootEventGroup(group);
    request.options["x"] = {true};
    group->postProcessSequence(request);
    group->postProcessSequence({PostProcessTarget("Late", "broken")});
    group->postProcessSequence({PostProcessTarget("Late", "sum")});
    auto parse = scheduler->parse(shot, firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    REQUIRE(scheduler->play(parse.pid, source).status == EngineJobStatus::New);
    REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    REQUIRE(scheduler->getStatus(id) == EngineJobStatus::Completed);
    std::shared_ptr<PostProcessingManager> base;
    REQUIRE(device.getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<LocalPostProcessingManager>(base);
    REQUIRE(manager);
    manager->stop();
    auto conflict = manager->sequenceOutcome(id, "sequence-1");
    auto exception = manager->sequenceOutcome(id, "sequence-2");
    REQUIRE(conflict);
    CHECK(conflict->key == "same");
    CHECK(conflict->status == PostProcessingStatus::Failed);
    CHECK(conflict->errorMessage.find("index=0") != std::string::npos);
    REQUIRE(exception);
    CHECK(exception->errorMessage == "bad data");
    CHECK(exception->status == PostProcessingStatus::Failed);
}

TEST_CASE("Submitted sequence analysis survives failed parses and cancellation", "[eventengine][sequenceanalysis]")
{
    using namespace STI::Engine;
    using namespace std::chrono_literals;
    SequenceModeDevice device("Failures", 53, "Normal");
    auto scheduler = schedulerFor(device);
    auto source = makeSource();
    auto plan = makeSequence(source);
    auto result = std::make_shared<std::promise<std::shared_ptr<SequenceResult>>>();
    auto ready = result->get_future();
    device.addPostProcessingSequenceTarget("sum", [result](auto snapshot, const auto&) {
        result->set_value(snapshot);
        return STI::Utils::MetaData{};
    });
    SequenceAnalysis request{PostProcessTarget("Failures", "sum"), {}, "one"};
    plan->postProcessSequence(request);
    const bool partial = GENERATE(false, true);
    if (partial) plan->addEntry(SequenceIndex(1, 0), {});
    auto id = scheduler->addSequence(plan, source).seqid;
    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(device.getID(), 99), 1'000'000.0, MixedValue(1.0), RawEventType::Play);
    request.options["ignored"] = {true};
    group->postProcessSequence(request);
    auto parse = scheduler->parse(scheduler->createShot(plan->shotConfig, group), firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Canceled);
    if (partial) scheduler->cancelSequence(id);
    REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    auto snapshot = ready.get();
    CHECK(snapshot->canceled == partial);
    CHECK(snapshot->outcomes.at(SequenceIndex(0, 0)).execution == SequenceExecution::ParseFailed);
    if (partial) CHECK(snapshot->outcomes.size() == 2);
}

TEST_CASE("Automatic sequence readers survive eviction and an earlier callback failure",
    "[eventengine][sequenceanalysis][retention]")
{
    using namespace STI::Engine;
    using namespace STI::Device;
    using namespace std::chrono_literals;

    SequenceModeDevice device("Automatic", 54, "Normal");
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto repo = std::make_shared<TransientRepository>(std::filesystem::temp_directory_path().string(),
        std::make_shared<STI::Utils::LocalFileServer>(device.getID()));
    persistence->setShotRepository(repo);
    std::shared_ptr<PostProcessingManager> base;
    REQUIRE(device.getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<LocalPostProcessingManager>(base);
    REQUIRE(manager);

    auto started = std::make_shared<std::promise<void>>();
    auto ready = started->get_future();
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto loaded = std::make_shared<std::promise<ShotID>>();
    auto result = loaded->get_future();
    const SequenceIndex first(0, 1);
    device.addPostProcessingSequenceTarget("fail", [](auto, const auto&) -> STI::Utils::MetaData {
        throw std::runtime_error("first analysis failed");
    });
    device.addPostProcessingSequenceTarget("read", [started, gate, loaded, first](auto snapshot, const auto&) {
        started->set_value();
        if (gate.wait_for(5s) != std::future_status::ready) throw std::runtime_error("reader timeout");
        loaded->set_value(snapshot->loadShot(first)->sid);
        return STI::Utils::MetaData{};
    });

    auto source = makeSource();
    auto plan = makeSequence(source);
    for (int i = 1; i <= 6; ++i) plan->addEntry(SequenceIndex(i, 0), {});
    plan->addEntry(first, {});
    plan->postProcessSequence({PostProcessTarget("Automatic", "fail")});
    plan->postProcessSequence({PostProcessTarget("Automatic", "read")});
    auto id = scheduler->addSequence(plan, source).seqid;
    // Play repeat one before repeat zero. No explicit reader holds this run.
    ShotID expected;
    for (int i = -1; i <= 6; ++i) {
        auto index = i < 0 ? first : SequenceIndex(i, 0);
        auto shot = makeSequenceShot(*scheduler, device.getID(), source);
        auto parse = scheduler->parse(shot, SequenceEntryID(id, index));
        REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
        auto play = scheduler->play(parse.pid, source);
        REQUIRE(play.status == EngineJobStatus::New);
        scheduler->waitForSettlement(play.sid);
        if (i < 0) expected = play.sid;
    }

    REQUIRE(ready.wait_for(3s) == std::future_status::ready);
    auto failed = manager->sequenceOutcome(id, "sequence-1");
    REQUIRE(failed);
    CHECK(failed->errorMessage == "first analysis failed");
    CHECK_FALSE(repo->findShotResult(expected));
    CHECK(persistence->findShot(expected));
    CHECK(persistence->sequenceRetentionUsage().retainedBytes > 0);

    // A subsequent canceled run queues behind this reader. Stopping must
    // release its inputs without running its callback or invalidating ours.
    auto pending = std::make_shared<Sequence>();
    pending->postProcessSequence({PostProcessTarget("Automatic", "read")});
    pending->postProcessSequence({PostProcessTarget("Automatic", "unknown")});
    auto canceled = scheduler->addSequence(pending, source).seqid;
    scheduler->cancelSequence(canceled);
    auto awaitOutcome = [&](const SequenceID& run, const std::string& request) {
        for (int i = 0; i < 300 && !manager->sequenceOutcome(run, request); ++i)
            std::this_thread::sleep_for(10ms);
        return manager->sequenceOutcome(run, request);
    };
    REQUIRE(awaitOutcome(canceled, "sequence-2"));
    REQUIRE(persistence->sequenceRetentionUsage().pendingRuns == 2);
    auto stopping = std::async(std::launch::async, [manager] { manager->stop(); });
    auto abandoned = awaitOutcome(canceled, "sequence-1");
    REQUIRE(abandoned);
    CHECK(abandoned->errorMessage == "Sequence processing stopped before execution");
    for (int i = 0; i < 100 && persistence->sequenceRetentionUsage().pendingRuns == 2; ++i)
        std::this_thread::sleep_for(10ms);
    CHECK(persistence->sequenceRetentionUsage().pendingRuns == 1);
    release.set_value();
    stopping.get();
    auto success = manager->sequenceOutcome(id, "sequence-2");
    REQUIRE(success);
    INFO(success->errorMessage);
    REQUIRE(success->status == PostProcessingStatus::Success);
    REQUIRE(result.wait_for(0s) == std::future_status::ready);
    CHECK(result.get() == expected);
    CHECK_FALSE(persistence->findShot(expected));
    CHECK(persistence->sequenceRetentionUsage().pendingRuns == 0);
    CHECK(persistence->sequenceRetentionUsage().retainedBytes == 0);
}

TEST_CASE("Sequence callback quota failures preserve acquisition and report the input error",
    "[eventengine][sequenceanalysis][retention]")
{
    using namespace STI::Engine;
    using namespace STI::Device;
    using namespace std::chrono_literals;
    const auto limit = GENERATE("sequenceMaxBytes", "sequenceMaxRuns");
    auto config = makeDeviceConfig("Quota", "Normal");
    config.set("PersistenceManager", limit, 0u);
    SequenceModeDevice device("Quota", 55, config);
    auto scheduler = schedulerFor(device);
    auto persistence = persistenceFor(device);
    auto calls = std::make_shared<std::atomic<int>>(0);
    device.addPostProcessingSequenceTarget("summary", [calls](auto, const auto&) {
        ++*calls;
        return STI::Utils::MetaData{};
    });
    auto source = makeSource();
    auto plan = makeSequence(source);
    plan->postProcessSequence({PostProcessTarget("Quota", "summary")});
    auto id = scheduler->addSequence(plan, source).seqid;
    auto shot = makeSequenceShot(*scheduler, device.getID(), source);
    auto parse = scheduler->parse(shot, firstEntry(id));
    REQUIRE(waitForParseTerminal(*scheduler, parse.pid) == EngineJobStatus::Completed);
    auto play = scheduler->play(parse.pid, source);
    REQUIRE(play.status == EngineJobStatus::New);
    scheduler->waitForSettlement(play.sid);
    std::shared_ptr<PostProcessingManager> base;
    REQUIRE(device.getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<LocalPostProcessingManager>(base);
    REQUIRE(manager);
    for (int i = 0; i < 300 && !manager->sequenceOutcome(id, "sequence-1"); ++i)
        std::this_thread::sleep_for(10ms);
    auto message = manager->sequenceOutcome(id, "sequence-1");
    REQUIRE(message);
    std::shared_ptr<SequenceResult> result;
    REQUIRE(persistence->getSequenceResult(id, result));
    CHECK(result->outcomes.at(SequenceIndex(0, 0)).save == SequenceSave::Saved);
    CHECK_FALSE(result->inputError().empty());
    CHECK(message->status == PostProcessingStatus::Failed);
    CHECK(message->errorMessage == result->inputError());
    CHECK(*calls == 0);
    CHECK(persistence->sequenceRetentionUsage().rejectedRuns == 1);
}
