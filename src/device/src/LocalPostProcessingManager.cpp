#include "LocalPostProcessingManager.h"

#include <sti/device/Device.h>
#include <sti/device/DeviceMessage.h>
#include <sti/device/DeviceMessageDispatcher.h>
#include <sti/device/DeviceTrace.h>
#include <sti/device/PersistenceManager.h>
#include <sti/device/Logger.h>
#include <sti/engine/SequenceResult.h>
#include <sti/engine/ShotResult.h>

#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <exception>
#include <stdexcept>

using STI::Device::LocalPostProcessingManager;
using STI::Device::PostProcessWorkItem;
using STI::Device::PostProcessingFunction;
using STI::Device::PostProcessingTargetInfo;
using STI::Device::PostProcessingTargetBuilder;
using STI::Device::PostProcessingStatus;
using STI::Device::PostProcessingCompleteMessage;
using STI::Device::DeviceID;
using STI::Device::DeviceCollection;
using STI::Device::Device;
using STI::Device::PersistenceManager;
using STI::Device::DeviceMessageDispatcher;
using STI::Device::Logger;
using STI::Engine::ShotID;
using STI::Engine::PostProcessAdmission;
using STI::Engine::PostProcessIdentity;
using STI::Engine::ShotResult;
using STI::Utils::MetaData;


namespace
{
// EventQueue::stop moves the thread handle before joining. Identify the
// caller independently of that handle throughout all worker loops.
thread_local const LocalPostProcessingManager* workerManager = nullptr;

auto managerWorker(const LocalPostProcessingManager* manager, auto run)
{
    return [manager, run = std::move(run)] {
        workerManager = manager;
        run();
        workerManager = nullptr;
    };
}
}

LocalPostProcessingManager::LocalPostProcessingManager(const DeviceID& deviceID,
                                                       const std::shared_ptr<DeviceMessageDispatcher>& dispatcher,
                                                       const std::shared_ptr<DeviceCollection>& deviceCollection,
                                                       const std::shared_ptr<PersistenceManager>& persistenceManager,
                                                       Logger* logger)
: deviceID(deviceID), dispatcher(dispatcher), deviceCollection(deviceCollection),
  persistenceManager(persistenceManager), logger(logger),
  issuer(boost::uuids::to_string(boost::uuids::random_generator{}()))
{
}

LocalPostProcessingManager::~LocalPostProcessingManager()
{
    stop();
}

PostProcessingTargetBuilder LocalPostProcessingManager::addPostProcessingTarget(const std::string& name,
                                                                                PostProcessingFunction function,
                                                                                const std::string& description)
{
    // Both copying and destroying a Python capture can acquire the GIL.
    // Swap handles so a replaced callback is released after unlocking.
    auto callback = std::make_shared<const PostProcessingFunction>(std::move(function));
    PostProcessingTargetInfo* info = nullptr;
    {
        std::unique_lock<std::mutex> lock(registryMutex);
        TargetEntry& entry = targets[name];
        entry.function.swap(callback);
        entry.info.name = name;
        entry.info.description = description;
        entry.info.options.clear();   //re-registering a name resets its option hints
        info = &entry.info;
        if (!stopped && !worker.joinable()) {
            // If the second launch fails, keep the idle watchdog for a retry.
            if (!watchdog.joinable()) watchdog = std::thread(managerWorker(this, [this] { watch(); }));
            worker = std::thread(managerWorker(this, [this] { work(); }));
        }
    }

    //The builder points into the node-stable map entry; option hints declared
    //through it land directly on the stored discovery info.
    return PostProcessingTargetBuilder(*info);
}

std::vector<PostProcessingTargetInfo> LocalPostProcessingManager::getPostProcessingTargets() const
{
    std::unique_lock<std::mutex> lock(registryMutex);

    std::vector<PostProcessingTargetInfo> result;
    result.reserve(targets.size());
    for (const auto& entry : targets) {
        result.push_back(entry.second.info);   //pre-built; no per-call reconstruction
    }
    return result;
}

std::shared_ptr<const PostProcessingFunction> LocalPostProcessingManager::getTarget(const std::string& name) const
{
    std::lock_guard lock(registryMutex);
    auto it = targets.find(name);
    return it == targets.end() ? nullptr : it->second.function;
}

bool LocalPostProcessingManager::requestPostProcessing(const std::string& name,
                                                       const ShotID& shotID,
                                                       const DeviceID& shotOwnerID,
                                                       const MetaData& options)
{
    return admit(name, shotID, shotOwnerID, options, {}) == PostProcessAdmission::Accepted;
}

PostProcessAdmission LocalPostProcessingManager::admit(const std::string& name,
    const ShotID& shotID, const DeviceID& owner, const MetaData& options,
    const PostProcessIdentity& identity)
{
    PostProcessWorkItem item{name, shotID, owner, options, identity};
    std::string error;
    {
        std::lock_guard lock(registryMutex);
        if (!reserve(item, "direct/")) return Admission::Duplicate;
        if (stopped) error = "post-processing stopped";
        else if (!targets.contains(name)) error = "unregistered post-processing target: " + name;
        else if (!worker.joinable()) error = "post-processing worker unavailable";
        else if (current.stalled) error = "post-processing worker stalled";
        else if (pending.size() >= current.capacity) error = "post-processing queue full";
        else {
            pending.push_back(std::move(item));
            changed.notify_all();
            return Admission::Accepted;
        }
    }
    dispatchComplete(item, PostProcessingStatus::Failed, {}, error);
    return PostProcessAdmission::Rejected;
}

bool LocalPostProcessingManager::reserve(PostProcessWorkItem& item, const char* prefix)
{
    auto& id = item.identity.requestId;
    if (!id.empty()) return records.try_emplace({item.shotID, id}).second;

    do {
        id = prefix + issuer + "/" + std::to_string(nextNumber++);
    } while (!records.try_emplace({item.shotID, id}).second);
    return true;
}

void LocalPostProcessingManager::deliverRoute(PostProcessWorkItem& item, const Delivery& deliver,
                                               bool generated, bool active)
{
    // Only a definite Duplicate for a fresh, unnumbered request permits
    // another ID. A lost reply could mean the fit is already running.
    constexpr unsigned maxAttempts = 8;
    for (unsigned attempt = 0; ; ++attempt) {
        Admission result = Admission::Unreachable;
        if (active && deliver && attempt < maxAttempts) {
            try {
                result = deliver(item.identity);
            }
            catch (...) {
                // Transport exceptions are isolated to this invocation.
            }
        }
        {
            std::lock_guard guard(registryMutex);
            Invocation key{item.shotID, item.identity.requestId};
            records.at(key).forwarded = result;
            if (result != Admission::Unreachable) remember(key);
            if (generated && result == Admission::Duplicate) {
                item.identity.requestId.clear();
                reserve(item, "route/");
                active = !stopped;
                continue;
            }
        }
        if (result == Admission::Unreachable) {
            const char* error = !active ? "post-processing routing stopped" :
                attempt == maxAttempts ? "post-processing route ID collisions" :
                "post-processing route unavailable";
            dispatchComplete(item, PostProcessingStatus::Failed, {}, error);
        }
        return;
    }
}

PostProcessAdmission LocalPostProcessingManager::forward(PostProcessWorkItem item, Delivery deliver)
{
    const bool missingRoute = !deliver;
    const bool generated = item.identity.requestId.empty();
    std::string queueError;
    Route route;
    {
        std::lock_guard lock(registryMutex);
        if (!reserve(item, "route/")) return Admission::Duplicate;
        route = [this, item, generated, deliver = std::move(deliver)](bool active) mutable {
            deliverRoute(item, deliver, generated, active);
        };
        if (!stopped && !missingRoute && outstandingRoutes >= current.capacity + 1) {
            records.at({item.shotID, item.identity.requestId}).forwarded = Admission::Unreachable;
            queueError = "post-processing routing queue full";
        }
        else if (!stopped && !missingRoute) {
            try {
                routes.startWith([this](auto run) { return launchRoutingWorker(managerWorker(this, run)); });
                if (routes.addEvent([this, route](bool active) {
                    route(active);
                    std::lock_guard guard(registryMutex);
                    --outstandingRoutes;
                })) {
                    ++outstandingRoutes;
                    return Admission::Accepted;
                }
            }
            catch (const std::exception& e) {
                records.at({item.shotID, item.identity.requestId}).forwarded = Admission::Unreachable;
                queueError = std::string("post-processing routing worker unavailable: ") + e.what();
            }
        }
    }
    // A missing route fails immediately. A closed queue cancels a valid route.
    if (queueError.empty()) route(missingRoute);
    else dispatchComplete(item, PostProcessingStatus::Failed, {}, queueError);
    return Admission::Unreachable;
}

std::optional<PostProcessAdmission> LocalPostProcessingManager::forwardedAdmission(
    const ShotID& shotID, const std::string& requestId) const
{
    std::lock_guard lock(registryMutex);
    auto it = records.find({shotID, requestId});
    return it == records.end() ? std::nullopt : it->second.forwarded;
}

std::shared_ptr<const PostProcessingCompleteMessage> LocalPostProcessingManager::outcome(
    const ShotID& shotID, const std::string& requestId) const
{
    std::lock_guard lock(registryMutex);
    auto it = records.find({shotID, requestId});
    return it == records.end() ? nullptr : it->second.outcome;
}

PostProcessingTargetBuilder LocalPostProcessingManager::addPostProcessingSequenceTarget(
    const std::string& name, SequenceProcessingFunction function, const std::string& description)
{
    auto callback = std::make_shared<const SequenceProcessingFunction>(std::move(function));
    std::lock_guard lock(registryMutex);
    auto& entry = sequenceTargets[name];
    entry.function.swap(callback);
    entry.info = {name, description, {}};
    return PostProcessingTargetBuilder(entry.info);
}

std::vector<PostProcessingTargetInfo> LocalPostProcessingManager::getPostProcessingSequenceTargets() const
{
    std::lock_guard lock(registryMutex);
    std::vector<PostProcessingTargetInfo> result;
    for (const auto& [name, entry] : sequenceTargets) result.push_back(entry.info);
    return result;
}

void LocalPostProcessingManager::enqueueSequence(
    const std::shared_ptr<const STI::Engine::SequenceResult>& snapshot,
    const DeviceID& owner, const STI::Engine::SequenceInvocation& invocation)
{
    auto message = std::make_shared<SequencePostProcessingCompleteMessage>(DeviceTrace(deviceID));
    message->seqid = snapshot->seqid;
    message->owner = owner;
    message->targetDevice = invocation.request.target.device().deviceID();
    message->targetName = invocation.request.target.name();
    message->requestId = invocation.requestId;
    message->key = invocation.request.key;
    message->errorMessage = invocation.error;

    // The scheduler holds the submission through dispatch. Each queued request
    // needs its own reference, even while an earlier callback is running.
    auto inputs = snapshot->retainInputs();
    if (!inputs && message->errorMessage.empty()) {
        message->errorMessage = snapshot->inputError();
        if (message->errorMessage.empty()) message->errorMessage = "Sequence inputs expired";
    }

    std::unique_lock lock(registryMutex);
    if (!finalRecords.try_emplace({snapshot->seqid, invocation.requestId}).second) return;
    if (message->errorMessage.empty()) {
        auto target = sequenceTargets.find(message->targetName);
        if (stopped) message->errorMessage = "Sequence processing stopped";
        else if (target == sequenceTargets.end()) message->errorMessage = "Unknown sequence target";
        else if (invocation.request.collect || invocation.request.wait)
            message->errorMessage = "Collection is unavailable in end-only analysis";
        else try {
            finals.startWith([this](auto run) { return std::thread(managerWorker(this, std::move(run))); });
            // Copy only the handle under the registry lock. Each consumer gets
            // its own detached plan, copied on the final worker.
            if (finals.addEvent([this, snapshot, message, inputs = std::move(inputs),
                                 callback = target->second.function,
                                 options = invocation.request.options](bool execute) mutable {
                if (!execute) message->errorMessage = "Sequence processing stopped before execution";
                else try {
                    message->results = (*callback)(snapshot->copy(), options);
                    message->status = PostProcessingStatus::Success;
                }
                catch (const std::exception& e) { message->errorMessage = e.what(); }
                catch (...) { message->errorMessage = "Sequence callback failed"; }
                inputs.reset();
                publishSequence(message);
            })) return;
            message->errorMessage = "Sequence queue closed";
        }
        catch (const std::exception& e) { message->errorMessage = e.what(); }
    }
    lock.unlock();
    publishSequence(message);
}

void LocalPostProcessingManager::publishSequence(
    const std::shared_ptr<SequencePostProcessingCompleteMessage>& message)
{
    {
        std::lock_guard lock(registryMutex);
        FinalKey key{message->seqid, message->requestId};
        finalRecords.at(key) = message;
        finalHistory.push_back(key);
        if (finalHistory.size() > 4096) {
            finalRecords.erase(finalHistory.front());
            finalHistory.pop_front();
        }
    }
    if (dispatcher) {
        try { dispatcher->addMessage(std::make_shared<SequencePostProcessingCompleteMessage>(*message)); }
        catch (...) { /* The recorded outcome remains available. */ }
    }
}

std::shared_ptr<const STI::Device::SequencePostProcessingCompleteMessage>
LocalPostProcessingManager::sequenceOutcome(const STI::Engine::SequenceID& id, const std::string& requestId) const
{
    std::lock_guard lock(registryMutex);
    auto it = finalRecords.find({id, requestId});
    return it == finalRecords.end() ? nullptr : it->second;
}

void LocalPostProcessingManager::stop()
{
    std::call_once(closeOnce, [this] {
        std::deque<Route> forwarding;
        std::deque<Route> finalWork;
        std::deque<PostProcessWorkItem> abandoned;
        {
            std::lock_guard lock(registryMutex);
            stopped = true;
            abandoned.swap(pending);
            changed.notify_all();
            forwarding = routes.closeAndTakePending();
            finalWork = finals.closeAndTakePending();
        }
        for (auto& finish : finalWork) finish(false);
        for (auto& route : forwarding) route(false);
        for (const auto& item : abandoned) {
            dispatchComplete(item, PostProcessingStatus::Failed, {}, "post-processing stopped before execution");
        }
    });

    // Only an external stop joins. A worker cannot wait on its own joiner.
    if (workerManager == this) return;
    std::call_once(joinOnce, [this] {
        routes.stop();
        finals.stop();
        if (worker.joinable()) worker.join();
        if (watchdog.joinable()) watchdog.join();
    });
}

bool LocalPostProcessingManager::resolveOwnerPersistenceManager(const DeviceID& shotOwnerID,
                                                               std::shared_ptr<PersistenceManager>& ownerPM) const
{
    //Resolve the owning device's PersistenceManager (local or remote via the
    //abstract Device interface). A remote owner is reachable iff it was declared
    //as a partner on this device (addPartner puts a direct reference in the
    //collection, independent of server-chain locality).
    if (shotOwnerID == deviceID || shotOwnerID.empty()) {
        ownerPM = persistenceManager;
        return ownerPM != 0;
    }

    if (deviceCollection != 0) {
        std::shared_ptr<Device> dev;
        if (deviceCollection->get(shotOwnerID, dev) && dev != 0) {
            dev->getPersistenceManager(ownerPM);
        }
    }
    return ownerPM != 0;
}

void LocalPostProcessingManager::remember(const Invocation& key)
{
    // Count a timeout at settlement. If it ages out while still running,
    // defer only the record removal until the worker returns.
    completed.push_back(key);
    if (completed.size() > 4096) {
        const auto& oldest = completed.front();
        if (active && current.stalled && active->shotID == oldest.first &&
            active->identity.requestId == oldest.second) {
            activeOutsideWindow = true;
        }
        else {
            records.erase(oldest);
        }
        completed.pop_front();
    }
}

void LocalPostProcessingManager::configure(std::size_t capacity, unsigned fetchMs, unsigned fitMs)
{
    if (!capacity || capacity > 4096 || !fetchMs || !fitMs)
        throw std::invalid_argument("Expected queue capacity 1..4096 and positive timeouts in milliseconds");
    std::lock_guard guard(registryMutex);
    if (active || !pending.empty() || outstandingRoutes || stopped)
        throw std::logic_error("Configure post-processing while idle");
    current.capacity = capacity;
    current.fetchTimeoutMs = fetchMs;
    current.fitTimeoutMs = fitMs;
}

STI::Device::PostProcessingState LocalPostProcessingManager::state() const
{
    std::lock_guard guard(registryMutex);
    auto snapshot = current;
    snapshot.queueDepth = pending.size();
    snapshot.outstandingRoutes = outstandingRoutes;
    snapshot.records = records.size();
    snapshot.stopped = stopped;
    if (active) {
        snapshot.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
        snapshot.cancellationRequested = canceled || stopped || current.stalled;
    }
    return snapshot;
}

bool LocalPostProcessingManager::cancel(std::uint64_t run)
{
    std::lock_guard guard(registryMutex);
    if (!active || current.run != run || current.stalled || stopped || canceled) return false;
    canceled = true;
    return true;
}

void LocalPostProcessingManager::beginPhase(const char* phase, unsigned timeoutMs)
{
    current.phase = phase;
    started = Clock::now();
    deadline = started + std::chrono::milliseconds(timeoutMs);
    changed.notify_all();
}

void LocalPostProcessingManager::watch()
{
    std::unique_lock lock(registryMutex);
    for (;;) {
        changed.wait(lock, [&] { return active ? !current.stalled : stopped; });
        if (!active) return;
        auto limit = deadline;
        if (changed.wait_until(lock, limit, [&] { return !active || deadline != limit; })) continue;

        current.stalled = reportingStall = true;
        std::deque<PostProcessWorkItem> abandoned;
        abandoned.swap(pending);
        auto stalledItem = active;
        auto error = "post-processing " + current.phase + " timeout";
        lock.unlock();
        dispatchComplete(*stalledItem, PostProcessingStatus::Failed, {}, error);
        for (const auto& item : abandoned)
            dispatchComplete(item, PostProcessingStatus::Failed, {}, "post-processing worker stalled before execution");
        lock.lock();
        reportingStall = false;
        changed.notify_all();
    }
}

bool LocalPostProcessingManager::finishPhase(std::unique_lock<std::mutex>& lock)
{
    // Crossing a deadline before the watchdog gets scheduled is still a
    // timeout. Let it publish exactly once before retiring the active ID.
    if (Clock::now() >= deadline)
        changed.wait(lock, [&] { return current.stalled && !reportingStall; });
    return !current.stalled && !canceled;
}

void LocalPostProcessingManager::work()
{
    for (;;) {
        std::unique_lock lock(registryMutex);
        changed.wait(lock, [&] { return stopped || !pending.empty(); });
        if (stopped) return;
        auto item = std::make_shared<PostProcessWorkItem>(std::move(pending.front()));
        pending.pop_front();
        active = item;
        ++current.run;
        beginPhase("fetch", current.fetchTimeoutMs);
        lock.unlock();

        MetaData results;
        std::string error;
        bool success = false;
        try {
            results = execute(*item);
            success = true;
        }
        catch (const std::exception& e) {
            error = e.what();
        }
        catch (...) {
            error = "Unknown exception in post-processing";
        }

        lock.lock();
        if (!finishPhase(lock)) {
            success = false;
            error = "post-processing canceled";
        }
        bool timedOut = current.stalled;
        active.reset();
        if (activeOutsideWindow) {
            records.erase({item->shotID, item->identity.requestId});
            activeOutsideWindow = false;
        }
        current.phase = "idle";
        current.stalled = canceled = false;
        changed.notify_all();
        lock.unlock();

        if (!timedOut)
            dispatchComplete(*item, success ? PostProcessingStatus::Success : PostProcessingStatus::Failed,
                             results, error);
    }
}

MetaData LocalPostProcessingManager::execute(const PostProcessWorkItem& item)
{
    auto function = getTarget(item.targetName);
    if (!function) throw std::runtime_error("post-processing target removed");

    std::shared_ptr<PersistenceManager> ownerPM;
    if (!resolveOwnerPersistenceManager(item.shotOwnerID, ownerPM))
        throw std::runtime_error("post-processing owner device '" + item.shotOwnerID.getID() +
            "' is not reachable; declare it as a partner (addPartner) on the post-processing device");

    {
        std::unique_lock lock(registryMutex);
        if (!finishPhase(lock)) return {};
        if (stopped) throw std::runtime_error("post-processing stopped before fetch");
    }
    std::shared_ptr<ShotResult> shotResult;
    if (!ownerPM->getShotResult(item.shotID, shotResult) || !shotResult)
        throw std::runtime_error("shot result '" + item.shotID.print() + "' not found on owner device '" +
                                 item.shotOwnerID.getID() + "'");

    {
        std::unique_lock lock(registryMutex);
        if (!finishPhase(lock)) return {};
        if (stopped) throw std::runtime_error("post-processing stopped before fit");
        beginPhase("fit", current.fitTimeoutMs);
    }
    return (*function)(shotResult, item.options);
}

void LocalPostProcessingManager::dispatchComplete(const PostProcessWorkItem& item,
                                                  PostProcessingStatus status,
                                                  const MetaData& results,
                                                  const std::string& errorMessage)
{
    STI::Device::DeviceTrace trace(deviceID);
    auto mess = std::make_shared<PostProcessingCompleteMessage>(trace);
    mess->shotID = item.shotID;
    mess->identity = item.identity;
    mess->options = item.options;
    mess->targetName = item.targetName;
    mess->status = status;
    if (status == PostProcessingStatus::Success) {
        mess->results = results;
    }
    else {
        mess->errorMessage = errorMessage;
    }

    {
        std::lock_guard lock(registryMutex);
        auto& recorded = records.at({item.shotID, item.identity.requestId}).outcome;
        if (recorded) return;
        recorded = mess;
        remember({item.shotID, item.identity.requestId});
    }
    if (dispatcher) {
        try {
            dispatcher->addMessage(std::make_shared<PostProcessingCompleteMessage>(*mess));
        }
        catch (...) {
            // Broadcast is optional. Keep the recorded terminal outcome.
        }
    }
}
