#include "LocalJobAttempt.h"

#include <sti/device/DeviceID.h>
#include <sti/engine/EngineID.h>
#include <sti/engine/EngineJobID.h>
#include <sti/engine/EngineParsingMessage.h>
#include <sti/engine/EnginePlayingMessage.h>
#include <sti/engine/EventEngineJob.h>
#include <sti/engine/ParseID.h>
#include <sti/engine/RawEvent.h>

#include "EventEngineDependencyTree.h"
#include <sti/engine/Shot.h>

#include <set>
#include <memory>

using STI::Device::DeviceID;

using STI::Engine::EventEngineJob;
using STI::Engine::LocalEventEngineJob;
using STI::Engine::EngineJobID;
using STI::Engine::ParseID;
using STI::Engine::Shot;
using STI::Engine::EventEngineDependencyTree;
using STI::Engine::EventEngineJobType;
using STI::Engine::EngineID;
using STI::Engine::EngineParsingMessage;
using STI::Engine::ParsingMessageType;
using STI::Engine::EngineJobStatus;
using STI::Engine::EnginePlayingMessage;
using STI::Engine::PlayingMessageType;


void LocalEventEngineJob::Attempt::record(const std::string& reason, Cause cause)
{
    std::lock_guard lock(mutex);
    if (first.cause == Cause::Pending) first = {cause, reason};
}

LocalEventEngineJob::Attempt::Decision LocalEventEngineJob::Attempt::decision() const
{
    std::lock_guard lock(mutex);
    return first;
}

void LocalEventEngineJob::Attempt::recordTargetSaveFailure(const std::string& reason)
{
    std::lock_guard lock(mutex);
    if (saveError.empty()) saveError = reason;
}

std::string LocalEventEngineJob::Attempt::targetSaveFailure() const
{
    std::lock_guard lock(mutex);
    return saveError;
}

void LocalEventEngineJob::recordParseErrors(const std::vector<EngineParsingMessage>& messages)
{
    if (!attempt) return;
    for (const auto& message : messages) {
        if (message.getType() != ParsingMessageType::Error) continue;
        attempt->record(message.getName());
        break;
    }
}

LocalEventEngineJob::LocalEventEngineJob(const ParseID& parseID, 
                                         const std::shared_ptr<Shot>& shot,
                                         const STI::Device::DeviceID& owner)
: LocalEventEngineJob(EngineJobID(parseID), shot, owner)
{
}


LocalEventEngineJob::LocalEventEngineJob(const EngineJobID& id, 
                                         const std::shared_ptr<Shot>& shot, 
                                         const DeviceID& owner)
: jobID(id), shot_(shot), jobOwner(owner)
{
    std::unique_lock< std::mutex > writeLock(jobMutex);
    status = EngineJobStatus::New;
    if (id.pid.shotType == STI::Engine::ShotType::SequenceEntry)
        attempt = std::make_shared<Attempt>();
}
                   

EngineJobID LocalEventEngineJob::getJobID() const
{
    std::unique_lock< std::mutex > writeLock(jobMutex);
    return jobID;
}

STI::Device::DeviceID LocalEventEngineJob::getJobOwner() const
{
    return jobOwner;
}

EngineJobStatus LocalEventEngineJob::getStatus() const
{
    std::unique_lock< std::mutex > writeLock(jobMutex);
    return status;
}

void LocalEventEngineJob::setStatus(const EngineJobStatus& jobStatus)
{
    std::unique_lock< std::mutex > writeLock(jobMutex);
    status = jobStatus;
}

void LocalEventEngineJob::markRunning(const EngineID& id)
{
    std::unique_lock< std::mutex > writeLock(jobMutex);
    status = EngineJobStatus::Running;
    engineID = id;
}

void LocalEventEngineJob::markComplete()
{
    std::unique_lock< std::mutex > writeLock(jobMutex);
    status = EngineJobStatus::Completed;
}


void LocalEventEngineJob::markCancelled()
{
     std::unique_lock< std::mutex > writeLock(jobMutex);
     status = EngineJobStatus::Canceled;
}

void LocalEventEngineJob::markArchived()
{
     std::unique_lock< std::mutex > writeLock(jobMutex);
     status = EngineJobStatus::Archived;
}

void LocalEventEngineJob::attachSubjob(const std::shared_ptr<EventEngineJob>& job)
{
    //store job references for owned devices
    //This is needed so remote owned devices have a servant.
    attachedJobs.push_back(job);
}

bool LocalEventEngineJob::getShot(std::shared_ptr<Shot>& shot) const
{
    shot = shot_;

    return (shot != 0);
}

bool LocalEventEngineJob::getDependencies(std::shared_ptr<EventEngineDependencyTree>& tree) const
{
    tree = dependencies;

    return (tree != 0);
}

std::set<STI::Device::DeviceID> LocalEventEngineJob::getMissingTargetIDs() const
{
    return missingTargetIDs;
}

void LocalEventEngineJob::setDependencies(const std::shared_ptr<EventEngineDependencyTree>& tree)
{
    dependencies = tree;
}
void LocalEventEngineJob::setMissingTargets(const std::set<STI::Device::DeviceID>& missingTargets)
{
    missingTargetIDs = missingTargets;
}

void LocalEventEngineJob::addMessages(const std::vector<EngineParsingMessage>& messages)
{
    recordParseErrors(messages);
    parsingMessages.insert(parsingMessages.end(), messages.begin(), messages.end());
}

EngineParsingMessage& LocalEventEngineJob::addMessage(const EngineParsingMessage& message)
{
    if (attempt && message.getType() == ParsingMessageType::Error)
        attempt->record(message.getName());
    parsingMessages.push_back(message);
    return parsingMessages.back();
}

EngineParsingMessage& LocalEventEngineJob::addMessage(const ParsingMessageType& type, unsigned id, const std::string& name)
{
    return addMessage(EngineParsingMessage(jobOwner, type, id, name));
}

void LocalEventEngineJob::addPlayMessages(const std::vector<EnginePlayingMessage>& messages)
{
    if (attempt) {
        for (const auto& message : messages) {
            if (message.getType() != PlayingMessageType::Error) continue;
            attempt->record(message.getName());
            break;
        }
    }
    playingMessages.insert(playingMessages.end(), messages.begin(), messages.end());
}

EnginePlayingMessage& LocalEventEngineJob::addPlayMessage(const EnginePlayingMessage& message)
{
    playingMessages.push_back(message);
    return playingMessages.back();
}

EnginePlayingMessage& LocalEventEngineJob::addPlayMessage(const PlayingMessageType& type, unsigned id, const std::string& name)
{
    playingMessages.emplace_back(jobOwner, type, id, name);
    return playingMessages.back();
}
