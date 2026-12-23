#include <sti/extern/cereal/archives/xml.hpp>
#include <sstream>
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <sti/engine/SequenceJob.h>
#include <sti/engine/SequenceResult.h>
#include <sti/utils/BinaryData.h>

using namespace STI::Engine;

TEST_CASE("SequenceJob joins out-of-order plays and saves by repeat and freezes once", "[sequencejob][sequence]")
{
    const EngineJobSourceID source;
    const auto id = SequenceID::generateUniqueID(source);
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    const SequenceIndex first(0, 0), second(0, 1);
    plan->addEntry(first, {});
    plan->addEntry(second, {});
    auto result = std::make_shared<SequenceResult>(id, plan);
    SequenceJob job(EngineJobID(id), {}, plan, result);
    const auto parse = ParseID::generateUniqueID(source, SequenceEntryID(id, first));
    const auto repeat = ParseID::generateUniqueID(source, SequenceEntryID(id, second));
    const auto a = ShotID::generateUniqueID(parse, source);
    const auto b = ShotID::generateUniqueID(repeat, source);
    REQUIRE(job.accept(parse));
    REQUIRE(job.accept(repeat));
    REQUIRE(job.accept(a));
    REQUIRE(job.accept(b));
    CHECK_FALSE(job.accept(a));
    job.settle(parse, EngineJobStatus::Completed);
    job.settle(repeat, EngineJobStatus::Completed);
    job.recordSave(b, {SequenceExecution::Completed, SequenceSave::Partial, {}, "Missing dependency"});
    job.settle(b, EngineJobStatus::Completed);
    job.settle(b, EngineJobStatus::Canceled);
    job.close();
    CHECK_FALSE(job.finalize());
    job.recordSave(a, {SequenceExecution::Completed, SequenceSave::Failed, {}, "Write failed"});
    job.recordSave(a, {SequenceExecution::Completed, SequenceSave::Saved});
    CHECK_FALSE(job.finalize());
    job.settle(a, EngineJobStatus::Completed);
    REQUIRE(job.finalize());
    job.cancel();
    job.settle(a, EngineJobStatus::Canceled);
    CHECK_FALSE(job.finalize());
    CHECK_FALSE(result->canceled);
    REQUIRE(result->outcomes.size() == 2);
    CHECK(result->outcomes.begin()->first == first);
    CHECK(result->outcomes.at(first).save == SequenceSave::Failed);
    CHECK(result->outcomes.at(first).saveReason == "Write failed");
    CHECK(result->outcomes.at(second).save == SequenceSave::Partial);
    CHECK(result->shots.at(second) == b);
}

TEST_CASE("SequenceJob counts terminal rows once in completion order", "[sequencejob][progress]")
{
    const EngineJobSourceID source;
    const auto id = SequenceID::generateUniqueID(source);
    auto plan = std::make_shared<Sequence>(SequenceType::Open);
    const SequenceIndex first(0, 0), second(0, 1), third(1, 1);
    for (auto index : {first, second, third}) plan->addEntry(index, {});
    auto result = std::make_shared<SequenceResult>(id, plan);
    SequenceJob job(EngineJobID(id), {}, plan, result);
    const auto parse = ParseID::generateUniqueID(source, SequenceEntryID(id, first));
    const auto repeat = ParseID::generateUniqueID(source, SequenceEntryID(id, second));
    const auto play = ShotID::generateUniqueID(parse, source);
    const auto queued = ShotID::generateUniqueID(repeat, source);
    REQUIRE(job.accept(parse));
    REQUIRE(job.accept(play));
    REQUIRE(job.accept(repeat));
    REQUIRE(job.accept(queued));
    job.settle(parse, EngineJobStatus::Completed);
    job.analysis.push_back({{}, "sequence-1", "timing", {}});
    CHECK(job.takeProgress().empty());
    job.settle(repeat, EngineJobStatus::Canceled);
    job.settle(queued, EngineJobStatus::Canceled, true);
    job.recordSave(play, {SequenceExecution::Completed, SequenceSave::Partial});
    auto events = job.takeProgress();
    REQUIRE(events.size() == 1);
    CHECK(events.front().index == second);
    CHECK(events.front().finished == 1);
    CHECK_FALSE(events.front().total);
    CHECK(events.front().entryStatus == SequenceExecution::ParseFailed);
    CHECK(events.front().saveStatus == SequenceSave::NotAttempted);

    job.settle(play, EngineJobStatus::Completed);
    job.settle(play, EngineJobStatus::Canceled);
    job.cancel();
    job.cancel();
    events = job.takeProgress();
    REQUIRE(events.size() == 2);
    CHECK(events[0].index == first);
    CHECK(events[0].shotID == play);
    CHECK(events[0].finished == 2);
    CHECK_FALSE(events[0].total);
    CHECK(events[0].saveStatus == SequenceSave::Partial);
    CHECK(events[1].index == third);
    CHECK_FALSE(events[1].shotID);
    CHECK(events[1].finished == 3);
    CHECK(events[1].total == 3);
    CHECK(events[1].entryStatus == SequenceExecution::Canceled);
    CHECK(job.takeProgress().empty());
}

TEST_CASE("SequenceJob retains failed parses even when a play was queued", "[sequencejob][sequence]")
{
    const EngineJobSourceID source;
    const auto id = SequenceID::generateUniqueID(source);
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    const SequenceIndex index(0, 0);
    plan->addEntry(index, {});
    auto result = std::make_shared<SequenceResult>(id, plan);
    SequenceJob job(EngineJobID(id), {}, plan, result);
    auto parse = ParseID::generateUniqueID(source, SequenceEntryID(id, index));
    auto play = ShotID::generateUniqueID(parse, source);
    REQUIRE(job.accept(parse));
    REQUIRE(job.accept(play));
    SECTION("parser returns first") {
        job.settle(parse, EngineJobStatus::Canceled);
        CHECK_FALSE(job.finalize());
        job.settle(play, EngineJobStatus::Canceled, true);
    }
    SECTION("queued play is canceled first") {
        job.settle(play, EngineJobStatus::Canceled, true);
        CHECK_FALSE(job.finalize());
        job.settle(parse, EngineJobStatus::Canceled);
    }
    SECTION("successful parse after queued play cancellation") {
        job.settle(play, EngineJobStatus::Canceled, true);
        CHECK_FALSE(job.finalize());
        job.settle(parse, EngineJobStatus::Completed);
        REQUIRE(job.finalize());
        CHECK(result->outcomes.at(index).execution == SequenceExecution::Skipped);
        return;
    }
    REQUIRE(job.finalize());
    CHECK(result->outcomes.at(index).execution == SequenceExecution::ParseFailed);
    CHECK(result->outcomes.at(index).save == SequenceSave::NotAttempted);
    CHECK(result->outcomes.at(index).reason == "Parse failed");
}

TEST_CASE("SequenceJob settlement preserves running play outcomes", "[sequencejob][sequence]")
{
    const EngineJobSourceID source;
    const auto id = SequenceID::generateUniqueID(source);
    auto plan = std::make_shared<Sequence>();
    auto result = std::make_shared<SequenceResult>(id, plan);
    SequenceJob job(EngineJobID(id), {}, plan, result);
    auto index = result->append(EngineJobStatus::New);
    auto next = result->append(EngineJobStatus::New);
    CHECK(index == SequenceIndex(0, 0));
    CHECK(next == SequenceIndex(1, 0));
    auto parse = ParseID::generateUniqueID(source, SequenceEntryID(id, index));
    auto play = ShotID::generateUniqueID(parse, source);
    REQUIRE(job.accept(parse));
    job.settle(parse, EngineJobStatus::Completed);
    REQUIRE(job.accept(play));
    SECTION("a failed play with no report remains a failure") {
        job.settle(play, EngineJobStatus::Canceled);
        job.close();
        REQUIRE(job.finalize());
        CHECK(result->outcomes.at(index).execution == SequenceExecution::PlayFailed);
        CHECK(result->outcomes.at(index).save == SequenceSave::NotAttempted);
        return;
    }
    SECTION("a saved playback error survives cancellation") {
        job.recordSave(play, {SequenceExecution::PlayFailed, SequenceSave::Saved, "Trigger failed"});
        job.cancel();
        job.settle(play, EngineJobStatus::Canceled);
        REQUIRE(job.finalize());
        CHECK(result->outcomes.at(index).execution == SequenceExecution::PlayFailed);
        CHECK(result->outcomes.at(index).reason == "Trigger failed");
        CHECK(result->outcomes.at(index).save == SequenceSave::Saved);
        return;
    }
    SECTION("a stopped play can still save") {
        job.cancel();
        CHECK_FALSE(job.finalize());
        job.recordSave(play, {SequenceExecution::Canceled, SequenceSave::Saved, "Stopped"});
        job.settle(play, EngineJobStatus::Canceled);
        REQUIRE(job.finalize());
        CHECK(result->canceled);
        CHECK(result->outcomes.at(index).save == SequenceSave::Saved);
        CHECK(result->outcomes.at(next).execution == SequenceExecution::Canceled);
        CHECK_FALSE(result->shots.contains(next));
    }
}

TEST_CASE("Open sequence append retains local binary bytes and dimensions", "[sequencejob][sequence]")
{
    SequenceResult result;
    auto data = std::make_shared<STI::Utils::BinaryData>();
    data->allocate<unsigned short>(2)[0] = 123;
    auto index = result.append(EngineJobStatus::New,
        {ParsedVar("mask", nullptr, STI::Utils::MixedValue(data), {}, {})});
    data->clear();
    const auto& vars = result.sequence->sequenceTable.at(index).overwritten;
    REQUIRE(vars.size() == 1);
    auto saved = vars.begin()->value.getBinary();
    REQUIRE(saved);
    CHECK(saved->length() == 2);
    CHECK(saved->wordsize() == sizeof(unsigned short));
    CHECK(saved->hasLocalData());
}

TEST_CASE("SequenceJob waits for every mixed job in all legal settlement orders", "[sequencejob][sequence]")
{
    const EngineJobSourceID source;
    const auto id = SequenceID::generateUniqueID(source);
    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    const auto parse = [&](int index) {
        const SequenceIndex row(index, 0);
        plan->addEntry(row, {});
        return ParseID::generateUniqueID(source, SequenceEntryID(id, row));
    };
    const auto p0 = parse(0);
    const auto p1 = parse(1);
    const auto s1 = ShotID::generateUniqueID(p1, source);
    const auto p2 = parse(2);
    const auto s0 = ShotID::generateUniqueID(p0, source);
    const auto s2 = ShotID::generateUniqueID(p2, source);
    const std::array<EngineJobID, 6> jobs{p0, p1, s1, p2, s0, s2};
    std::array<int, 6> order{0, 1, 2, 3, 4, 5};
    int tested = 0;
    do {
        const auto position = [&](int n) { return std::find(order.begin(), order.end(), n); };
        if (position(0) > position(4) || position(1) > position(2) || position(3) > position(5)) continue;
        CAPTURE(order);
        auto result = std::make_shared<SequenceResult>(id, plan);
        SequenceJob job(EngineJobID(id), {}, plan, result);
        for (const auto& entry : jobs) REQUIRE(job.accept(entry));
        job.close();
        for (int n : order) {
            const auto& entry = jobs[n];
            REQUIRE_FALSE(job.finalize());
            if (entry.type == EventEngineJobType::Play) {
                job.recordSave(entry.sid, {SequenceExecution::Completed, SequenceSave::Saved});
                REQUIRE_FALSE(job.finalize());
            }
            job.settle(entry, EngineJobStatus::Completed);
        }
        REQUIRE(job.finalize());
        CHECK_FALSE(job.finalize());
        REQUIRE(result->outcomes.size() == 3);
        for (const auto& [index, row] : result->outcomes) {
            CHECK(row.execution == SequenceExecution::Completed);
            CHECK(row.save == SequenceSave::Saved);
        }
        ++tested;
    } while (std::next_permutation(order.begin(), order.end()));
    CHECK(tested == 90);
}

TEST_CASE("Sequence XML preserves extra repeats without expanding the plan", "[sequencejob][sequence]")
{
    for (unsigned extra : {0u, 1u}) {
        Sequence plan(SequenceType::Closed);
        CHECK(plan.repeats == 0);
        plan.addEntry(SequenceIndex(0, 0), {});
        plan.repeats = extra;
        std::stringstream xml;
        { cereal::XMLOutputArchive out(xml); out(plan); }
        Sequence restored;
        restored.repeats = 2;
        { cereal::XMLInputArchive in(xml); in(restored); }
        CHECK(restored.repeats == extra);
        REQUIRE(restored.sequenceTable.size() == 1);
        CHECK(restored.sequenceTable.contains(SequenceIndex(0, 0)));
    }
}
