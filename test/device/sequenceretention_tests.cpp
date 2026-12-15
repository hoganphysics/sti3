#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <future>

#include "SequenceCollection.h"
#include "SequenceRetention.h"
#include "LocalPostProcessingManager.h"
#include "LocalFileServer.h"
#include "LocalPersistenceManager.h"
#include "TransientRepository.h"
#include "fileholder_tests_support.h"
#include <sti/engine/ShotResult.h>
#include <sti/utils/BinaryData.h>
#include <sti/utils/Image.h>

using namespace STI::Engine;

namespace {

struct Scan {
    fileholder_test_support::TempDir dir;
    STI::Device::DeviceID device = fileholder_test_support::makeTestDeviceID();
    std::shared_ptr<STI::Device::LocalPersistenceManager> manager;
    SequenceResult result;
    std::shared_ptr<SequenceInputs> initial;

    explicit Scan(uint64_t limit = 1048576)
    {
        STI::Utils::Configuration config;
        config.set("PersistenceManager", "sequenceMaxRuns", 1);
        config.set("PersistenceManager", "sequenceMaxBytes", limit);
        manager = std::make_shared<STI::Device::LocalPersistenceManager>(
            device, config, dir.path.string(),
            std::make_shared<STI::Utils::LocalFileHolderFactory>(device.getID()), nullptr, nullptr);
        manager->setShotRepository(std::make_shared<TransientRepository>(
            dir.path.string(), std::make_shared<STI::Utils::LocalFileServer>(device)));
        result.seqid = SequenceID::generateUniqueID({});
        initial = manager->beginSequenceInputs(result, manager);
        REQUIRE(initial);
    }

    std::string save(int i, bool image = false)
    {
        SequenceIndex index(i % 4, i / 4);
        auto id = ShotID::generateUniqueID(ParseID::generateUniqueID({}, SequenceEntryID(result.seqid, index)), {});
        auto full = std::make_shared<FullShotResult>();
        auto shot = full->shotResult = std::make_shared<ShotResult>();
        shot->sid = id;
        auto file = fileholder_test_support::makeFileID(device, dir.path, std::to_string(i) + ".bin");
        auto measurement = std::make_shared<Measurement>();
        if (image) {
            auto frame = std::make_shared<STI::Utils::Image>(file);
            auto pixels = std::make_shared<STI::Utils::BinaryData>();
            std::fill_n(pixels->allocate<char>(1024), 1024, 'x');
            frame->setImageData(pixels);
            measurement->setMeasurementResult(STI::Utils::MixedValue(frame));
        } else {
            std::ofstream(file.getFullFilename()) << "pixels-" << i;
            measurement->setMeasurementResult(STI::Utils::MixedValue(file));
        }
        (*shot->measurements)[device].push_back(measurement);
        REQUIRE(manager->saveShot(id, full, true));
        REQUIRE_FALSE(full->shotResult->shotResultRecord.isPartialRecord());
        result.sequence->addEntry(index, {});
        result.shots[index] = id;
        result.outcomes[index] = {SequenceExecution::Completed, SequenceSave::Saved};
        const auto& data = measurement->data();
        return (image ? data.getImage()->getFileID() : data.getFileID()).getFullFilename();
    }
};

} // namespace

TEST_CASE("Late sequence readers share transient files across repeats and eviction", "[sequence][retention]")
{
    Scan scan;
    auto path = scan.save(0);
    for (int i = 1; i != 8; ++i) scan.save(i);
    REQUIRE(std::filesystem::exists(path));
    auto usage = scan.manager->sequenceRetentionUsage();
    CHECK(usage.pendingRuns == 1);
    CHECK(usage.retainedBytes >= 8 * 8);
    auto first = scan.result.retainInputs();
    auto second = scan.result.retainInputs();
    REQUIRE(first);
    REQUIRE(second);
    scan.result.finalized = true;
    auto snapshot = scan.result.copy();
    scan.initial.reset();
    first.reset();
    for (int i = 7; i >= 0; --i) {
        SequenceIndex index(i % 4, i / 4);
        auto shot = snapshot->loadShot(index);
        REQUIRE(shot->sid == snapshot->shots.at(index));
        auto file = shot->measurements->at(scan.device).at(0)->data().getFileID();
        CHECK(fileholder_test_support::readFileToString(file.getFullFilename()) == "pixels-" + std::to_string(i));
    }
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes == usage.retainedBytes);
    second.reset();
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK(scan.manager->sequenceRetentionUsage().pendingRuns == 0);
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes == 0);
    CHECK_FALSE(snapshot->retainInputs());
    const SequenceIndex index(0, 0);
    CHECK_THROWS_AS(snapshot->loadShot(index), ShotUnavailableError);
    CHECK(snapshot->outcomes.at(index).save == SequenceSave::Saved);
    CHECK(snapshot->shots.at(index) == scan.result.shots.at(index));
    CHECK(snapshot->sequence->sequenceTable.contains(index));
}

TEST_CASE("Sequence resource limits reject analysis and allow continued saves", "[sequence][retention]")
{
    const auto limit = sizeof(ShotResult) + sizeof(STI::Utils::MixedValue) + 512;
    Scan scan(limit);
    SequenceResult next;
    next.seqid = SequenceID::generateUniqueID({});
    CHECK_FALSE(scan.manager->beginSequenceInputs(next, scan.manager));
    CHECK(next.inputError().find("pending runs") != std::string::npos);
    // The shot and measurement objects fit. The image file exceeds the budget.
    scan.save(0, true);
    CHECK(scan.result.inputError().find("retained bytes") != std::string::npos);
    for (int i = 1; i < 7; ++i) scan.save(i);
    CHECK_FALSE(scan.result.retainInputs());
    CHECK(scan.result.inputError().find("retained bytes") != std::string::npos);
    CHECK_THROWS_AS(scan.result.loadShot(SequenceIndex(0, 1)), ShotUnavailableError);
    auto usage = scan.manager->sequenceRetentionUsage();
    CHECK(usage.retainedBytes == 0);
    CHECK(usage.rejectedRuns == 2);
    CHECK(usage.maxBytes == limit);
    CHECK(usage.maxRuns == 1);
    scan.initial.reset();
    auto admitted = scan.manager->beginSequenceInputs(next, scan.manager);
    REQUIRE(admitted);
    admitted.reset();
    CHECK(scan.manager->sequenceRetentionUsage().pendingRuns == 0);
}

TEST_CASE("Unavailable sequence rows report the full index and leave metadata intact", "[sequence][retention]")
{
    Scan scan;
    const SequenceIndex index(0, 1);
    auto path = scan.save(4);
    SECTION("missing file") { REQUIRE(std::filesystem::remove(path)); }
    SECTION("partial save") {
        scan.result.outcomes[index].save = SequenceSave::Partial;
        scan.result.outcomes[index].saveReason = "missing camera";
    }
    SECTION("unreachable owner") { scan.manager.reset(); }
    SECTION("missing shot") { scan.result.shots.erase(index); }
    SECTION("unknown entry") { scan.result.outcomes.erase(index); }
    try {
        scan.result.loadShot(index);
        FAIL("Expected an unavailable shot");
    } catch (const ShotUnavailableError& error) {
        CHECK(error.index == index);
        CHECK_FALSE(error.reason.empty());
        CHECK(std::string(error.what()).find(index.print()) != std::string::npos);
        if (scan.result.outcomes.contains(index) && scan.result.outcomes.at(index).save == SequenceSave::Partial)
            CHECK(error.reason.find("missing camera") != std::string::npos);
    }
    CHECK(scan.result.sequence->sequenceTable.contains(index));
}

TEST_CASE("Abandoned sequence with no readers frees evicted files", "[sequence][retention]")
{
    Scan scan;
    auto path = scan.save(0);
    for (int i = 1; i < 6; ++i) scan.save(i);
    REQUIRE(std::filesystem::exists(path));
    scan.initial.reset();
    CHECK_FALSE(std::filesystem::exists(path));
    CHECK(scan.manager->sequenceRetentionUsage().pendingRuns == 0);
}

TEST_CASE("Sequence image retention keeps file bytes without caching raw pixels", "[sequence][retention]")
{
    Scan scan;
    auto path = scan.save(0, true);
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes >= 1024);
    for (int i = 1; i <= 5; ++i) scan.save(i);
    auto reader = scan.result.retainInputs();
    REQUIRE(reader);
    scan.initial.reset();
    auto shot = scan.result.loadShot(SequenceIndex(0, 0));
    auto image = shot->measurements->at(scan.device).at(0)->data().getImage();
    REQUIRE(image);
    std::shared_ptr<STI::Utils::BinaryData> pixels;
    CHECK_FALSE(image->getData(pixels));
    CHECK(fileholder_test_support::readFileToString(path) == std::string(1024, 'x'));
    reader.reset();
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("A delayed reader can fetch its final snapshot after five later runs", "[sequence][retention]")
{
    Scan scan;
    auto reader = scan.result.retainInputs();
    scan.save(0);
    scan.result.finalized = true;
    auto live = scan.result.copy();
    live->finalized = false;
    live->shots.clear();
    live->outcomes.clear();
    CHECK_FALSE(scan.manager->cacheFinalSequence(scan.result.copy()));
    scan.initial.reset();
    std::shared_ptr<SequenceResult> fetched;
    REQUIRE(scan.manager->getSequenceResult(scan.result.seqid, fetched));
    fetched.reset();
    for (int i = 0; i < 5; ++i) {
        auto next = std::make_shared<SequenceResult>();
        next->seqid = SequenceID::generateUniqueID({});
        next->finalized = true;
        CHECK_FALSE(scan.manager->cacheFinalSequence(next));
    }
    REQUIRE(scan.manager->sequenceRetentionUsage().pendingRuns == 1);
    REQUIRE(scan.manager->getSequenceResult(scan.result.seqid, fetched));
    const SequenceIndex index(0, 0);
    CHECK(fetched->loadShot(index)->sid == scan.result.shots.at(index));
    CHECK(live->loadShot(index)->sid == scan.result.shots.at(index));
    reader.reset();
    CHECK_FALSE(scan.manager->getSequenceResult(scan.result.seqid, fetched));
}

TEST_CASE("One reader extracting a result preserves the other reader and cleanup", "[sequence][retention]")
{
    Scan scan;
    auto file = scan.save(0);
    for (int i = 1; i < 6; ++i) scan.save(i);
    auto first = scan.result.retainInputs();
    auto second = scan.result.retainInputs();
    scan.initial.reset();
    STI::Utils::MixedValue value;
    scan.result.loadShot(SequenceIndex(0, 0))->measurements->at(scan.device).front()->extractMeasurementResult(value);
    first.reset();
    REQUIRE(std::filesystem::exists(file));
    auto other = scan.result.loadShot(SequenceIndex(0, 0))->measurements->at(scan.device).front();
    CHECK(other->dataReady());
    CHECK(other->data().getType() == STI::Utils::MixedValueType::File);
    second.reset();
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes == 0);
    CHECK_FALSE(std::filesystem::exists(file));
}

TEST_CASE("Truncated retained image is unavailable", "[sequence][retention]")
{
    Scan scan;
    auto file = scan.save(0, true);
    auto loaded = scan.result.loadShot(SequenceIndex(0, 0));
    REQUIRE(loaded);
    REQUIRE(std::filesystem::file_size(file) == 1024);
    std::filesystem::resize_file(file, 1);
    const SequenceIndex index(0, 0);
    try {
        scan.result.loadShot(index);
        FAIL("Expected truncated file to be unavailable");
    } catch (const ShotUnavailableError& error) {
        CHECK(error.index == index);
        CHECK(error.reason.find("size") != std::string::npos);
    }
    CHECK(scan.result.outcomes.at(index).save == SequenceSave::Saved);
}

TEST_CASE("Manager teardown preserves files for a registered reader", "[sequence][retention]")
{
    Scan scan;
    auto file = scan.save(0, true);
    auto loaded = scan.result.loadShot(SequenceIndex(0, 0));
    REQUIRE(loaded);
    auto reader = scan.result.retainInputs();
    scan.initial.reset();
    REQUIRE(std::filesystem::exists(file));
    scan.manager.reset();
    CHECK(std::filesystem::exists(file));
    CHECK_THROWS_AS(scan.result.loadShot(SequenceIndex(0, 0)), ShotUnavailableError);
    reader.reset();
    CHECK_FALSE(std::filesystem::exists(file));
}

TEST_CASE("Image metadata changes remain local to one reader", "[sequence][retention]")
{
    Scan scan;
    auto path = scan.save(0, true);
    const SequenceIndex index(0, 0);
    auto first = scan.result.loadShot(index);
    auto image = first->measurements->at(scan.device).front()->data().getImage();
    REQUIRE(image);
    image->setFilename("changed.bin");
    auto second = scan.result.loadShot(index);
    auto original = second->measurements->at(scan.device).front()->data().getImage();
    REQUIRE(original);
    CHECK(original->getFileID().getFullFilename() == path);
}

TEST_CASE("Late registration survives five other live submissions", "[sequence][retention]")
{
    Scan scan;
    scan.manager->addSequence(scan.result.copy());
    for (int i = 0; i < 5; ++i) {
        auto other = std::make_shared<SequenceResult>();
        other->seqid = SequenceID::generateUniqueID({});
        scan.manager->addSequence(other);
    }
    REQUIRE(scan.manager->sequenceRetentionUsage().pendingRuns == 1);
    std::shared_ptr<SequenceResult> live;
    REQUIRE(scan.manager->getSequenceResult(scan.result.seqid, live));
    auto reader = live->retainInputs();
    REQUIRE(reader);
    scan.save(0);
    scan.result.finalized = true;
    CHECK_FALSE(scan.manager->cacheFinalSequence(scan.result.copy()));
    scan.initial.reset();
    std::shared_ptr<SequenceResult> final;
    REQUIRE(scan.manager->getSequenceResult(scan.result.seqid, final));
    REQUIRE(final->finalized);
    const SequenceIndex index(0, 0);
    CHECK(live->loadShot(index)->sid == final->shots.at(index));
    reader.reset();
    CHECK(scan.manager->sequenceRetentionUsage().pendingRuns == 0);
}

TEST_CASE("Cached image length is checked after the last release", "[sequence][retention]")
{
    Scan scan;
    auto file = scan.save(4, true);
    const SequenceIndex index(0, 1);
    scan.result.finalized = true;
    auto frozen = scan.result.copy();
    scan.initial.reset();
    REQUIRE(scan.manager->sequenceRetentionUsage().pendingRuns == 0);
    REQUIRE(scan.manager->sequenceRetentionUsage().retainedBytes == 0);
    REQUIRE(frozen->loadShot(index)->sid == frozen->shots.at(index));
    REQUIRE(std::filesystem::file_size(file) == 1024);
    std::filesystem::resize_file(file, 1);
    try {
        frozen->loadShot(index);
        FAIL("Expected truncated cached file to be unavailable");
    } catch (const ShotUnavailableError& error) {
        CHECK(error.index == index);
        CHECK(error.reason.find("size") != std::string::npos);
    }
    CHECK(frozen->outcomes.at(index).save == SequenceSave::Saved);
}

TEST_CASE("Transient repositories sharing a base clean up independently", "[sequence][retention]")
{
    Scan scan;
    auto other = std::make_shared<TransientRepository>(scan.dir.path.string(),
        std::make_shared<STI::Utils::LocalFileServer>(scan.device));
    auto file = scan.save(0, true);
    auto otherDir = other->getTemporaryPath();
    REQUIRE_FALSE(otherDir.empty());
    auto sibling = std::filesystem::path(otherDir) / "sibling.bin";
    std::ofstream(sibling) << "other";
    auto reader = scan.result.retainInputs();
    REQUIRE(reader);
    scan.initial.reset();
    scan.manager.reset();
    REQUIRE(std::filesystem::exists(file));
    reader.reset();
    CHECK_FALSE(std::filesystem::exists(file));
    CHECK(fileholder_test_support::readFileToString(sibling.string()) == "other");
    other.reset();
    CHECK_FALSE(std::filesystem::exists(sibling));
}

TEST_CASE("Cached sequence reads isolate extraction and preserve eviction cleanup", "[sequence][retention]")
{
    Scan scan;
    const SequenceIndex index(0, 0);
    auto path = scan.save(0);
    scan.result.finalized = true;
    scan.initial.reset();
    REQUIRE(scan.manager->sequenceRetentionUsage().pendingRuns == 0);

    auto first = scan.result.loadShot(index);
    auto second = scan.result.loadShot(index);
    STI::Utils::MixedValue extracted;
    first->measurements->at(scan.device).front()->extractMeasurementResult(extracted);
    CHECK(second->measurements->at(scan.device).front()->dataReady());
    CHECK_NOTHROW(scan.result.loadShot(index));

    scan.result = SequenceResult();
    scan.result.seqid = SequenceID::generateUniqueID({});
    scan.initial = scan.manager->beginSequenceInputs(scan.result, scan.manager);
    REQUIRE(scan.initial);
    for (int i = 1; i <= 5; ++i) scan.save(i);
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("Repeated image references retain only file-backed metadata", "[sequence][retention]")
{
    Scan scan;
    const SequenceIndex index(0, 0);
    auto id = ShotID::generateUniqueID(ParseID::generateUniqueID({}, SequenceEntryID(scan.result.seqid, index)), {});
    std::weak_ptr<STI::Utils::BinaryData> producerPixels;
    {
        auto full = std::make_shared<FullShotResult>();
        auto shot = full->shotResult = std::make_shared<ShotResult>();
        shot->sid = id;
        auto file = fileholder_test_support::makeFileID(scan.device, scan.dir.path, "frame.bin");
        STI::Utils::Image frame(file);
        frame.setWidth(64).setHeight(16);
        auto pixels = std::make_shared<STI::Utils::BinaryData>();
        producerPixels = pixels;
        std::fill_n(pixels->allocate<char>(1024), 1024, 'x');
        frame.setImageData(pixels);
        for (int i = 0; i < 2; ++i) {
            auto measurement = std::make_shared<Measurement>();
            measurement->setMeasurementResult(STI::Utils::MixedValue(std::make_shared<STI::Utils::Image>(frame)));
            (*shot->measurements)[scan.device].push_back(measurement);
        }
        REQUIRE(scan.manager->saveShot(id, full, true));
        REQUIRE_FALSE(full->shotResult->shotResultRecord.isPartialRecord());
        scan.result.shots[index] = id;
        scan.result.outcomes[index] = {SequenceExecution::Completed, SequenceSave::Saved};
    }
    for (int i = 1; i <= 5; ++i) scan.save(i);
    CHECK(producerPixels.expired());

    auto loaded = scan.result.loadShot(index);
    const auto& measurements = loaded->measurements->at(scan.device);
    REQUIRE(measurements.size() == 2);
    std::string path;
    for (const auto& measurement : measurements) {
        auto image = measurement->data().getImage();
        REQUIRE(image);
        CHECK(image->getWidth() == 64);
        CHECK(image->getHeight() == 16);
        std::shared_ptr<STI::Utils::BinaryData> pixels;
        CHECK_FALSE(image->getData(pixels));
        std::shared_ptr<STI::Utils::FileHolder> file;
        REQUIRE(image->getFile(file));
        if (path.empty()) path = image->getFileID().getFullFilename();
        CHECK(image->getFileID().getFullFilename() == path);
        CHECK(fileholder_test_support::readFileToString(path) == std::string(1024, 'x'));
    }
    scan.initial.reset();
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("Collection orders reverse replies across repeats and freezes each cutoff",
          "[sequence][collection][retention]")
{
    Scan scan;
    const PostProcessTarget target("Analysis", "mean");
    auto ledger = scan.initial->collection(target);
    std::vector<ShotID> shots;
    for (int i : {4, 1, 0}) {
        scan.save(i);
        const auto& shot = scan.result.shots.at(SequenceIndex(i % 4, i / 4));
        shots.push_back(shot);
        for (unsigned ordinal : {0, 1}) {
            STI::Utils::MetaData options;
            options.addMetaData("roi", std::string(ordinal ? "lower" : "upper"));
            PostProcessRequest request(target, options);
            request.identity = {ordinal ? "a" : "z", ordinal, "same"};
            ledger->expect(shot, request);
            ledger->expect(shot, request);
        }
    }
    REQUIRE(ledger->pending({}) == 6);
    auto before = SequenceCollection::Clock::now();
    STI::Utils::MetaData success;
    success.addMetaData("mean", 2.5);
    for (const auto& shot : shots) ledger->settle(shot, "a", &success, "");
    auto halfway = SequenceCollection::Clock::now();
    for (const auto& shot : shots) {
        ledger->settle(shot, "z", nullptr, "bad image");
        ledger->settle(shot, "z", &success, "");
    }
    CHECK(ledger->pending({}) == 0);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].index == SequenceIndex(0, 0));
    CHECK(rows[1].index == SequenceIndex(1, 0));
    CHECK(rows[2].index == SequenceIndex(0, 1));
    for (const auto& row : rows) {
        REQUIRE(row.matches.size() == 2);
        CHECK(row.shotID == scan.result.shots.at(row.index));
        CHECK(row.matches[0].requestId == "z");
        CHECK(row.matches[0].error == "bad image");
        CHECK(row.matches[0].status == "failed");
        CHECK(row.matches[1].status == "ok");
        CHECK(row.matches[1].result->getMetaData("mean").getDouble() == 2.5);
        CHECK(row.matches[0].key == row.matches[1].key);
    }
    auto early = ledger->rows(scan.result, before);
    CHECK(early[0].matches[1].status == "timeout");
    CHECK_FALSE(early[0].matches[1].result);
    auto partial = ledger->rows(scan.result, halfway);
    CHECK(partial[0].matches[0].status == "timeout");
    CHECK(partial[0].matches[1].status == "ok");
    auto bytes = scan.manager->sequenceRetentionUsage().retainedBytes;
    scan.initial->sealCollections();
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes == bytes);
    ledger.reset();
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes < bytes);
}

TEST_CASE("Collected rejection survives manager eviction and explicit retry",
          "[sequence][collection][postprocessing]")
{
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    PostProcessRequest request(PostProcessTarget("Analysis", "unknown"), {});
    auto ledger = scan.initial->collection(request.target());
    request.identity = {"first", 0, "", ledger};
    ledger->expect(shot, request);
    STI::Device::LocalPostProcessingManager manager(scan.device, nullptr, nullptr, scan.manager);
    auto reject = [&](const PostProcessIdentity& id) {
        return manager.admit("unknown", shot, scan.device, {}, id);
    };
    REQUIRE(reject(request.identity) == PostProcessAdmission::Rejected);
    REQUIRE(reject(request.identity) == PostProcessAdmission::Duplicate);
    for (int i = 0; i < 4096; ++i)
        REQUIRE(reject({std::to_string(i)}) == PostProcessAdmission::Rejected);
    CHECK_FALSE(manager.outcome(shot, "first"));
    CHECK(reject(request.identity) == PostProcessAdmission::Rejected);
    REQUIRE(ledger->pending({}) == 0);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::now());
    REQUIRE(rows.front().matches.size() == 1);
    CHECK(rows.front().matches.front().status == "failed");
    CHECK_FALSE(rows.front().matches.front().error.empty());
}

TEST_CASE("Collection quota failure leaves sequence readers usable", "[sequence][collection][retention]")
{
    Scan scan(4096);
    auto ledger = scan.initial->collection(PostProcessTarget("Analysis", "mean"));
    STI::Utils::MetaData large;
    large.addMetaData("large", std::string(5000, 'x'));
    PostProcessRequest request(PostProcessTarget("Analysis", "mean"), large);
    request.identity.requestId = "large";
    ledger->expect({}, request);
    CHECK_THROWS_AS(ledger->rows(scan.result, SequenceCollection::Clock::now()), std::runtime_error);
    CHECK(scan.result.retainInputs());
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes == 0);
}

TEST_CASE("Collection freezes local binary options and results for each consumer",
          "[sequence][collection][retention]")
{
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    auto bytes = std::make_shared<STI::Utils::BinaryData>();
    auto data = bytes->allocate<char>(1);
    *data = 'a';
    STI::Utils::MetaData options;
    options.addMetaData("value", STI::Utils::MixedValue(bytes));
    PostProcessRequest request(PostProcessTarget("Analysis", "mean"), options);
    request.identity.requestId = "first";
    auto ledger = scan.initial->collection(request.target());
    ledger->expect(shot, request);
    *data = 'b';
    ledger->settle(shot, "first", &options, "");
    *data = 'c';
    for (int i = 0; i < 2; ++i) {
        auto rows = ledger->rows(scan.result, SequenceCollection::Clock::now());
        const auto& match = rows.at(0).matches.at(0);
        REQUIRE(match.result);
        char* saved = nullptr;
        REQUIRE(match.options.getMetaData("value").getBinary()->getBytes(saved));
        CHECK(*saved == 'a');
        *saved = 'x';
        REQUIRE(match.result->getMetaData("value").getBinary()->getBytes(saved));
        CHECK(*saved == 'b');
        *saved = 'y';
    }
}

TEST_CASE("Collection follows the replacement ID after a generated route collision",
          "[sequence][collection][delivery]")
{
    using namespace std::chrono_literals;
    using Admission = PostProcessAdmission;
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    auto bytes = std::make_shared<STI::Utils::BinaryData>();
    auto data = bytes->allocate<char>(1);
    *data = 'a';
    STI::Utils::MetaData options;
    options.addMetaData("roi", STI::Utils::MixedValue(bytes));
    PostProcessRequest request(PostProcessTarget("Analysis", "unknown"), options);
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto ledger = scan.initial->collection(request.target());
    request.identity.collection = ledger;
    std::vector<std::string> attempts;
    std::promise<void> done;
    STI::Device::LocalPostProcessingManager destination(scan.device, nullptr, nullptr, scan.manager);
    STI::Device::LocalPostProcessingManager owner(scan.device, nullptr, nullptr, scan.manager);
    auto deliver = [&](const PostProcessIdentity& identity) {
        gate.wait_for(5s);
        attempts.push_back(identity.requestId);
        if (attempts.size() == 1)
            destination.admit("other", shot, scan.device, {}, {identity.requestId});
        auto admission = destination.admit("unknown", shot, scan.device, options, identity);
        if (admission == Admission::Rejected) done.set_value();
        return admission;
    };
    REQUIRE(owner.forward({"unknown", shot, scan.device, options, request.identity}, deliver, &request)
            == Admission::Accepted);
    *data = 'b';
    release.set_value();
    REQUIRE(done.get_future().wait_for(2s) == std::future_status::ready);
    REQUIRE(attempts.size() == 2);
    const auto occupied = attempts.front();
    request.identity.requestId = occupied;
    REQUIRE(owner.forward({"unknown", shot, scan.device, options, request.identity}, deliver, &request)
            == Admission::Duplicate);
    owner.stop();
    REQUIRE(attempts.size() == 2);
    CHECK(ledger->pending({}) == 0);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    REQUIRE(rows.at(0).matches.size() == 1);
    char* saved = nullptr;
    REQUIRE(rows.at(0).matches.front().options.getMetaData("roi").getBinary()->getBytes(saved));
    CHECK(*saved == 'a');
    CHECK(rows.at(0).matches.front().requestId == attempts.back());
    CHECK(rows.at(0).matches.front().error.find("unknown") != std::string::npos);
}

TEST_CASE("Collect duplicate after recorded rejection", "[sequence][collection][delivery]")
{
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    PostProcessTarget target(RawEventTargetDevice(scan.device), "unregistered");
    PostProcessRequest request(target, {});
    request.identity.requestId = "post/0";
    STI::Device::LocalPostProcessingManager manager(scan.device, nullptr, nullptr, scan.manager);
    auto deliver = [&] { return manager.admit(target.name(), shot, scan.device, {}, request.identity); };
    REQUIRE(deliver() == PostProcessAdmission::Rejected);
    REQUIRE(manager.outcome(shot, "post/0"));
    auto ledger = scan.initial->collection(target);
    ledger->expect(shot, request);
    request.identity.collection = ledger;
    REQUIRE(deliver() == PostProcessAdmission::Duplicate);
    CHECK(ledger->pending({}) == 0);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    CHECK(rows.at(0).matches.at(0).status == "failed");
}

TEST_CASE("Keep typed options frozen at expect", "[sequence][collection][delivery]")
{
    Scan scan(4096);
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    PostProcessRequest request(PostProcessTarget("Analysis", "mean"), {});
    request.identity.requestId = "post/0";
    auto options = std::make_shared<AnalysisValue::Map>();
    (*options)["roi"] = {std::string("upper")};
    request.typedOptions = options;
    auto ledger = scan.initial->collection(request.target());
    ledger->expect(shot, request);
    auto usage = scan.manager->sequenceRetentionUsage().retainedBytes;
    (*options)["roi"] = {std::string("lower")};
    (*options)["extra"] = {std::string(8192, 'x')};
    ledger->settle(shot, "post/0", nullptr, "rejected");
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    auto received = rows.at(0).matches.at(0).typedOptions;
    REQUIRE(received);
    CHECK(scan.manager->sequenceRetentionUsage().retainedBytes == usage + std::string("rejected").size());
    CHECK(std::get<std::string>(received->at("roi").value) == "upper");
    CHECK(received->size() == 1);
}

TEST_CASE("Forwarded rejection settles a collector attached on retry",
          "[sequence][collection][delivery]")
{
    using namespace std::chrono_literals;
    using Admission = PostProcessAdmission;
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    PostProcessRequest request(PostProcessTarget(RawEventTargetDevice(scan.device), "unknown"), {});
    request.identity.requestId = "manual";
    STI::Device::LocalPostProcessingManager destination(scan.device, nullptr, nullptr, scan.manager);
    STI::Device::LocalPostProcessingManager owner(
        STI::Device::DeviceID("Owner", "localhost", 12), nullptr, nullptr, scan.manager);
    int calls = 0;
    auto deliver = [&](const PostProcessIdentity& identity) {
        ++calls;
        return destination.admit("unknown", shot, scan.device, {}, identity);
    };
    auto send = [&] {
        return owner.forward({"unknown", shot, scan.device, {}, request.identity}, deliver);
    };
    REQUIRE(send() == Admission::Accepted);
    for (int i = 0; i < 1000 && !owner.forwardedAdmission(shot, "manual"); ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE(owner.forwardedAdmission(shot, "manual") == Admission::Rejected);
    REQUIRE(destination.outcome(shot, "manual"));
    auto ledger = scan.initial->collection(request.target());
    ledger->expect(shot, request);
    request.identity.collection = ledger;
    REQUIRE(send() == Admission::Duplicate);
    owner.stop();
    destination.stop();
    CHECK(calls == 1);
    CHECK(ledger->pending({}) == 0);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    REQUIRE(rows.at(0).matches.size() == 1);
    CHECK(rows.at(0).matches.front().status == "failed");
}

TEST_CASE("Collection preserves cutoff membership and metadata across route changes",
          "[sequence][collection][delivery]")
{
    using Clock = SequenceCollection::Clock;
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    PostProcessRequest request(PostProcessTarget("Analysis", "mean"), {});
    auto ledger = scan.initial->collection(request.target());
    request.identity = {"manual", 0, "retry"};
    ledger->expect(shot, request);
    auto cutoff = Clock::now();
    auto first = ledger->rows(scan.result, cutoff);
    REQUIRE(first.at(0).matches.size() == 1);
    CHECK(first.front().matches.front().status == "timeout");

    // A second callback with the same deadline can execute after the
    // partner has reported a different key or a different target.
    SECTION("The original invocation has a different key") {
        request.identity.key = "original";
        ledger->reconcile(shot, "manual", &request);
        ledger->settle(shot, "manual", nullptr, "rejected");
        auto current = ledger->rows(scan.result, Clock::time_point::max());
        REQUIRE(current.front().matches.size() == 1);
        CHECK(current.front().matches.front().key == "original");
    }
    SECTION("The ID belongs to another target") {
        ledger->reconcile(shot, "manual", nullptr);
        auto current = ledger->rows(scan.result, Clock::time_point::max());
        CHECK(current.front().matches.empty());
    }
    CHECK(ledger->pending({}) == 0);
    request.identity.requestId = "late";
    ledger->expect(shot, request);
    auto second = ledger->rows(scan.result, cutoff);
    REQUIRE(second.at(0).matches.size() == 1);
    const auto& match = second.front().matches.front();
    CHECK(match.key == "retry");
    CHECK(match.requestId == "manual");
    CHECK(match.status == "timeout");
}

TEST_CASE("Late collection replays binary results frozen before buffer reuse",
          "[sequence][collection][delivery]")
{
    using namespace std::chrono_literals;
    using Admission = PostProcessAdmission;
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    PostProcessRequest request(PostProcessTarget(RawEventTargetDevice(scan.device), "analysis"), {});
    auto bytes = std::make_shared<STI::Utils::BinaryData>();
    auto buffer = bytes->allocate<char>(1);
    STI::Device::LocalPostProcessingManager manager(scan.device, nullptr, nullptr, scan.manager);
    manager.addPostProcessingTarget("analysis", [bytes, buffer](auto, const auto& options) {
        *buffer = options.contains("reuse") ? 'b' : 'a';
        STI::Utils::MetaData result;
        result.addMetaData("value", STI::Utils::MixedValue(bytes));
        return result;
    });
    auto run = [&](const std::string& id, const STI::Utils::MetaData& options) {
        REQUIRE(manager.admit("analysis", shot, scan.device, options, {id}) == Admission::Accepted);
        for (int i = 0; i < 2000 && !manager.outcome(shot, id); ++i)
            std::this_thread::sleep_for(1ms);
        REQUIRE(manager.outcome(shot, id));
    };
    run("first", {});
    STI::Utils::MetaData reuse;
    reuse.addMetaData("reuse", true);
    run("second", reuse);
    REQUIRE(*buffer == 'b');
    auto ledger = scan.initial->collection(request.target());
    request.identity = {"first", 0, "", ledger};
    REQUIRE(manager.admit("analysis", shot, scan.device, {}, request.identity) == Admission::Duplicate);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    const auto& match = rows.at(0).matches.at(0);
    REQUIRE(match.result);
    char* saved = nullptr;
    REQUIRE(match.result->getMetaData("value").getBinary()->getBytes(saved));
    CHECK(*saved == 'a');
}

TEST_CASE("Queued analysis uses the binary options recorded at admission",
          "[sequence][collection][delivery]")
{
    using namespace std::chrono_literals;
    using Admission = PostProcessAdmission;
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    auto bytes = std::make_shared<STI::Utils::BinaryData>();
    auto data = bytes->allocate<char>(1);
    *data = 'a';
    STI::Utils::MetaData options;
    options.addMetaData("roi", STI::Utils::MixedValue(bytes));
    PostProcessRequest request(PostProcessTarget(RawEventTargetDevice(scan.device), "mean"), options);
    auto ledger = scan.initial->collection(request.target());
    request.identity = {"second", 1, "", ledger};
    std::promise<void> release, started;
    auto gate = release.get_future().share();
    STI::Device::LocalPostProcessingManager manager(scan.device, nullptr, nullptr, scan.manager);
    manager.addPostProcessingTarget("mean", [&](auto, const auto& opts) {
        STI::Utils::MetaData result;
        if (!opts.contains("roi")) {
            started.set_value();
            gate.wait_for(5s);
        }
        else {
            char* actual = nullptr;
            opts.getMetaData("roi").getBinary()->getBytes(actual);
            result.addMetaData("used", std::string(1, *actual));
        }
        return result;
    });
    REQUIRE(manager.admit("mean", shot, scan.device, {}, {"first"}) == Admission::Accepted);
    REQUIRE(started.get_future().wait_for(2s) == std::future_status::ready);
    REQUIRE(manager.admit({"mean", shot, scan.device, options, request.identity}, &request) == Admission::Accepted);
    *data = 'b';
    release.set_value();
    for (int i = 0; i < 2000 && ledger->pending({}); ++i) std::this_thread::sleep_for(1ms);
    REQUIRE(ledger->pending({}) == 0);
    auto rows = ledger->rows(scan.result, SequenceCollection::Clock::time_point::max());
    auto& match = rows.at(0).matches.at(0);
    REQUIRE(match.result);
    char* saved = nullptr;
    REQUIRE(match.options.getMetaData("roi").getBinary()->getBytes(saved));
    CHECK(*saved == 'a');
    CHECK(match.result->getMetaData("used").getString() == std::string(1, *saved));
}

TEST_CASE("A timed-out partner ID stays protected until callback return",
          "[sequence][collection][delivery]")
{
    using namespace std::chrono_literals;
    using Admission = PostProcessAdmission;
    using STI::Device::LocalPostProcessingManager;
    Scan scan;
    scan.save(0);
    auto shot = scan.result.shots.begin()->second;
    std::promise<void> release;
    auto gate = release.get_future().share();
    LocalPostProcessingManager partner(scan.device, nullptr, nullptr, scan.manager);
    LocalPostProcessingManager owner(scan.device, nullptr, nullptr, scan.manager);
    partner.configure(1, 5000, 100);
    partner.addPostProcessingTarget("mean", [gate](auto, const auto&) {
        gate.wait_for(10s);
        return STI::Utils::MetaData{};
    });
    auto route = [&](const PostProcessIdentity& identity) {
        return partner.admit("mean", shot, scan.device, {}, identity);
    };
    STI::Device::PostProcessWorkItem item{"mean", shot, scan.device, {}, {"held"}};
    REQUIRE(owner.forward(item, route) == Admission::Accepted);
    for (int i = 0; i < 2000 && !partner.outcome(shot, "held"); ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE(partner.outcome(shot, "held"));
    REQUIRE(partner.outcome(shot, "held")->errorMessage == "post-processing fit timeout");
    for (int i = 0; i < 4096; ++i)
        REQUIRE(owner.admit("missing", shot, scan.device, {}, {std::to_string(i)}) == Admission::Rejected);
    REQUIRE(owner.forward(item, {}) == Admission::Duplicate);
    release.set_value();
    for (int i = 0; i < 2000 && partner.state().stalled; ++i)
        std::this_thread::sleep_for(1ms);
    REQUIRE_FALSE(partner.state().stalled);
    CHECK(owner.state().records == 4096);
    CHECK(owner.outcome(shot, "0"));
    CHECK(owner.forward(item, {}) == Admission::Unreachable);
}
