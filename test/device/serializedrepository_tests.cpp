#include "SerializedRepository.h"
#include "fileholder_tests_support.h"

#include <sti/LocalDevice.h>
#include <sti/device/PersistenceManager.h>
#include <sti/engine/FullShotResult.h>
#include <sti/engine/Measurement.h>
#include <sti/engine/ShotResult.h>
#include <sti/utils/Image.h>
#include <sti/utils/VirtualFileHolder.h>

#include <catch2/catch_test_macros.hpp>
#include <barrier>
#include <future>
#include <thread>

namespace {
using namespace STI::Engine;
using namespace STI::Utils;
using namespace fileholder_test_support;

struct CheckingHolder : VirtualFileHolder {
    using VirtualFileHolder::VirtualFileHolder;
    std::function<bool()> check;
    bool exists() const override { return check(); }
};

auto makeShot(int nanos)
{
    auto full = std::make_shared<FullShotResult>();
    full->shotResult = std::make_shared<ShotResult>();
    auto entry = SequenceEntryID(SequenceID::generateUniqueID({}), SequenceIndex(0, nanos));
    auto pid = ParseID::generateUniqueID({}, entry);
    full->shotResult->sid = ShotID(pid, {}, TimeStamp(2026, 12, 17, 1, 2, 3, 0, 0, nanos));
    return full;
}

void addImage(ShotResult& shot, const TempDir& dir, std::function<bool()> check)
{
    auto device = makeTestDeviceID();
    auto holder = std::make_shared<CheckingHolder>("local", makeFileID(device, dir.path, "image.bin"));
    holder->check = std::move(check);
    auto image = std::make_shared<Image>();
    image->setImageData(holder);
    auto m = std::make_shared<Measurement>(1., 1, device, GraphPathLabel{}, "");
    m->setMeasurementResult(MixedValue(image));
    (*shot.measurements)[device].push_back(m);
}

bool reenter(bool throughManager, int nanos)
{
    TempDir dir;
    SerializedRepository repo(dir.path.string());
    std::shared_ptr<STI::Device::LocalDevice> owner;
    std::shared_ptr<STI::Device::PersistenceManager> pm;
    if (throughManager) {
        Configuration config;
        config.set("PersistenceManager", "root path", dir.path.string());
        config.set("EngineManager", "Engine Count", 0);
        owner = std::make_shared<STI::Device::LocalDevice>("Owner", "localhost", 1, "root", config);
        if (!owner->getPersistenceManager(pm)) return false;
    }
    auto save = [&](const auto& full) {
        auto id = full->shotResult->sid;
        return pm ? pm->saveShot(id, full, true) : repo.saveShot(id, full);
    };
    auto prior = makeShot(1);
    auto id = prior->shotResult->sid;
    if (!save(prior)) return false;
    auto read = [&](auto& result) {
        return (pm ? pm->getShotResult(id, result) : repo.getShotResult(id, result)) &&
            result && result->loadedFromXml;
    };
    bool checked = false;
    auto next = makeShot(nanos);
    addImage(*next->shotResult, dir, [&] {
        std::shared_ptr<ShotResult> result;
        checked = read(result);
        return checked;
    });
    if (!save(next) || !checked) return false;

    bool released = false;
    std::shared_ptr<ShotResult> displaced(new ShotResult, [&](ShotResult* old) {
        delete old;
        std::shared_ptr<ShotResult> result;
        released = read(result);
    });
    return read(displaced) && released;
}

TEST_CASE("Image saves and displaced shot results can reenter archive reads", "[serializedrepository]")
{
    bool manager = false;
    SECTION("repository") {}
    SECTION("ordinary persistence manager") { manager = true; }
    for (int nanos : {17, 2}) {
        CAPTURE(manager, nanos);
        // The task owns all fixtures so a lock regression cannot hang the test runner.
        std::packaged_task<bool()> task([=] { return reenter(manager, nanos); });
        auto result = task.get_future();
        std::thread worker(std::move(task));
        if (result.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
            worker.detach();
            FAIL("Archive reentry timed out");
        }
        worker.join();
        REQUIRE(result.get());
    }
}

TEST_CASE("Failed archive writes preserve the previous shot and clean up staging", "[serializedrepository]")
{
    TempDir dir;
    SerializedRepository repo(dir.path.string());
    auto full = makeShot(1);
    auto id = full->shotResult->sid;
    REQUIRE(repo.saveShot(id, full));
    auto folder = std::filesystem::path(repo.preparePaths(id).experimentPath);
    auto path = folder / ("shot_" + id.submissionTime.time_hh_mm_ss_mmmuuunnn() + ".xml");
    auto original = readFileToString(path);
    REQUIRE_FALSE(original.empty());

    SECTION("exception during serialization") {
        addImage(*full->shotResult, dir, []() -> bool { throw std::runtime_error("holder failure"); });
        REQUIRE_THROWS_AS(repo.saveShot(id, full), std::runtime_error);
    }
    SECTION("replacement refused") {
        auto backup = folder / "original";
        std::filesystem::rename(path, backup);
        std::filesystem::create_directory(path);
        REQUIRE_FALSE(repo.saveShot(id, full));
        REQUIRE(std::filesystem::remove(path));
        std::filesystem::rename(backup, path);
    }
    CHECK(readFileToString(path) == original);
    std::shared_ptr<ShotResult> read;
    REQUIRE(repo.getShotResult(id, read));
    REQUIRE(read);
    CHECK(read->verifiedXmlContext);
    for (const auto& item : std::filesystem::recursive_directory_iterator(dir.path))
        CHECK_FALSE(item.path().filename().string().starts_with(".pending-"));
}

TEST_CASE("Concurrent archive readers see one complete shot and its matching proof", "[serializedrepository]")
{
    TempDir dir;
    SerializedRepository repo(dir.path.string());
    auto safe = makeShot(1);
    auto grouped = makeShot(2);
    auto id = safe->shotResult->sid;
    grouped->shotResult->sid = id;
    auto device = makeTestDeviceID();
    for (auto& shot : {safe, grouped}) {
        auto m = std::make_shared<Measurement>(1., 1, device, GraphPathLabel{}, shot == safe ? "" : "omitted");
        m->setMeasurementResult(MixedValue(shot == safe ? 1 : 2));
        (*shot->shotResult->measurements)[device].push_back(m);
    }
    auto consistent = [&] {
        std::shared_ptr<ShotResult> read;
        if (!repo.getShotResult(id, read) || !read || !read->measurements) return false;
        const auto& values = read->measurements->at(device);
        if (values.size() != 1 || !values.front()) return false;
        return values.front()->data().getInt() == (read->verifiedXmlContext ? 1 : 2);
    };
    REQUIRE(repo.saveShot(id, safe));
    REQUIRE(consistent());
    REQUIRE(repo.saveShot(id, grouped));
    REQUIRE(consistent());

    std::barrier start(3);
    auto write = [&](auto shot) {
        start.arrive_and_wait();
        for (int i = 0; i < 40; ++i)
            if (!repo.saveShot(id, shot)) return false;
        return true;
    };
    auto first = std::async(std::launch::async, write, safe);
    auto second = std::async(std::launch::async, write, grouped);
    start.arrive_and_wait();
    for (int i = 0; i < 100; ++i) REQUIRE(consistent());
    REQUIRE(first.get());
    REQUIRE(second.get());
    REQUIRE(consistent());
    for (const auto& item : std::filesystem::recursive_directory_iterator(dir.path))
        CHECK_FALSE(item.path().filename().string().starts_with(".pending-"));
}
}
