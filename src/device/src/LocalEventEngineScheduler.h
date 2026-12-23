#ifndef STI_ENGINE_LOCALEVENTENGINESCHEDULER_H
#define STI_ENGINE_LOCALEVENTENGINESCHEDULER_H

#include <sti/LocalDevice.h>

#include <sti/device/Device.h>
#include <sti/device/DeviceTrace.h>
#include <sti/device/DeviceMessage.h>
#include <sti/device/DeviceMessageListener.h>

#include <sti/engine/EngineID.h>
#include <sti/engine/EngineJobID.h>
#include <sti/engine/EngineJobStatus.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/ParseID.h>
#include <sti/engine/ShotID.h>
#include <sti/engine/SequenceResult.h>

#include <sti/utils/SynchronizedMap.h>

#include "MessageGenerator.h"
#include <sti/engine/Shot.h>
#include "utils/OrderedBufferMap.h"
#include <sti/utils/VirtualFileServer.h>

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <string>
#include <vector>

/*
Implements prioritized parallel distributed scheduling:
- Prioritized: Each job has an absolute priority rank and jobs proceed in order.
- Parallel: Multiple jobs can be run in parallel, depending on overlap restrictions of the specific jobs.
- Distributed: Jobs are run synchronously across the network, without global network information (only local knowledge at each node).
- Scheduling: Jobs (play/parse) are added to a queue and run when required resources are available, based on priority.
*/

    // Rules:
    // 1) Each engine can only do one thing at a time.
    // 2) Only one engine can play at a time.
    // 3) An engine must be parsed with the correct ID before it can play that ID.
    //      3b) If an ID is not parsed, it cannot be played.
    // (with the exception of async engine... TBD)

    /*
    Wait until refresh. Wake with (event complete on any thread; add event; cancel event;). On wake:
    - If playing, wait.
    - If 
    
    */

namespace STI
{
namespace Utils
{
class Configuration;
}

namespace Engine
{

namespace detail
{
inline bool earlierSequenceEntry(const EngineJobID& lhs, const EngineJobID& rhs)
{
    const auto submitted = [](const EngineJobID& entry) {
        return entry.type == EventEngineJobType::Play
            ? entry.sid.submissionTime : entry.pid.parseTimestamp;
    };
    const auto a = submitted(lhs);
    const auto b = submitted(rhs);
    return a == b ? lhs < rhs : a < b;
}
}

class LocalEventEngineDependencyParser;
class EventEngineFactory;
class EventEngineJob;
class EventEngineManager;
class LocalEventEngine;
class EventEngineDependencyTree;
class PostProcessRequest;
class ParseID;
class Shot;
class ShotResult;
class LocalEventEngineJob;
class SequenceJob;
class SequenceInputs;
struct SequenceOutcome;
class EngineConflictPolicy;

enum class SequenceSchedulingMode { Normal, Interleaved };


class LocalEventEngineScheduler : public EventEngineScheduler,
                                  public STI::Device::MessageGenerator
{
public:
    
    LocalEventEngineScheduler(STI::Device::LocalDevice* localDevice, 
                                const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory,
                                const std::shared_ptr<STI::Device::DeviceMessageDispatcher>& dispatcher,
                                const std::shared_ptr<STI::Device::PersistenceManager>& persistenceManager,
                                const STI::Utils::Configuration& config);
    LocalEventEngineScheduler(STI::Device::LocalDevice* localDevice,
                                const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory,
                                const std::shared_ptr<STI::Device::DeviceMessageDispatcher>& dispatcher,
                                const std::shared_ptr<STI::Device::PersistenceManager>& persistenceManager);
    ~LocalEventEngineScheduler();

    ParseJobStatus parse(const std::shared_ptr<Shot>& shot);        //local; add event to queue
    ParseJobStatus parse(const std::shared_ptr<Shot>& shot, const SequenceEntryID& sequenceEntryID);
    ParseJobStatus parse(const std::shared_ptr<Shot>& shot, const SequenceID& sequenceID);

    PlayJobStatus play(const ParseID& parseID, const EngineJobSourceID& source);

    AddSequenceStatus addSequence(const std::shared_ptr<Sequence>& sequence, const EngineJobSourceID& source);
    void closeSequence(const SequenceID& seqid);
    void cancelSequence(const SequenceID& seqid);

    EngineJobStatus getStatus(const ParseID& pid);
    EngineJobStatus getStatus(const ShotID& sid);
    EngineJobStatus getStatus(const SequenceID& seqID);

    bool getDependencyParser(std::shared_ptr<EventEngineDependencyParser>& dependencyParser);

    bool getJob(const EngineJobID& id, std::shared_ptr<EventEngineJob>& job) const;
    void waitForSettlement(const EngineJobID& id) const;
    void addJob(const std::shared_ptr<EventEngineJob>& newJob);

    bool needsLocalSnapshot(const std::vector<PostProcessRequest>& requests) const;
    std::vector<STI::Engine::PostProcessAdmission> distributePostProcessing(const std::vector<PostProcessRequest>& requests,
                                  const std::shared_ptr<EventEngineDependencyTree>& tree,
                                  const ShotID& shotID, const STI::Device::DeviceID& jobOwnerID) override;

    void cancelJob(const EngineJobID& jobID);
    void recordSequenceSave(const ShotID& id, const SequenceOutcome& outcome);
    void jobCanceled(const EngineJobID& jobID);
    void jobComplete(const EngineJobID& jobID);
    void saveFailedSequenceParse(const std::shared_ptr<EventEngineJob>& job);
    void cancelAll();
    void stopAll();
    void clearAll();

    std::set<EngineJobID> getJobIDs(const EventEngineJobList& jobListType) const;
    std::vector<std::shared_ptr<EventEngineJob>> getJobs(const EventEngineJobList& jobListType) const;

    std::shared_ptr<Shot> createShot(const ShotConfig& shotConfig, const std::shared_ptr<STI::Engine::RawEventGroup>& eventGroup);

    void setEngineFactory(const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory);
 
    void addEngine(const EngineID& engineID, DeviceEventParser* deviceParser, EngineTriggerTarget* triggerTarget);

    void getEngineIDs(std::set<EngineID>& engineIDs) const;
    EngineState getEngineState(const EngineID& engineID) const;

    void clearEngine(const EngineID& engineID);
    void stopEngine(const EngineID& engineID);

    void getEngineStates(std::map<EngineID, EngineState>& engineStates) const;

    void setEngineConflictPolicy(const std::shared_ptr<EngineConflictPolicy>& policy);
    void setSequenceSchedulingMode(SequenceSchedulingMode mode);
    SequenceSchedulingMode getSequenceSchedulingMode() const;

    static std::string sequenceSchedulingModeToString(SequenceSchedulingMode mode);
    static bool parseSequenceSchedulingMode(const std::string& value, SequenceSchedulingMode& mode);

    bool getParseResult(const ParseID& parseID, std::shared_ptr<ParseResult>& parseResult) const;
    bool getShotResult(const ShotID& shotID, std::shared_ptr<ShotResult>& shotResult) const;
    bool getLastParseResult(const EngineID& engineID, std::shared_ptr<ParseResult>& parseResult) const;
    bool getLastShotResult(const EngineID& engineID, std::shared_ptr<ShotResult>& shotResult) const;

    std::shared_ptr<STI::Device::DeviceMessageListener<STI::Device::EngineSchedulerMessage>> getMessageListener() const
    {
        return engineSchedulerMessageListenerDelegate;
    }

    //reserve is only called on other devices.  The main device just calls engine->parse when job is activated.  Inside the main engine, the 
    //device references are used to call schedulder->reserveParse on all owned devices.  Callback messages are directed to the main device engine.
    //Callbacks contain engine references for all top level (owned) devices. When all are reserved, the main engine calls engine->parse on all devices.    
//    void reserveParse(const ParseID& parseID, ParseTree tree);          //local, when ready; create global dependency graph, reserve parse on all dependents
//    void reservePlay(ShotID shotID);       //just waits for engine reservations down the chain, then calls engine->play
    
    void parseJob(const std::shared_ptr<EventEngineJob>& job);

    static void definePlayMessageIDs();
    static const std::map<std::string, unsigned>& getPlayMessageIDs();

private:

    static std::map<std::string, unsigned> playMessageIDs;

    void addSequenceJob(const std::shared_ptr<SequenceJob>& job);
    void refreshSequenceJobs(const std::set<EngineJobID>& queuedJobIDs);
    struct ShotMetadata {
        ShotConfig config;
        std::set<ParsedVar> overrides;
        bool parseWithdrawn = false;
        STI::Device::DeviceID owner;
        EngineID engine;
        EngineJobStatus status = EngineJobStatus::New;
        EngineParsingMessageCount parsing;
        EnginePlayingMessageCount playing;
        std::vector<SequenceAnalysis> declarations;
        AnalysisCursor admission;
    };
    static ShotMetadata readMetadata(const std::shared_ptr<Shot>& shot);
    void enqueueJob(const EngineJobID& id, const std::shared_ptr<EventEngineJob>& job, ShotMetadata metadata);
    void completeJob(const EngineJobID& id, const std::shared_ptr<EventEngineJob>& job,
                     EngineJobStatus status, bool skipped);
    void queueJobUpdate(const EngineJobID& id, EventEngineJobList list, EngineJobStatus status);
    std::map<EngineJobID, ShotMetadata> jobMetadata;
    ParseJobStatus submitEntry(const std::shared_ptr<Shot>& shot, SequenceEntryID entry, bool append);
    // Capture transitions under jobMutex. Only assignJobs drains this FIFO,
    // with the lock released for synchronous dispatcher callbacks.
    struct PendingUpdate {
        std::shared_ptr<STI::Device::EngineJobUpdateDeviceMessage> message;
        // An eviction may release the last reference to a user-defined shot.
        std::shared_ptr<EventEngineJob> terminalJob;
        std::shared_ptr<SequenceJob> retiredSequence;
        std::shared_ptr<SequenceResult> retiredLiveResult;
        std::shared_ptr<SequenceJob> finalized;
        std::shared_ptr<SequenceInputs> inputs;
        std::vector<SequenceProgress> progress;
        std::vector<SequenceInvocation> recipients;
        AnalysisCursor admission;
    };
    std::list<PendingUpdate> pendingUpdates;
    bool getSequenceIDForJob(const EngineJobID& jobID, SequenceID& seqid) const;
    bool getActiveSequenceJob(const SequenceID& seqid, std::shared_ptr<SequenceJob>& job) const;
    bool getSequenceJob(const SequenceID& seqid, std::shared_ptr<SequenceJob>& job) const;
    bool getSequenceJobForQueuedJob(const EngineJobID& queuedJobID, std::shared_ptr<SequenceJob>& job) const;
    void promoteSequenceJob(const std::shared_ptr<SequenceJob>& job);
    // Final notifications may drain during teardown. Do not dereference
    // the non-owning device pointer from the pending update queue.
    std::once_flag analysisInitialized;
    std::weak_ptr<STI::Device::PostProcessingManager> analysisOrigin;
    std::weak_ptr<STI::Device::DeviceCollection> analysisDevices;
    void resolveAnalysis(std::vector<SequenceAnalysis>& requests) const;
    void dispatchAnalysis(const PendingUpdate& update);
    void completeSequenceJob(const std::shared_ptr<SequenceJob>& job);
    void updateSequenceJobStatus(const EngineJobID& jobID, EngineJobStatus status, bool skipped = false);


    // void play(const ShotID& shotID, const std::shared_ptr<Shot>& shot);
    void stop();

    void findEventTargets(const std::shared_ptr<STI::Engine::RawEventGroup>& eventGroup, std::set<STI::Device::DeviceID>& eventTargets);
    void findPostProcessTargets(const std::shared_ptr<STI::Engine::RawEventGroup>& eventGroup, std::set<STI::Device::DeviceID>& ppTargets);
    void transferTimingFiles(StackTraceData& stackTraceData, STI::Utils::FileServer& remoteFileSever, STI::Utils::VirtualFileServer& targetFileServer);
   
    enum class Assignment { NoChange, Refresh };
    void assignJobs();
    Assignment assignPlayJobs(std::unique_lock<std::mutex>& jobLock, const std::set<EngineJobID>& queuedJobIDs, std::set<EngineID>& freeEngines);
    Assignment assignParseJobs(std::unique_lock<std::mutex>& jobLock, const std::set<EngineJobID>& queuedJobIDs, std::set<EngineID>& freeEngines);

    Assignment assignJob(std::unique_lock<std::mutex>& jobLock, const EngineJobID& jobID, const EngineID& engineID);
    void finishJob(const EngineJobID& key, EngineJobStatus status);
    void _cancelJob(const EngineJobID& jobID);
    bool isCanceledJob(const STI::Engine::ParseID& parseID);
    bool satisfiesConflictPolicy(const EngineConflictPolicy& policy, const std::shared_ptr<EventEngineJob>& runningJob, const EventEngineJobType& newJobType, const EngineID& engineID);
    void unloadEngines(const EngineConflictPolicy& policy, const EventEngineJobType& type, const EngineID& engineID);

    bool findJob(const ParseID& parseID, std::shared_ptr<EventEngineJob>& job) const;
    bool findJob(const ShotID& shotID, std::shared_ptr<EventEngineJob>& job) const;

    bool findOldestParsedEngine(std::set<EngineID>& freeEngines, EngineID& engineID);
    bool findParsedEngine(const STI::Engine::ParseID& parseID, std::set<EngineID>& freeEngines, EngineID& engineID);
    bool findRunningEngine(const ShotID& shotID, std::shared_ptr<LocalEventEngine>& engine) const;
    bool findCompletedEngine(const ShotID& shotID, std::shared_ptr<LocalEventEngine>& engine) const;
    
    int getTargetPool(const EngineJobID& jobID);
    bool getParsedEngine(const ParseID& parseID, std::shared_ptr<LocalEventEngine>& engine) const;
    bool getManager(const EngineJobID& jobID, std::shared_ptr<EventEngineManager>& manager) const;


    void handleMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& mess);

    STI::Device::DeviceID localDeviceID;
    STI::Device::LocalDevice* localDevice;   //non-owning; outlives the scheduler. Used for post-processing routing (collection + local PostProcessingManager).

    std::shared_ptr<LocalEventEngineDependencyParser> localDependencyParser;
	std::shared_ptr<STI::Engine::EventEngineFactory> eventEngineFactory;
    std::shared_ptr<STI::Device::PersistenceManager> persistenceManager;
    std::shared_ptr<EngineConflictPolicy> conflictPolicy;

    std::chrono::milliseconds ownedDevicePlayReadyTimeout;
    std::chrono::milliseconds ownedDeviceTriggerTimeout;
    std::chrono::milliseconds ownedDevicePlayCompleteGrace;
    std::chrono::milliseconds ownedDeviceMaxMeasurementGrace;
    std::chrono::milliseconds ownedDeviceMeasurementPollInterval;
    std::atomic<SequenceSchedulingMode> sequenceSchedulingMode;

    STI::Utils::SynchronizedMap<EngineID, std::shared_ptr<EventEngineManager>> engineManagers;  

    STI::Utils::SynchronizedMap<EngineJobID, std::shared_ptr<EventEngineJob>> queuedJobs;
    STI::Utils::SynchronizedMap<EngineJobID, std::shared_ptr<EventEngineJob>> runningJobs;
    STI::Utils::OrderedBufferMap<EngineJobID, std::shared_ptr<EventEngineJob>> completedParseJobs;
    STI::Utils::OrderedBufferMap<EngineJobID, std::shared_ptr<EventEngineJob>> completedPlayJobs;
    
    STI::Utils::SynchronizedMap<EngineJobID, std::shared_ptr<SequenceJob>> queuedSequenceJobs;
    std::shared_ptr<SequenceJob> currentSequenceJob;
    STI::Utils::OrderedBufferMap<EngineJobID, std::shared_ptr<SequenceJob>> completedSequenceJobs;

    bool running;
    std::thread schedulerThread;

    mutable std::mutex jobMutex;
    size_t schedulingRevision = 0;
    mutable std::condition_variable jobCondition;

    mutable std::mutex parseResultMutex;
    mutable bool searchingParseResult;

    mutable std::mutex shotResultMutex;
    mutable bool searchingShotResult;


    class EngineSchedulerMessageListenerDelegate : public STI::Device::DeviceMessageListener<STI::Device::EngineSchedulerMessage>
    {
    public:

        EngineSchedulerMessageListenerDelegate(LocalEventEngineScheduler* scheduler) : scheduler(scheduler) {}

        void handleMessage(const std::shared_ptr<STI::Device::EngineSchedulerMessage>& mess)
        {
            scheduler->handleMessage(mess);
        }

    private:

        LocalEventEngineScheduler* scheduler;
    };

    std::shared_ptr<EngineSchedulerMessageListenerDelegate> engineSchedulerMessageListenerDelegate;

};

} //Engine
} //STI

#endif
