#include "LocalPostProcessingManager.h"

#include "SequenceRetention.h"
#include "SequenceOverrides.h"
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
#include <cmath>
#include <iostream>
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
    return addTypedTarget(name, [function = std::move(function)](
        const std::shared_ptr<ShotResult>& shot, const MetaData& options, const STI::Engine::AnalysisValue::Map*) {
        return function(shot, options);
    }, description);
}

PostProcessingTargetBuilder LocalPostProcessingManager::addTypedTarget(
    const std::string& name, TypedFunction function, const std::string& description)
{
    // Both copying and destroying a Python capture can acquire the GIL.
    // Swap handles so a replaced callback is released after unlocking.
    auto callback = std::make_shared<const TypedFunction>(std::move(function));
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

std::shared_ptr<const LocalPostProcessingManager::TypedFunction> LocalPostProcessingManager::getTarget(const std::string& name) const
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
    return admit({name, shotID, owner, options, identity}, nullptr);
}

PostProcessAdmission LocalPostProcessingManager::admit(PostProcessWorkItem item,
    STI::Engine::PostProcessRequest* request)
{
    if (!prepare(item, false, request)) return Admission::Duplicate;
    std::string error;
    {
        std::lock_guard lock(registryMutex);
        if (stopped) error = "post-processing stopped";
        else if (!targets.contains(item.targetName)) error = "unregistered post-processing target: " + item.targetName;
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

namespace STI::Engine {

// A local route and its destination share the same settlement. Each manager
// evicts its own record independently. Neither record keeps consumers alive.
class LocalPostProcessDelivery {
public:
    LocalPostProcessDelivery(const DeviceID& device, const PostProcessWorkItem& item,
                             const PostProcessRequest* request)
    {
        auto target = request ? request->target() :
            PostProcessTarget(RawEventTargetDevice(device), item.targetName);
        try {
            original = PostProcessRequest(target, copySequenceMetadata(item.options),
                                          request ? request->trace() : CompressedStackTrace{});
        } catch (const std::invalid_argument&) {
            // Preserve the existing collection error for non-local options.
            original = PostProcessRequest(target, item.options);
        }
        if (request && request->typedOptions)
            original.typedOptions = std::make_shared<const AnalysisValue::Map>(*request->typedOptions);
        original.identity = item.identity;
        original.identity.delivery.reset();
        original.identity.collection.reset();
    }

    PostProcessRequest original;

    void observe(const ShotID& shot, const std::shared_ptr<SequenceCollection>& ledger,
                 const PostProcessTarget& target, bool reconcile)
    {
        std::unique_lock lock(mutex);
        // A generated collision stays in the retry window, but it no
        // longer represents work. Its observers moved to the replacement.
        if (displaced || observers.contains(ledger)) return;
        if (destination) {
            auto prior = destination;
            lock.unlock();
            prior->observe(shot, ledger, target, true);
            return;
        }
        const bool matches = original.target() == target;
        if (reconcile) ledger->reconcile(shot, original.identity.requestId, matches ? &original : nullptr);
        else if (matches) ledger->expect(shot, original);
        if (!matches) return;
        auto prior = outcome;
        if (!prior) observers.insert(ledger);
        lock.unlock();
        if (prior) settle(*ledger, *prior);
    }

    // An explicit ID can already exist at the partner before the owner
    // routes it. Move pending observers to that original admission once.
    void follow(const ShotID& shot, const std::shared_ptr<LocalPostProcessDelivery>& prior)
    {
        Observers waiting;
        {
            std::lock_guard lock(mutex);
            destination = prior;
            waiting.swap(observers);
        }
        for (const auto& observer : waiting)
            if (auto ledger = observer.lock())
                prior->observe(shot, ledger, original.target(), true);
    }

    void displace(const ShotID& shot, const std::shared_ptr<LocalPostProcessDelivery>& next)
    {
        Observers waiting;
        {
            std::lock_guard lock(mutex);
            displaced = true;
            waiting.swap(observers);
        }
        for (const auto& observer : waiting) {
            if (auto ledger = observer.lock()) {
                ledger->reconcile(shot, original.identity.requestId, &next->original);
                next->observe(shot, ledger, next->original.target(), false);
            }
        }
    }

    static std::shared_ptr<const PostProcessingCompleteMessage> freeze(
        const std::shared_ptr<const PostProcessingCompleteMessage>& message)
    {
        // Keep replay independent of both callback-owned buffers and the
        // public completion message (whose binary fields are mutable).
        if (message->status == PostProcessingStatus::Success) {
            auto frozen = std::make_shared<PostProcessingCompleteMessage>(*message);
            try {
                frozen->results = copySequenceMetadata(message->results);
            } catch (const std::invalid_argument&) {
                frozen->results = {};
                frozen->status = PostProcessingStatus::Failed;
                frozen->errorMessage = "Collection result requires local data";
            }
            return frozen;
        }
        return message;
    }

    // A transport-only admission has no local completion to wait for.
    // A local duplicate follows the destination's original admission.
    bool local = false;
    enum class Event { Completed, TimedOut, Returned };
    using Listener = std::function<void(Event)>;

    void track(Listener notify)
    {
        std::unique_lock lock(mutex);
        if (destination) {
            auto prior = destination;
            lock.unlock();
            prior->track(std::move(notify));
            return;
        }
        if (outcome || !local)
            notify(runningAfterTimeout ? Event::TimedOut : Event::Completed);
        if (local && (!outcome || runningAfterTimeout))
            listeners.push_back(std::move(notify));
    }

    void returned()
    {
        std::lock_guard lock(mutex);
        runningAfterTimeout = false;
        for (auto& notify : listeners) notify(Event::Returned);
        listeners.clear();
    }

    void complete(const std::shared_ptr<const PostProcessingCompleteMessage>& message, bool running)
    {
        Observers waiting;
        {
            std::lock_guard lock(mutex);
            if (outcome) return;
            outcome = message;
            runningAfterTimeout = running;
            for (auto& notify : listeners)
                notify(running ? Event::TimedOut : Event::Completed);
            if (!running) listeners.clear();
            waiting.swap(observers);
        }
        for (const auto& observer : waiting)
            if (auto ledger = observer.lock()) settle(*ledger, *message);
    }

private:
    static void settle(SequenceCollection& ledger, const PostProcessingCompleteMessage& message)
    {
        ledger.settle(message.shotID, message.identity.requestId,
            message.status == PostProcessingStatus::Success ? &message.results : nullptr,
            message.errorMessage);
    }

    using Observer = std::weak_ptr<SequenceCollection>;
    using Observers = std::set<Observer, std::owner_less<Observer>>;
    std::mutex mutex;
    Observers observers;
    std::vector<Listener> listeners;
    bool runningAfterTimeout = false;
    bool displaced = false;
    std::shared_ptr<LocalPostProcessDelivery> destination;
    std::shared_ptr<const PostProcessingCompleteMessage> outcome;
};

} // namespace STI::Engine

STI::Engine::PostProcessRequest LocalPostProcessingManager::routedRequest(
    const STI::Engine::PostProcessRequest& request, const PostProcessIdentity& identity)
{
    auto delivery = identity.delivery.lock();
    auto routed = delivery ? delivery->original : request;
    routed.identity = identity;
    return routed;
}

bool LocalPostProcessingManager::prepare(PostProcessWorkItem& item, bool route,
                                         STI::Engine::PostProcessRequest* request)
{
    using namespace STI::Engine;
    auto incoming = route ? nullptr : item.identity.delivery.lock();
    auto candidate = incoming ? incoming :
        std::make_shared<LocalPostProcessDelivery>(deviceID, item, request);
    std::shared_ptr<LocalPostProcessDelivery> delivery;
    bool fresh, existingRoute;
    {
        std::lock_guard lock(history->mutex);
        fresh = reserve(item, route ? "route/" : "direct/");
        auto& record = history->records.at({item.shotID, item.identity.requestId});
        if (fresh) {
            if (!incoming) candidate->original.identity.requestId = item.identity.requestId;
            candidate->local = !route;
            record.delivery = candidate;
            record.route = route;
        }
        delivery = record.delivery;
        existingRoute = record.route;
    }
    // Execution gets its own bytes. A callback can mutate binary storage
    // even through const MetaData, so keep replay metadata private.
    if (fresh) {
        item.options = candidate->original.options();
        item.typedOptions = candidate->original.typedOptions;
        if (!route) {
            try {
                item.options = copySequenceMetadata(item.options);
            } catch (const std::invalid_argument&) {
                // As at registration, non-local streams cannot be frozen.
            }
        }
    }
    if (incoming) {
        if (!fresh && !item.identity.freshRoute && !existingRoute && incoming != delivery)
            incoming->follow(item.shotID, delivery);
    } else {
        if (route) item.identity.delivery = delivery;
        if (auto ledger = item.identity.collection.lock())
            delivery->observe(item.shotID, ledger, candidate->original.target(), !fresh);
    }
    return fresh;
}

bool LocalPostProcessingManager::reserve(PostProcessWorkItem& item, const char* prefix)
{
    auto& id = item.identity.requestId;
    if (!id.empty()) return history->records.try_emplace({item.shotID, id}).second;

    do {
        id = prefix + issuer + "/" + std::to_string(nextNumber++);
    } while (!history->records.try_emplace({item.shotID, id}).second);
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
            std::unique_lock guard(registryMutex);
            std::unique_lock historyLock(history->mutex);
            Invocation key{item.shotID, item.identity.requestId};
            history->records.at(key).forwarded = result;

            if (generated && result == Admission::Duplicate) {
                history->remember(key);
                item.identity.requestId.clear();
                reserve(item, "route/");
                auto previous = item.identity.delivery.lock();
                auto next = std::make_shared<STI::Engine::LocalPostProcessDelivery>(
                    deviceID, item, &previous->original);
                auto& replacement = history->records.at({item.shotID, item.identity.requestId});
                replacement.route = true;
                replacement.delivery = next;
                item.identity.delivery = next;
                active = !stopped;
                historyLock.unlock();
                guard.unlock();
                previous->displace(item.shotID, next);
                continue;
            }
            if (result != Admission::Unreachable) {
                auto delivery = history->records.at(key).delivery;
                historyLock.unlock();
                guard.unlock();
                // Never hold a history lock while entering a delivery.
                delivery->track([weak = std::weak_ptr(history), key](auto event) {
                    using Event = STI::Engine::LocalPostProcessDelivery::Event;
                    if (auto owner = weak.lock()) {
                        std::lock_guard lock(owner->mutex);
                        if (event == Event::Returned) owner->retire(key);
                        else owner->remember(key, event == Event::TimedOut);
                    }
                });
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

PostProcessAdmission LocalPostProcessingManager::forward(PostProcessWorkItem item, Delivery deliver,
    STI::Engine::PostProcessRequest* request)
{
    const bool missingRoute = !deliver;
    const bool generated = item.identity.requestId.empty();
    if (!prepare(item, true, request)) return Admission::Duplicate;
    item.identity.freshRoute = generated;
    std::string queueError;
    Route route;
    {
        std::lock_guard lock(registryMutex);
        route = [this, item, generated, deliver = std::move(deliver)](bool active) mutable {
            deliverRoute(item, deliver, generated, active);
        };
        if (!stopped && !missingRoute && outstandingRoutes >= current.capacity + 1) {
            std::lock_guard historyLock(history->mutex);
            history->records.at({item.shotID, item.identity.requestId}).forwarded = Admission::Unreachable;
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
                std::lock_guard historyLock(history->mutex);
                history->records.at({item.shotID, item.identity.requestId}).forwarded = Admission::Unreachable;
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
    std::lock_guard lock(history->mutex);
    auto it = history->records.find({shotID, requestId});
    return it == history->records.end() ? std::nullopt : it->second.forwarded;
}

std::shared_ptr<const PostProcessingCompleteMessage> LocalPostProcessingManager::outcome(
    const ShotID& shotID, const std::string& requestId) const
{
    std::lock_guard lock(history->mutex);
    auto it = history->records.find({shotID, requestId});
    return it == history->records.end() ? nullptr : it->second.outcome;
}

PostProcessingTargetBuilder LocalPostProcessingManager::addPostProcessingSequenceTarget(
    const std::string& name, SequenceProcessingFunction function, const std::string& description,
    SequenceProgressFunction onEntry)
{
    auto hook = onEntry ? std::make_shared<const SequenceProgressFunction>(std::move(onEntry)) : nullptr;
    auto callback = std::make_shared<const SequenceProcessingFunction>(std::move(function));
    std::lock_guard lock(registryMutex);
    auto& entry = sequenceTargets[name];
    entry.onEntry.swap(hook);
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

void LocalPostProcessingManager::enqueueProgress(
    const STI::Engine::SequenceProgress& event, const STI::Engine::SequenceInvocation& invocation)
{
    auto report = [id = event.seqid, index = event.index, request = invocation.requestId](const char* error) {
        std::cerr << "Sequence onEntry " << id.print() << " " << request << " "
                  << index.print() << " failed " << error << std::endl;
    };
    try {
        std::lock_guard lock(registryMutex);
        auto target = sequenceTargets.find(invocation.request.target.name());
        if (stopped || target == sequenceTargets.end() || !target->second.onEntry) return;
        progress.startWith([this](auto run) { return std::thread(managerWorker(this, std::move(run))); });
        auto update = event;
        update.requestId = invocation.requestId;
        progress.addEvent([hook = target->second.onEntry, update = std::move(update),
                           options = invocation.request.options, report](bool run) {
            if (!run) return;
            try { (*hook)(update, options); }
            catch (const std::exception& error) { report(error.what()); }
            catch (...) { report("Unknown exception"); }
        });
    }
    catch (const std::exception& error) { report(error.what()); }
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
        else if (auto& source = invocation.request.collect; source &&
                 (source->isAbstract() || source->device().deviceID() != deviceID))
            message->errorMessage = "Collection requires a shot target on the same local device";
        else if (auto wait = invocation.request.wait; wait && (!std::isfinite(*wait) || *wait < 0))
            message->errorMessage = "Invalid collection wait";
        else try {
            finals.startWith([this](auto run) { return std::thread(managerWorker(this, std::move(run))); });
            // Copy only the handle under the registry lock. Each consumer gets
            // its own detached plan, copied on the final worker.
            std::shared_ptr<STI::Engine::SequenceCollection> collection;
            auto cutoff = Clock::time_point::max();
            if (auto& source = invocation.request.collect) {
                collection = inputs->collection(*source);
                if (auto seconds = invocation.request.wait) {
                    auto start = snapshot->finalizedAt;
                    auto delay = std::chrono::duration<double>(*seconds);
                    if (delay < cutoff - start)
                        cutoff = start + std::chrono::duration_cast<Clock::duration>(delay);
                }
            }
            Route finish = [this, snapshot, message, collection, cutoff, inputs,
                                 callback = target->second.function,
                                 options = invocation.request.options](bool execute) mutable {
                if (!execute) {
                    if (message->errorMessage.empty())
                        message->errorMessage = "Sequence processing stopped before execution";
                }
                else try {
                    auto view = snapshot->copy();
                    if (collection) view->rows = collection->rows(*snapshot, cutoff);
                    message->results = (*callback)(view, options);
                    message->status = PostProcessingStatus::Success;
                }
                catch (const std::exception& e) { message->errorMessage = e.what(); }
                catch (...) { message->errorMessage = "Sequence callback failed"; }
                collection.reset();
                inputs.reset();
                publishSequence(message);
            };
            if (collection && cutoff > Clock::now() && collection->pending(signal)) {
                if (!coordinator.joinable())
                    coordinator = std::thread(managerWorker(this, [this] { coordinate(); }));
                waiting.emplace(FinalKey{snapshot->seqid, invocation.requestId},
                                Wait{collection, cutoff, message, std::move(finish)});
                signal->notify();
                return;
            }
            if (finals.addEvent(finish)) return;
            message->errorMessage = "Sequence queue closed";
        }
        catch (const std::exception& e) { message->errorMessage = e.what(); }
    }
    lock.unlock();
    publishSequence(message);
}

// No worker is occupied by a pending consumer. The timestamp on each slot
// enforces the cutoff even when the final worker runs much later.
void LocalPostProcessingManager::coordinate()
{
    for (;;) {
        std::unique_lock lock(registryMutex);
        if (stopped) return;
        std::unique_lock wake(signal->mutex);
        auto revision = signal->revision;
        auto next = Clock::time_point::max();
        for (auto it = waiting.begin(); it != waiting.end();) {
            auto& wait = it->second;
            if (Clock::now() >= wait.cutoff || !wait.collection->pending(signal)) {
                finals.addEvent(wait.finish);
                it = waiting.erase(it);
            } else {
                next = std::min(next, wait.cutoff);
                ++it;
            }
        }
        lock.unlock();
        auto changed = [&] { return revision != signal->revision; };
        if (next == Clock::time_point::max()) signal->changed.wait(wake, changed);
        else signal->changed.wait_until(wake, next, changed);
    }
}

std::vector<STI::Device::PendingCollection> LocalPostProcessingManager::pendingCollections() const
{
    std::lock_guard lock(registryMutex);
    std::vector<PendingCollection> result;
    for (const auto& [key, wait] : waiting)
        result.push_back({key.first, key.second, wait.collection->pending(signal)});
    return result;
}

bool LocalPostProcessingManager::cancelCollection(const STI::Engine::SequenceID& id,
                                                   const std::string& requestId)
{
    Route finish;
    {
        std::lock_guard lock(registryMutex);
        auto entry = waiting.find({id, requestId});
        if (entry == waiting.end() || Clock::now() >= entry->second.cutoff ||
            !entry->second.collection->pending(signal)) return false;
        entry->second.message->errorMessage = "Sequence collection canceled";
        finish = std::move(entry->second.finish);
        waiting.erase(entry);
    }
    signal->notify();
    finish(false);
    return true;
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
        std::deque<Route> progressWork;
        std::deque<PostProcessWorkItem> abandoned;
        {
            std::lock_guard lock(registryMutex);
            stopped = true;
            abandoned.swap(pending);
            changed.notify_all();
            forwarding = routes.closeAndTakePending();
            finalWork = finals.closeAndTakePending();
            progressWork = progress.closeAndTakePending();
            for (auto& [key, wait] : waiting) finalWork.push_back(std::move(wait.finish));
            waiting.clear();
            signal->notify();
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
        if (coordinator.joinable()) coordinator.join();
        finals.stop();
        progress.stop();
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

void LocalPostProcessingManager::History::remember(const Invocation& key, bool running)
{
    // Count timeouts at settlement but protect the ID until the worker returns.
    records.at(key).runningAfterTimeout = running;
    completed.push_back(key);
    if (completed.size() > 4096) {
        auto oldest = records.find(completed.front());
        if (oldest->second.runningAfterTimeout) oldest->second.expired = true;
        else records.erase(oldest);
        completed.pop_front();
    }
}

void LocalPostProcessingManager::History::retire(const Invocation& key)
{
    auto it = records.find(key);
    if (it->second.expired) records.erase(it);
    else it->second.runningAfterTimeout = false;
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
    {
        std::lock_guard lock(history->mutex);
        snapshot.records = history->records.size();
    }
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
        if (timedOut) {
            std::shared_ptr<STI::Engine::LocalPostProcessDelivery> delivery;
            {
                std::lock_guard guard(history->mutex);
                Invocation key{item->shotID, item->identity.requestId};
                delivery = history->records.at(key).delivery;
                history->retire(key);
            }
            delivery->returned();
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
    return (*function)(shotResult, item.options, item.typedOptions.get());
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
    mess->identity.freshRoute = false;
    mess->identity.delivery.reset();
    mess->options = item.options;
    mess->targetName = item.targetName;
    mess->status = status;
    if (status == PostProcessingStatus::Success) {
        mess->results = results;
    }
    else {
        mess->errorMessage = errorMessage;
    }

    auto replay = STI::Engine::LocalPostProcessDelivery::freeze(mess);
    std::shared_ptr<STI::Engine::LocalPostProcessDelivery> delivery;
    bool running;
    {
        std::lock_guard lock(registryMutex);
        running = active.get() == &item && current.stalled;
        std::lock_guard historyLock(history->mutex);
        auto& record = history->records.at({item.shotID, item.identity.requestId});
        if (record.outcome) return;
        record.outcome = mess;
        delivery = record.delivery;
        history->remember({item.shotID, item.identity.requestId}, running);
    }
    delivery->complete(replay, running);
    if (dispatcher) {
        try {
            dispatcher->addMessage(std::make_shared<PostProcessingCompleteMessage>(*mess));
        }
        catch (...) {
            // Broadcast is optional. Keep the recorded terminal outcome.
        }
    }
}
