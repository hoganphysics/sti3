#include "EventEngineManager.h"

#include <sti/engine/EngineID.h>
#include <sti/engine/EventEngineJob.h>
#include <sti/engine/ParseID.h>

#include "LocalEventEngine.h"
#include "LocalEventEngineScheduler.h"

#include <mutex>

using STI::Engine::EventEngineManager;
using STI::Engine::EventEngineJob;
using STI::Engine::ParseID;
using STI::Engine::EngineID;
using STI::Engine::LocalEventEngine;
using STI::Engine::LocalEventEngineScheduler;


EventEngineManager::EventEngineManager(const EngineID& engineID, 
                                        const std::shared_ptr<LocalEventEngine>& engine, 
                                        LocalEventEngineScheduler* scheduler)
: engineID(engineID), engine(engine), scheduler(scheduler), running(false), jobFinished(true)
{
}

EventEngineManager::~EventEngineManager()
{
    abortJob();
    
    if(jobThread.joinable()) {
        jobThread.join();
    }
}

bool EventEngineManager::getEngine(std::shared_ptr<LocalEventEngine>& eventEngine)
{
    eventEngine = engine;
    
    return (eventEngine != 0);
}

bool EventEngineManager::isParsed(const ParseID& parseID)
{
    if (jobRunning()) return false;

    return engine->isState(STI::Engine::EngineState::Parsed) 
            && engine->getLastParseID() == parseID;
}

const ParseID& EventEngineManager::getLastParseID()
{
    return engine->getLastParseID();
}

// bool EventEngineManager::submitJob(const std::shared_ptr<EventEngineJob>& job)
// {
//     std::thread threadToJoin;
//     std::unique_lock<std::mutex> writeLock(jobMutex);

//     if(running || job == 0) {
//         return false;
//     }

//     // if (job->getStatus() != STI::Engine::EngineJobStatus::New) {
//     //     return false;
//     // }

//     if (jobThread.joinable()) {
//         if (!jobFinished) {
//             return false;
//         }
//         threadToJoin = std::move(jobThread);
//     }

//     currentJob = job;
//     currentJob->markRunning(engineID);
//     running = true;
//     jobFinished = false;

//     jobThread = std::thread(&EventEngineManager::runJob, this);

//     writeLock.unlock();
//     if (threadToJoin.joinable()) {
//         threadToJoin.join();
//     }

//     return true;
// }

bool EventEngineManager::reserveJob(const std::shared_ptr<EventEngineJob>& job)
{
    std::lock_guard lock(jobMutex);
    if (running || stopping || clearing || !job) return false;

    currentJob = job;
    running = true;
    starting = true;
    cancelOnStart = false;
    return true;
}

void EventEngineManager::startJob()
{
    // Reservation makes cancellation visible while a custom markRunning
    // reenters the scheduler. Start the worker only after that call returns.
    if (jobThread.joinable()) jobThread.join();
    currentJob->markRunning(engineID);
    bool canceled;
    {
        std::lock_guard lock(jobMutex);
        starting = false;
        canceled = cancelOnStart;
    }
    if (canceled) currentJob->markCancelled();
    jobThread = std::thread(&EventEngineManager::runJob, this);
}

bool EventEngineManager::getJob(std::shared_ptr<EventEngineJob>& job)
{
    std::unique_lock<std::mutex> writeLock(jobMutex);
    
    if(currentJob != 0) {
        job = currentJob;
        return true;
    }
    return false;
}

bool EventEngineManager::jobRunning()
{
    std::unique_lock<std::mutex> writeLock(jobMutex);
    return running || stopping || clearing;
}

void EventEngineManager::abortJob(const std::shared_ptr<EventEngineJob>& expected)
{
    std::unique_lock lock(jobMutex);
    if (!running || stopping || (expected && expected != currentJob)) return;
    if (starting) {
        cancelOnStart = true;
        return;
    }
    auto job = currentJob;
    if (!job) return;
    stopping = true;
    lock.unlock();
    job->markCancelled();
    engine->stop();
    lock.lock();
    stopping = false;
    clearIfIdle(lock);
}

void EventEngineManager::runJob()
{
    if(currentJob == 0) {
        return;
    }

    switch(currentJob->getJobID().type) {
        case EventEngineJobType::Parse:
            scheduler->parseJob(currentJob);
            currentJob->setEventEngine(engine);
            engine->parse(*currentJob); 
        break;

        case EventEngineJobType::Play:
            currentJob->setEventEngine(engine);
            engine->play(*currentJob);  //reserve not needed because it's already handled by the queue system.  When play is called, engines should call upstreat with their reference; server then calls play when all have been received.
        break;
    }
   
    if (engine->jobCancelled() || currentJob->getStatus() == EngineJobStatus::Canceled) {
        if (currentJob->getJobID().type == EventEngineJobType::Parse) {
            scheduler->saveFailedSequenceParse(currentJob);
        }
        scheduler->jobCanceled(currentJob->getJobID());
    }
    else {
        scheduler->jobComplete(currentJob->getJobID());
    }

    // Release the previous shot before another submission can join this thread
    // under the scheduler lock. Its destructor may perform a scheduler lookup.
    std::shared_ptr<EventEngineJob> finished;
    {
        std::lock_guard lock(jobMutex);
        finished.swap(currentJob);
    }
    finished.reset();
    {
        std::unique_lock lock(jobMutex);
        running = false;
        clearIfIdle(lock);
    }

    // {
    //     std::unique_lock<std::mutex> writeLock(jobMutex);
    //     jobFinished = true;
    // }
}

void EventEngineManager::clearEngine()
{
    std::unique_lock lock(jobMutex);
    clearPending = true;
    clearIfIdle(lock);
}

void EventEngineManager::clearIfIdle(std::unique_lock<std::mutex>& lock)
{
    // A stop can change the engine state while playback, collection or save
    // still owns its buffers. The last worker or stop performs the clear.
    if (!clearPending || running || stopping || clearing) return;
    clearing = true;
    lock.unlock();
    engine->clear();
    lock.lock();
    clearPending = false;
    clearing = false;
}

void EventEngineManager::unloadEngine()
{
    if (engine != 0) {
        engine->unload();
    }
}

void EventEngineManager::handleParseMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& evt)
{
    if(jobRunning()) {
        engine->handleParseMessage(evt);
    }
}

void EventEngineManager::handlePlayReadyMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& evt)
{
    if(jobRunning()) {
        engine->handlePlayReadyMessage(evt);
    }
}

void EventEngineManager::handlePlayCompleteMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& evt)
{
    if(jobRunning()) {
        engine->handlePlayCompleteMessage(evt);
    }
}
