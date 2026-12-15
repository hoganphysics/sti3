#include <catch2/catch_test_macros.hpp>
#include <algorithm>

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
