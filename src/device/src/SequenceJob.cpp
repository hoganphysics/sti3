#include <sti/engine/SequenceJob.h>

#include <sti/engine/Sequence.h>
#include <sti/engine/SequenceResult.h>
#include <sti/engine/EngineJobStatus.h>
#include <sti/engine/EventEngineJob.h>

using STI::Engine::SequenceJob;
using STI::Engine::SequenceProgress;
using STI::Engine::Sequence;
using STI::Engine::SequenceResult;
using STI::Engine::EngineJobStatus;
using STI::Engine::EventEngineJob;

#include <vector>
#include <set>
#include <memory>


SequenceJob::SequenceJob(const EngineJobID& jobID, const STI::Device::DeviceID& jobOwner,
    const std::shared_ptr<Sequence>& sequence, const std::shared_ptr<SequenceResult>& sequenceResult)
: jobID(jobID), jobOwner(jobOwner), jobStatus(EngineJobStatus::New), sequence(sequence), sequenceResult(sequenceResult)
{
    jobSubmitted = false;
    if (sequence && sequenceResult) {
        for (const auto& [index, entry] : sequence->sequenceTable) {
            sequenceResult->status.try_emplace(index, EngineJobStatus::New);
            sequenceResult->outcomes.try_emplace(index);
        }
    }
}

bool SequenceJob::accept(const EngineJobID& id)
{
    if (submissionsClosed || !isMemberOfSequence(id) || sequenceResult->finalized) return false;
    const auto& index = id.pid.sequenceEntryID.seqIndex;
    if (!sequence->sequenceTable.contains(index)) return false;
    auto& row = sequenceResult->outcomes[index];
    if (row.execution != SequenceExecution::Pending) return false;
    if (id.type == EventEngineJobType::Parse) {
        if (!parses.emplace(index, id.pid).second) return false;
    }
    else {
        auto parse = parses.find(index);
        if (parse == parses.end() || !(parse->second == id.pid) ||
            !sequenceResult->shots.emplace(index, id.sid).second) return false;
    }
    pending.insert(id);
    markJobSubmitted();
    return true;
}

void SequenceJob::recordSave(const ShotID& id, const SequenceOutcome& outcome)
{
    if (!pending.contains(EngineJobID(id))) return;
    auto& row = sequenceResult->outcomes.at(id.parseID.sequenceEntryID.seqIndex);
    if (row.save == SequenceSave::NotAttempted && row.saveReason.empty()) row = outcome;
}

void SequenceJob::settle(const EngineJobID& id, EngineJobStatus status, bool skipped)
{
    if (!pending.erase(id)) return;
    const auto& index = id.pid.sequenceEntryID.seqIndex;
    auto& row = sequenceResult->outcomes.at(index);
    const bool parse = id.type == EventEngineJobType::Parse;
    // A queued play can be withdrawn while its parser is still running.
    // Let that parser supply the outcome first, including any diagnostic.
    if (!parse && skipped && pending.contains(EngineJobID(id.pid))) return;
    if (parse && status == EngineJobStatus::Completed) {
        auto play = sequenceResult->shots.find(index);
        skipped = play != sequenceResult->shots.end() && !pending.contains(EngineJobID(play->second));
    }
    if (row.execution == SequenceExecution::Pending && (!parse || skipped || status == EngineJobStatus::Canceled)) {
        if (sequenceResult->canceled) {
            row.execution = SequenceExecution::Canceled;
            row.reason = "Sequence canceled";
        }
        else if (skipped) {
            row.execution = SequenceExecution::Skipped;
            row.reason = "Job canceled before execution";
        }
        else if (status == EngineJobStatus::Canceled) {
            row.execution = parse ? SequenceExecution::ParseFailed : SequenceExecution::PlayFailed;
            if (row.reason.empty()) row.reason = parse ? "Parse failed" : "Playback failed";
        }
        else {
            row.execution = SequenceExecution::Completed;
        }
    }
    if (row.execution != SequenceExecution::Pending) {
        markTerminal(index);
        if (row.save == SequenceSave::NotAttempted && row.saveReason.empty()) {
            row.saveReason = "No shot save attempted";
        }
    }
    if (submissionsClosed && pending.empty()) finishUnplayed();
}

void SequenceJob::markTerminal(const SequenceIndex& index)
{
    // A failed parse and its queued play may both settle the same row.
    auto& status = sequenceResult->status[index];
    if (status == EngineJobStatus::Completed || status == EngineJobStatus::Canceled) return;
    const auto& row = sequenceResult->outcomes.at(index);
    status = row.execution == SequenceExecution::Completed
        ? EngineJobStatus::Completed : EngineJobStatus::Canceled;
    ++finished;
    if (analysis.empty()) return; // Future declarations get the count without replay.
    SequenceProgress event{jobID.seqid, {}, index, {}, row.execution, row.save, finished, {}};
    if (auto shot = sequenceResult->shots.find(index); shot != sequenceResult->shots.end())
        event.shotID = shot->second;
    if (sequence->type == SequenceType::Closed) event.total = sequence->sequenceTable.size();
    progress.push_back(std::move(event));
}

std::vector<SequenceProgress> SequenceJob::takeProgress()
{
    std::vector<SequenceProgress> events;
    events.swap(progress);
    return events;
}

void SequenceJob::finishUnplayed()
{
    for (auto& [index, row] : sequenceResult->outcomes) {
        if (row.execution != SequenceExecution::Pending) continue;
        row.execution = sequenceResult->canceled ? SequenceExecution::Canceled : SequenceExecution::Skipped;
        row.reason = sequenceResult->canceled ? "Sequence canceled" : "Closed without playback";
        row.saveReason = "No shot save attempted";
        markTerminal(index);
    }
}

bool SequenceJob::allShotsDone() const
{
    if (!pending.empty()) return false;
    for (const auto& [index, entry] : sequence->sequenceTable) {
        auto it = sequenceResult->status.find(index);
        if (it == sequenceResult->status.end() ||
            (it->second != EngineJobStatus::Completed && it->second != EngineJobStatus::Canceled)) return false;
    }
    return true;
}

bool SequenceJob::finalize()
{
    if (!sequenceResult || sequenceResult->finalized ||
        sequence->type != SequenceType::Closed || !allShotsDone()) return false;
    sequenceResult->finalizedAt = std::chrono::steady_clock::now();
    sequenceResult->finalized = true;
    submissionsClosed = true;
    jobStatus = sequenceResult->canceled ? EngineJobStatus::Canceled : EngineJobStatus::Completed;
    return true;
}

EngineJobStatus SequenceJob::getJobStatus()
{
    return sequenceResult ? jobStatus : EngineJobStatus::NotFound;
}

bool SequenceJob::isDone()
{
    return sequenceResult && sequenceResult->finalized;
}

void SequenceJob::close()
{
    if (isDone()) return;
    submissionsClosed = true;
    sequence->type = SequenceType::Closed;
    if (pending.empty()) finishUnplayed();
}

void SequenceJob::cancel()
{
    if (isDone() || sequenceResult->canceled) return;
    sequenceResult->canceled = true;
    close();
}

bool SequenceJob::hasPriority(const std::set<EngineJobID>& jobsIDs)
{
    (void)jobsIDs;
    return hasSubmittedJobs();
}

bool SequenceJob::isMemberOfSequence(const EngineJobID& jid)
{
    if (jid.type == EventEngineJobType::Parse && jid.pid.shotType == ShotType::SequenceEntry) {
        return jid.pid.sequenceEntryID.seqID == jobID.seqid;
    }

    if (jid.type == EventEngineJobType::Play && jid.sid.parseID.shotType == ShotType::SequenceEntry) {
        return jid.sid.parseID.sequenceEntryID.seqID == jobID.seqid;
    }

    return false;
}

void SequenceJob::markJobSubmitted()
{
    jobSubmitted = true;
}

bool SequenceJob::hasSubmittedJobs() const
{
    return jobSubmitted;
}

void SequenceJob::filter(const std::set<EngineJobID>& queued, std::set<EngineJobID>& filtered)
{
    filtered.clear();

    for (const auto& jid : queued) {
        if (isMemberOfSequence(jid))
        {
            filtered.insert(jid);
        }
    }

}
