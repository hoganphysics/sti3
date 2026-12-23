#include <sti/engine/AddSequenceStatus.h>
#include <sti/engine/ParseJobStatus.h>
#include <sti/engine/PlayJobStatus.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "LocalPersistenceManager.h"
#include "LocalPostProcessingManager.h"
#include "RemoteDevice.h"
#include "RemotePostProcessingManager.h"
#include "TDevice_i.h"
#include "convert/Convert_DeviceMessage.h"
#include "convert/Convert_SequenceAnalysis.h"
#include "NetworkConvert.h"
#include "../device/fileholder_tests_support.h"
#include <sti/device/DeviceMessageReceiver.h>
#include <sti/LocalDevice.h>
#include <sti/utils/Image.h>
#include <sti/utils/VirtualFileHolder.h>
#include <omniORB4/internal/orbParameters.h>
#include <sti/utils/BinaryData.h>
#include <sti/engine/ShotResult.h>
#include <future>
#include "LocalEventEngineScheduler.h"
#include "StackTrace.h"
#include <sti/engine/RawEventGroup.h>
#include <sti/engine/RawEventTarget.h>
#include <sti/engine/Shot.h>

namespace {
using namespace STI::Engine;
using namespace STI::Device;
using namespace std::chrono_literals;
using STI::Utils::MetaData;
using STI::Utils::MixedValue;
using STI::Utils::MixedValueType;
using STI::Network::RemoteDevice;
using STI::Network::RemotePostProcessingManager;
using DeviceServant = STI::Network::ServantHolder<STI::TNetwork::TDevice_i, STI::TNetwork::TDevice>;

template<class Manager>
std::shared_ptr<Manager> managerFor(const std::shared_ptr<Device>& device)
{
    std::shared_ptr<PostProcessingManager> base;
    REQUIRE(device->getPostProcessingManager(base));
    auto manager = std::dynamic_pointer_cast<Manager>(base);
    REQUIRE(manager);
    return manager;
}

template<class Predicate>
bool eventually(Predicate ready)
{
    for (int i = 0; i < 500; ++i) {
        if (ready()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

TEST_CASE("Sequence display survives the device message relay", "[network][sequencepeer][display]")
{
    DeviceID owner("owner", "localhost", 1);
    DeviceID target("analysis", "localhost", 2);
    auto update = std::make_shared<SequenceAnalysisUpdateMessage>(DeviceTrace(target));
    update->owner = owner;
    update->seqid = SequenceID::generateUniqueID({"user", "machine"});
    update->requestId = "request-23";
    update->targetName = "summary";
    update->run = "partial";
    update->collection = "partial";
    update->analysis = "success";
    update->finished = 3;
    update->total = 3;
    std::string label("left\0right", 10);
    update->results.addMetaData("label", label);
    std::shared_ptr<DeviceMessage> base = update;
    STI::TNetwork::TAnyMessage wire;
    REQUIRE(STI::Network::convert(base, wire));
    std::shared_ptr<DeviceMessage> restored;
    REQUIRE(STI::Network::convert(wire, restored));
    auto result = std::dynamic_pointer_cast<SequenceAnalysisUpdateMessage>(restored);
    REQUIRE(result);
    CHECK(result->originalSourceID() == target);
    CHECK(result->owner == owner);
    CHECK(result->seqid == update->seqid);
    CHECK(result->seqid.jobSourceID.user == "user");
    CHECK(result->seqid.jobSourceID.machine == "machine");
    CHECK(result->requestId == update->requestId);
    CHECK(result->run == "partial");
    CHECK(result->collection == "partial");
    CHECK(result->analysis == "success");
    CHECK(result->total == 3);
    CHECK(result->finished == 3);
    CHECK(result->results.getMetaData("label").getString() == label);
}

TEST_CASE("Analysis previews keep owner admission and full partner identities", "[network][sequencepeer][display]")
{
    DeviceID owner("owner", "localhost", 1, "root");
    DeviceID target("analysis", "localhost", 2, "other");
    CHECK_FALSE(sameAnalysisDevice(target, DeviceID("analysis", "localhost", 2, "root")));
    auto event = std::make_shared<AnalysisPreviewMessage>(DeviceTrace(target));
    event->route = {{"epoch", (1ULL << 60) + 3}, target, ""};
    event->state.owner = owner;
    event->state.requestId = "post/2";
    event->state.targetName = "mean";
    event->state.analysis = "failed";
    event->state.errorMessage = "bad data";
    event->state.seqid = SequenceID::generateUniqueID({"user", "host"});
    event->key = std::string("a\0b", 3);
    SECTION("repeated shot") {
        event->ordinal = 2;
        event->shot = ShotID::generateUniqueID(ParseID::generateUniqueID({"parse", "node"},
            SequenceEntryID(event->state.seqid, SequenceIndex(1, 4))), {"play", "engine"});
    }
    SECTION("standalone shot") {
        event->shot = ShotID::generateUniqueID(ParseID::generateUniqueID(EngineJobSourceID{}), {});
    }
    SECTION("pending sequence") {
        event->state.analysis = "pending";
        event->state.finished = 3;
        event->state.total = 3;
        event->state.collection = "waiting";
        event->key.reset();
    }
    STI::TNetwork::TAnyMessage wire;
    std::shared_ptr<DeviceMessage> base = event, restored;
    REQUIRE(STI::Network::convert(base, wire));
    REQUIRE(STI::Network::convert(wire, restored));
    auto result = std::dynamic_pointer_cast<AnalysisPreviewMessage>(restored);
    REQUIRE(result);
    CHECK(sameAnalysisDevice(result->state.owner, owner));
    CHECK(sameAnalysisDevice(result->route.target, target));
    CHECK(result->route.cursor.incarnation == "epoch");
    CHECK(result->route.cursor.order == event->route.cursor.order);
    CHECK(result->key == event->key);
    CHECK(result->ordinal == event->ordinal);
    CHECK(result->state.analysis == event->state.analysis);
    CHECK(result->state.errorMessage == event->state.errorMessage);
    CHECK(result->state.collection == event->state.collection);
    REQUIRE(bool(result->shot) == bool(event->shot));
    if (event->shot)
        CHECK(STI::Engine::detail::partnerIdentity(*result->shot) == STI::Engine::detail::partnerIdentity(*event->shot));
}

TEST_CASE("Sequence V3 keeps typed options and failed repeated entries", "[network][sequencepeer]")
{
    using namespace STI::Network;
    SequenceInvocation request;
    request.requestId = "sequence-42";
    request.request.target = PostProcessTarget(RawEventTargetDevice(DeviceID("partner", "localhost", 1)), "mean");
    request.request.key = "";
    CHECK(fromWire(toWire(request)).request.key == "");
    request.request.key = std::string("left\0right", 10);
    request.request.options[std::string("a\0b", 3)].value = std::string("left\0right", 10);
    request.request.options["data"].value = AnalysisValue::List{
        AnalysisValue{AnalysisValue::Map{}}, AnalysisValue{int64_t(1) << 50}, AnalysisValue{true}, {}};
    auto restored = fromWire(toWire(request));
    CHECK(restored.requestId == request.requestId);
    CHECK(restored.request == request.request);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    view->canceled = true;
    SequenceIndex index(2, 3);
    ParsedVar x;
    x.name = "x";
    x.value = STI::Utils::MixedValue(2.5);
    view->sequence->addEntry(index, {x});
    view->status[index] = EngineJobStatus::Canceled;
    view->outcomes[index] = {SequenceExecution::PlayFailed, SequenceSave::Partial, "play", "missing file"};
    auto copy = fromWire(toWire(view), false);
    REQUIRE(copy->canceled);
    CHECK(copy->status.at(index) == EngineJobStatus::Canceled);
    CHECK(copy->outcomes.at(index).saveReason == "missing file");
    CHECK(copy->outcomes.at(index).execution == SequenceExecution::PlayFailed);
    auto& vars = copy->sequence->sequenceTable.at(index).overwritten;
    REQUIRE(vars.size() == 1);
    CHECK(vars.begin()->value.getDouble() == 2.5);
    CHECK_FALSE(copy->rows);
}

TEST_CASE("Sequence partners share one admission and independently freeze results", "[network][sequencepeer]")
{
    fileholder_test_support::TempDir dir;
    STI::Utils::Configuration config;
    config.set("PersistenceManager", "root path", dir.path.string());
    config.set("EngineManager", "Engine Count", 0);
    auto owner = std::make_shared<LocalDevice>("Owner", "localhost", 1, "root", config);
    auto analysis = std::make_shared<LocalDevice>("Analysis", "localhost", 2, "root", config);
    auto started = std::make_shared<std::promise<void>>();
    auto unblock = std::make_shared<std::promise<void>>();
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto progress = std::make_shared<std::promise<SequenceProgress>>();
    analysis->addPostProcessingTarget("mean", [started, gate = unblock->get_future().share()](auto, auto) {
        started->set_value();
        gate.wait_for(5s);
        MetaData result;
        result.addMetaData("mean", 3.5);
        return result;
    });
    analysis->addPostProcessingSequenceTarget("summary", [calls](auto view, auto) {
        ++*calls;
        auto& first = view->rows->at(0);
        auto& match = first.matches.at(0);
        MetaData result;
        result.addMetaData("state", match.status);
        if (match.result) result.addMetaData("mean", match.result->getMetaData("mean"));
        if (view->loadShot(first.index)->sid != *first.shotID) throw std::runtime_error("wrong shot");
        try { view->loadShot(view->rows->at(1).index); }
        catch (const ShotUnavailableError& e) { result.addMetaData("last", e.reason); }
        return result;
    }, "", [progress](auto event, auto) { progress->set_value(event); });

    DeviceServant ownerServant(new STI::TNetwork::TDevice_i(owner));
    DeviceServant analysisServant(new STI::TNetwork::TDevice_i(analysis));
    auto partner = std::make_shared<RemoteDevice>(analysisServant.getRefVar());
    std::shared_ptr<DeviceCollection> devices;
    analysis->addPartner(owner->getID());
    analysis->getCollection(devices);
    auto ownerProxy = std::make_shared<RemoteDevice>(ownerServant.getRefVar());
    REQUIRE(devices->add(owner->getID(), ownerProxy));
    auto origin = managerFor<LocalPostProcessingManager>(owner);
    auto peer = managerFor<RemotePostProcessingManager>(partner);
    REQUIRE(peer->supportsSequences());
    REQUIRE(peer->getPostProcessingSequenceTargets().size() == 1);

    std::shared_ptr<PersistenceManager> base;
    REQUIRE(owner->getPersistenceManager(base));
    auto pm = std::dynamic_pointer_cast<LocalPersistenceManager>(base);
    REQUIRE(pm);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    auto inputs = pm->beginSequenceInputs(*view, pm);
    REQUIRE(inputs);
    SequenceIndex first(0, 1), last(1, 1);
    auto sid = ShotID::generateUniqueID(ParseID::generateUniqueID({}, SequenceEntryID(view->seqid, first)), {});
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    full->shotResult->sid = sid;
    auto file = fileholder_test_support::makeFileID(owner->getID(), dir.path, "pixels.bin");
    std::ofstream(file.getFullFilename()) << "pixels";
    auto measurement = std::make_shared<Measurement>();
    measurement->setMeasurementResult(STI::Utils::MixedValue(file));
    (*full->shotResult->measurements)[owner->getID()].push_back(measurement);
    REQUIRE(pm->saveShot(sid, full, true));
    view->sequence->addEntry(first, {});
    view->sequence->addEntry(last, {});
    view->shots[first] = sid;
    view->outcomes[first] = {SequenceExecution::Completed, SequenceSave::Saved};
    view->outcomes[last] = {SequenceExecution::ParseFailed, SequenceSave::NotAttempted, "bad scan"};
    RawEventTargetDevice target(analysis->getID());
    PostProcessRequest shot(PostProcessTarget(target, "mean"), {});
    shot.identity = {"roi", 7, "upper"};
    shot.identity.preview = {origin->nextAdmission(), analysis->getID(), ""};
    auto remoteCursor = managerFor<RemotePostProcessingManager>(ownerProxy)->analysisCursor();
    CHECK(remoteCursor.incarnation == shot.identity.preview.cursor.incarnation);
    CHECK(remoteCursor.order == shot.identity.preview.cursor.order);
    auto ledger = inputs->collection(shot.target());
    ledger->expect(sid, shot);
    shot.identity.collection = ledger;
    REQUIRE(origin->forwardCollected(peer, sid, owner->getID(), shot) == PostProcessAdmission::Accepted);
    REQUIRE(peer->admitCollected(sid, owner->getID(), shot) == PostProcessAdmission::Duplicate);
    REQUIRE(started->get_future().wait_for(2s) == std::future_status::ready);
    view->finalized = true;
    view->finalizedAt = std::chrono::steady_clock::now();
    (void)pm->cacheFinalSequence(view);
    SequenceInvocation request;
    request.request.target = PostProcessTarget(target, "summary");
    request.request.collect = shot.target();
    request.requestId = "all";
    origin->enqueueProgress({view->seqid, {}, last, {}, SequenceExecution::ParseFailed,
                             SequenceSave::NotAttempted, 2, 2}, request, partner);
    origin->enqueueSequence(view, owner->getID(), request, partner);
    request.requestId = "now";
    request.request.wait = 0;
    origin->enqueueSequence(view, owner->getID(), request, partner);
    inputs->sealCollections();
    inputs.reset();
    ledger.reset();
    auto update = progress->get_future();
    REQUIRE(update.wait_for(2s) == std::future_status::ready);
    CHECK(update.get().requestId == "all");
    REQUIRE(eventually([&] { return origin->sequenceOutcome(view->seqid, "now"); }));
    auto early = origin->sequenceOutcome(view->seqid, "now");
    INFO(early->errorMessage);
    REQUIRE(early->status == PostProcessingStatus::Success);
    CHECK(early->results.getMetaData("state").getString() == "timeout");
    CHECK(early->results.getMetaData("last").getString().find("bad scan") != std::string::npos);
    CHECK_FALSE(origin->sequenceOutcome(view->seqid, "all"));
    CHECK(pm->sequenceRetentionUsage().pendingRuns == 1);
    // The owner, not the analysis host, checks file availability.
    REQUIRE(std::filesystem::remove(measurement->data().getFileID().getFullFilename()));
    auto reverse = managerFor<RemotePostProcessingManager>(ownerProxy);
    REQUIRE_THROWS_WITH(reverse->readEntry(sid), Catch::Matchers::ContainsSubstring("Missing measurement file"));
    std::ofstream(measurement->data().getFileID().getFullFilename()) << "pixels";
    unblock->set_value();
    REQUIRE(eventually([&] { return origin->sequenceOutcome(view->seqid, "all"); }));
    auto final = origin->sequenceOutcome(view->seqid, "all");
    INFO(final->errorMessage);
    REQUIRE(final->status == PostProcessingStatus::Success);
    auto actual = managerFor<LocalPostProcessingManager>(analysis)->outcome(sid, "roi");
    REQUIRE(actual);
    CHECK(actual->identity.preview.cursor.incarnation == remoteCursor.incarnation);
    CHECK(actual->identity.preview.cursor.order == remoteCursor.order);
    CHECK(sameAnalysisDevice(actual->identity.preview.target, analysis->getID()));
    auto reply = peer->reply(view->seqid, "all", owner->getID());
    REQUIRE(reply);
    CHECK(sameAnalysisDevice(reply->executor, analysis->getID()));
    CHECK(final->results.getMetaData("mean").getDouble() == 3.5);
    REQUIRE(eventually([&] { return pm->sequenceRetentionUsage().pendingRuns == 0; }));
    // A duplicate final must not rerun the callback after release.
    auto retry = view->copy();
    request.request.collect.reset();
    peer->receiveFinal(retry, owner->getID(), request);
    CHECK(*calls == 2);
    origin->stop();
    devices->clear();
    reverse->disable();
    REQUIRE_THROWS_WITH(reverse->readEntry(sid), "Sequence route lost");
}

TEST_CASE("Sequence routing reports old peers, missing routes and lost replies", "[network][sequencepeer]")
{
    struct Legacy : STI::TNetwork::TPostProcessingManager_i {
        using TPostProcessingManager_i::TPostProcessingManager_i;
        CORBA::UShort sequenceVersion() override { throw CORBA::BAD_OPERATION(); }
    };
    struct Lost : STI::TNetwork::TPostProcessingManager_i {
        using TPostProcessingManager_i::TPostProcessingManager_i;
        CORBA::UShort sequenceVersion() override { return 3; }
        CORBA::Boolean replyV3(const STI::TNetwork::TSequenceID&, const char*, const STI::TNetwork::TDeviceID&,
            STI::TNetwork::TMixedValue_out, CORBA::String_out) override { throw CORBA::TRANSIENT(); }
    };
    struct LostV5 : STI::TNetwork::TPostProcessingManager_i {
        using TPostProcessingManager_i::TPostProcessingManager_i;
        CORBA::Boolean replyV5(const STI::TNetwork::TSequenceID&, const char*, const STI::TNetwork::TDeviceID&,
            STI::TNetwork::TMixedValue_out, CORBA::String_out, STI::TNetwork::TDeviceID_out) override
        { throw CORBA::TRANSIENT(); }
    };
    struct Route : RemoteDevice {
        Route() : RemoteDevice(STI::TNetwork::TDevice::_nil()) {}
        std::shared_ptr<PostProcessingManager> manager;
        bool getPostProcessingManager(std::shared_ptr<PostProcessingManager>& result) override
        {
            result = manager;
            return bool(result);
        }
    };
    fileholder_test_support::TempDir dir;
    STI::Utils::Configuration config;
    config.set("PersistenceManager", "root path", dir.path.string());
    config.set("EngineManager", "Engine Count", 0);
    auto analysis = std::make_shared<LocalDevice>("Analysis", "localhost", 3, "root", config);
    auto route = std::make_shared<Route>();
    STI::Network::ServantHolder<STI::TNetwork::TPostProcessingManager_i,
                                STI::TNetwork::TPostProcessingManager> servant;
    std::string expected;
    SECTION("older peer") {
        servant.reset(new Legacy(analysis));
        expected = "lacks sequence support";
    }
    SECTION("missing manager") { expected = "unreachable"; }
    SECTION("partner lost after admission") {
        servant.reset(new Lost(analysis));
        expected = "route lost";
    }
    SECTION("V5 partner lost after admission") {
        servant.reset(new LostV5(analysis));
        expected = "route lost";
    }
    SECTION("unknown target") {
        servant.reset(new STI::TNetwork::TPostProcessingManager_i(analysis));
        expected = "Unknown sequence target";
    }
    if (servant) route->manager = std::make_shared<RemotePostProcessingManager>(servant.getRefVar(), "");
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    view->finalized = true;
    auto retention = std::make_shared<SequenceRetention>(1, 65536);
    auto inputs = retention->begin(*view, {});
    SequenceInvocation request;
    request.requestId = "one";
    request.request.target = PostProcessTarget(RawEventTargetDevice(analysis->getID()), "absent");
    DeviceID owner("owner", "localhost", 9);
    LocalPostProcessingManager origin(owner, {}, {}, {});
    origin.enqueueSequence(view, owner, request, route);
    inputs.reset();
    REQUIRE(eventually([&] { return origin.sequenceOutcome(view->seqid, "one"); }));
    auto outcome = origin.sequenceOutcome(view->seqid, "one");
    CHECK(outcome->status == PostProcessingStatus::Failed);
    CHECK(outcome->errorMessage.find(expected) != std::string::npos);
    CHECK(eventually([&] { return retention->usage().pendingRuns == 0; }));
}

TEST_CASE("Remote submissions preserve GUI and attached sequence analysis", "[network][sequencepeer][display]")
{
    struct Simulation : LocalDevice {
        using LocalDevice::LocalDevice;
        bool writeChannel(short, const MixedValue&) override { return true; }
    };
    fileholder_test_support::TempDir dir;
    STI::Utils::Configuration config;
    config.set("PersistenceManager", "root path", dir.path.string());
    config.set("EngineManager", "Engine Count", 1);
    auto device = std::make_shared<Simulation>("Analysis", "localhost", 1, "root", config);
    device->addOutputChannel(0, MixedValueType::Double, "out");
    device->addPostProcessingTarget("mean", [](auto, auto) {
        MetaData value;
        value.addMetaData("mean", 2.5);
        return value;
    });
    device->addPostProcessingSequenceTarget("summary", [](auto view, auto options) {
        MetaData result;
        result.addMetaData("mean", view->rows->at(0).matches.at(0).result.value().getMetaData("mean"));
        result.addMetaData("label", std::get<std::string>(options.at("label").value));
        return result;
    });
    DeviceServant servant(new STI::TNetwork::TDevice_i(device));
    auto proxy = std::make_shared<RemoteDevice>(servant.getRefVar());
    std::shared_ptr<EventEngineScheduler> scheduler;
    REQUIRE(proxy->getEngineScheduler(scheduler));
    auto manager = managerFor<LocalPostProcessingManager>(device);
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    SequenceIndex index(0, 0);
    plan->addEntry(index, {});
    auto group = std::make_shared<RawEventGroup>("root", "");
    group->addEvent(RawEventTarget(device->getID(), 0), 10000000., MixedValue(1.0), RawEventType::Play);
    PostProcessTarget source(RawEventTargetDevice(device->getID()), "mean");
    group->addPostProcessRequest(source, {}, StackTrace());
    SequenceAnalysis request{PostProcessTarget("Analysis", "summary")};
    request.options["label"].value = std::string("image");
    request.key = "left";
    request.collect = source;
    request.wait = 4.0;
    SECTION("GUI timing declaration") { group->postProcessSequence(request); }
    SECTION("Python plan before submission") { plan->postProcessSequence(request); }
    ShotConfig configShot;
    auto id = scheduler->addSequence(plan, configShot.jobSourceID).seqid;
    auto shot = scheduler->createShot(configShot, group);
    auto parsed = scheduler->parse(shot, SequenceEntryID(id, index));
    REQUIRE(eventually([&] { return scheduler->getStatus(parsed.pid) == EngineJobStatus::Completed; }));
    auto played = scheduler->play(parsed.pid, configShot.jobSourceID);
    REQUIRE(eventually([&] { return scheduler->getStatus(played.sid) == EngineJobStatus::Completed; }));
    REQUIRE(eventually([&] { return manager->sequenceOutcome(id, "sequence-1"); }));
    auto result = manager->sequenceOutcome(id, "sequence-1");
    INFO(result->errorMessage);
    REQUIRE(result->status == PostProcessingStatus::Success);
    CHECK(result->key == "left");
    CHECK(result->results.getMetaData("label").getString() == "image");
    CHECK(result->results.getMetaData("mean").getDouble() == 2.5);
}

TEST_CASE("Remote wait cancellation allows the next acquisition and releases its pins",
          "[network][sequencepeer]")
{
    struct Simulation : LocalDevice {
        using LocalDevice::LocalDevice;
        bool writeChannel(short, const STI::Utils::MixedValue&) override { return true; }
    };
    fileholder_test_support::TempDir dir;
    STI::Utils::Configuration config;
    config.set("PersistenceManager", "root path", dir.path.string());
    config.set("EngineManager", "Engine Count", 1);
    auto owner = std::make_shared<Simulation>("Owner", "localhost", 1, "root", config);
    owner->addOutputChannel(0, STI::Utils::MixedValueType::Double, "out");
    auto analysis = std::make_shared<LocalDevice>("Analysis", "localhost", 2, owner->getID().getID(), config);
    auto started = std::make_shared<std::promise<void>>();
    auto unblock = std::make_shared<std::promise<void>>();
    analysis->addPostProcessingTarget("mean", [started, gate = unblock->get_future().share()](auto, auto) {
        started->set_value();
        gate.wait_for(10s);
        return MetaData{};
    });
    analysis->addPostProcessingSequenceTarget("summary", [](auto, auto) { return MetaData{}; });
    DeviceServant ownerServant(new STI::TNetwork::TDevice_i(owner));
    DeviceServant analysisServant(new STI::TNetwork::TDevice_i(analysis));
    std::shared_ptr<DeviceCollection> a, b;
    owner->addPartner(analysis->getID());
    analysis->addPartner(owner->getID());
    owner->getCollection(a);
    analysis->getCollection(b);
    REQUIRE(a->add(analysis->getID(), std::make_shared<RemoteDevice>(analysisServant.getRefVar())));
    REQUIRE(b->add(owner->getID(), std::make_shared<RemoteDevice>(ownerServant.getRefVar())));
    std::shared_ptr<LocalEventEngineScheduler> scheduler;
    REQUIRE(owner->getEngineScheduler(scheduler));
    auto origin = managerFor<LocalPostProcessingManager>(owner);
    RawEventTargetDevice target(analysis->getID());
    PostProcessTarget source(target, "mean"), summary(target, "summary");
    using Preview = std::shared_ptr<AnalysisPreviewMessage>;
    auto final = std::make_shared<std::promise<Preview>>();
    auto failure = std::make_shared<std::promise<Preview>>();
    auto shotResult = std::make_shared<std::promise<Preview>>();
    std::shared_ptr<DeviceMessageReceiver> receiver;
    REQUIRE(owner->getMessageReceiver(receiver));
    receiver->addListener<AnalysisPreviewMessage>(owner->getID(), "remote sequence",
        [final, failure](const Preview& event) {
            if (event->shot) return;
            if (event->state.analysis == "success") final->set_value(event);
            if (event->state.analysis == "failed") failure->set_value(event);
        });
    REQUIRE(analysis->getMessageReceiver(receiver));
    receiver->addListener<AnalysisPreviewMessage>(analysis->getID(), "remote shot",
        [shotResult](const Preview& event) {
            if (event->shot) shotResult->set_value(event);
        });
    auto run = [&](bool collect) {
        ShotConfig shotConfig;
        auto group = std::make_shared<RawEventGroup>("root", "");
        group->addEvent(RawEventTarget(owner->getID(), 0), 10000000., STI::Utils::MixedValue(1.0), RawEventType::Play);
        if (collect) group->addPostProcessRequest(source, {}, StackTrace());
        auto plan = std::make_shared<Sequence>(SequenceType::Closed);
        SequenceIndex index(0, 0);
        plan->addEntry(index, {});
        SequenceAnalysis request{summary};
        if (collect) request.collect = source;
        plan->postProcessSequence(request);
        auto id = scheduler->addSequence(plan, shotConfig.jobSourceID).seqid;
        auto shot = scheduler->createShot(shotConfig, group);
        auto parsed = scheduler->parse(shot, SequenceEntryID(id, index));
        REQUIRE(eventually([&] { return scheduler->getStatus(parsed.pid) == EngineJobStatus::Completed; }));
        auto played = scheduler->play(parsed.pid, shotConfig.jobSourceID);
        REQUIRE(eventually([&] { return scheduler->getStatus(played.sid) == EngineJobStatus::Completed; }));
        return id;
    };
    auto first = run(true);
    REQUIRE(started->get_future().wait_for(2s) == std::future_status::ready);
    REQUIRE(eventually([&] { return origin->pendingCollections().size() == 1; }));
    auto second = run(false);
    REQUIRE(eventually([&] { return origin->sequenceOutcome(second, "sequence-1"); }));
    CHECK(origin->sequenceOutcome(second, "sequence-1")->status == PostProcessingStatus::Success);
    CHECK(origin->cancelCollection(first, "sequence-1"));
    unblock->set_value();
    REQUIRE(eventually([&] { return origin->sequenceOutcome(first, "sequence-1"); }));
    auto receive = [&](auto promise) -> Preview {
        auto future = promise->get_future();
        REQUIRE(future.wait_for(5s) == std::future_status::ready);
        auto event = future.get();
        CHECK(sameAnalysisDevice(event->state.owner, owner->getID()));
        CHECK(sameAnalysisDevice(event->route.target, analysis->getID()));
        CHECK(event->route.diagnostic.empty());
        CHECK(event->route.cursor.incarnation == origin->analysisCursor().incarnation);
        return event;
    };
    auto newer = receive(final);
    auto older = receive(failure);
    auto shotEvent = receive(shotResult);
    CHECK(newer->state.seqid == second);
    CHECK(older->state.seqid == first);
    CHECK(shotEvent->shot->parseID.sequenceEntryID.seqID == first);
    CHECK(older->route.cursor.order < shotEvent->route.cursor.order);
    CHECK(shotEvent->route.cursor.order < newer->route.cursor.order);
    CHECK(origin->sequenceOutcome(first, "sequence-1")->status == PostProcessingStatus::Failed);
    std::shared_ptr<PersistenceManager> pm;
    REQUIRE(owner->getPersistenceManager(pm));
    CHECK(eventually([&] { return pm->sequenceRetentionUsage().pendingRuns == 0; }));
    origin->stop();
    a->clear();
    b->clear();
}
}

namespace {
using Admission = PostProcessAdmission;

struct ReceiptPeer : STI::TNetwork::TPostProcessingManager_i {
    using TPostProcessingManager_i::TPostProcessingManager_i;
    std::atomic<int> polls{0}, releases{0};
    bool losePoll = false, loseRelease = false, wrongReply = false;

    char* readEntryV3(const STI::TNetwork::TShotID& sid, STI::TNetwork::TShotResult_out shot) override
    {
        auto error = TPostProcessingManager_i::readEntryV3(sid, shot);
        if (wrongReply) shot->sid.parseID.jobSourceID.user = "wrong";
        return error;
    }

    std::shared_future<void> gate;

    CORBA::Boolean settledV3(const STI::TNetwork::TShotID& sid, const char* id, const STI::TNetwork::TDeviceID& owner,
                             CORBA::Boolean release) override
    {
        if (release) {
            if (++releases == 1 && loseRelease) throw CORBA::TRANSIENT();
        } else {
            if (++polls == 1 && losePoll) throw CORBA::TRANSIENT();
            if (gate.valid()) gate.wait_for(5s);
        }
        return TPostProcessingManager_i::settledV3(sid, id, owner, release);
    }
};

struct PartnerRun {
    fileholder_test_support::TempDir dir;
    std::shared_ptr<LocalDevice> device;
    std::shared_ptr<std::atomic<int>> calls = std::make_shared<std::atomic<int>>(0);
    ReceiptPeer* impl;
    STI::Network::ServantHolder<STI::TNetwork::TPostProcessingManager_i,
                                STI::TNetwork::TPostProcessingManager> servant;
    std::shared_ptr<RemotePostProcessingManager> peer;
    std::shared_ptr<SequenceRetention> retention = std::make_shared<SequenceRetention>(1, 65536);
    SequenceResult view;
    std::shared_ptr<SequenceInputs> inputs;
    SequenceIndex index{0, 0};
    ShotID sid;
    PostProcessTarget mean;

    explicit PartnerRun(int module = 2, unsigned runs = 1, unsigned bytes = 65536)
    {
        STI::Utils::Configuration config;
        config.set("PersistenceManager", "root path", dir.path.string());
        config.set("PersistenceManager", "sequenceMaxRuns", runs);
        config.set("PersistenceManager", "sequenceMaxBytes", bytes);
        config.set("EngineManager", "Engine Count", 0);
        device = std::make_shared<LocalDevice>("Analysis", "localhost", module, "root", config);
        device->addPostProcessingTarget("mean", [count = calls](auto, auto) {
            ++*count;
            MetaData result;
            result.addMetaData("mean", 3.5);
            return result;
        });
        impl = new ReceiptPeer(device);
        servant.reset(impl);
        peer = std::make_shared<RemotePostProcessingManager>(servant.getRefVar(), "");
        mean = PostProcessTarget(RawEventTargetDevice(device->getID()), "mean");
        view.seqid = SequenceID::generateUniqueID({});
        inputs = retention->begin(view, {});
        sid = newShot(view.seqid);
        view.shots[index] = sid;
        view.outcomes[index] = {SequenceExecution::Completed, SequenceSave::Saved};
        std::shared_ptr<PersistenceManager> pm;
        REQUIRE(device->getPersistenceManager(pm));
        auto full = std::make_shared<FullShotResult>();
        full->shotResult = std::make_shared<ShotResult>();
        full->shotResult->sid = sid;
        REQUIRE(pm->saveShot(sid, full, true));
    }

    ShotID newShot(const SequenceID& id)
    {
        return ShotID::generateUniqueID(ParseID::generateUniqueID({}, SequenceEntryID(id, index)), {});
    }

    void send(LocalPostProcessingManager& origin, PostProcessRequest request, Admission expected)
    {
        request.identity.collection = inputs->collection(request.target());
        auto id = request.identity.requestId;
        REQUIRE(origin.forward({request.target().name(), sid, device->getID(), request.options(), request.identity},
            [this, &origin, request](const PostProcessIdentity& identity) {
                return origin.forwardCollected(peer, sid, device->getID(), origin.routedRequest(request, identity));
            }, &request) == Admission::Accepted);
        REQUIRE(eventually([&] { return origin.forwardedAdmission(sid, id) == expected; }));
    }

    auto matches(const PostProcessTarget& target)
    {
        return inputs->collection(target)->rows(view, SequenceCollection::Clock::now()).front().matches;
    }
};

TEST_CASE("Partner retries use original target, key, options and ordinal", "[network][sequencepeer]")
{
    bool v3 = false;
    SECTION("V2 original") {}
    SECTION("V3 original") { v3 = true; }
    PartnerRun run;
    LocalPostProcessingManager origin(DeviceID("Owner", "localhost", 1), {}, {}, {});
    MetaData options;
    options.addMetaData("level", 42.0);
    PostProcessRequest original(run.mean, options);
    original.identity = {"manual", 1, "upper"};
    auto owner = run.device->getID();
    auto admission = v3 ? run.peer->admitCollected(run.sid, owner, original)
                        : run.peer->admit("mean", run.sid, owner, options, original.identity);
    REQUIRE(admission == Admission::Accepted);
    PostProcessTarget other(run.mean.device(), "other");
    PostProcessRequest retry(other, {});
    retry.identity = {"manual", 5, "lower"};
    run.send(origin, retry, Admission::Duplicate);
    CHECK(run.matches(other).empty());

    LocalPostProcessingManager second(DeviceID("Owner", "localhost", 1), {}, {}, {});
    PostProcessRequest same(run.mean, {});
    same.identity = {"middle", 3, "middle"};
    run.send(second, same, Admission::Accepted);
    same.identity = retry.identity;
    run.send(second, same, Admission::Duplicate);
    REQUIRE(eventually([&] {
        auto matches = run.matches(run.mean);
        return matches.size() == 2 && matches.front().status == "ok" && matches.back().status == "ok";
    }));
    auto matches = run.matches(run.mean);
    CHECK(matches.front().requestId == "manual");
    CHECK(matches.front().key == "upper");
    CHECK(matches.front().options.getMetaData("level").getDouble() == 42);
    CHECK(run.calls->load() == 2);
}

TEST_CASE("Partner collection limits preserve ordinary shot execution", "[network][sequencepeer]")
{
    unsigned runs = 1, bytes = 65536;
    SECTION("zero runs") { runs = 0; }
    SECTION("zero bytes") { bytes = 0; }
    SECTION("occupied run") {}
    SECTION("options exceed a nonzero byte budget") { bytes = 1; }
    PartnerRun run(2, runs, bytes);
    LocalPostProcessingManager origin(DeviceID("Owner", "localhost", 1), {}, {}, {});
    PostProcessRequest request(run.mean, {});
    request.identity.requestId = "reserved";
    auto other = run.newShot(SequenceID::generateUniqueID({}));
    if (bytes != 1) {
        auto admission = run.peer->admitCollected(other, run.device->getID(), request);
        REQUIRE(admission == (runs && bytes ? Admission::Accepted : Admission::Rejected));
    }
    request.identity.requestId = "ordinary";
    run.send(origin, request, Admission::Accepted);
    REQUIRE(eventually([&] { return run.calls->load() == 1; }));
    auto matches = run.matches(run.mean);
    REQUIRE(matches.size() == 1);
    CHECK(matches.front().status == "failed");
    CHECK(matches.front().error == "Partner collection resource limit");
    if (runs && bytes > 1) run.peer->settled(other, "reserved", run.device->getID(), true);
}

TEST_CASE("Partner shot strings which cannot cross V2 are rejected before dispatch", "[network][sequencepeer]")
{
    PartnerRun run;
    const auto owner = run.device->getID();
    PostProcessRequest request(run.mean, {});
    request.identity = {"manual", 0, std::string("a\0b", 3)};
    REQUIRE_THROWS_AS(run.peer->admitCollected(run.sid, owner, request), std::invalid_argument);
    MetaData options;
    options.addMetaData("label", std::string("a\0b", 3));
    request.identity.key.clear();
    REQUIRE_THROWS_AS(run.peer->admit("mean", run.sid, owner, options, request.identity), std::invalid_argument);
    REQUIRE(run.peer->admitCollected(run.sid, owner, request) == Admission::Accepted);
    run.peer->settled(run.sid, "manual", owner, true);
}

TEST_CASE("Lost partner receipts and releases restore capacity without replay", "[network][sequencepeer]")
{
    PartnerRun run;
    SECTION("lost poll") { run.impl->losePoll = true; }
    SECTION("lost release") { run.impl->loseRelease = true; }
    LocalPostProcessingManager origin(DeviceID("Owner", "localhost", 1), {}, {}, {});
    PostProcessRequest request(run.mean, {});
    request.identity.requestId = "one";
    run.send(origin, request, Admission::Accepted);
    REQUIRE(eventually([&] { return run.matches(run.mean).front().status != "timeout"; }));
    CHECK(run.matches(run.mean).front().status == (run.impl->losePoll ? "failed" : "ok"));
    run.inputs.reset();
    origin.stop();
    CHECK(run.impl->releases >= (run.impl->loseRelease ? 2 : 1));
    REQUIRE(eventually([&] { return run.calls->load() == 1; }));
    auto next = run.newShot(SequenceID::generateUniqueID({}));
    request.identity.requestId = "two";
    REQUIRE(run.peer->admitCollected(next, run.device->getID(), request) == Admission::Accepted);
    REQUIRE(run.peer->settled(run.sid, "one", run.device->getID(), true));
    CHECK(run.peer->admitCollected(next, run.device->getID(), request) == Admission::Duplicate);
    run.peer->settled(next, "two", run.device->getID(), true);
}

TEST_CASE("A blocked receipt leaves other partner receipts independent", "[network][sequencepeer]")
{
    PartnerRun slow, fast(3);
    std::promise<void> unblock;
    slow.impl->gate = unblock.get_future().share();
    LocalPostProcessingManager origin(DeviceID("Owner", "localhost", 1), {}, {}, {});
    PostProcessRequest request(slow.mean, {});
    request.identity.requestId = "slow";
    slow.send(origin, request, Admission::Accepted);
    REQUIRE(eventually([&] { return slow.impl->polls > 0; }));
    PostProcessRequest next(fast.mean, {});
    next.identity.requestId = "fast";
    fast.send(origin, next, Admission::Accepted);
    CHECK(eventually([&] { return fast.matches(fast.mean).front().status == "ok"; }));
    CHECK(slow.matches(slow.mean).front().status == "timeout");
    unblock.set_value();
    REQUIRE(eventually([&] { return slow.matches(slow.mean).front().status == "ok"; }));
}
}

TEST_CASE("Wrong target cannot poison a correct retry on the same manager", "[network][sequencepeer][revision3]")
{
    PartnerRun run;
    LocalPostProcessingManager origin(DeviceID("Owner", "localhost", 1), {}, {}, {});
    PostProcessRequest original(run.mean, {});
    original.identity = {"manual", 1, "upper"};
    auto owner = run.device->getID();
    SECTION("V2") {
        REQUIRE(run.peer->admit("mean", run.sid, owner, {}, original.identity) == Admission::Accepted);
    }
    SECTION("V3") {
        REQUIRE(run.peer->admitCollected(run.sid, owner, original) == Admission::Accepted);
    }
    PostProcessTarget other(run.mean.device(), "other");
    PostProcessRequest retry(other, {});
    retry.identity = {"manual", 5, "lower"};
    run.send(origin, retry, Admission::Duplicate);
    REQUIRE(run.matches(other).empty());
    original.identity.collection = run.inputs->collection(run.mean);
    REQUIRE(origin.forward({"mean", run.sid, owner, {}, original.identity},
        [&](const PostProcessIdentity& identity) {
            return origin.forwardCollected(run.peer, run.sid, owner, origin.routedRequest(original, identity));
        }, &original) == Admission::Duplicate);
    REQUIRE(eventually([&] {
        auto matches = run.matches(run.mean);
        return matches.size() == 1 && matches.front().status == "ok";
    }));
    CHECK(run.matches(run.mean).front().key == "upper");
    CHECK(run.calls->load() == 1);
}

TEST_CASE("Partner final replies isolate owners and preserve dictionary bytes", "[network][sequencepeer][revision3]")
{
    PartnerRun run;
    const std::string text("left\0right", 10);
    auto count = std::make_shared<std::atomic<int>>(0);
    run.device->addPostProcessingSequenceTarget("summary", [text, count](auto view, auto options) {
        ++*count;
        MetaData result;
        result.addMetaData("source", view->seqid.jobSourceID.machine);
        result.addMetaData("value", text);
        result.addMetaData(text, 42.0);
        return result;
    });
    SequenceInvocation request;
    request.request.target = PostProcessTarget(run.mean.device(), "summary");
    request.requestId = "sequence-1";
    for (int i = 1; i <= 2; ++i) {
        auto view = std::make_shared<SequenceResult>();
        view->seqid.timestamp = run.view.seqid.timestamp;
        auto source = "owner" + std::to_string(i);
        view->seqid.jobSourceID = {"test", source};
        view->finalized = true;
        DeviceID owner(source, "localhost", i);
        run.peer->receiveFinal(view, owner, request);
        run.peer->receiveFinal(view, owner, request);
        auto poll = [&] { return run.peer->reply(view->seqid, request.requestId, owner); };
        REQUIRE(eventually([&] { return poll().has_value(); }));
        auto result = poll();
        REQUIRE(result->error.empty());
        CHECK(result->results.getMetaData("source").getString() == source);
        CHECK(result->results.getMetaData("value").getString() == text);
        CHECK(result->results.getMetaData(text).getDouble() == 42.0);
    }
    CHECK(count->load() == 2);
}

TEST_CASE("V3 scan overrides retain embedded NULs", "[network][sequencepeer][revision3]")
{
    auto view = std::make_shared<SequenceResult>();
    SequenceIndex index(0, 0);
    ParsedVar x;
    x.name = "x";
    std::string value("left\0right", 10);
    x.value = STI::Utils::MixedValue(value);
    view->sequence->addEntry(index, {x});
    auto restored = STI::Network::fromWire(STI::Network::toWire(view), false);
    CHECK(restored->sequence->sequenceTable.at(index).overwritten.begin()->value.getString() == value);
}

TEST_CASE("Owner scopes partner shot reservations, results and release", "[network][sequencepeer][revision3]")
{
    PartnerRun run(2, 2);
    auto first = run.device->getID();
    DeviceID second("Other", "localhost", 8);
    PostProcessRequest request(run.mean, {});
    request.identity = {"manual", 1, "first"};
    REQUIRE(run.peer->admitCollected(run.sid, first, request) == Admission::Accepted);
    request.identity.key = "second";
    REQUIRE(run.peer->admitCollected(run.sid, second, request) == Admission::Accepted);
    REQUIRE(run.peer->admitCollected(run.sid, second, request) == Admission::Duplicate);
    for (auto owner : {first, second}) {
        REQUIRE(eventually([&] { return run.peer->settled(run.sid, "manual", owner, false); }));
    }
    // Both final requests have the very same sequence, source and ID.
    // Only the first owner has a readable shot.
    run.device->addPostProcessingSequenceTarget("summary", [](auto view, auto) {
        MetaData data;
        const auto& match = view->rows->at(0).matches.at(0);
        data.addMetaData("key", match.key.value_or(""));
        data.addMetaData("status", match.status);
        return data;
    });
    SequenceInvocation final;
    final.request.target = PostProcessTarget(run.mean.device(), "summary");
    final.request.collect = run.mean;
    final.requestId = "sequence-1";
    for (auto owner : {first, second}) {
        auto view = run.view.copy();
        view->finalized = true;
        SequenceMatch match;
        match.requestId = "manual";
        match.status = "ok";
        view->rows.emplace();
        view->rows->push_back({run.index, run.sid, run.view.outcomes.at(run.index), {match}, {}});
        run.peer->receiveFinal(view, owner, final);
        auto poll = [&] { return run.peer->reply(view->seqid, final.requestId, owner); };
        REQUIRE(eventually([&] { return poll().has_value(); }));
        auto result = poll();
        REQUIRE(result->error.empty());
        CHECK(result->results.getMetaData("key").getString() == (owner == first ? "first" : "second"));
        CHECK(result->results.getMetaData("status").getString() == (owner == first ? "ok" : "failed"));
        REQUIRE(run.peer->settled(run.sid, "manual", owner, true));
        REQUIRE(run.peer->settled(run.sid, "manual", owner, true));
    }
    CHECK(run.peer->reply(run.view.seqid, final.requestId, first)->results.getMetaData("key").getString() == "first");
    CHECK(run.calls->load() == 1);
}

TEST_CASE("Correct retry arriving before partner admission reply follows the original", "[network][sequencepeer][revision3]")
{
    PartnerRun run;
    auto owner = run.device->getID();
    PostProcessRequest original(run.mean, {});
    original.identity = {"manual", 1, "upper"};
    REQUIRE(run.peer->admitCollected(run.sid, owner, original) == Admission::Accepted);
    std::promise<void> resume;
    LocalPostProcessingManager origin(owner, {}, {}, {});
    PostProcessTarget other(run.mean.device(), "other");
    PostProcessRequest wrong(other, {});
    wrong.identity = {"manual", 2, "lower"};
    wrong.identity.collection = run.inputs->collection(other);
    REQUIRE(origin.forward({"other", run.sid, owner, {}, wrong.identity},
        [&, wrong, gate = resume.get_future().share()](const PostProcessIdentity& identity) {
            gate.wait_for(3s);
            return origin.forwardCollected(run.peer, run.sid, owner, origin.routedRequest(wrong, identity));
        }, &wrong) == Admission::Accepted);
    original.identity.collection = run.inputs->collection(run.mean);
    auto retry = origin.forward({"mean", run.sid, owner, {}, original.identity}, {}, &original);
    resume.set_value();
    REQUIRE(retry == Admission::Duplicate);
    REQUIRE(eventually([&] { return origin.forwardedAdmission(run.sid, "manual") == Admission::Duplicate; }));
    CHECK(run.matches(other).empty());
    CHECK(eventually([&] {
        auto matches = run.matches(run.mean);
        return matches.size() == 1 && matches.front().status == "ok" && matches.front().key == "upper";
    }));
    CHECK(run.calls->load() == 1);
}

TEST_CASE("V3 polls and releases require the complete shot identity", "[network][sequencepeer][revision4]")
{
    PartnerRun run;
    auto owner = run.device->getID();
    PostProcessRequest request(run.mean, {});
    request.identity = {"manual", 1, "upper"};
    REQUIRE(run.peer->admitCollected(run.sid, owner, request) == Admission::Accepted);
    auto poll = [&](const ShotID& shot) { return run.peer->settled(shot, "manual", owner, false); };
    REQUIRE(eventually([&] { return poll(run.sid); }));
    DeviceID other(owner.getName(), owner.getAddress(), owner.getModule(), "different-server");
    CHECK_THROWS(run.peer->settled(run.sid, "manual", other, false));
    CHECK(run.peer->settled(run.sid, "manual", other, true));
    CHECK(poll(run.sid));
    std::vector<ShotID> wrong(8, run.sid);
    ++wrong[0].parseID.sequenceEntryID.seqIndex.repeat;
    ++wrong[1].parseID.sequenceEntryID.seqIndex.index;
    wrong[2].parseID.jobSourceID.machine += "other";
    wrong[3].parseID.sequenceEntryID.seqID.jobSourceID.user += "other";
    wrong[4].jobSourceID.machine += "other";
    wrong[5].parseID.sequenceEntryID.seqID.timestamp = SequenceID::generateUniqueID({}).timestamp;
    wrong[6].parseID.parseTimestamp = run.newShot(run.view.seqid).parseID.parseTimestamp;
    wrong[7].submissionTime = run.newShot(run.view.seqid).submissionTime;
    for (auto& shot : wrong) {
        CHECK_THROWS(poll(shot));
        CHECK(run.peer->settled(shot, "manual", owner, true));
        CHECK_NOTHROW(poll(run.sid));
    }
    std::string alias("manual\0extra", 12);
    CHECK_THROWS(run.peer->settled(run.sid, alias, owner, false));
    CHECK(run.peer->settled(run.sid, alias, owner, true));
    CHECK_NOTHROW(poll(run.sid));
    // A distinct entry gets its own admission. A timestamp-only repository
    // hit on the original must never invoke the analysis with that data.
    REQUIRE(run.peer->admitCollected(wrong.front(), owner, request) == Admission::Accepted);
    REQUIRE(eventually([&] { return poll(wrong.front()); }));
    CHECK(run.calls->load() == 1);
    CHECK(run.peer->admitCollected(run.sid, owner, request) == Admission::Duplicate);
    for (auto& shot : {run.sid, wrong.front()})
        CHECK(run.peer->settled(shot, "manual", owner, true));
}

TEST_CASE("V3 repeated lazy reads preserve nested measurement bytes per device", "[network][sequencepeer][revision4]")
{
    PartnerRun run;
    std::shared_ptr<PersistenceManager> base;
    REQUIRE(run.device->getPersistenceManager(base));
    auto pm = std::dynamic_pointer_cast<LocalPersistenceManager>(base);
    REQUIRE(pm);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({"user", "sequence"});
    auto inputs = pm->beginSequenceInputs(*view, pm);
    REQUIRE(inputs);
    using STI::Utils::MixedValue;
    const std::string text("left\0right", 10);
    DeviceID other("Camera", "localhost", 9);
    for (int repeat : {0, 1}) {
        SequenceIndex index(0, repeat);
        auto parse = ParseID::generateUniqueID({"user", "parse"}, {view->seqid, index});
        auto sid = ShotID::generateUniqueID(parse, {"user", "shot"});
        auto full = std::make_shared<FullShotResult>();
        full->shotResult = std::make_shared<ShotResult>();
        full->shotResult->sid = sid;
        auto add = [&](const DeviceID& id, const MixedValue& value) {
            auto measurement = std::make_shared<Measurement>();
            measurement->setMeasurementResult(value);
            (*full->shotResult->measurements)[id].push_back(measurement);
        };
        add(run.device->getID(), MixedValue(text + std::to_string(repeat)));
        MixedValue nested;
        nested.addValue(text);
        nested.addValue(std::string("\\0"));
        add(other, nested);
        REQUIRE(pm->saveShot(sid, full, true));
        view->sequence->addEntry(index, {});
        view->shots[index] = sid;
        view->outcomes[index] = {SequenceExecution::Completed, SequenceSave::Saved};
    }
    view->finalized = true;
    (void)pm->cacheFinalSequence(view);
    for (const auto& [index, sid] : view->shots) {
        run.impl->wrongReply = true;
        CHECK_THROWS(run.peer->readEntry(sid));
        run.impl->wrongReply = false;
        auto remote = run.peer->readEntry(sid);
        auto expected = text + std::to_string(index.repeat);
        CHECK(view->loadShot(index)->measurements->at(run.device->getID()).at(0)->data().getString() == expected);
        auto wrong = sid;
        wrong.jobSourceID.machine += "other";
        CHECK_THROWS(run.peer->readEntry(wrong));
        wrong = sid;
        wrong.parseID.jobSourceID.user += "other";
        CHECK_THROWS(run.peer->readEntry(wrong));
        wrong = sid;
        wrong.parseID.sequenceEntryID.seqID.jobSourceID.machine += "other";
        CHECK_THROWS(run.peer->readEntry(wrong));
        CHECK(remote->measurements->at(run.device->getID()).at(0)->data().getString() == expected);
        const auto& nested = remote->measurements->at(other).at(0)->data().getVector();
        REQUIRE(nested.size() == 2);
        CHECK(nested[0].getString() == text);
        CHECK(nested[1].getString() == "\\0");
    }
}

TEST_CASE("V3 rejects contradictory final rows and unrepresentable fields", "[network][sequencepeer][revision4]")
{
    PartnerRun run;
    auto view = run.view.copy();
    auto wrong = run.sid;
    ++wrong.parseID.sequenceEntryID.seqIndex.repeat;
    view->rows.emplace();
    view->rows->push_back({run.index, wrong, {}, {}, {}});
    CHECK_THROWS(STI::Network::toWire(view));
    view->rows->front().shotID = run.sid;
    auto& match = view->rows->front().matches.emplace_back();
    const std::string text("bytes\0more", 10);
    match.options.addMetaData(text, text);
    auto wire = STI::Network::toWire(view);
    auto decoded = STI::Network::fromWire(wire, true);
    CHECK(decoded->rows->front().matches.front().options.getMetaData(text).getString() == text);
    ++wire.snapshot.shots[0].sid.parseID.sequenceEntryID.seqIndex.repeat;
    CHECK_THROWS(STI::Network::fromWire(wire, true));
    match.requestId = text;
    CHECK_THROWS(STI::Network::toWire(view));
    view->rows.reset();
    view->shots[run.index] = wrong;
    CHECK_THROWS(STI::Network::toWire(view));
    view->shots[run.index] = run.sid;
    view->outcomes[run.index].reason = std::string("bad\0reason", 10);
    CHECK_THROWS(STI::Network::toWire(view));
    auto owner = run.device->getID();
    PostProcessRequest request(run.mean, {});
    request.identity = {"manual", 1, "upper"};
    wrong = run.sid;
    wrong.parseID.jobSourceID.user += std::string("\0suffix", 7);
    CHECK_THROWS(run.peer->admitCollected(wrong, owner, request));
}

TEST_CASE("V3 collected callbacks read exact measurement bytes before finalization", "[network][sequencepeer][revision4]")
{
    PartnerRun analysis;
    PartnerRun owner(3);
    auto id = owner.device->getID();
    DeviceServant servant(new STI::TNetwork::TDevice_i(owner.device));
    std::shared_ptr<DeviceCollection> devices;
    analysis.device->addPartner(id);
    analysis.device->getCollection(devices);
    REQUIRE(devices->add(id, std::make_shared<RemoteDevice>(servant.getRefVar())));
    auto result = std::make_shared<std::promise<std::string>>();
    auto received = result->get_future();
    analysis.device->addPostProcessingTarget("bytes", [result, id](auto shot, auto) {
        result->set_value(shot->measurements->at(id).at(0)->data().getString());
        return MetaData{};
    });
    auto sid = owner.newShot(owner.view.seqid);
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    full->shotResult->sid = sid;
    full->shotResult->jobOwner = id;
    const std::string text("left\0right", 10);
    auto measurement = std::make_shared<Measurement>();
    measurement->setMeasurementResult(STI::Utils::MixedValue(text));
    (*full->shotResult->measurements)[id].push_back(measurement);
    std::shared_ptr<PersistenceManager> pm;
    REQUIRE(owner.device->getPersistenceManager(pm));
    auto local = std::dynamic_pointer_cast<LocalPersistenceManager>(pm);
    REQUIRE(local);
    SequenceResult view;
    view.seqid = owner.view.seqid;
    auto inputs = local->beginSequenceInputs(view, pm);
    REQUIRE(inputs);
    REQUIRE(pm->saveShot(sid, full, true));
    std::shared_ptr<ShotResult> original;
    REQUIRE(pm->getShotResult(sid, original));
    REQUIRE(original->measurements->at(id).at(0)->data().getString() == text);
    PostProcessRequest request(PostProcessTarget(analysis.mean.device(), "bytes"), {});
    request.identity = {"manual", 1, "upper"};
    REQUIRE(analysis.peer->admitCollected(sid, id, request) == Admission::Accepted);
    REQUIRE(eventually([&] { return analysis.peer->settled(sid, "manual", id, false); }));
    REQUIRE(received.wait_for(1s) == std::future_status::ready);
    CHECK(received.get() == text);
    CHECK(analysis.peer->settled(sid, "manual", id, true));
    inputs.reset();
    REQUIRE_THROWS_WITH(owner.peer->fetchCollected(sid), Catch::Matchers::ContainsSubstring("XML reload"));
    devices->clear();
}

TEST_CASE("V3 final matching cannot reuse a receipt across parse sources", "[network][sequencepeer][revision4]")
{
    PartnerRun run;
    auto owner = run.device->getID();
    PostProcessRequest request(run.mean, {});
    request.identity = {"manual", 1, "upper"};
    REQUIRE(run.peer->admitCollected(run.sid, owner, request) == Admission::Accepted);
    REQUIRE(eventually([&] { return run.peer->settled(run.sid, "manual", owner, false); }));
    run.device->addPostProcessingSequenceTarget("summary", [](auto view, auto) {
        MetaData result;
        result.addMetaData("state", view->rows->at(0).matches.at(0).status);
        return result;
    });
    SequenceInvocation final;
    final.request.target = PostProcessTarget(run.mean.device(), "summary");
    final.request.collect = run.mean;
    for (bool conflict : {true, false}) {
        final.requestId = conflict ? "wrong" : "original";
        auto view = run.view.copy();
        auto& shot = view->shots.at(run.index);
        if (conflict) shot.parseID.jobSourceID.machine += "other";
        SequenceMatch match;
        match.requestId = "manual";
        match.status = "ok";
        view->rows.emplace();
        view->rows->push_back({run.index, shot, view->outcomes.at(run.index), {match}, {}});
        run.peer->receiveFinal(view, owner, final);
        auto poll = [&] { return run.peer->reply(view->seqid, final.requestId, owner); };
        REQUIRE(eventually([&] { return poll().has_value(); }));
        CHECK(poll()->results.getMetaData("state").getString() == (conflict ? "failed" : "ok"));
    }
    CHECK(run.peer->settled(run.sid, "manual", owner, true));
}

TEST_CASE("An explicitly bound empty scan vector stays bound on V3", "[network][sequencepeer][revision5]")
{
    auto view = std::make_shared<SequenceResult>();
    SequenceIndex index(0, 0);
    ParsedVar var;
    var.name = "regions";
    var.value.setValue(std::vector<MixedValue>{});
    view->sequence->addEntry(index, {var});
    REQUIRE(view->sequence->sequenceTable.at(index).overwritten.begin()->isBound());
    auto remote = STI::Network::fromWire(STI::Network::toWire(view), false);
    auto& restored = *remote->sequence->sequenceTable.at(index).overwritten.begin();
    CHECK(restored.isBound());
    CHECK(restored.value.getType() == MixedValueType::Vector);
}

TEST_CASE("Empty findings in a successful final stay a vector", "[network][sequencepeer][revision5]")
{
    PartnerRun run;
    run.device->addPostProcessingSequenceTarget("summary", [](auto, auto) {
        MetaData m;
        MixedValue empty;
        empty.setValue(std::vector<MixedValue>{});
        m.addMetaData("findings", empty);
        return m;
    });
    SequenceInvocation req;
    req.request.target = PostProcessTarget(run.mean.device(), "summary");
    req.requestId = "sequence-1";
    auto owner = run.device->getID();
    auto view = run.view.copy();
    view->finalized = true;
    run.peer->receiveFinal(view, owner, req);
    auto poll = [&] { return run.peer->reply(view->seqid, req.requestId, owner); };
    REQUIRE(eventually([&] { return poll().has_value(); }));
    auto local = managerFor<LocalPostProcessingManager>(run.device)->reply(view->seqid, req.requestId, owner);
    REQUIRE(local);
    REQUIRE(local->results.getMetaData("findings").getType() == MixedValueType::Vector);
    auto remote = poll();
    REQUIRE(remote);
    REQUIRE(remote->error.empty());
    CHECK(remote->results.contains("findings"));
    CHECK(remote->results.getMetaData("findings").getType() == MixedValueType::Vector);
}

TEST_CASE("V3 keeps nested empty vectors in live and saved measurements", "[network][sequencepeer][revision5]")
{
    PartnerRun run;
    auto device = run.device->getID();
    auto pm = managerFor<LocalPostProcessingManager>(run.device);
    std::shared_ptr<PersistenceManager> base;
    REQUIRE(run.device->getPersistenceManager(base));
    auto persistence = std::dynamic_pointer_cast<LocalPersistenceManager>(base);
    REQUIRE(persistence);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    auto inputs = persistence->beginSequenceInputs(*view, persistence);
    REQUIRE(inputs);
    auto sid = run.newShot(view->seqid);
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    full->shotResult->sid = sid;
    full->shotResult->jobOwner = device;
    auto measurement = std::make_shared<Measurement>();
    MixedValue empty, nested;
    empty.setValue(std::vector<MixedValue>{});
    nested.addValue(empty);
    nested.addValue(42);
    measurement->setMeasurementResult(nested);
    (*full->shotResult->measurements)[device].push_back(measurement);
    REQUIRE(persistence->saveShot(sid, full, true));
    auto type = [&](auto shot) {
        return shot->measurements->at(device).at(0)->data().getVector().at(0).getType();
    };
    REQUIRE(type(pm->fetchCollected(sid)) == MixedValueType::Vector);
    CHECK(type(run.peer->fetchCollected(sid)) == MixedValueType::Vector);
    view->sequence->addEntry(run.index, {});
    view->shots[run.index] = sid;
    view->outcomes[run.index] = {SequenceExecution::Completed, SequenceSave::Saved};
    view->finalized = true;
    (void)persistence->cacheFinalSequence(view);
    REQUIRE(type(pm->readEntry(sid)) == MixedValueType::Vector);
    CHECK(type(run.peer->readEntry(sid)) == MixedValueType::Vector);
}

TEST_CASE("V3 keeps empty vectors in shot options", "[network][sequencepeer][revision5]")
{
    PartnerRun run;
    auto owner = run.device->getID();
    auto result = std::make_shared<std::promise<MixedValueType>>();
    auto future = result->get_future();
    run.device->addPostProcessingTarget("inspect", [result](auto, auto options) {
        result->set_value(options.getMetaData("regions").getType());
        return MetaData{};
    });
    MixedValue empty;
    empty.setValue(std::vector<MixedValue>{});
    MetaData options;
    options.addMetaData("regions", empty);
    PostProcessRequest request(PostProcessTarget(run.mean.device(), "inspect"), options);
    request.identity = {"manual", 1, "upper"};
    REQUIRE(request.options().getMetaData("regions").getType() == MixedValueType::Vector);
    REQUIRE(run.peer->admitCollected(run.sid, owner, request) == Admission::Accepted);
    REQUIRE(future.wait_for(2s) == std::future_status::ready);
    CHECK(future.get() == MixedValueType::Vector);
    CHECK(eventually([&] { return run.peer->settled(run.sid, "manual", owner, true); }));
}

TEST_CASE("V3 retry metadata and row options distinguish nested empty vectors from Empty",
          "[network][sequencepeer][revision5]")
{
    PartnerRun run;
    MixedValue empty, nested;
    empty.setValue(std::vector<MixedValue>{});
    nested.setValue(std::vector<MixedValue>{MixedValue{}, empty, MixedValue("literal\\0")});
    MetaData options;
    options.addMetaData("regions", nested);
    auto check = [](const MetaData& metadata) {
        auto regions = metadata.getMetaData("regions");
        const auto& children = regions.getVector();
        REQUIRE(children.size() == 3);
        CHECK(children.at(0).getType() == MixedValueType::Empty);
        CHECK(children.at(1).getType() == MixedValueType::Vector);
        CHECK(children.at(1).getVector().empty());
        CHECK(children.at(2).getString() == "literal\\0");
    };

    SECTION("duplicate admission returns the original options") {
        auto owner = run.device->getID();
        PostProcessRequest original(run.mean, options);
        original.identity = {"manual", 1, "upper"};
        REQUIRE(run.peer->admitCollected(run.sid, owner, original) == Admission::Accepted);
        PostProcessRequest retry(run.mean, {});
        retry.identity = original.identity;
        CollectionAdmission route;
        REQUIRE(run.peer->admitCollected(run.sid, owner, retry, &route) == Admission::Duplicate);
        REQUIRE(route.original);
        check(route.original->options());
        REQUIRE(eventually([&] { return run.peer->settled(run.sid, "manual", owner, true); }));
    }
    SECTION("frozen row carries match options") {
        auto view = run.view.copy();
        view->rows.emplace();
        view->rows->push_back({run.index, run.sid, {}, {}, {}});
        view->rows->front().matches.emplace_back().options = options;
        auto remote = STI::Network::fromWire(STI::Network::toWire(view), true);
        check(remote->rows->at(0).matches.at(0).options);
    }
}

TEST_CASE("V3 preserves typed image metadata and mixed measurements on live and saved reads", "[network][sequencepeer][revision6]")
{
    PartnerRun run;
    auto device = run.device->getID();
    auto pm = managerFor<LocalPostProcessingManager>(run.device);
    std::shared_ptr<PersistenceManager> base;
    REQUIRE(run.device->getPersistenceManager(base));
    auto persistence = std::dynamic_pointer_cast<LocalPersistenceManager>(base);
    REQUIRE(persistence);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    auto inputs = persistence->beginSequenceInputs(*view, persistence);
    REQUIRE(inputs);
    auto sid = run.newShot(view->seqid);
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    full->shotResult->sid = sid;
    full->shotResult->jobOwner = device;
    auto file = fileholder_test_support::makeFileID(device, run.dir.path, "pixels.bin");
    std::ofstream(file.getFullFilename()) << "pixels";
    auto image = std::make_shared<STI::Utils::Image>(file);
    MixedValue empty;
    empty.setValue(std::vector<MixedValue>{});
    double calibration = 1.234567890123;
    image->setWidth(3).setHeight(2);
    image->setMetaData("regions", empty);
    image->setMetaData("gain", MixedValue(calibration));
    image->setMetaData("literal", MixedValue(std::string("()")));
    MixedValue ints, noInts, nested;
    ints.setValue(std::vector<int>{-2147483647, 0, 2147483647});
    noInts.setValue(std::vector<int>{});
    const std::string bytes("a\0\\0", 4);
    auto binary = std::make_shared<STI::Utils::BinaryData>();
    auto samples = binary->allocate<double>(2);
    samples[0] = calibration;
    samples[1] = -0.25;
    nested.setValue(std::vector<MixedValue>{
        "\\image", MixedValue{}, empty, true, -17, calibration, bytes, ints, noInts, file, binary});
    image->setMetaData(bytes, nested);
    auto measurement = std::make_shared<Measurement>();
    measurement->setMeasurementResult(MixedValue(image));
    (*full->shotResult->measurements)[device].push_back(measurement);
    auto other = std::make_shared<Measurement>();
    // Persistence moves measurement buffers to files. Keep the inline
    // binary sample in metadata and compare persisted IDs against the owner.
    auto plain = nested;
    plain.vec().pop_back();
    other->setMeasurementResult(plain);
    (*full->shotResult->measurements)[device].push_back(other);
    REQUIRE(persistence->saveShot(sid, full, true));
    auto checkValues = [&](const MixedValue& values, const MixedValue& local, bool withBinary) {
        REQUIRE(values.getType() == MixedValueType::Vector);
        const auto& items = values.getVector();
        REQUIRE(items.size() == local.getVector().size());
        REQUIRE(items.size() == (withBinary ? 11 : 10));
        for (size_t i = 0; i < items.size(); ++i) {
            CAPTURE(i);
            CHECK(items[i].getType() == nested.getVector()[i].getType());
        }
        CHECK(items[0].getString() == "\\image");
        CHECK(items[2].getVector().empty());
        CHECK(items[3].getBoolean());
        CHECK(items[4].getInt() == -17);
        CHECK(items[5].getDouble() == calibration);
        CHECK(items[6].getString() == bytes);
        const std::vector<int>* flat = nullptr;
        REQUIRE(items[7].getFlatVector(flat));
        CHECK(*flat == std::vector<int>{-2147483647, 0, 2147483647});
        REQUIRE(items[8].getFlatVector(flat));
        CHECK(flat->empty());
        CHECK(items[9].getFileID() == local.getVector()[9].getFileID());
        if (!withBinary) return;
        auto data = items[10].getBinary();
        REQUIRE(data);
        REQUIRE(data->length() == 2);
        double* received = nullptr;
        REQUIRE(data->get(received));
        CHECK(received[0] == calibration);
        CHECK(received[1] == -0.25);
    };
    auto check = [&](auto shot, auto local, std::string path) {
        INFO(path);
        auto received = shot->measurements->at(device).at(0)->data().getImage();
        REQUIRE(received);
        CHECK(received->getWidth() == 3);
        CHECK(received->getHeight() == 2);
        const auto& original = local->measurements->at(device);
        auto source = original.at(0)->data().getImage();
        REQUIRE(source);
        CHECK(received->getFileID() == source->getFileID());
        checkValues(received->metaData.getMetaData(bytes), source->metaData.getMetaData(bytes), true);
        checkValues(shot->measurements->at(device).at(1)->data(), original.at(1)->data(), false);
        auto gain = received->metaData.getMetaData("gain");
        auto regions = received->metaData.getMetaData("regions");
        auto literal = received->metaData.getMetaData("literal");
        CAPTURE(gain.print(), regions.print());
        CHECK(gain.getType() == MixedValueType::Double);
        CHECK(gain.getDouble() == calibration);
        CHECK(regions.getType() == MixedValueType::Vector);
        CHECK(literal.getType() == MixedValueType::String);
        CHECK(literal.getString() == "()");
        CHECK_FALSE(regions == literal);
    };
    auto live = pm->fetchCollected(sid);
    check(live, live, "local live");
    check(run.peer->fetchCollected(sid), live, "V3 live");
    view->sequence->addEntry(run.index, {});
    view->shots[run.index] = sid;
    view->outcomes[run.index] = {SequenceExecution::Completed, SequenceSave::Saved};
    view->finalized = true;
    (void)persistence->cacheFinalSequence(view);
    auto saved = pm->readEntry(sid);
    check(saved, saved, "local saved");
    check(run.peer->readEntry(sid), saved, "V3 saved");
}

TEST_CASE("V3 rejects signed char buffers before they become plain char", "[network][sequencepeer][revision6]")
{
    auto data = std::make_shared<STI::Utils::BinaryData>();
    data->allocate<signed char>(1)[0] = -1;
    STI::TNetwork::TMixedValue wire;
    MixedValue value(data);
    REQUIRE(STI::Network::convert<MixedValue, STI::TNetwork::TMixedValue>(value, wire));
    REQUIRE_THROWS_WITH(STI::Network::encodeSequenceStrings(value, wire),
                        Catch::Matchers::ContainsSubstring("signed char"));
}

TEST_CASE("V3 nested images require typed metadata even when empty", "[network][sequencepeer][revision6]")
{
    using STI::TNetwork::TMixedValue;
    using STI::Network::convert;
    auto pixels = std::make_shared<STI::Utils::BinaryData>();
    pixels->allocate<unsigned char>(1)[0] = 255;
    auto image = std::make_shared<STI::Utils::Image>();
    image->setImageData(pixels);
    image->setWidth(1).setHeight(1);
    image->metaData.clear(); // Dimension setters add width and height keys.
    REQUIRE(image->metaData.keys().empty());
    TMixedValue wire;
    REQUIRE(convert<MixedValue, TMixedValue>(MixedValue(image), wire));
    auto legacy = convert<TMixedValue, MixedValue>(wire);
    REQUIRE_THROWS_WITH(STI::Network::decodeSequenceValue(wire, legacy),
                        Catch::Matchers::ContainsSubstring("missing typed metadata"));

    MixedValue nested;
    nested.addValue(MixedValue(image));
    REQUIRE(convert<MixedValue, TMixedValue>(nested, wire));
    STI::Network::encodeSequenceStrings(nested, wire);
    auto result = convert<TMixedValue, MixedValue>(wire);
    STI::Network::decodeSequenceValue(wire, result);
    auto received = result.getVector().at(0).getImage();
    REQUIRE(received);
    CHECK(received->metaData.keys().empty());
    CHECK(received->metaData.getMetaData().getType() == MixedValueType::Empty);
    std::shared_ptr<STI::Utils::BinaryData> data;
    REQUIRE(received->getData(data));
    unsigned char* bytes = nullptr;
    REQUIRE(data->get(bytes));
    REQUIRE(data->length() == 1);
    CHECK(bytes[0] == 255);
}

TEST_CASE("V3 verifies groups and attributes on both partner reads", "[network][sequencepeer][revision8]")
{
    PartnerRun run;
    auto device = run.device->getID();
    std::shared_ptr<PersistenceManager> base;
    REQUIRE(run.device->getPersistenceManager(base));
    auto persistence = std::dynamic_pointer_cast<LocalPersistenceManager>(base);
    REQUIRE(persistence);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    auto inputs = persistence->beginSequenceInputs(*view, persistence);
    REQUIRE(inputs);
    auto sid = run.newShot(view->seqid);
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    auto& shot = full->shotResult;
    shot->sid = sid;
    shot->jobOwner = device;
    const std::string truncated("left\0right", 10);
    std::string group, key = "roi", value = "left";
    bool retained = true, reload = false;
    bool rewrite = false, resave = false, evict = false;
    SECTION("ordinary attributes survive reload") { reload = true; }
    SECTION("empty value survives reload") { value.clear(); reload = true; }
    SECTION("group exists only while retained") { group = "camera.left"; }
    SECTION("embedded NUL in group") { group = truncated; retained = false; }
    SECTION("embedded NUL in key") { key = truncated; retained = false; }
    SECTION("embedded NUL in value") { value = truncated; retained = false; }
    SECTION("oversize context remains usable while retained") { value.assign(4097, 'x'); }
    SECTION("eviction leaves no proof even for an empty group") { evict = true; }
    SECTION("replacement cannot inherit proof") { rewrite = true; }
    SECTION("saving a reload cannot restore an omitted group") { group = "camera.left"; resave = true; }

    shot->attributes[device][key] = value;
    auto measurement = std::make_shared<Measurement>(1., 1, device, STI::Utils::GraphPathLabel{}, group);
    measurement->setMeasurementResult(MixedValue(1.25));
    (*shot->measurements)[device].push_back(measurement);
    REQUIRE(persistence->saveShot(sid, full, true));
    view->sequence->addEntry(run.index, {});
    view->shots[run.index] = sid;
    view->outcomes[run.index] = {SequenceExecution::Completed, SequenceSave::Saved};
    view->finalized = true;
    (void)persistence->cacheFinalSequence(view);

    auto check = [&](const std::shared_ptr<ShotResult>& result) {
        const auto& m = result->measurements->at(device).at(0);
        CHECK(m->groupName() == group);
        CHECK(m->data().getDouble() == 1.25);
        CHECK(result->attributes.at(device).at(key) == value);
    };
    if (retained) {
        check(run.peer->fetchCollected(sid));
        check(run.peer->readEntry(sid));
    } else {
        REQUIRE_THROWS_WITH(run.peer->fetchCollected(sid), Catch::Matchers::ContainsSubstring("NUL"));
        REQUIRE_THROWS_WITH(run.peer->readEntry(sid), Catch::Matchers::ContainsSubstring("NUL"));
    }

    inputs.reset();
    std::shared_ptr<ShotResult> local;
    REQUIRE(persistence->getShotResult(sid, local));
    REQUIRE(local->loadedFromXml);
    if (evict) {
        check(run.peer->readEntry(sid));
        std::shared_ptr<ShotRepository> repo;
        REQUIRE(persistence->getShotRepository(repo));
        // Later submissions with identical nanoseconds fill the same bucket.
        for (int i = 0; i < 256; ++i) {
            shot->sid.submissionTime = STI::Utils::TimeStamp(
                sid.submissionTime.year() + 1, 1, 1, 0, 0, 0, i, 0, sid.submissionTime.nanos());
            REQUIRE(repo->saveShot(shot->sid, full));
        }
        REQUIRE(persistence->getShotResult(sid, local));
        REQUIRE(local->loadedFromXml);
    }
    if (rewrite) {
        check(run.peer->fetchCollected(sid));
        shot->attributes[device][key] = truncated;
        REQUIRE(persistence->saveShot(sid, full, true));
    }
    if (resave) {
        shot = local;
        REQUIRE(persistence->saveShot(sid, full, true));
    }
    if (reload) {
        check(run.peer->fetchCollected(sid));
        check(run.peer->readEntry(sid));
    } else {
        auto error = Catch::Matchers::ContainsSubstring("context unavailable after XML reload");
        REQUIRE_THROWS_WITH(run.peer->fetchCollected(sid), error);
        REQUIRE_THROWS_WITH(run.peer->readEntry(sid), error);
    }
}

TEST_CASE("V3 verifies nested images on live and saved reads after XML reload", "[network][sequencepeer][revision7]")
{
    PartnerRun run(2, 1, 256 * 1024 * 1024); // Retain both files across the transfer boundary.
    auto device = run.device->getID();
    std::shared_ptr<PersistenceManager> base;
    REQUIRE(run.device->getPersistenceManager(base));
    auto persistence = std::dynamic_pointer_cast<LocalPersistenceManager>(base);
    REQUIRE(persistence);
    auto view = std::make_shared<SequenceResult>();
    view->seqid = SequenceID::generateUniqueID({});
    auto inputs = persistence->beginSequenceInputs(*view, persistence);
    REQUIRE(inputs);
    auto sid = run.newShot(view->seqid);
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    full->shotResult->sid = sid;
    full->shotResult->jobOwner = device;
    auto file = fileholder_test_support::makeFileID(device, run.dir.path, "pixels.bin");
    std::string pixels("p\0xels", 6);
    std::ofstream(file.getFullFilename(), std::ios::binary) << pixels;
    auto image = std::make_shared<STI::Utils::Image>(file);
    image->setWidth(3).setHeight(2);
    image->metaData.clear();

    const std::string label("left\0right", 10);
    std::string key;
    size_t count = 0;
    bool persistedArray = false;
    SECTION("file only") {}
    SECTION("large pixels and a persisted numeric array") {
        const auto limit = omni::orbParameters::giopMaxMsgSize;
        REQUIRE(limit <= 64 * 1024 * 1024);
        auto data = std::make_shared<STI::Utils::BinaryData>();
        auto samples = data->allocate<double>(limit / sizeof(double) + 1);
        for (size_t i = 0; i < data->length(); ++i) samples[i] = i + 0.25;
        persistedArray = true;
        pixels.assign(reinterpret_cast<const char*>(samples), data->bytes());
        image->setImageData(data);
        auto array = std::make_shared<Measurement>();
        array->setMeasurementResult(MixedValue(data));
        (*full->shotResult->measurements)[device].push_back(array);
    }
    SECTION("key alone is unverifiable") {
        key = label;
        image->setMetaData(key, MixedValue(42));
    }
    SECTION("nested label") {
        key = "roi";
        MixedValue regions;
        regions.addValue(label);
        image->setMetaData(key, regions);
    }
    SECTION("numeric metadata at and above the transfer limit") {
        const auto limit = omni::orbParameters::giopMaxMsgSize;
        REQUIRE(limit <= 64 * 1024 * 1024);
        REQUIRE(limit >= sizeof(double));
        SECTION("inline") { count = limit / sizeof(double); }
        SECTION("stream") { count = limit / sizeof(double) + 1; }
        key = "samples";
        auto data = std::make_shared<STI::Utils::BinaryData>();
        auto values = data->allocate<double>(count);
        for (size_t i = 0; i < count; ++i) values[i] = i - 1.25;
        image->setMetaData(key, MixedValue(data));
    }
    MixedValue nested;
    nested.addValue(MixedValue(image));
    auto measurement = std::make_shared<Measurement>();
    measurement->setMeasurementResult(nested);
    (*full->shotResult->measurements)[device].push_back(measurement);
    REQUIRE(persistence->saveShot(sid, full, true));

    auto check = [&](const std::shared_ptr<ShotResult>& shot) {
        const auto& measurements = shot->measurements->at(device);
        auto received = measurements.back()->data().getVector().at(0).getImage();
        REQUIRE(received);
        CHECK(received->getWidth() == 3);
        CHECK(received->getHeight() == 2);
        std::shared_ptr<STI::Utils::BinaryData> cache;
        REQUIRE_FALSE(received->getData(cache));
        std::shared_ptr<STI::Utils::FileServer> server;
        REQUIRE(base->getFileServer(server));
        auto checkFile = [&](const STI::Utils::FileID& id) {
            auto destination = std::make_shared<STI::Utils::VirtualFileHolder>("reader", id);
            REQUIRE(server->transferFile(id, destination, STI::Utils::FileTransferType::Binary));
            auto bytes = destination->getBytes();
            REQUIRE(bytes.size() == pixels.size());
            CHECK(std::equal(pixels.begin(), pixels.end(), bytes.begin()));
        };
        checkFile(received->getFileID());
        if (persistedArray) {
            REQUIRE(measurements.size() == 2);
            REQUIRE(measurements.front()->data().getType() == MixedValueType::File);
            checkFile(measurements.front()->data().getFileID());
        }
        if (key.empty()) return;
        auto value = received->metaData.getMetaData(key);
        if (count) {
            auto data = value.getBinary();
            REQUIRE(data);
            REQUIRE(data->length() == count);
            double* values = nullptr;
            REQUIRE(data->get(values));
            for (size_t i = 0; i < count; ++i)
                if (values[i] != i - 1.25) FAIL("Changed sample at " << i);
        } else if (key == label) {
            CHECK(value.getInt() == 42);
        } else {
            CHECK(value.getVector().at(0).getString() == label);
        }
    };
    check(run.peer->fetchCollected(sid));
    view->sequence->addEntry(run.index, {});
    view->shots[run.index] = sid;
    view->outcomes[run.index] = {SequenceExecution::Completed, SequenceSave::Saved};
    view->finalized = true;
    (void)persistence->cacheFinalSequence(view);
    check(run.peer->readEntry(sid));
    inputs.reset();
    std::shared_ptr<ShotResult> xml;
    REQUIRE(persistence->getShotResult(sid, xml));
    REQUIRE(xml->loadedFromXml);
    if (key.empty()) {
        check(run.peer->fetchCollected(sid));
        check(run.peer->readEntry(sid));
    } else {
        REQUIRE_THROWS_WITH(run.peer->fetchCollected(sid), Catch::Matchers::ContainsSubstring("XML reload"));
        REQUIRE_THROWS_WITH(run.peer->readEntry(sid), Catch::Matchers::ContainsSubstring("XML reload"));
    }
}

TEST_CASE("V3 keeps unsigned image samples at and above the stream boundary", "[network][sequencepeer][revision7]")
{
    using namespace STI::Network;
    using STI::TNetwork::TMixedValue;
    const auto limit = omni::orbParameters::giopMaxMsgSize;
    REQUIRE(limit <= 64 * 1024 * 1024);
    for (size_t count : {limit / sizeof(unsigned short), limit / sizeof(unsigned short) + 1}) {
        CAPTURE(count);
        auto image = std::make_shared<STI::Utils::Image>();
        auto data = std::make_shared<STI::Utils::BinaryData>();
        auto samples = data->allocate<unsigned short>(count);
        for (size_t i = 0; i < count; ++i) samples[i] = static_cast<unsigned short>(i + 32768);
        image->setImageData(data);
        TMixedValue wire;
        MixedValue original(image);
        REQUIRE(convert<MixedValue, TMixedValue>(original, wire));
        encodeSequenceStrings(original, wire);
        auto result = convert<TMixedValue, MixedValue>(wire);
        decodeSequenceValue(wire, result);
        auto received = result.getImage();
        REQUIRE(received);
        std::shared_ptr<STI::Utils::BinaryData> pixels;
        REQUIRE(received->getData(pixels));
        REQUIRE(pixels->length() == count);
        unsigned short* values = nullptr;
        REQUIRE(pixels->get(values));
        CHECK(std::equal(samples, samples + count, values));
    }
}
