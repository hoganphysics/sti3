#include "SequenceCollection.h"
#include "SequenceRetention.h"
#include "LocalEventEngineScheduler.h"

#include <sti/fwd/RawEvent_fwd.h>

#include <sti/device/DeviceID.h>
#include <sti/device/DeviceMessage.h>
#include <sti/device/PostProcessingManager.h>
#include <sti/engine/PostProcessRequest.h>

#include <sti/engine/AddSequenceStatus.h>
#include <sti/engine/EventEngineJob.h>
#include <sti/engine/EngineConflictPolicy.h>
#include <sti/engine/EngineJobID.h>
#include <sti/engine/EngineParsingMessage.h>
#include <sti/engine/ResultsCollector.h>
#include <sti/engine/ParseID.h>
#include <sti/engine/ParseJobStatus.h>
#include <sti/engine/PlayJobStatus.h>
#include <sti/engine/RawEventGroup.h>
#include <sti/engine/ResultTicket.h>
#include <sti/engine/Sequence.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/SequenceJob.h>
#include <sti/engine/SequenceResult.h>
#include "SequenceOverrides.h"
#include <stdexcept>
#include <sti/engine/Shot.h>
#include <sti/engine/ShotID.h>
#include <sti/engine/StackTraceData.h>

#include <sti/utils/Configuration.h>
#include <sti/utils/SynchronizedMap.h>
#include <sti/utils/VirtualFileHolder.h>
#include <sti/utils/VirtualFileServer.h>

#include "EventEngineDependencyTree.h"
#include "EventEngineFactory.h"
#include "EventEngineManager.h"
#include "LocalEventEngine.h"
#include "LocalEventEngineDependencyParser.h"
#include "LocalEventEngineFactory.h"
#include "LocalJobAttempt.h"
#include "ParseWithdrawal.h"
#include "LocalPersistenceManager.h"
#include "LocalPostProcessingManager.h"
#include "LocalShot.h"



#include <algorithm>
#include <iterator>
#include <memory>
#include <set>
#include <vector>


using STI::Device::DeviceID;
using STI::Device::EngineSchedulerMessage;

using STI::Engine::LocalEventEngineJob;
using STI::Engine::LocalEventEngineScheduler;
using STI::Engine::EventEngineDependencyTree;
using STI::Engine::EngineID;
using STI::Engine::EventEngine;
using STI::Engine::LocalEventEngine;
using STI::Engine::ParseID;
using STI::Engine::EventEngineJob;
using STI::Engine::Shot;
using STI::Engine::LocalEventEngineJob;
using STI::Engine::ShotID;
using STI::Engine::ShotResult;
using STI::Engine::EngineJobID;
using STI::Engine::EventEngineManager;
using STI::Engine::LocalEventEngineFactory;
using STI::Engine::EngineParsingMessage;
using STI::Engine::ParsingMessageType;
using STI::Engine::LocalShot;
using STI::Engine::ResultTicket;
using STI::Engine::ResultsCollector;
using STI::Engine::EngineJobStatus;
using STI::Engine::EventEngineDependencyParser;
using STI::Engine::SequenceID;
using STI::Engine::Sequence;
using STI::Engine::SequenceEntryID;
using STI::Engine::SequenceResult;
using STI::Engine::ParseJobStatus;
using STI::Engine::PlayJobStatus;
using STI::Engine::AddSequenceStatus;
using STI::Engine::StackTraceData;
using STI::Utils::FileServer;
using STI::Utils::FileID;
using STI::Utils::VirtualFileHolder;
using STI::Utils::VirtualFileServer;
using STI::Engine::SequenceJob;
using STI::Engine::EngineState;
using STI::Engine::ParseResult;
using STI::Device::LocalPersistenceManager;
using STI::Utils::Configuration;
using STI::Utils::normalizeStringForLookup;
using STI::Engine::SequenceSchedulingMode;

std::map<std::string, unsigned> LocalEventEngineScheduler::playMessageIDs;

namespace {

void collectAnalysis(const std::shared_ptr<STI::Engine::RawEventGroup>& group,
                     std::vector<STI::Engine::SequenceAnalysis>& declarations)
{
    if (!group) return;
    const auto& requests = group->sequenceAnalysis;
    declarations.insert(declarations.end(), requests.begin(), requests.end());
    for (const auto& child : group->getSubgroups()) collectAnalysis(child, declarations);
}

void mergeAnalysis(std::vector<STI::Engine::SequenceInvocation>& registry,
                   const std::vector<STI::Engine::SequenceAnalysis>& declarations,
                   const std::string& source)
{
    for (const auto& request : declarations) {
        auto existing = std::find_if(registry.begin(), registry.end(), [&](const auto& item) {
            return request.key ? item.request.key == request.key : item.request == request;
        });
        if (existing == registry.end()) {
            registry.push_back({request, "sequence-" + std::to_string(registry.size() + 1), source, {}});
        }
        else if (existing->request != request && existing->error.empty()) {
            existing->error = "Conflicting sequence key '" + *request.key + "' at " +
                              existing->source + " and " + source;
            if (source == "submission") throw std::invalid_argument(existing->error);
        }
    }
}

void collectOverrides(const std::shared_ptr<STI::Engine::RawEventGroup>& group,
                      std::set<STI::Engine::ParsedVar>& overrides)
{
    if (!group) return;
    for (auto var : group->getOverwrittenVars()) {
        var.setParentGroup(nullptr); // retain the cached group name without borrowing the shot
        overrides.insert(std::move(var));
    }
    for (const auto& child : group->getSubgroups()) collectOverrides(child, overrides);
}

std::chrono::milliseconds getPositiveMilliseconds(
    const Configuration& config,
    const std::string& key,
    std::chrono::milliseconds defaultValue)
{
    auto value = config.get<int>("EngineManager", key, static_cast<int>(defaultValue.count())).get();
    if (value <= 0) {
        return defaultValue;
    }
    return std::chrono::milliseconds(value);
}

//Like getPositiveMilliseconds, but zero is a valid (feature-disabling) value.
std::chrono::milliseconds getNonNegativeMilliseconds(
    const Configuration& config,
    const std::string& key,
    std::chrono::milliseconds defaultValue)
{
    auto value = config.get<int>("EngineManager", key, static_cast<int>(defaultValue.count())).get();
    if (value < 0) {
        return defaultValue;
    }
    return std::chrono::milliseconds(value);
}

SequenceSchedulingMode getConfiguredSequenceSchedulingMode(const Configuration& config)
{
    auto configuredMode = config.get<std::string>(
        "EventScheduler",
        "Sequence Mode",
        LocalEventEngineScheduler::sequenceSchedulingModeToString(SequenceSchedulingMode::Normal)).get();

    SequenceSchedulingMode mode = SequenceSchedulingMode::Normal;
    LocalEventEngineScheduler::parseSequenceSchedulingMode(configuredMode, mode);
    return mode;
}

} // namespace


LocalEventEngineScheduler::LocalEventEngineScheduler(STI::Device::LocalDevice* localDevice, 
                                                    const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory,
                                                    const std::shared_ptr<STI::Device::DeviceMessageDispatcher>& dispatcher,
                                                    const std::shared_ptr<STI::Device::PersistenceManager>& persistenceManager)
: LocalEventEngineScheduler(localDevice, engineFactory, dispatcher, persistenceManager, Configuration())
{
}

LocalEventEngineScheduler::LocalEventEngineScheduler(STI::Device::LocalDevice* localDevice,
                                                    const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory,
                                                    const std::shared_ptr<STI::Device::DeviceMessageDispatcher>& dispatcher,
                                                    const std::shared_ptr<STI::Device::PersistenceManager>& persistenceManager,
                                                    const Configuration& config)
: MessageGenerator(dispatcher),
completedParseJobs(3),
completedPlayJobs(3),
completedSequenceJobs(3),
persistenceManager(persistenceManager),
ownedDevicePlayReadyTimeout(getPositiveMilliseconds(config, "PlayReady Timeout ms", LocalEventEngine::DefaultOwnedDevicePlayReadyTimeout)),
ownedDeviceTriggerTimeout(getPositiveMilliseconds(config, "Trigger Timeout ms", LocalEventEngine::DefaultOwnedDeviceTriggerTimeout)),
ownedDevicePlayCompleteGrace(getPositiveMilliseconds(config, "PlayComplete Grace ms", LocalEventEngine::DefaultOwnedDevicePlayCompleteGrace)),
ownedDeviceMaxMeasurementGrace(getNonNegativeMilliseconds(config, "Max Measurement Grace ms", LocalEventEngine::DefaultOwnedDeviceMaxMeasurementGrace)),
ownedDeviceMeasurementPollInterval(getPositiveMilliseconds(config, "Measurement Poll ms", LocalEventEngine::DefaultOwnedDeviceMeasurementPollInterval)),
sequenceSchedulingMode(getConfiguredSequenceSchedulingMode(config))
{
    completedParseJobs.setMaxSize(3);
    completedPlayJobs.setMaxSize(6);
    completedSequenceJobs.setMaxSize(3);

    localDeviceID = localDevice->getID();
    this->localDevice = localDevice;

    localDependencyParser = std::make_shared<LocalEventEngineDependencyParser>(localDevice);

    conflictPolicy = std::make_shared<EngineConflictPolicyDefault>();
    running = true;
    schedulerThread = std::thread(&LocalEventEngineScheduler::assignJobs, this);

    searchingParseResult = false;
    searchingShotResult = false;

    setEngineFactory(engineFactory);

    engineSchedulerMessageListenerDelegate = std::make_shared<LocalEventEngineScheduler::EngineSchedulerMessageListenerDelegate>(this);

}

std::string LocalEventEngineScheduler::sequenceSchedulingModeToString(SequenceSchedulingMode mode)
{
    switch (mode) {
    case SequenceSchedulingMode::Normal:
        return "Normal";
    case SequenceSchedulingMode::Interleaved:
        return "Interleaved";
    default:
        return "Normal";
    }
}

bool LocalEventEngineScheduler::parseSequenceSchedulingMode(const std::string& value, SequenceSchedulingMode& mode)
{
    auto normalized = normalizeStringForLookup(value);

    if (normalized == "normal") {
        mode = SequenceSchedulingMode::Normal;
        return true;
    }

    if (normalized == "interleaved" || normalized == "interleave") {
        mode = SequenceSchedulingMode::Interleaved;
        return true;
    }

    return false;
}

void LocalEventEngineScheduler::setSequenceSchedulingMode(SequenceSchedulingMode mode)
{
    std::lock_guard lock(jobMutex);
    sequenceSchedulingMode.store(mode);
    ++schedulingRevision;
    jobCondition.notify_all();
}

SequenceSchedulingMode LocalEventEngineScheduler::getSequenceSchedulingMode() const
{
    return sequenceSchedulingMode.load();
}

LocalEventEngineScheduler::~LocalEventEngineScheduler()
{
    stopAll();
    clearAll();
    
    stop();
    schedulerThread.join();
}


bool LocalEventEngineScheduler::getDependencyParser(std::shared_ptr<EventEngineDependencyParser>& dependencyParser)
{
    dependencyParser = localDependencyParser;
    return (dependencyParser != 0);
}

void LocalEventEngineScheduler::stop()
{
    std::lock_guard lock(jobMutex);
    running = false;

    jobCondition.notify_all();
}

void LocalEventEngineScheduler::setEngineFactory(const std::shared_ptr<STI::Engine::EventEngineFactory>& engineFactory)
{
    if (engineFactory == 0) {
        return;
    }

    eventEngineFactory = engineFactory;

    //replace existing engines using new factory

    std::set<EngineID> ids;
    engineManagers.getKeys(ids);
    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;

    for (auto& id : ids) {
        if (engineManagers.get(id, manager) && manager != 0 && manager->getEngine(engine)) {
            
            addEngine(id, engine->getDeviceParser(), engine->getTriggerTarget());  //replaces existing engine with newly created engine (using new factory)
        }
    }
}

void LocalEventEngineScheduler::addEngine(const EngineID& engineID, DeviceEventParser* deviceParser, EngineTriggerTarget* triggerTarget)
{
    if (eventEngineFactory != 0) {
 
        std::shared_ptr<LocalEventEngine> engine = eventEngineFactory->createEngine(engineID, deviceParser, triggerTarget);
        engine->setPlaybackTimeouts(ownedDevicePlayReadyTimeout, ownedDeviceTriggerTimeout, ownedDevicePlayCompleteGrace);
        engine->setMeasurementGrace(ownedDeviceMaxMeasurementGrace, ownedDeviceMeasurementPollInterval);
        engine->setScheduler(this);   //so the engine can initiate post-processing dispatch at PlayComplete
        auto manager = std::make_shared<EventEngineManager>(engineID, engine, this);

        engineManagers.add(engineID, manager);        
    }
}

void LocalEventEngineScheduler::getEngineIDs(std::set<EngineID>& engineIDs) const
{
    engineManagers.getKeys(engineIDs);
}

EngineState LocalEventEngineScheduler::getEngineState(const EngineID& engineID) const
{
    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;

    if (engineManagers.get(engineID, manager) && manager != 0 && manager->getEngine(engine) && engine != 0) {
        return engine->getState();
    }
    return EngineState::Missing;
}

void LocalEventEngineScheduler::clearEngine(const EngineID& engineID)
{
    std::shared_ptr<EventEngineManager> manager;
    if (engineManagers.get(engineID, manager) && manager) manager->clearEngine();
}

void LocalEventEngineScheduler::stopEngine(const EngineID& engineID)
{
    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;

    if (engineManagers.get(engineID, manager) && manager != 0 && manager->getEngine(engine) && engine != 0) {
        std::shared_ptr<EventEngineJob> job;
        if (manager->getJob(job) && job != 0 && job->getStatus() == EngineJobStatus::Running) {
            cancelJob(job->getJobID());
        }
        else {
            engine->stop();
        }
    }
}

void LocalEventEngineScheduler::getEngineStates(std::map<EngineID, EngineState>& engineStates) const
{
    std::set<EngineID> engineIDs;
    engineManagers.getKeys(engineIDs);
    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;

    for (auto& id : engineIDs) {
        engineStates[id] = getEngineState(id);
    }
}

void LocalEventEngineScheduler::setEngineConflictPolicy(const std::shared_ptr<EngineConflictPolicy>& policy)
{
    if (policy == 0) return;
    auto replacement = policy;
    std::lock_guard lock(jobMutex);
    conflictPolicy.swap(replacement);
    ++schedulingRevision;
    jobCondition.notify_all();
}

EngineJobStatus LocalEventEngineScheduler::getStatus(const ParseID& pid)
{
    std::lock_guard lock(jobMutex);
    auto it = jobMetadata.find(EngineJobID(pid));
    return it == jobMetadata.end() ? EngineJobStatus::NotFound : it->second.status;
}

EngineJobStatus LocalEventEngineScheduler::getStatus(const ShotID& sid)
{
    std::lock_guard lock(jobMutex);
    auto it = jobMetadata.find(EngineJobID(sid));
    return it == jobMetadata.end() ? EngineJobStatus::NotFound : it->second.status;
}

EngineJobStatus LocalEventEngineScheduler::getStatus(const SequenceID& seqID)
{
    std::shared_ptr<SequenceJob> job;

    std::lock_guard lock(jobMutex);
    return getSequenceJob(seqID, job) ? job->getJobStatus() : EngineJobStatus::NotFound;
}

/// Recursively find all concrete event targets in event group
void LocalEventEngineScheduler::findEventTargets(const std::shared_ptr<STI::Engine::RawEventGroup>& eventGroup, std::set<DeviceID>& eventTargets)
{
    if (eventGroup == 0) return;

    if (eventGroup->getEvents() != 0) {
        auto events = eventGroup->getEvents();
        for(auto& evt : *events) {
            if (!evt.target().isAbstract()) {
                eventTargets.insert(evt.target().device().deviceID());
            }
        }
    }

    for (auto& g : eventGroup->getSubgroups()) {
        findEventTargets(g, eventTargets);
    }
}


/// Recursively find all concrete post-processing target devices in the side-list.
/// Mirrors findEventTargets but reads the post-processing requests instead of the
/// hard-timed event table. Abstract (name-only) targets are skipped here; they are
/// reported as non-fatal "Missing post-processing target" warnings during resolve.
void LocalEventEngineScheduler::findPostProcessTargets(const std::shared_ptr<STI::Engine::RawEventGroup>& eventGroup, std::set<DeviceID>& ppTargets)
{
    if (eventGroup == 0) return;

    for (auto& request : eventGroup->postProcessRequests()) {
        if (!request.target().device().isAbstract()) {
            ppTargets.insert(request.target().device().deviceID());
        }
    }

    for (auto& g : eventGroup->getSubgroups()) {
        findPostProcessTargets(g, ppTargets);
    }
}


ParseJobStatus LocalEventEngineScheduler::parse(const std::shared_ptr<Shot>& shot)
{
    if (shot == 0) {
        ParseJobStatus parseJobStatus;
        parseJobStatus.status = EngineJobStatus::Canceled;
        return parseJobStatus;
    }

    ParseJobStatus parseJobStatus;
    parseJobStatus.status = EngineJobStatus::New;
    parseJobStatus.pid = ParseID::generateUniqueID(shot->getShotConfig().jobSourceID);
    parseJobStatus.pid.shotType = shot->getShotConfig().shotType;

    auto job = std::make_shared<LocalEventEngineJob>(parseJobStatus.pid, shot, localDeviceID);

    //parse(job);
    addJob(job);

    return parseJobStatus;
}


void LocalEventEngineScheduler::transferTimingFiles(StackTraceData& stackTraceData, FileServer& remoteFileSever, VirtualFileServer& targetFileServer)
{
    const std::vector<FileID>& fileIDs = stackTraceData.getTimingFiles();

    for (auto& fileID : fileIDs) {
        auto virtualFile = persistenceManager->makeVirtualFileHolder(fileID);
        remoteFileSever.transferFile(fileID, virtualFile, STI::Utils::FileTransferType::Binary);
        targetFileServer.addFile(virtualFile);
        stackTraceData.replaceFile(fileID.getFullFilename(), virtualFile->getID()); //replace orginal filename with new FileID
    }
    
}

void LocalEventEngineScheduler::parseJob(const std::shared_ptr<EventEngineJob>& job)
{
    if (job == 0) return;

    if (job->getJobOwner() != localDeviceID) {
        // Only parse jobs owned by local device need to be processed here
        return;
    }

    //Get list unique device targets
    std::set<DeviceID> eventTargets;
    std::set<DeviceID> ppTargets;       //post-processing side-list targets (concrete)
    std::shared_ptr<STI::Engine::RawEventGroup> eventGroup;

    std::shared_ptr<Shot> shot;
    if (job->getShot(shot)) {
        shot->getRootEventGroup(eventGroup);
    }

    // A lookup may finish after cancellation. Discard its result before
    // reporting a missing group or starting timing-file transfers.
    if (job->getStatus() == EngineJobStatus::Canceled) return;

    if (eventGroup != 0) {
        findEventTargets(eventGroup, eventTargets);
        findPostProcessTargets(eventGroup, ppTargets);

        auto stackTraceData = eventGroup->getStackTraceData();
        std::shared_ptr<STI::Utils::FileServer> remoteFileServer;
        auto virtualFileServer = persistenceManager->makeVirtualFileServer();
        
        if (stackTraceData != 0 && stackTraceData->getFileServer(remoteFileServer)) {
            transferTimingFiles(*stackTraceData, *remoteFileServer, *virtualFileServer);

            stackTraceData->setFileServer(virtualFileServer);
        }
    }
    else {
        job->addMessage(ParsingMessageType::Error, 5, "Missing Root Group")
            << "Invalid shot: the root event group is missing.";
        job->markCancelled();
    }

    //Create dependency tree
    auto tree = std::make_shared<EventEngineDependencyTree>();
    tree->addVertex(localDeviceID);     //begin tree with parse job owner
    
    //Dependency discovery follows declared event-target edges so generated partner
    //events can be routed later. A target missing during this phase is only a
    //potential requirement until an event in this shot actually targets it.
    std::set<DeviceID> discoveryMissingTargets;
    std::vector<EngineParsingMessage> messages;

    // Begin multi-pass search. Keep calling while new missing targets are found.
    if (localDependencyParser != 0) {
        localDependencyParser->getDependants(eventTargets, *tree, discoveryMissingTargets, messages, 5);  //max 5 passes

        //Extend the SAME tree with the post-processing targets' owning-server chains
        //so the owner can route dispatch to nested analysis devices (getDependants is
        //additive — it adds vertices/edges and never clears the passed-in tree). The
        //ppMissing/ppMessages results are intentionally kept separate from the event
        //path: a missing analysis device must never make the shot abstract or emit a
        //"Missing Targets" warning. Unreachable post-process targets are reported as a
        //non-fatal "Missing post-processing target" warning during resolve.
        std::set<DeviceID> ppMissing;
        std::vector<EngineParsingMessage> ppMessages;
        localDependencyParser->getDependants(ppTargets, *tree, ppMissing, ppMessages, 5);
    }

    for (auto& m : messages) {
        job->addMessage(m);
    }

    //Only discovery misses that are concrete targets in the submitted shot are
    //required now. Missing targets reached solely through a device's declaration
    //remain warning-only unless parsing actually generates events for them.
    std::set<DeviceID> missingTargets;
    std::set_intersection(eventTargets.begin(), eventTargets.end(),
                          discoveryMissingTargets.begin(), discoveryMissingTargets.end(),
                          std::inserter(missingTargets, missingTargets.end()));

    //Check for targets missing from original event target list
    std::set<DeviceID> resolvedTargets;
    tree->getNodes(resolvedTargets);

    std::set<DeviceID> diff;
    std::set_difference(eventTargets.begin(), eventTargets.end(), 
                        resolvedTargets.begin(), resolvedTargets.end(),
                        std::inserter(diff, diff.end()));

    if (diff.size() > 0) {
        //missing targets...
        //Warning: will attempt parse but cannot play
        auto& m = job->addMessage(ParsingMessageType::Warning, 102, "Missing Targets")
            << "Some required event targets could not be found. "
            << "Parsing is proceeding as an abstract shot. Playing will not be possible. "
            << "Missing targets: \n";
        for (auto& id : diff) {
            m << "    " << id.getID() << "\n";
        }
    }

    missingTargets.insert(diff.begin(), diff.end());

    //check for circular dependencies
    std::vector<DeviceID> orderedNodes;
    bool isDAG = tree->sortTree(orderedNodes);
    
    if (!isDAG) {
        //Error: Circular dependency loop detected. The device network must be a directed acyclic graph (DAG).
        auto& err = job->addMessage(ParsingMessageType::Error, 1, "Circular Dependency")
            << "Circular dependency detected. The event dependency network must be a directed acyclic graph (DAG). \n";
        //The following devices specify event targets that form the illegal loop:
        
        std::vector<DeviceID> cycle;
        if(tree->getCycle(cycle)) {
            //Throw error with cycle
            err << "The following devices form an illegal event dependency loop:\n";

            for (auto& id : cycle) {
                err << "\t" << id.getID() << "\n";
            }
        }
        job->markCancelled();
        //return; //abort
    }

    job->setDependencies(tree);
    job->setMissingTargets(missingTargets);

    //addJob(job);
}


PlayJobStatus LocalEventEngineScheduler::play(const ParseID& key, const EngineJobSourceID& source)
{
    PlayJobStatus playJobStatus;
    playJobStatus.status = EngineJobStatus::New;

    std::shared_ptr<EventEngineJob> parseJob;
    std::shared_ptr<Shot> shot;
    std::shared_ptr<EventEngineDependencyTree> tree;
    
    {
        // Parse IDs compare by timestamp. A string round trip loses sequence
        // metadata, so use the registered parse for both the shot and admission.
        std::lock_guard lock(jobMutex);
        const bool found = findJob(key, parseJob);
        const auto parseID = found ? jobMetadata.find(EngineJobID(key))->first.pid : key;
        playJobStatus.sid = ShotID::generateUniqueID(parseID, source);
        if (!found) {
            // The parse cache can evict an accepted row before its play request.
            // Only settle a matching, still unplayed parse owned by this scheduler.
            std::shared_ptr<SequenceJob> owner;
            const auto& entry = parseID.sequenceEntryID;
            if (parseID.shotType == ShotType::SequenceEntry &&
                getActiveSequenceJob(entry.seqID, owner) && owner->accept(playJobStatus.sid)) {
                owner->sequenceResult->shots.erase(entry.seqIndex);
                owner->settle(playJobStatus.sid, EngineJobStatus::Canceled, true);
                owner->sequenceResult->outcomes.at(entry.seqIndex).reason = "Parse no longer available";
                completeSequenceJob(owner);
            }
            playJobStatus.status = EngineJobStatus::NotFound;
            return playJobStatus;
        }
    }

    parseJob->getDependencies(tree);
    parseJob->getShot(shot);
    auto metadata = readMetadata(shot);
    EngineJobID jobID(playJobStatus.sid);
    auto job = std::make_shared<LocalEventEngineJob>(jobID, shot, localDeviceID);
    job->setDependencies(tree);
    job->setMissingTargets(parseJob->getMissingTargetIDs());
    //Resolved post-processing requests are owned by the engine that parsed the
    //shot (see LocalEventEngine::resolvePostProcessRequests). Play is always
    //assigned to that same engine, so the PlayComplete dispatch reads them
    //directly off the engine — no scheduler-side stash and no play-job copy.

    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (localDevice) localDevice->getPostProcessingManager(manager);
    auto origin = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(manager);
    std::lock_guard lock(jobMutex);
    if (jobID.pid.shotType == ShotType::SequenceEntry) {
        std::shared_ptr<SequenceJob> owner;
        if (!getActiveSequenceJob(jobID.pid.sequenceEntryID.seqID, owner) || !owner->accept(jobID)) {
            playJobStatus.status = EngineJobStatus::Canceled;
            return playJobStatus;
        }
    }
    metadata.owner = localDeviceID;
    if (origin) metadata.admission = origin->nextAdmission();
    enqueueJob(jobID, job, std::move(metadata));

    return playJobStatus;
}

bool LocalEventEngineScheduler::needsLocalSnapshot(const std::vector<PostProcessRequest>& requests) const
{
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (!localDevice || !localDevice->getPostProcessingManager(manager)) return false;
    auto local = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(manager);
    if (!local) return false;
    for (const auto& request : requests) {
        if (request.target().device().deviceID() == localDeviceID &&
            local->isIsolatedTarget(request.target().name())) return true;
    }
    return false;
}

std::vector<STI::Engine::PostProcessAdmission> LocalEventEngineScheduler::distributePostProcessing(const std::vector<PostProcessRequest>& requests,
                                                         const std::shared_ptr<EventEngineDependencyTree>& tree,
                                                         const ShotID& shotID, const STI::Device::DeviceID& jobOwnerID)
{
    using Admission = PostProcessAdmission;
    std::vector<Admission> results(requests.size(), Admission::Unreachable);
    if (!localDevice) return results;

    std::shared_ptr<STI::Device::DeviceCollection> collection;
    localDevice->getCollection(collection);
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    localDevice->getPostProcessingManager(manager);

    auto origin = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(manager);
    std::shared_ptr<SequenceInputs> inputs;
    AnalysisCursor admission;
    if (jobOwnerID == localDeviceID) {
        std::lock_guard lock(jobMutex);
        std::shared_ptr<SequenceJob> job;
        if (auto it = jobMetadata.find(EngineJobID(shotID));
            it != jobMetadata.end() && sameAnalysisDevice(jobOwnerID, localDeviceID))
            admission = it->second.admission;
        if (shotID.parseID.shotType == ShotType::SequenceEntry &&
            getActiveSequenceJob(shotID.parseID.sequenceEntryID.seqID, job)) inputs = job->inputs;
    }
    for (std::size_t i = 0; i < requests.size(); ++i) {
        auto request = requests[i];
        const auto target = request.target().device().deviceID();
        if (admission.order) {
            auto& route = request.identity.preview;
            route.cursor = admission;
            if (route.target.empty()) route.target = target;
        }
        // Resolve retries against the original invocation before registering
        // any metadata, even when the caller supplies an explicit ID.
        const bool registerAtOwner = inputs && origin;
        if (inputs) {
            auto ledger = inputs->collection(request.target());
            if (!registerAtOwner) ledger->expect(shotID, request);
            request.identity.collection = ledger;
        }
        if (target == localDeviceID) {
            if (origin) {
                results[i] = origin->admit({request.target().name(), shotID, jobOwnerID,
                                            request.options(), request.identity}, &request);
            } else if (manager) {
                results[i] = manager->admit(request.target().name(), shotID, jobOwnerID,
                                            request.options(), request.identity);
            }
            continue;
        }

        // Capture the routing inputs by value. No scheduler, play job or engine
        // pointer may escape into the owner's asynchronous handoff.
        DeviceID branch;
        STI::Device::LocalPostProcessingManager::Delivery deliver;
        std::shared_ptr<STI::Device::Device> direct;
        // V3 receipts need a direct owner-to-analysis route. A tree hop
        // through an older scheduler would silently drop the collection.
        const bool partner = inputs && collection && collection->get(target, direct) && direct &&
            !std::dynamic_pointer_cast<STI::Device::LocalDevice>(direct);
        if (partner || (tree && tree->getBranchToTarget(localDeviceID, target, branch))) {
            if (partner) branch = target;
            deliver = [collection, branch, target, source = request, tree, shotID, jobOwnerID, router = origin.get()]
                      (const PostProcessIdentity& identity) {
                auto request = STI::Device::LocalPostProcessingManager::routedRequest(source, identity);
                std::shared_ptr<STI::Device::Device> device;
                if (!collection || !collection->get(branch, device) || !device) return Admission::Unreachable;
                if (branch == target) {
                    std::shared_ptr<STI::Device::PostProcessingManager> destination;
                    if (!device->getPostProcessingManager(destination) || !destination) return Admission::Unreachable;
                    if (router && !identity.collection.expired() &&
                        !std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(destination)) {
                        auto peer = std::dynamic_pointer_cast<STI::Device::SequencePeer>(destination);
                        if (peer && peer->supportsSequences())
                            return router->forwardCollected(peer, shotID, jobOwnerID, request);
                        if (auto ledger = identity.collection.lock())
                            ledger->settle(shotID, identity.requestId, nullptr, "Peer lacks sequence support");
                    }
                    return destination->admit(request.target().name(), shotID, jobOwnerID,
                                              request.options(), request.identity);
                }
                if (!std::dynamic_pointer_cast<STI::Device::LocalDevice>(device)) {
                    if (auto ledger = identity.collection.lock())
                        ledger->settle(shotID, identity.requestId, nullptr, "Collection needs a direct partner");
                }
                std::shared_ptr<EventEngineScheduler> scheduler;
                if (!device->getEngineScheduler(scheduler) || !scheduler) return Admission::Unreachable;
                auto reply = scheduler->distributePostProcessing({request}, tree, shotID, jobOwnerID);
                return reply.size() == 1 ? reply.front() : Admission::Unreachable;
            };
        }

        if (jobOwnerID == localDeviceID && origin) {
            results[i] = origin->forward({request.target().name(), shotID, jobOwnerID,
                                          request.options(), request.identity}, std::move(deliver),
                                          &request);
        }
        else if (deliver) {
            try {
                results[i] = deliver(request.identity);
            }
            catch (...) {
                // Propagate the failed hop to the owner for settlement.
            }
        }
    }
    return results;
}

// void LocalEventEngineScheduler::play(const ShotID& shotID, const std::shared_ptr<Shot>& shot)
// {
//     //Make play job
//     EngineJobID jobID(shotID);
//     auto job = std::make_shared<LocalEventEngineJob>(jobID, shot, localDeviceID);

//     addJob(job);
// }


// Name lookup and device calls always run outside jobMutex. Sequence targets
// need not participate in the last shot's dependency tree.
void LocalEventEngineScheduler::resolveAnalysis(std::vector<SequenceAnalysis>& requests) const
{
    if (requests.empty()) return;
    std::set<DeviceID> devices;
    std::shared_ptr<STI::Device::DeviceCollection> collection;
    localDevice->getCollection(collection);
    if (collection) collection->getIDs(devices);
    devices.insert(localDeviceID);
    auto resolve = [&](PostProcessTarget& target) {
        if (!target.isAbstract()) return;
        const DeviceID* match = nullptr;
        for (const auto& id : devices) {
            if (id.getName() != target.device().name()) continue;
            if (match) return; // ambiguous
            match = &id;
        }
        if (match) target = PostProcessTarget(RawEventTargetDevice(*match), target.name());
    };
    for (auto& request : requests) {
        resolve(request.target);
        if (request.collect) resolve(*request.collect);
    }
}

void LocalEventEngineScheduler::dispatchAnalysis(const PendingUpdate& update)
{
    using namespace STI::Device;
    auto origin = std::dynamic_pointer_cast<LocalPostProcessingManager>(analysisOrigin.lock());
    const auto& requests = update.finalized ? update.finalized->analysis : update.recipients;
    for (auto invocation : requests) {
        auto destination = origin;
        std::shared_ptr<STI::Device::Device> partner;
        const auto& target = invocation.request.target.device();
        auto& route = invocation.preview;
        route.cursor = update.finalized ? update.finalized->admission : update.admission;
        if (target.isAbstract()) route.diagnostic = "Missing or ambiguous device " + target.name();
        else route.target = target.deviceID();
        DeviceID selected = localDeviceID;
        if (target.isAbstract()) {
            if (invocation.error.empty()) invocation.error = "Missing or ambiguous device " + target.name();
        }
        else if (target.deviceID() != localDeviceID) {
            auto collection = analysisDevices.lock();
            std::shared_ptr<STI::Device::Device> device;
            std::shared_ptr<PostProcessingManager> manager;
            if (collection && collection->get(target.deviceID(), device) && device) {
                try { selected = device->getID(); }
                catch (...) { route.diagnostic = "Unable to confirm sequence destination"; }
                if (!std::dynamic_pointer_cast<LocalDevice>(device)) partner = device;
                else if (device->getPostProcessingManager(manager))
                    destination = std::dynamic_pointer_cast<LocalPostProcessingManager>(manager);
                else destination.reset();
            } else destination.reset();
            if (!destination) {
                destination = origin;
                if (invocation.error.empty()) invocation.error = "Sequence target device unavailable locally or through partners";
            }
        }
        if (!target.isAbstract()) {
            if (!sameAnalysisDevice(route.target, selected))
                route.diagnostic = "Unavailable or conflicting sequence destination";
            else route.target = selected;
        }
        // Report acquisition even for targets without an onEntry hook.
        for (const auto& event : update.progress) {
            auto progress = std::make_shared<SequenceAnalysisUpdateMessage>(DeviceTrace(localDeviceID));
            progress->owner = localDeviceID;
            progress->seqid = event.seqid;
            progress->requestId = invocation.requestId;
            progress->targetName = invocation.request.target.name();
            progress->finished = event.finished;
            progress->total = event.total;
            if (invocation.request.collect) progress->collection = "requested";
            try {
                auto preview = std::make_shared<AnalysisPreviewMessage>(DeviceTrace(localDeviceID));
                preview->state = *progress;
                preview->route = route;
                preview->key = invocation.request.key;
                sendMessage(progress);
                sendMessage(preview);
            }
            catch (...) { /* A display failure must not interrupt dispatch. */ }
        }
        if (!destination) continue;
        if (update.finalized)
            destination->enqueueSequence(update.finalized->sequenceResult, localDeviceID, invocation, partner);
        else if (invocation.error.empty())
            for (const auto& event : update.progress) destination->enqueueProgress(event, invocation, partner);
    }
}

AddSequenceStatus LocalEventEngineScheduler::addSequence(const std::shared_ptr<Sequence>& sequence, const EngineJobSourceID& source)
{
    AddSequenceStatus addSequenceStatus;
    addSequenceStatus.seqid = SequenceID::generateUniqueID(source);

    if (sequence == 0) {
        addSequenceStatus.status = EngineJobStatus::Canceled;
        return addSequenceStatus;
    }
    addSequenceStatus.status = EngineJobStatus::New;

    // Neither caller edits nor incremental repository updates may settle owner rows.
    std::shared_ptr<SequenceResult> result;
    try {
        result = SequenceResult(addSequenceStatus.seqid, sequence).copy();
    }
    catch (const std::invalid_argument&) {
        addSequenceStatus.status = EngineJobStatus::Canceled;
        return addSequenceStatus;
    }
    std::call_once(analysisInitialized, [this] {
        std::shared_ptr<STI::Device::PostProcessingManager> manager;
        std::shared_ptr<STI::Device::DeviceCollection> collection;
        localDevice->getPostProcessingManager(manager);
        localDevice->getCollection(collection);
        analysisOrigin = manager;
        analysisDevices = collection;
    });
    auto declarations = sequence->sequenceAnalysis;
    resolveAnalysis(declarations);
    std::vector<SequenceInvocation> analysis;
    mergeAnalysis(analysis, declarations, "submission");
    result->sequence->shotConfig.shotType = ShotType::Sequence;
    result->sequence->shotConfig.jobSourceID = source;
    std::shared_ptr<SequenceInputs> inputs;
    if (auto local = std::dynamic_pointer_cast<LocalPersistenceManager>(persistenceManager)) {
        inputs = local->beginSequenceInputs(*result, persistenceManager);
    }
    if (persistenceManager) {
        persistenceManager->addSequence(result->copy());
    }

    //Make sequence job
    EngineJobID jobID;
    jobID.seqid = addSequenceStatus.seqid;
    jobID.type = EventEngineJobType::Sequence;

    auto job = std::make_shared<SequenceJob>(jobID, localDeviceID, result->sequence, result);
    job->analysis = std::move(analysis);
    job->inputs = std::move(inputs);
    addSequenceJob(job);

    return addSequenceStatus;
}


void LocalEventEngineScheduler::addSequenceJob(const std::shared_ptr<SequenceJob>& job)
{
    std::unique_lock<std::mutex> jobLock(jobMutex);

    if (job != 0) {
        if (auto origin = std::dynamic_pointer_cast<STI::Device::LocalPostProcessingManager>(analysisOrigin.lock()))
            job->admission = origin->nextAdmission();
        queuedSequenceJobs.add(job->jobID, job);

        auto message = std::make_shared<STI::Device::EngineJobUpdateDeviceMessage>(localDeviceID);
        message->toQueuedList(job);
        pendingUpdates.push_back({std::move(message)});
        completeSequenceJob(job);
    }

    jobCondition.notify_all();
}

void LocalEventEngineScheduler::closeSequence(const SequenceID& seqid)
{
    std::lock_guard lock(jobMutex);
    std::shared_ptr<SequenceJob> job;
    if (!getActiveSequenceJob(seqid, job)) return;
    job->close();
    completeSequenceJob(job);
}

void LocalEventEngineScheduler::cancelSequence(const SequenceID& seqid)
{
    std::vector<std::pair<EngineJobID, std::shared_ptr<EventEngineJob>>> active;
    {
        std::lock_guard lock(jobMutex);
        std::shared_ptr<SequenceJob> job;
        if (!getActiveSequenceJob(seqid, job) || job->sequenceResult->canceled) return;
        job->cancel();

        std::set<EngineJobID> ids;
        queuedJobs.getKeys(ids);
        for (const auto& id : ids) {
            if (job->isMemberOfSequence(id)) _cancelJob(id);
        }
        ids.clear();
        runningJobs.getKeys(ids);
        for (const auto& id : ids) {
            std::shared_ptr<EventEngineJob> worker;
            if (job->isMemberOfSequence(id) && runningJobs.get(id, worker)) {
                if (auto local = std::dynamic_pointer_cast<LocalEventEngineJob>(worker); local && local->attempt)
                    local->attempt->withdraw(id.type);
                active.emplace_back(id, worker);
            }
        }
        completeSequenceJob(job);
    }
    // A stop may invoke device code. The worker still owns completion and save.
    for (const auto& [id, worker] : active) {
        std::shared_ptr<EventEngineManager> manager;
        if (getManager(id, manager)) manager->abortJob(worker);
    }
}

ParseJobStatus LocalEventEngineScheduler::parse(const std::shared_ptr<Shot>& shot, const SequenceID& id)
{
    return submitEntry(shot, SequenceEntryID(id, SequenceIndex(0, 0)), true);
}

ParseJobStatus LocalEventEngineScheduler::parse(const std::shared_ptr<Shot>& shot, const SequenceEntryID& entry)
{
    return submitEntry(shot, entry, false);
}

ParseJobStatus LocalEventEngineScheduler::submitEntry(const std::shared_ptr<Shot>& shot, SequenceEntryID entry, bool append)
{
    ParseJobStatus result;
    result.status = EngineJobStatus::Canceled;
    if (!shot) return result;
    std::shared_ptr<RawEventGroup> root;
    shot->getRootEventGroup(root);
    std::set<ParsedVar> overrides;
    collectOverrides(root, overrides);
    ShotMetadata metadata{shot->getShotConfig(), {}};
    collectAnalysis(root, metadata.declarations);
    resolveAnalysis(metadata.declarations);
    if (root) metadata.overrides = root->getOverwrittenVars();
    auto source = metadata.config.jobSourceID;

    std::lock_guard lock(jobMutex);
    std::shared_ptr<SequenceJob> owner;
    if (!getActiveSequenceJob(entry.seqID, owner)) {
        result.status = EngineJobStatus::NotFound;
        return result;
    }
    if (owner->sealed()) return result;
    try {
        if (append) {
            if (owner->sequence->type != SequenceType::Open) return result;
            entry.seqIndex = owner->sequenceResult->append(EngineJobStatus::New, overrides);
        }
        else if (owner->sequence->type == SequenceType::Open &&
                 !owner->sequence->sequenceTable.contains(entry.seqIndex)) {
            owner->sequence->addEntry(entry.seqIndex, copySequenceOverrides(overrides));
            owner->sequenceResult->status[entry.seqIndex] = EngineJobStatus::New;
        }
    }
    catch (const std::invalid_argument&) {
        return result;
    }
    result.pid = ParseID::generateUniqueID(source, entry);
    auto job = std::make_shared<LocalEventEngineJob>(result.pid, shot, localDeviceID);
    if (!owner->accept(result.pid)) return result;
    metadata.owner = localDeviceID;
    enqueueJob(result.pid, job, std::move(metadata));
    result.status = EngineJobStatus::New;
    return result;
}

LocalEventEngineScheduler::ShotMetadata LocalEventEngineScheduler::readMetadata(const std::shared_ptr<Shot>& shot)
{
    ShotMetadata metadata;
    if (shot) {
        metadata.config = shot->getShotConfig();
        std::shared_ptr<RawEventGroup> root;
        shot->getRootEventGroup(root);
        if (root) metadata.overrides = root->getOverwrittenVars();
    }
    return metadata;
}

void LocalEventEngineScheduler::waitForSettlement(const EngineJobID& id) const
{
    // stop() changes engine state before the worker finishes. Only removal
    // from both registries acknowledges completion, even after history eviction.
    std::unique_lock lock(jobMutex);
    jobCondition.wait(lock, [&] { return !queuedJobs.contains(id) && !runningJobs.contains(id); });
}

void LocalEventEngineScheduler::addJob(const std::shared_ptr<EventEngineJob>& newJob)
{
    if (!newJob) return;
    std::shared_ptr<Shot> shot;
    newJob->getShot(shot);
    auto metadata = readMetadata(shot);
    const auto id = newJob->getJobID();
    metadata.owner = newJob->getJobOwner();
    metadata.engine = newJob->getEngineID();
    metadata.status = newJob->getStatus();
    metadata.parsing.setCounts(newJob->getParsingMessages());
    metadata.playing.setCounts(newJob->getPlayMessages());
    std::lock_guard lock(jobMutex);
    enqueueJob(id, newJob, std::move(metadata));
}

void LocalEventEngineScheduler::enqueueJob(const EngineJobID& id, const std::shared_ptr<EventEngineJob>& job,
                                           ShotMetadata metadata)
{
    if (id.type == EventEngineJobType::Sequence) return;
    const auto status = metadata.status;
    if (!jobMetadata.emplace(id, std::move(metadata)).second) return;
    queuedJobs.add(id, job);
    queueJobUpdate(id, EventEngineJobList::Queued, status);
    jobCondition.notify_all();
}

// Capture transitions from scheduler-owned data only. Running uses the counts
// at admission, before the worker can append to either message vector.
void LocalEventEngineScheduler::queueJobUpdate(const EngineJobID& id, EventEngineJobList list, EngineJobStatus status)
{
    ++schedulingRevision;
    auto& metadata = jobMetadata.at(id);
    metadata.status = status;
    auto message = std::make_shared<STI::Device::EngineJobUpdateDeviceMessage>(localDeviceID, list);
    message->jobID = id;
    message->jobOwner = metadata.owner;
    message->jobStatus = status;
    message->engineID = metadata.engine;
    message->shotConfig = metadata.config;
    message->overwrittenVars = metadata.overrides;
    message->parsingMessageCount = metadata.parsing;
    message->playingMessageCount = metadata.playing;
    pendingUpdates.push_back({std::move(message)});
}

void LocalEventEngineScheduler::cancelAll()
{
    std::vector<std::pair<EngineJobID, std::shared_ptr<EventEngineJob>>> active;
    {
        std::lock_guard lock(jobMutex);
        // Seal every owner before settling its queued entries. Keep the lock
        // through retirement so releasing priority cannot expose a captured
        // play. Each terminal update invalidates unlocked policy checks.
        std::set<EngineJobID> sequences, queued, runningIDs;
        queuedSequenceJobs.getKeys(sequences);
        if (currentSequenceJob) sequences.insert(currentSequenceJob->jobID);
        for (const auto& id : sequences) {
            std::shared_ptr<SequenceJob> owner;
            if (getActiveSequenceJob(id.seqid, owner)) owner->cancel();
        }

        runningJobs.getKeys(runningIDs);
        for (const auto& id : runningIDs) {
            std::shared_ptr<EventEngineJob> worker;
            if (!runningJobs.get(id, worker)) continue;
            if (auto local = std::dynamic_pointer_cast<LocalEventEngineJob>(worker); local && local->attempt)
                local->attempt->withdraw(id.type);
            // A participating scheduler has no local owner to record the cancellation.
            if (id.type == EventEngineJobType::Parse && id.pid.shotType == ShotType::SequenceEntry &&
                !sequences.contains(EngineJobID(id.pid.sequenceEntryID.seqID)))
                jobMetadata.at(id).parseWithdrawn = true;
            active.emplace_back(id, worker);
        }

        queuedJobs.getKeys(queued);
        for (const auto& id : queued) _cancelJob(id);
        // Idle plans have no worker or queued entry to trigger finalization.
        for (const auto& id : sequences) {
            std::shared_ptr<SequenceJob> owner;
            if (getActiveSequenceJob(id.seqid, owner)) completeSequenceJob(owner);
        }
    }
    for (const auto& [id, worker] : active) {
        std::shared_ptr<EventEngineManager> manager;
        if (getManager(id, manager)) manager->abortJob(worker);
    }
    stopAll();
}

void LocalEventEngineScheduler::stopAll()
{
    std::set<EngineID> ids;
    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;
    engineManagers.getKeys(ids);

    for (auto& id : ids) {
        if (engineManagers.get(id, manager) && (manager != 0)) {
            manager->getEngine(engine);
            if (engine != 0) {
                engine->stop();
            }
        }
    }
}

void LocalEventEngineScheduler::clearAll()
{
    std::set<EngineID> ids;
    engineManagers.getKeys(ids);
    for (const auto& id : ids) clearEngine(id);
}

std::set<EngineJobID> LocalEventEngineScheduler::getJobIDs(const EventEngineJobList& jobListType) const
{
    std::lock_guard lock(jobMutex);

    std::set<EngineJobID> jobIDs;
    std::set<EngineJobID> seqJobIDs;

    switch (jobListType)
    {
    case EventEngineJobList::Queued:
        queuedJobs.getKeys(jobIDs);
        queuedSequenceJobs.getKeys(seqJobIDs);
        break;
    case EventEngineJobList::Running:
        runningJobs.getKeys(jobIDs);
        if (currentSequenceJob != 0) {
            seqJobIDs.insert(currentSequenceJob->jobID);
        }
        break;
    case EventEngineJobList::Completed:
        completedParseJobs.getKeys(jobIDs);
        {
            std::set<EngineJobID> playJobIDs;
            completedPlayJobs.getKeys(playJobIDs);
            jobIDs.insert(playJobIDs.begin(), playJobIDs.end());
        }
        completedSequenceJobs.getKeys(seqJobIDs);
        break;
    case EventEngineJobList::Archived:
        break;
    default:
        break;
    }
    
    jobIDs.insert(seqJobIDs.begin(), seqJobIDs.end());
    return jobIDs;
}

std::vector<std::shared_ptr<EventEngineJob>> LocalEventEngineScheduler::getJobs(const EventEngineJobList& jobListType) const
{
    std::vector<std::shared_ptr<EventEngineJob>> jobs;

    switch (jobListType)
    {
    case EventEngineJobList::Queued:
        queuedJobs.getValues(jobs);
        break;
    case EventEngineJobList::Running:
        runningJobs.getValues(jobs);
        break;
    case EventEngineJobList::Completed:
        completedParseJobs.getValues(jobs);
        {
            std::vector<std::shared_ptr<EventEngineJob>> playJobs;
            completedPlayJobs.getValues(playJobs);
            jobs.insert(jobs.end(), playJobs.begin(), playJobs.end());
        }
        break;
    case EventEngineJobList::Archived:
        break;
    default:
        break;
    }

    return jobs;
}

bool LocalEventEngineScheduler::getJob(const EngineJobID& id, std::shared_ptr<EventEngineJob>& job) const
{
    std::shared_ptr<EventEngineJob> found;
    {
        std::lock_guard lock(jobMutex);
        if (id.type == EventEngineJobType::Parse) findJob(id.pid, found);
        if (id.type == EventEngineJobType::Play) findJob(id.sid, found);
    }
    if (!found) return false;
    job = std::move(found);
    return true;
}

void LocalEventEngineScheduler::cancelJob(const EngineJobID& jobID)
{
    if (jobID.type == EventEngineJobType::Sequence) return cancelSequence(jobID.seqid);
    std::shared_ptr<EventEngineJob> job;
    {
        std::lock_guard lock(jobMutex);
        if (!runningJobs.get(jobID, job)) return _cancelJob(jobID);
        if (auto local = std::dynamic_pointer_cast<LocalEventEngineJob>(job); local && local->attempt)
            local->attempt->withdraw(jobID.type);
        // The worker may already have selected jobComplete before we reach abortJob.
        // Keep the request until removal from runningJobs under this same lock.
        const auto& id = jobMetadata.find(jobID)->first;
        if (id.type == EventEngineJobType::Parse && id.pid.shotType == ShotType::SequenceEntry) {
            jobMetadata.at(id).parseWithdrawn = true;
        }
    }
    std::shared_ptr<EventEngineManager> manager;
    if (getManager(jobID, manager)) manager->abortJob(job);
}

// Queued jobs have no worker to acknowledge cancellation.
void LocalEventEngineScheduler::_cancelJob(const EngineJobID& key)
{
    std::shared_ptr<EventEngineJob> job;
    if (!queuedJobs.get(key, job) || !job) return;
    const auto id = jobMetadata.find(key)->first;
    if (auto local = std::dynamic_pointer_cast<LocalEventEngineJob>(job); local && local->attempt)
        local->attempt->withdraw(id.type);
    queuedJobs.remove(id);
    completeJob(id, job, EngineJobStatus::Canceled, true);
}

namespace {
void markTerminal(EventEngineJob& job, EngineJobStatus status)
{
    if (status == EngineJobStatus::Archived) job.markArchived();
    else if (status == EngineJobStatus::Canceled) job.markCancelled();
    else job.markComplete();
}
}

void LocalEventEngineScheduler::completeJob(const EngineJobID& id, const std::shared_ptr<EventEngineJob>& job,
                                            EngineJobStatus status, bool skipped)
{
    auto& history = id.type == EventEngineJobType::Parse ? completedParseJobs : completedPlayJobs;
    std::shared_ptr<EventEngineJob> retired;
    EngineJobID retiredID;
    const bool evicted = history.addAndRemove(id, job, retired, &retiredID);
    queueJobUpdate(id, EventEngineJobList::Completed, status);
    // Signal even if the target prepared a successful ParseComplete before
    // withdrawal. The only stop listener is the parent's condition wait.
    if (id.type == EventEngineJobType::Parse && status == EngineJobStatus::Canceled) {
        if (auto local = std::dynamic_pointer_cast<LocalEventEngineJob>(job); local && local->parentParseWait) {
            local->parentParseWait->source.request_stop();
        }
    }
    // Native jobs have lock-only setters and tickets expect immediate status.
    // Custom overrides may call the scheduler, so run them in FIFO order at dispatch.
    if (typeid(*job) == typeid(LocalEventEngineJob)) markTerminal(*job, status);
    else pendingUpdates.back().terminalJob = job;
    updateSequenceJobStatus(id, status, skipped);
    if (evicted) {
        queueJobUpdate(retiredID, EventEngineJobList::Archived, EngineJobStatus::Archived);
        pendingUpdates.back().terminalJob = std::move(retired);
        jobMetadata.erase(retiredID);
    }
    jobCondition.notify_all();
}

std::shared_ptr<Shot> LocalEventEngineScheduler::createShot(const ShotConfig& shotConfig, const std::shared_ptr<STI::Engine::RawEventGroup>& eventGroup)
{
    auto shot = std::make_shared<LocalShot>(shotConfig, eventGroup);
    return shot;
}

void LocalEventEngineScheduler::jobComplete(const EngineJobID& key)
{
    finishJob(key, EngineJobStatus::Completed);
}

void LocalEventEngineScheduler::jobCanceled(const EngineJobID& key)
{
    finishJob(key, EngineJobStatus::Canceled);
}

void LocalEventEngineScheduler::finishJob(const EngineJobID& key, EngineJobStatus status)
{
    // The worker has finished writing. No virtual getter runs under jobMutex.
    std::shared_ptr<EventEngineJob> job;
    if (!runningJobs.get(key, job) || !job) return;
    const auto& messages = job->getParsingMessages();
    EngineParsingMessageCount parsing(messages);
    EnginePlayingMessageCount playing(job->getPlayMessages());

    std::lock_guard lock(jobMutex);
    if (!runningJobs.contains(key)) return;
    auto& [id, metadata] = *jobMetadata.find(key);
    metadata.parsing = parsing;
    metadata.playing = playing;
    runningJobs.remove(id);
    if (id.type == EventEngineJobType::Parse && id.pid.shotType == ShotType::SequenceEntry) {
        const auto& entry = id.pid.sequenceEntryID;
        std::shared_ptr<SequenceJob> owner;
        // Only the accepting scheduler has a SequenceJob. A participating
        // scheduler must also honor withdrawal before retiring its worker.
        const bool withdrawn = metadata.parseWithdrawn;
        if (withdrawn) status = EngineJobStatus::Canceled;
        if (getActiveSequenceJob(entry.seqID, owner)) {
            if (owner->sequenceResult->canceled) status = EngineJobStatus::Canceled;
            if (status == EngineJobStatus::Completed)
                mergeAnalysis(owner->analysis, metadata.declarations, "timing " + entry.seqIndex.print());
            metadata.declarations.clear();

            auto& row = owner->sequenceResult->outcomes.at(entry.seqIndex);
            if (status == EngineJobStatus::Canceled && row.execution == SequenceExecution::Pending) {
                // The first error wins even if cancellation arrived during diagnostic I/O.
                // Withdrawing after Parsed can leave no error message at all.
                for (const auto& message : messages) {
                    if (message.getType() != ParsingMessageType::Error) continue;
                    row.reason = message.getName();
                    row.execution = SequenceExecution::ParseFailed;
                    if (auto local = std::dynamic_pointer_cast<LocalEventEngineJob>(job); local && local->attempt) {
                        // The shared attempt records withdrawal before stopping a worker.
                        // A device can legitimately use the same name as an engine diagnostic.
                        const auto first = local->attempt->decision();
                        if (first.cause == LocalEventEngineJob::Attempt::Cause::Withdrawal)
                            row.execution = SequenceExecution::Canceled;
                        else if (!first.reason.empty())
                            row.reason = first.reason;
                    }
                    break;
                }
                if (withdrawn && row.execution == SequenceExecution::Pending) {
                    row.execution = SequenceExecution::Canceled;
                    row.reason = "Parse withdrawn";
                }
            }
        }
    }
    completeJob(id, job, status, false);
}

void LocalEventEngineScheduler::saveFailedSequenceParse(const std::shared_ptr<EventEngineJob>& job)
{
    if (job == 0) return;

    auto jobID = job->getJobID();
    if (jobID.type != EventEngineJobType::Parse) return;
    if (jobID.pid.shotType != ShotType::SequenceEntry) return;

    std::shared_ptr<EventEngine> eventEngine;
    if (!job->getEngine(eventEngine) || eventEngine == 0) return;

    std::shared_ptr<ParseResult> parseResult;
    if (!eventEngine->getParseResult(jobID.pid, parseResult) || parseResult == 0) return;

    auto localPersistenceManager = std::dynamic_pointer_cast<LocalPersistenceManager>(persistenceManager);
    if (localPersistenceManager == 0) return;

    // A diagnostic write must never prevent the worker's terminal signal.
    try {
        localPersistenceManager->saveSequenceParseResult(
            jobID.pid, parseResult, job->getStatus(), job->getJobOwner() == localDeviceID);
    }
    catch (...) {
        localDevice->log() << "Could not persist failed parse " << jobID.pid.print() << "\n";
    }
}

bool LocalEventEngineScheduler::getSequenceIDForJob(const EngineJobID& jobID, SequenceID& seqid) const
{
    if (jobID.type == EventEngineJobType::Parse && jobID.pid.shotType == ShotType::SequenceEntry) {
        seqid = jobID.pid.sequenceEntryID.seqID;
        return true;
    }

    if (jobID.type == EventEngineJobType::Play && jobID.sid.parseID.shotType == ShotType::SequenceEntry) {
        seqid = jobID.sid.parseID.sequenceEntryID.seqID;
        return true;
    }

    return false;
}

bool LocalEventEngineScheduler::getActiveSequenceJob(const SequenceID& seqid, std::shared_ptr<SequenceJob>& job) const
{
    if (currentSequenceJob != 0 && currentSequenceJob->jobID.seqid == seqid) {
        job = currentSequenceJob;
        return true;
    }

    EngineJobID seqJobID(seqid);
    return queuedSequenceJobs.get(seqJobID, job) && job != 0;
}

bool LocalEventEngineScheduler::getSequenceJob(const SequenceID& seqid, std::shared_ptr<SequenceJob>& job) const
{
    if (getActiveSequenceJob(seqid, job)) {
        return true;
    }

    EngineJobID seqJobID(seqid);
    return completedSequenceJobs.get(seqJobID, job) && job != 0;
}

bool LocalEventEngineScheduler::getSequenceJobForQueuedJob(const EngineJobID& queuedJobID, std::shared_ptr<SequenceJob>& job) const
{
    SequenceID seqid;
    if (!getSequenceIDForJob(queuedJobID, seqid)) {
        return false;
    }

    EngineJobID seqJobID(seqid);
    return queuedSequenceJobs.get(seqJobID, job) && job != 0;
}

void LocalEventEngineScheduler::recordSequenceSave(const ShotID& id, const SequenceOutcome& outcome)
{
    std::lock_guard lock(jobMutex);
    std::shared_ptr<SequenceJob> owner;
    if (getActiveSequenceJob(id.parseID.sequenceEntryID.seqID, owner)) owner->recordSave(id, outcome);
}

void LocalEventEngineScheduler::updateSequenceJobStatus(const EngineJobID& id, EngineJobStatus status, bool skipped)
{
    SequenceID seqid;
    std::shared_ptr<SequenceJob> job;
    if (!getSequenceIDForJob(id, seqid) || !getActiveSequenceJob(seqid, job)) return;
    if (id.type == EventEngineJobType::Parse && status == EngineJobStatus::Canceled) {
        // A parsed engine can outlive the canceled parse's history entry.
        // Withdraw its queued play while the parse is still pending so the
        // parse supplies the row's diagnostic and owns the final settlement.
        const auto& shots = job->sequenceResult->shots;
        auto play = shots.find(id.pid.sequenceEntryID.seqIndex);
        if (play != shots.end()) _cancelJob(play->second);
    }
    job->settle(id, status, skipped);
    completeSequenceJob(job);
}

void LocalEventEngineScheduler::promoteSequenceJob(const std::shared_ptr<SequenceJob>& job)
{
    if (job == 0) return;

    queuedSequenceJobs.remove(job->jobID);
    currentSequenceJob = job;

    auto message = std::make_shared<STI::Device::EngineJobUpdateDeviceMessage>(localDeviceID);
    message->toRunningList(currentSequenceJob);
    pendingUpdates.push_back({std::move(message)});
}

// Called under jobMutex on submission, seal, cancellation and worker return.
// A completed run must not depend on another job arriving or a free engine.
void LocalEventEngineScheduler::completeSequenceJob(const std::shared_ptr<SequenceJob>& job)
{
    // Freeze recipients at settlement. Later parses can add requests or invalidate a key
    // before the scheduler drains the FIFO outside jobMutex.
    if (auto events = job->takeProgress(); !events.empty()) {
        auto& update = pendingUpdates.emplace_back();
        update.progress = std::move(events);
        update.recipients = job->analysis;
        update.admission = job->admission;
        jobCondition.notify_all();
    }
    if (!job->finalize()) return;
    ++schedulingRevision;
    if (currentSequenceJob == job) currentSequenceJob.reset();
    queuedSequenceJobs.remove(job->jobID);
    std::shared_ptr<SequenceJob> retired;
    completedSequenceJobs.addAndRemove(job->jobID, job, retired);
    auto local = std::dynamic_pointer_cast<LocalPersistenceManager>(persistenceManager);
    // The live plan can have a user destructor that reads scheduler state.
    auto live = local ? local->cacheFinalSequence(job->sequenceResult) : nullptr;
    auto message = std::make_shared<STI::Device::EngineJobUpdateDeviceMessage>(localDeviceID);
    message->toCompleteList(job);
    // Keep the submission reference through final dispatch. Release it outside
    // jobMutex even for an empty, canceled or unobserved sequence.
    pendingUpdates.push_back({std::move(message), {}, std::move(retired), std::move(live),
                              job->analysis.empty() ? nullptr : job, std::move(job->inputs)});
    jobCondition.notify_all();
}

void LocalEventEngineScheduler::refreshSequenceJobs(const std::set<EngineJobID>& queuedJobIDs)
{
    if (currentSequenceJob) return;

    // Registration alone gives no priority. Compare eligible entries across
    // types independently of the registry order and per-parse play priority.
    const EngineJobID* oldest = nullptr;
    std::shared_ptr<SequenceJob> nextJob;
    for (const auto& entry : queuedJobIDs) {
        if (oldest && !detail::earlierSequenceEntry(entry, *oldest)) continue;
        std::shared_ptr<SequenceJob> candidate;
        if (getSequenceJobForQueuedJob(entry, candidate)) {
            oldest = &entry;
            nextJob = candidate;
        }
    }
    if (nextJob) promoteSequenceJob(nextJob);
}

LocalEventEngineScheduler::Assignment LocalEventEngineScheduler::assignPlayJobs(
    std::unique_lock<std::mutex>& jobLock, const std::set<EngineJobID>& queuedJobIDs, std::set<EngineID>& freeEngines)
{
    EngineID engineID;

    for (auto& jobID : queuedJobIDs) {
        if (jobID.type != EventEngineJobType::Play) {
            continue; //only process play jobs
        }

        //check if the associated parse job was canceled
        if (isCanceledJob(jobID.pid)) {
            _cancelJob(jobID);  //cancel play if parse was canceled
            continue;
        }

        if (!findParsedEngine(jobID.pid, freeEngines, engineID)) {
            EngineJobID parseJobID;
            parseJobID.type = EventEngineJobType::Parse;
            parseJobID.pid = jobID.pid;

            if (queuedJobs.contains(parseJobID) || runningJobs.contains(parseJobID)) {
                continue; //defer play while parse is queued or running
            }

            // EventEngineManager records scheduler completion just before it clears
            // its running flag. Refresh the manager directly so a play submitted in
            // that small window is deferred or assigned instead of being canceled.
            std::shared_ptr<EventEngineJob> completedParseJob;
            std::shared_ptr<EventEngineManager> completedParseManager;
            const bool hasCompletedParseEngine = completedParseJobs.get(parseJobID, completedParseJob)
                && completedParseJob != nullptr
                && engineManagers.get(jobMetadata.at(parseJobID).engine, completedParseManager)
                && completedParseManager != nullptr;

            if (hasCompletedParseEngine && completedParseManager->jobRunning()) {
                continue;
            }

            if (hasCompletedParseEngine && completedParseManager->isParsed(jobID.pid)) {
                engineID = jobMetadata.at(parseJobID).engine;
            }
            else {
                _cancelJob(jobID);  //no parsed engine and no parse capable of producing one
                continue;
            }
        }
    
        if (assignJob(jobLock, jobID, engineID) == Assignment::Refresh) return Assignment::Refresh;
    }
    return Assignment::NoChange;
}

int LocalEventEngineScheduler::getTargetPool(const EngineJobID& jobID)
{
    return jobMetadata.at(jobID).config.targetEnginePool;
}

LocalEventEngineScheduler::Assignment LocalEventEngineScheduler::assignParseJobs(
    std::unique_lock<std::mutex>& jobLock, const std::set<EngineJobID>& queuedJobIDs, std::set<EngineID>& freeEngines)
{
    EngineID engineID;

    for (auto& jobID : queuedJobIDs) {
        if (jobID.type != EventEngineJobType::Parse) {
            continue; //only process parse jobs
        }
        
        int targetEnginePool = getTargetPool(jobID);

        if (targetEnginePool == 0) {
            //async engine pool, assign engineID #0 if available
            EngineID asyncEngineID(0);
            auto it = freeEngines.find(asyncEngineID);
            
            if (it == freeEngines.end()) continue;
            engineID = *it;
        }
        else if (!findOldestParsedEngine(freeEngines, engineID)) continue;

        if (assignJob(jobLock, jobID, engineID) == Assignment::Refresh) return Assignment::Refresh;
    }
    return Assignment::NoChange;
}

void LocalEventEngineScheduler::assignJobs()
{
    std::unique_lock<std::mutex> jobLock(jobMutex);

    std::set<EngineID> allEngines;
    std::set<EngineID> freeEngines;
    std::set<EngineJobID> queuedJobIDs;     //sorted by priority

    std::set<EngineJobID> filteredJobsIDs;

    std::shared_ptr<EventEngineManager> manager;

    while (running || !pendingUpdates.empty()) {
        if (!pendingUpdates.empty()) {
            {
                auto update = std::move(pendingUpdates.front());
                pendingUpdates.pop_front();
                jobLock.unlock();
                if (update.terminalJob) markTerminal(*update.terminalJob, update.message->jobStatus);
                if (update.finalized || !update.progress.empty()) dispatchAnalysis(update);
                if (update.inputs) update.inputs->sealCollections();
                if (update.message) sendMessage(update.message);
            } // release the message and any evicted jobs before relocking
            jobLock.lock();
            continue;
        }
        engineManagers.getKeys(allEngines);
        queuedJobs.getKeys(queuedJobIDs);
        freeEngines.clear();

        //check for available engines
        for (auto& id : allEngines) {
            if (engineManagers.get(id, manager) && manager != 0 && !manager->jobRunning()) {
                freeEngines.insert(id);
            }
        }

        const auto assignableJobCount = queuedJobs.size();

        if (!freeEngines.empty() && assignableJobCount > 0) {
            std::set<EngineJobID>* assignableJobIDs = &queuedJobIDs;

            if (sequenceSchedulingMode.load() == SequenceSchedulingMode::Normal) {
                refreshSequenceJobs(queuedJobIDs);

                if (currentSequenceJob != 0 &&
                    !currentSequenceJob->isDone() &&
                    currentSequenceJob->hasPriority(queuedJobIDs)) {
                    currentSequenceJob->filter(queuedJobIDs, filteredJobsIDs);
                    assignableJobIDs = &filteredJobsIDs;
                }
            }

            // Rebuild priorities and availability after assignment or a stale policy check.
            if (assignPlayJobs(jobLock, *assignableJobIDs, freeEngines) == Assignment::Refresh ||
                assignParseJobs(jobLock, *assignableJobIDs, freeEngines) == Assignment::Refresh) continue;
        }

        if (!pendingUpdates.empty()) continue;
        if (queuedJobs.size() == 0) {
            jobCondition.wait(jobLock, [this] { return !running || !pendingUpdates.empty() || queuedJobs.size() > 0; } );
        }
        else if (assignableJobCount == queuedJobs.size()) {
            //no assignments made, wait for job completion or new job
            //100 ms timeout to recheck
            jobCondition.wait_for(jobLock, std::chrono::milliseconds(100));
        }
    }

}


bool LocalEventEngineScheduler::isCanceledJob(const STI::Engine::ParseID& parseID)
{
    auto it = jobMetadata.find(EngineJobID(parseID));
    return it != jobMetadata.end() && it->second.status == EngineJobStatus::Canceled;
}

bool LocalEventEngineScheduler::satisfiesConflictPolicy(const EngineConflictPolicy& policy, const std::shared_ptr<EventEngineJob>& runningJob,
                                                        const EventEngineJobType& newJobType,
                                                        const EngineID& engineID)
{
    if (runningJob == 0) return true;

    if (runningJob->getJobID().type == EventEngineJobType::Parse) {
        
        if (newJobType == EventEngineJobType::Parse) {
            //Parse vs Parse
            return policy.parseWhenParsing(runningJob->getEngineID(), engineID);
        }
        else if (newJobType == EventEngineJobType::Play) {
            //Parse vs Play
            return policy.playWhenParsing(runningJob->getEngineID(), engineID);
        }
    }
    else if (runningJob->getJobID().type == EventEngineJobType::Play) {
        
        if (newJobType == EventEngineJobType::Parse) {
            //Play vs Parse
            return policy.parseWhenPlaying(runningJob->getEngineID(), engineID);
        }
        else if (newJobType == EventEngineJobType::Play) {
            //Play vs Play (this should never happen as only one play job per engine is allowed)
            return false; //cannot play when playing
        }
    }
    return true;
}

void LocalEventEngineScheduler::unloadEngines(const EngineConflictPolicy& policy, const EventEngineJobType& type, const EngineID& engineID)
{
    //unload other engines according to policy, based on job type running on engineID

    std::shared_ptr<EventEngineManager> manager;
    std::set<EngineID> engineIDs;
    engineManagers.getKeys(engineIDs);

    for (auto& id : engineIDs) {
        if (id == engineID) continue;
        
        if (type == EventEngineJobType::Parse && policy.unloadAfterParsing(engineID, id)) {
            // engineID is parsing, unload other engines as per policy
            if (engineManagers.get(id, manager) && manager != 0) {
                manager->unloadEngine();
            }
        }
        else if (type == EventEngineJobType::Play && policy.unloadAfterPlaying(engineID, id)) {
            // engineID is playing, unload other engines as per policy
            if (engineManagers.get(id, manager) && manager != 0) {
                manager->unloadEngine();
            }
        }
    }
}

LocalEventEngineScheduler::Assignment LocalEventEngineScheduler::assignJob(
    std::unique_lock<std::mutex>& jobLock, const EngineJobID& jobID, const EngineID& engineID)
{
    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<EventEngineJob> job;

    if (!engineManagers.get(engineID, manager) || !manager || manager->jobRunning() ||
        !queuedJobs.get(jobID, job) || !job) return Assignment::NoChange;

    // Device policies can query the scheduler. Pin the policy and running jobs
    // while unlocked, then discard decisions spanning a change to either list.
    std::vector<std::shared_ptr<EventEngineJob>> active;
    runningJobs.getValues(active);
    if (!active.empty()) {
        auto policy = conflictPolicy;
        const auto revision = schedulingRevision;
        jobLock.unlock();
        const bool allowed = std::all_of(active.begin(), active.end(), [&](const auto& other) {
            return satisfiesConflictPolicy(*policy, other, jobID.type, engineID);
        });
        policy.reset(); // a replaced policy may also reenter on destruction
        jobLock.lock();
        if (!running || revision != schedulingRevision) return Assignment::Refresh;
        if (!allowed) return Assignment::NoChange;
    }

    switch (jobID.type)
    {
    case EventEngineJobType::Parse:
        if (manager->isParsed(jobID.pid)) {
            //already parsed on this engine
            return Assignment::NoChange;
        }
        break;
    case EventEngineJobType::Play:
        if (!manager->isParsed(jobID.pid)) {
            //not parsed on this engine
            return Assignment::NoChange;
        }
        break;
    }

    if (!manager->reserveJob(job)) return Assignment::NoChange;

    queuedJobs.remove(jobID);
    runningJobs.add(jobID, job);
    jobMetadata.at(jobID).engine = engineID;
    queueJobUpdate(jobID, EventEngineJobList::Running, EngineJobStatus::Running);

    // Only this thread assigns engines. Finish the transition before letting
    // callbacks observe it, and finish unloading before the next assignment.
    auto policy = conflictPolicy;
    jobLock.unlock();
    manager->startJob();
    unloadEngines(*policy, jobID.type, engineID);
    policy.reset();
    jobLock.lock();
    return Assignment::Refresh;
}

bool LocalEventEngineScheduler::findParsedEngine(const STI::Engine::ParseID& parseID, 
                                                 std::set<EngineID>& freeEngines, EngineID& engineID)
{
    std::shared_ptr<EventEngineManager> manager;
    bool found = false;

    for (auto& id : freeEngines) {
        if (engineManagers.get(id, manager) && manager != 0 && manager->isParsed(parseID)) {
            engineID = id;
            found = true;
            break;
        }
    }

    return found;
}

bool LocalEventEngineScheduler::findOldestParsedEngine(std::set<EngineID>& freeEngines, EngineID& engineID)
{
    std::shared_ptr<EventEngineManager> manager;
    STI::Utils::TimeStamp oldest;

    bool found = false;

    for (auto& id : freeEngines) {
        if (id.getNumber() == 0) continue; //skip async engine ID

        if (engineManagers.get(id, manager) && manager != 0) {
 
            //first time through, found == false, so we initialize with the first timestamp
            if (!found || manager->getLastParseID().parseTimestamp < oldest) {
                oldest = manager->getLastParseID().parseTimestamp;
                engineID = id;
                found = true;
            }
        }
    }

    return found;
}

void LocalEventEngineScheduler::handleMessage(const std::shared_ptr<EngineSchedulerMessage>& mess)
{
    typedef EngineSchedulerMessage::SchedulerMessageType MessageType;

    //ParseComplete, YieldParse, PartialParse, PlayReady, YieldPlay
    
    std::shared_ptr<EventEngineManager> manager;

    switch(mess->schedulerMessageType) {
        case MessageType::ParseComplete:
            if (getManager(mess->jobID, manager)) {
                manager->handleParseMessage(mess);
            }
        break;

        case MessageType::YieldParse:
        break;
        
        case MessageType::PlayReady:
            if (getManager(mess->jobID, manager)) {
                manager->handlePlayReadyMessage(mess);
            }
        break;
        
        case MessageType::PlayComplete:
            if (getManager(mess->jobID, manager)) {
                manager->handlePlayCompleteMessage(mess);
            }
        break;
    }
}

bool LocalEventEngineScheduler::getManager(const EngineJobID& jobID, std::shared_ptr<EventEngineManager>& manager) const
{
    std::lock_guard lock(jobMutex);
    return runningJobs.contains(jobID) && engineManagers.get(jobMetadata.at(jobID).engine, manager) && manager;
}

bool LocalEventEngineScheduler::findJob(const ParseID& parseID, std::shared_ptr<EventEngineJob>& job) const
{
    // std::unique_lock<std::mutex> jobLock(jobMutex);
    
    EngineJobID jobID;
    jobID.type = EventEngineJobType::Parse;
    jobID.pid = parseID;

    bool success = completedParseJobs.get(jobID, job);

    if (!success) {
        success = runningJobs.get(jobID, job);
    }
    if (!success) {
        success = queuedJobs.get(jobID, job);
    }

    return success && (job != 0);
}

bool LocalEventEngineScheduler::findJob(const ShotID& shotID, std::shared_ptr<EventEngineJob>& job) const
{
    // std::unique_lock<std::mutex> jobLock(jobMutex);
    
    EngineJobID jobID;
    jobID.type = EventEngineJobType::Play;
    jobID.sid = shotID;
    jobID.pid = shotID.parseID;

    bool success = completedPlayJobs.get(jobID, job);

    if (!success) {
        success = runningJobs.get(jobID, job);
    }
    if (!success) {
        success = queuedJobs.get(jobID, job);
    }

    return success && (job != 0);
}

bool LocalEventEngineScheduler::getParsedEngine(const ParseID& parseID, std::shared_ptr<LocalEventEngine>& engine) const
{
    std::shared_ptr<EventEngineJob> job;
    std::shared_ptr<EventEngineManager> manager;

    EngineJobID jobID;
    jobID.type = EventEngineJobType::Parse;
    jobID.pid = parseID;

    if (completedParseJobs.get(jobID, job) && job !=0 
        && engineManagers.get(job->getEngineID(), manager) && manager != 0) 
    {        
        manager->getEngine(engine);   
        return engine != 0 && engine->getLastParseID() == parseID;
    }

    return false;
}

bool LocalEventEngineScheduler::getParseResult(const ParseID& parseID, std::shared_ptr<ParseResult>& parseResult) const
{
    if (searchingParseResult) return false;

    std::unique_lock<std::mutex> resultLock(parseResultMutex);
    searchingParseResult = true;

    std::shared_ptr<LocalEventEngine> engine;

    bool success = false;

    if (getParsedEngine(parseID, engine)) {
        success = engine->getParseResult(parseID, parseResult);
    }
    else {
        //ParseResult is not in engine anymore; check for result in PersistenceManager
        success = persistenceManager != 0 && persistenceManager->getParseResult(parseID, parseResult);
    }

    searchingParseResult = false;
    return success;
}

bool LocalEventEngineScheduler::getShotResult(const ShotID& shotID, std::shared_ptr<ShotResult>& shotResult) const
{
    if (searchingShotResult) return false;

    std::unique_lock<std::mutex> resultLock(shotResultMutex);
    searchingShotResult = true;

    std::shared_ptr<LocalEventEngine> engine;

    bool success = false;

    if (findRunningEngine(shotID, engine) || findCompletedEngine(shotID, engine)) {
        success = engine->getShotResult(shotID, shotResult);
    }

    if (!success) {
        success = persistenceManager != 0 && persistenceManager->getShotResult(shotID, shotResult);
    }

    searchingShotResult = false;
    return success;
}

bool LocalEventEngineScheduler::getLastParseResult(const EngineID& engineID, std::shared_ptr<ParseResult>& parseResult) const
{
    if (searchingParseResult) return false;

    std::unique_lock<std::mutex> resultLock(parseResultMutex);
    searchingParseResult = true;

    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;

    bool success = engineManagers.get(engineID, manager) && manager != 0
        && manager->getEngine(engine) && engine != 0
        && engine->getLastParseResult(parseResult);

    searchingParseResult = false;
    return success;
}

bool LocalEventEngineScheduler::getLastShotResult(const EngineID& engineID, std::shared_ptr<ShotResult>& shotResult) const
{
    if (searchingShotResult) return false;

    std::unique_lock<std::mutex> resultLock(shotResultMutex);
    searchingShotResult = true;

    std::shared_ptr<EventEngineManager> manager;
    std::shared_ptr<LocalEventEngine> engine;

    bool success = engineManagers.get(engineID, manager) && manager != 0
        && manager->getEngine(engine) && engine != 0
        && engine->getLastShotResult(shotResult);

    searchingShotResult = false;
    return success;
}


bool LocalEventEngineScheduler::findRunningEngine(const ShotID& shotID, std::shared_ptr<LocalEventEngine>& engine) const
{
    std::shared_ptr<EventEngineManager> manager;
    return getManager(EngineJobID(shotID), manager) && manager->getEngine(engine);
}


bool LocalEventEngineScheduler::findCompletedEngine(const ShotID& shotID, std::shared_ptr<LocalEventEngine>& engine) const
{
    std::shared_ptr<EventEngineJob> job;
    std::shared_ptr<EventEngineManager> manager;

    EngineJobID jobID;
    jobID.type = EventEngineJobType::Play;
    jobID.sid = shotID;
    jobID.pid = shotID.parseID;

    if (completedPlayJobs.get(jobID, job) && job !=0 
        && engineManagers.get(job->getEngineID(), manager) && manager != 0) 
    {       
        manager->getEngine(engine);
        return engine != 0;
    }

    return false;
}

void LocalEventEngineScheduler::definePlayMessageIDs()
{
	// playMessageIDs["Missing Channel"] 					= 30;
	// playMessageIDs["Incorrect Output Type"]  			= 31;
    playMessageIDs["Cannot Play Abstract Shot"]             = 70;
    playMessageIDs["Bad engine state"]                      = 71;
    playMessageIDs["Owned devices not PlayReady"]           = 72;
    playMessageIDs["Not Parsed"]                            = 73;
    playMessageIDs["Failed to contact owned device"]        = 74;
    playMessageIDs["PlayReady message invalid"]             = 75;
    playMessageIDs["PlayComplete message invalid"]          = 76;
    playMessageIDs["Play called while not PlayReady"]       = 77;
    playMessageIDs["Play parse ID mismatch"]                = 78;
    playMessageIDs["Failed to enter WaitingForTrigger"]     = 79;
    playMessageIDs["Failed to enter Playing"]               = 80;
    playMessageIDs["Play canceled"]                         = 81;
    playMessageIDs["Owned device state invalid"]            = 82;
    playMessageIDs["Owned device PlayReady timeout"]        = 83;
    playMessageIDs["Owned device trigger timeout"]          = 84;
    playMessageIDs["Owned device PlayComplete timeout"]     = 85;
    playMessageIDs["Incorrect Measurement Type"]            = 86;
    playMessageIDs["Device read failed"]                    = 87;
    playMessageIDs["Device write failed"]                   = 88;
    playMessageIDs["Missing Measurement Result"]            = 89;
}

const std::map<std::string, unsigned>& LocalEventEngineScheduler::getPlayMessageIDs()
{
    static std::once_flag initFlag;
    std::call_once(initFlag, []() {
        LocalEventEngineScheduler::definePlayMessageIDs();
    });

    return playMessageIDs;
}
