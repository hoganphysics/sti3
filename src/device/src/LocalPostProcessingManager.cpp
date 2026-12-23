#include "LocalPostProcessingManager.h"

#include "SequenceRetention.h"
#include "SequenceOverrides.h"
#include <sti/device/Device.h>
#include "PartnerShotContext.h"
#include <sti/device/DeviceMessage.h>
#include <sti/device/DeviceMessageDispatcher.h>
#include <sti/device/DeviceTrace.h>
#include <sti/device/PersistenceManager.h>
#include <sti/device/Logger.h>
#include <sti/engine/SequenceResult.h>
#include <sti/engine/ShotResult.h>

#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <algorithm>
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
    const auto limits = persistenceManager ? persistenceManager->sequenceRetentionUsage() : SequenceRetentionUsage{};
    partnerRetention = std::make_shared<Engine::SequenceRetention>(
        persistenceManager ? limits.maxRuns : 32, persistenceManager ? limits.maxBytes : 1073741824);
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

bool LocalPostProcessingManager::isIsolatedTarget(const std::string& name) const
{
    std::lock_guard lock(registryMutex);
    auto it = targets.find(name);
    return it != targets.end() && it->second.isolated;
}

PostProcessingTargetBuilder LocalPostProcessingManager::addTypedTarget(
    const std::string& name, TypedFunction function, const std::string& description, bool isolated)
{
    // Both copying and destroying a Python capture can acquire the GIL.
    // Swap handles so a replaced callback is released after unlocking.
    auto callback = std::make_shared<const TypedFunction>(std::move(function));
    PostProcessingTargetInfo* info = nullptr;
    {
        std::unique_lock<std::mutex> lock(registryMutex);
        TargetEntry& entry = targets[name];
        entry.function.swap(callback);
        entry.isolated = isolated;
        entry.info.name = name;
        entry.info.description = description;
        entry.info.options.clear();   //re-registering a name resets its option hints
        info = &entry.info;
        if (!stopped && launched < current.workers) {
            // Slots never move after launch. On a partial startup failure no
            // admission is possible until registration retries the missing threads.
            if (slots.empty()) slots.resize(current.workers);
            if (!watchdog.joinable()) watchdog = std::thread(managerWorker(this, [this] { watch(); }));
            while (launched < slots.size()) {
                auto& slot = slots[launched];
                slot.worker = std::thread(managerWorker(this, [this, &slot] { work(slot); }));
                ++launched;
            }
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
    return enqueueShot(std::move(item));
}

PostProcessAdmission LocalPostProcessingManager::enqueueShot(PostProcessWorkItem item)
{
    std::string error;
    {
        std::lock_guard lock(registryMutex);
        if (stopped) error = "post-processing stopped";
        else if (!targets.contains(item.targetName)) error = "unregistered post-processing target: " + item.targetName;
        else if (launched != current.workers) error = "post-processing worker unavailable";
        else if (stalled == current.workers) error = "post-processing worker stalled";
        else if (pending.size() >= current.capacity) error = "post-processing queue full";
        else {
            // Take a bounded, in-memory reference at admission. An isolated
            // target never blocks on persistence, file or partner retrieval.
            if (targets.at(item.targetName).isolated)
                item.localShot = item.identity.localShot.lock();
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

    // A retry may precede the partner's admission reply. Only that reply
    // identifies the original target. Keep weak observers until it arrives.
    using PendingTargets = std::map<PostProcessTarget, std::weak_ptr<SequenceCollection>>;
    std::optional<PendingTargets> resolving;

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
        if (!matches) {
            if (resolving) (*resolving)[target] = ledger;
            return;
        }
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
        std::shared_ptr<SequenceCollection> retry;
        {
            std::lock_guard lock(mutex);
            destination = prior;
            waiting.swap(observers);
            if (resolving) {
                auto found = resolving->find(prior->original.target());
                if (found != resolving->end()) retry = found->second.lock();
                resolving.reset();
            }
        }
        if (retry) prior->observe(shot, retry, prior->original.target(), true);
        for (const auto& observer : waiting)
            if (auto ledger = observer.lock())
                prior->observe(shot, ledger, original.target(), true);
    }

    void displace(const ShotID& shot, const std::shared_ptr<LocalPostProcessDelivery>& next)
    {
        Observers waiting;
        {
            std::lock_guard lock(mutex);
            resolving.reset();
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
        resolving.reset();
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
            resolving.reset();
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
                                         STI::Engine::PostProcessRequest* request,
                                         std::shared_ptr<STI::Engine::LocalPostProcessDelivery>* resolved)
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
        auto& record = history->records.at({item.shotID, item.identity.requestId, item.shotOwnerID});
        if (fresh) {
            if (!incoming) candidate->original.identity.requestId = item.identity.requestId;
            candidate->local = !route;
            if (route && !item.identity.collection.expired() && !item.identity.requestId.empty())
                candidate->resolving.emplace();
            record.delivery = candidate;
            record.route = route;
        }
        delivery = record.delivery;
        existingRoute = record.route;
    }
    if (resolved) *resolved = delivery;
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
    if (!id.empty()) return history->records.try_emplace({item.shotID, id, item.shotOwnerID}).second;

    do {
        id = prefix + issuer + "/" + std::to_string(nextNumber++);
    } while (!history->records.try_emplace({item.shotID, id, item.shotOwnerID}).second);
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
            Invocation key{item.shotID, item.identity.requestId, item.shotOwnerID};
            history->records.at(key).forwarded = result;

            if (generated && result == Admission::Duplicate) {
                history->remember(key);
                item.identity.requestId.clear();
                reserve(item, "route/");
                auto previous = item.identity.delivery.lock();
                auto next = std::make_shared<STI::Engine::LocalPostProcessDelivery>(
                    deviceID, item, &previous->original);
                auto& replacement = history->records.at({item.shotID, item.identity.requestId, item.shotOwnerID});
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
            history->records.at({item.shotID, item.identity.requestId, item.shotOwnerID}).forwarded = Admission::Unreachable;
            queueError = "post-processing routing queue full";
        }
        else if (!stopped && !missingRoute) {
            try {
                auto& queue = request && !item.identity.collection.expired()
                    ? partners[request->target().device().deviceID()].shots : routes;
                queue.startWith([this](auto run) { return launchRoutingWorker(managerWorker(this, run)); });
                if (queue.addEvent([this, route](bool active) {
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
                history->records.at({item.shotID, item.identity.requestId, item.shotOwnerID}).forwarded = Admission::Unreachable;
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
    auto it = uniqueRequest(history->records, shotID, requestId);
    return it == history->records.end() ? std::nullopt : it->second.forwarded;
}

std::shared_ptr<const PostProcessingCompleteMessage> LocalPostProcessingManager::outcome(
    const ShotID& shotID, const std::string& requestId) const
{
    std::lock_guard lock(history->mutex);
    auto it = uniqueRequest(history->records, shotID, requestId);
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

static std::shared_ptr<STI::Device::SequencePeer> sequencePeer(const std::shared_ptr<Device>& partner)
{
    std::shared_ptr<STI::Device::PostProcessingManager> manager;
    if (!partner || !partner->getPostProcessingManager(manager) || !manager)
        throw std::runtime_error("Sequence partner unreachable");
    auto peer = std::dynamic_pointer_cast<STI::Device::SequencePeer>(manager);
    if (!peer || !peer->supportsSequences()) throw std::runtime_error("Peer lacks sequence support");
    return peer;
}

void LocalPostProcessingManager::enqueueProgress(
    const STI::Engine::SequenceProgress& event, const STI::Engine::SequenceInvocation& invocation,
    std::shared_ptr<Device> partner)
{
    auto report = [id = event.seqid, index = event.index, request = invocation.requestId](const char* error) {
        std::cerr << "Sequence onEntry " << id.print() << " " << request << " "
                  << index.print() << " failed " << error << std::endl;
    };
    try {
        std::lock_guard lock(registryMutex);
        auto target = sequenceTargets.find(invocation.request.target.name());
        if (stopped || (!partner && (target == sequenceTargets.end() || !target->second.onEntry))) return;
        auto& queue = partner ? partners[invocation.request.target.device().deviceID()].progress : progress;
        queue.startWith([this](auto run) { return std::thread(managerWorker(this, std::move(run))); });
        auto update = event;
        update.requestId = invocation.requestId;
        if (partner) {
            queue.addEvent([partner, update, invocation, report](bool run) {
                if (!run) return;
                try { sequencePeer(partner)->receiveProgress(update, invocation); }
                catch (const std::exception& e) { report(e.what()); }
                catch (...) { report("Partner route lost"); }
            });
            return;
        }
        queue.addEvent([hook = target->second.onEntry, update = std::move(update),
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
    const DeviceID& owner, const STI::Engine::SequenceInvocation& invocation,
    std::shared_ptr<Device> partner, bool relay)
{
    auto message = std::make_shared<SequencePostProcessingCompleteMessage>(DeviceTrace(deviceID));
    message->seqid = snapshot->seqid;
    message->owner = owner;
    message->targetDevice = invocation.request.target.device().deviceID();
    message->targetName = invocation.request.target.name();
    message->requestId = invocation.requestId;
    message->key = invocation.request.key;
    message->errorMessage = invocation.error;

    auto display = std::make_shared<SequenceAnalysisUpdateMessage>(DeviceTrace(deviceID));
    display->seqid = snapshot->seqid;
    display->owner = owner;
    display->requestId = invocation.requestId;
    display->targetName = message->targetName;
    display->finished = snapshot->outcomes.size();
    display->total = display->finished;
    display->run = "completed";
    for (const auto& [index, row] : snapshot->outcomes) {
        if (row.execution != Engine::SequenceExecution::Completed ||
            row.save == Engine::SequenceSave::Failed || row.save == Engine::SequenceSave::Partial)
            display->run = "partial";
    }
    if (snapshot->canceled) display->run = "canceled";
    if (invocation.request.collect) display->collection = "unavailable";
    auto preview = std::make_shared<AnalysisPreviewMessage>(DeviceTrace(deviceID));
    preview->route = invocation.preview;
    preview->key = message->key;
    if (!partner && !sameAnalysisDevice(preview->route.target, deviceID) && preview->route.diagnostic.empty())
        preview->route.diagnostic = "Sequence executor does not match destination";
    auto notify = [this, relay, preview](const SequenceAnalysisUpdateMessage& state, bool conflict = false) {
        if (relay && dispatcher) {
            try {
                dispatcher->addMessage(std::make_shared<SequenceAnalysisUpdateMessage>(state));
                auto event = std::make_shared<AnalysisPreviewMessage>(*preview);
                if (conflict) event->route.diagnostic = "Unconfirmed remote sequence executor";
                event->state = state;
                dispatcher->addMessage(event);
            }
            catch (...) { /* Display delivery cannot change the recorded result. */ }
        }
    };
    auto complete = [this, display, notify, message](bool conflict = false) {
        publishSequence(message);
        display->analysis = message->status == PostProcessingStatus::Success ? "success" : "failed";
        display->results = message->results;
        display->errorMessage = message->errorMessage;
        notify(*display, conflict);
    };

    // The scheduler holds the submission through dispatch. Each queued request
    // needs its own reference, even while an earlier callback is running.
    auto inputs = snapshot->retainInputs();
    if (!inputs && message->errorMessage.empty()) {
        message->errorMessage = snapshot->inputError();
        if (message->errorMessage.empty()) message->errorMessage = "Sequence inputs expired";
    }

    std::unique_lock lock(registryMutex);
    if (!finalRecords.try_emplace({snapshot->seqid, invocation.requestId, owner}).second) return;
    if (message->errorMessage.empty()) {
        auto target = sequenceTargets.find(message->targetName);
        if (stopped) message->errorMessage = "Sequence processing stopped";
        else if (!partner && target == sequenceTargets.end()) message->errorMessage = "Unknown sequence target";
        else if (auto& source = invocation.request.collect; source &&
                 (source->isAbstract() || source->device().deviceID() != message->targetDevice))
            message->errorMessage = "Collection requires a shot target on the same local device";
        else if (auto wait = invocation.request.wait; wait && (!std::isfinite(*wait) || *wait < 0))
            message->errorMessage = "Invalid collection wait";
        else try {
            auto& queue = partner ? partners[message->targetDevice].finals : finals;
            queue.startWith([this](auto run) { return std::thread(managerWorker(this, std::move(run))); });
            // Copy only the handle under the registry lock. Each consumer gets
            // its own detached plan, copied on the final worker.
            std::shared_ptr<STI::Engine::SequenceCollection> collection;
            auto cutoff = Clock::time_point::max();
            if (auto& source = invocation.request.collect; source && !snapshot->rows) {
                collection = inputs->collection(*source);
                if (auto seconds = invocation.request.wait) {
                    auto start = snapshot->finalizedAt;
                    auto delay = std::chrono::duration<double>(*seconds);
                    if (delay < cutoff - start)
                        cutoff = start + std::chrono::duration_cast<Clock::duration>(delay);
                }
            }
            Route finish = [this, snapshot, message, collection, cutoff, inputs, display, notify, complete,
                                 partner, invocation, preview, callback = partner ? nullptr : target->second.function,
                                 options = invocation.request.options](bool execute) mutable {
                if (!execute) {
                    if (message->errorMessage.empty())
                        message->errorMessage = "Sequence processing stopped before execution";
                }
                else try {
                    auto view = snapshot->copy();
                    if (collection) {
                        view->rows = collection->rows(*snapshot, cutoff);
                    }
                    display->analysis = "running";
                    notify(*display);
                    if (partner) {
                        auto peer = sequencePeer(partner);
                        peer->receiveFinal(view, message->owner, invocation);
                        monitor(message->targetDevice, [peer, message, inputs, collection, complete, preview](bool active) {
                            bool conflict = false;
                            try {
                                if (!active) throw std::runtime_error("Sequence routing stopped");
                                auto result = peer->reply(message->seqid, message->requestId, message->owner);
                                if (!result) return false;
                                conflict = !sameAnalysisDevice(preview->route.target, result->executor);
                                message->results = std::move(result->results);
                                message->errorMessage = result->error;
                                if (result->error.empty()) message->status = PostProcessingStatus::Success;
                            } catch (...) { message->errorMessage = "Sequence completion route lost"; }
                            complete(conflict);
                            return true;
                        });
                        return;
                    }
                    message->results = (*callback)(view, options);
                    message->status = PostProcessingStatus::Success;
                }
                catch (const std::exception& e) { message->errorMessage = e.what(); }
                catch (...) { message->errorMessage = partner ? "Sequence partner route lost" : "Sequence callback failed"; }
                collection.reset();
                inputs.reset();
                complete();
            };
            auto publishPending = [snapshot, collection, cutoff, display, notify] {
                if (collection) display->collection = collection->availability(*snapshot, cutoff);
                notify(*display);
            };
            if (collection && cutoff > Clock::now() && collection->pending(signal)) {
                if (!coordinator.joinable())
                    coordinator = std::thread(managerWorker(this, [this] { coordinate(); }));
                auto pendingDisplay = *display;
                pendingDisplay.collection = "waiting";
                waiting.emplace(FinalKey{snapshot->seqid, invocation.requestId, owner},
                                Wait{collection, cutoff, message, queue, std::move(publishPending), std::move(finish)});
                lock.unlock();
                signal->notify();
                notify(pendingDisplay);
                return;
            }
            // Playback and saves are settled even if another callback owns the
            // worker. Publish before enqueue so running cannot overtake pending.
            lock.unlock();
            publishPending();
            lock.lock();
            if (queue.addEvent(finish)) return;
            message->errorMessage = "Sequence queue closed";
        }
        catch (const std::exception& e) { message->errorMessage = e.what(); }
    }
    lock.unlock();
    complete();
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
        std::vector<Wait> settled;
        for (auto it = waiting.begin(); it != waiting.end();) {
            auto& wait = it->second;
            if (Clock::now() >= wait.cutoff || !wait.collection->pending(signal)) {
                settled.push_back(std::move(wait));
                it = waiting.erase(it);
            } else {
                next = std::min(next, wait.cutoff);
                ++it;
            }
        }
        lock.unlock();
        if (!settled.empty()) {
            wake.unlock();
            // These requests are no longer cancelable. Publish before handing
            // each one to the worker, with neither coordinator lock held.
            for (auto& wait : settled) {
                wait.publishPending();
                if (!wait.queue.addEvent(wait.finish)) wait.finish(false);
            }
            continue;
        }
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
        result.push_back({key.id, key.request, wait.collection->pending(signal)});
    return result;
}

bool LocalPostProcessingManager::cancelCollection(const STI::Engine::SequenceID& id,
                                                   const std::string& requestId)
{
    Route finish;
    {
        std::lock_guard lock(registryMutex);
        auto entry = uniqueRequest(waiting, id, requestId);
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
        FinalKey key{message->seqid, message->requestId, message->owner};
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
    auto it = uniqueRequest(finalRecords, id, requestId);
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
            pollChanged.notify_all();
            abandoned.swap(pending);
            changed.notify_all();
            forwarding = routes.closeAndTakePending();
            finalWork = finals.closeAndTakePending();
            progressWork = progress.closeAndTakePending();
            for (auto& [device, queues] : partners) {
                for (auto& task : queues.shots.closeAndTakePending()) forwarding.push_back(std::move(task));
                for (auto& task : queues.finals.closeAndTakePending()) finalWork.push_back(std::move(task));
                for (auto& task : queues.progress.closeAndTakePending()) progressWork.push_back(std::move(task));
            }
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
        for (auto& [device, queues] : partners) {
            queues.shots.stop();
            queues.finals.stop();
            queues.progress.stop();
        }
        for (auto& [device, poller] : pollers)
            if (poller.worker.joinable()) poller.worker.join();
        progress.stop();
        for (auto& slot : slots)
            if (slot.worker.joinable()) slot.worker.join();
        if (watchdog.joinable()) watchdog.join();
        std::lock_guard lock(partnerMutex);
        reservations.clear();
        partnerRuns.clear();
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

void LocalPostProcessingManager::setPostProcessingWorkers(int n)
{
    if (n < 1 || n > 64)
        throw std::invalid_argument("Expected 1..64 post-processing workers");
    std::lock_guard guard(registryMutex);
    if (stopped || !targets.empty() || !sequenceTargets.empty())
        throw std::logic_error("Set workers before registering any post-processing target");
    current.workers = n;
}

void LocalPostProcessingManager::configure(std::size_t capacity, unsigned fetchMs, unsigned fitMs)
{
    if (!capacity || capacity > 4096 || !fetchMs || !fitMs)
        throw std::invalid_argument("Expected queue capacity 1..4096 and positive timeouts in milliseconds");
    std::lock_guard guard(registryMutex);
    if (std::any_of(slots.begin(), slots.end(), [](const Slot& s) { return bool(s.active); }) ||
        !pending.empty() || outstandingRoutes || stopped)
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
    const auto now = Clock::now();
    for (const auto& slot : slots) {
        if (!slot.active) continue;
        auto run = slot.state;
        run.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - slot.started).count();
        run.cancellationRequested |= stopped || run.stalled || !slot.isolatedTimeout.empty();
        snapshot.activeRuns.push_back(run);
        // Keep single-worker diagnostics and cooperative polling source compatible.
        if (snapshot.phase == "idle" || slot.threadId == std::this_thread::get_id())
            static_cast<PostProcessingRun&>(snapshot) = run;
    }
    return snapshot;
}

// Resolve cancellation and timeout under the same lock before child cleanup.
// Keep the run active until the supervisor has reaped the child.
void LocalPostProcessingManager::recordIsolatedTimeout(std::uint64_t run, const std::string& reason)
{
    std::lock_guard guard(registryMutex);
    for (auto& slot : slots) {
        if (!slot.active || slot.state.run != run) continue;
        if (slot.state.phase == "isolated" && !slot.state.cancellationRequested && slot.isolatedTimeout.empty())
            slot.isolatedTimeout = reason;
        return;
    }
}

bool LocalPostProcessingManager::cancel(std::uint64_t run)
{
    std::lock_guard guard(registryMutex);
    for (auto& slot : slots) {
        if (!slot.active || slot.state.run != run) continue;
        if (slot.state.stalled || stopped || slot.state.cancellationRequested || !slot.isolatedTimeout.empty()) return false;
        slot.state.cancellationRequested = true;
        return true;
    }
    return false;
}

void LocalPostProcessingManager::beginPhase(Slot& slot, const char* phase, unsigned timeoutMs)
{
    slot.state.phase = phase;
    slot.started = Clock::now();
    slot.deadline = slot.started + std::chrono::milliseconds(timeoutMs);
    changed.notify_all();
}

void LocalPostProcessingManager::watch()
{
    std::unique_lock lock(registryMutex);
    for (;;) {
        Slot* next = nullptr;
        for (auto& slot : slots) {
            if (slot.active && !slot.state.stalled && slot.deadline != Clock::time_point::max() &&
                (!next || slot.deadline < next->deadline))
                next = &slot;
        }
        if (!next) {
            if (stopped) return;
            changed.wait(lock);
            continue;
        }
        if (Clock::now() < next->deadline) {
            auto deadline = next->deadline;
            changed.wait_until(lock, deadline);
            continue;
        }

        next->state.stalled = next->reportingStall = true;
        std::deque<PostProcessWorkItem> abandoned;
        if (++stalled == current.workers) abandoned.swap(pending);
        auto stalledItem = next->active;
        auto error = "post-processing " + next->state.phase + " timeout";
        lock.unlock();
        dispatchComplete(*stalledItem, PostProcessingStatus::Failed, {}, error, true);
        for (const auto& item : abandoned)
            dispatchComplete(item, PostProcessingStatus::Failed, {}, "post-processing worker stalled before execution");
        lock.lock();
        next->reportingStall = false;
        changed.notify_all();
    }
}

bool LocalPostProcessingManager::finishPhase(Slot& slot, std::unique_lock<std::mutex>& lock)
{
    // Even a late worker that beats the watchdog must wait for publication.
    if (Clock::now() >= slot.deadline)
        changed.wait(lock, [&] { return slot.state.stalled && !slot.reportingStall; });
    return !slot.state.stalled && !slot.state.cancellationRequested;
}

void LocalPostProcessingManager::work(Slot& slot)
{
    for (;;) {
        std::unique_lock lock(registryMutex);
        changed.wait(lock, [&] { return stopped || !pending.empty(); });
        if (stopped) return;
        auto item = std::make_shared<PostProcessWorkItem>(std::move(pending.front()));
        pending.pop_front();
        slot.active = item;
        slot.threadId = std::this_thread::get_id();
        slot.state = {};
        slot.state.run = ++current.run;
        beginPhase(slot, "fetch", current.fetchTimeoutMs);
        lock.unlock();

        MetaData results;
        std::string error;
        bool success = false;
        try {
            results = execute(slot, *item);
            success = true;
        }
        catch (const std::exception& e) {
            error = e.what();
        }
        catch (...) {
            error = "Unknown exception in post-processing";
        }

        lock.lock();
        if (!finishPhase(slot, lock)) {
            success = false;
            error = "post-processing canceled";
        } else if (!slot.isolatedTimeout.empty()) {
            success = false;
            error = std::move(slot.isolatedTimeout);
            slot.isolatedTimeout.clear();
        }
        bool timedOut = slot.state.stalled;
        slot.active.reset();
        if (timedOut) {
            std::shared_ptr<STI::Engine::LocalPostProcessDelivery> delivery;
            {
                std::lock_guard guard(history->mutex);
                Invocation key{item->shotID, item->identity.requestId, item->shotOwnerID};
                delivery = history->records.at(key).delivery;
                history->retire(key);
            }
            delivery->returned();
        }
        if (timedOut) --stalled;
        changed.notify_all();
        lock.unlock();

        if (!timedOut)
            dispatchComplete(*item, success ? PostProcessingStatus::Success : PostProcessingStatus::Failed,
                             results, error);
    }
}

MetaData LocalPostProcessingManager::execute(Slot& slot, const PostProcessWorkItem& item)
{
    std::shared_ptr<const TypedFunction> function;
    bool isolated;
    {
        std::unique_lock lock(registryMutex);
        const auto& target = targets.at(item.targetName);
        function = target.function;
        isolated = target.isolated;
        if (isolated) {
            if (!finishPhase(slot, lock)) return {};
            if (stopped) throw std::runtime_error("post-processing stopped before launch");
            if (!item.localShot || !(item.localShot->sid == item.shotID))
                throw std::runtime_error("Isolated analysis requires a local shot at dispatch");
            // The process supervisor owns startup and execution deadlines.
            // A recoverable timeout must never drain the legacy FIFO.
            slot.state.phase = "isolated";
            slot.started = Clock::now();
            slot.deadline = Clock::time_point::max();
            changed.notify_all();
        }
    }
    if (isolated) return (*function)(item.localShot, item.options, item.typedOptions.get());

    // Serialize access to shared persistence implementations and detach
    // mutable shot metadata before allowing parallel callbacks.
    std::unique_lock fetch(fetchMutex);
    std::shared_ptr<PersistenceManager> ownerPM;
    std::shared_ptr<Device> partner;
    if (item.partnerFetch && ownerKey(item.shotOwnerID) != ownerKey(deviceID)) {
        if (!deviceCollection || !deviceCollection->get(item.shotOwnerID, partner) || !partner ||
            ownerKey(partner->getID()) != ownerKey(item.shotOwnerID))
            throw std::runtime_error("Shot owner unreachable");
    } else if (!resolveOwnerPersistenceManager(item.shotOwnerID, ownerPM))
        throw std::runtime_error("post-processing owner device '" + item.shotOwnerID.getID() +
            "' is not reachable; declare it as a partner (addPartner) on the post-processing device");

    {
        std::unique_lock lock(registryMutex);
        if (!finishPhase(slot, lock)) return {};
        if (stopped) throw std::runtime_error("post-processing stopped before fetch");
    }
    std::shared_ptr<ShotResult> shotResult;
    if (item.partnerFetch)
        shotResult = partner ? sequencePeer(partner)->fetchCollected(item.shotID) : fetchCollected(item.shotID);
    else if (!ownerPM->getShotResult(item.shotID, shotResult)) shotResult.reset();
    if (!shotResult || (item.partnerFetch &&
         (Engine::detail::partnerIdentity(shotResult->sid) != Engine::detail::partnerIdentity(item.shotID) ||
          (!shotResult->jobOwner.empty() && ownerKey(shotResult->jobOwner) != ownerKey(item.shotOwnerID)))))
        throw std::runtime_error("shot result '" + item.shotID.print() + "' not found on owner device '" +
                                 item.shotOwnerID.getID() + "'");

    if (current.workers > 1) shotResult = Engine::copySequenceShot(*shotResult, true);
    fetch.unlock();
    {
        std::unique_lock lock(registryMutex);
        if (!finishPhase(slot, lock)) return {};
        if (stopped) throw std::runtime_error("post-processing stopped before fit");
        beginPhase(slot, "fit", current.fitTimeoutMs);
    }
    return (*function)(shotResult, item.options, item.typedOptions.get());
}

void LocalPostProcessingManager::dispatchComplete(const PostProcessWorkItem& item,
                                                  PostProcessingStatus status,
                                                  const MetaData& results,
                                                  const std::string& errorMessage, bool running)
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
    {
        std::lock_guard historyLock(history->mutex);
        auto& record = history->records.at({item.shotID, item.identity.requestId, item.shotOwnerID});
        if (record.outcome) return;
        record.outcome = mess;
        delivery = record.delivery;
        history->remember({item.shotID, item.identity.requestId, item.shotOwnerID}, running);
    }
    delivery->complete(replay, running);
    if (dispatcher) {
        try {
            dispatcher->addMessage(std::make_shared<PostProcessingCompleteMessage>(*mess));
            auto preview = std::make_shared<AnalysisPreviewMessage>(trace);
            preview->route = item.identity.preview;
            if (!sameAnalysisDevice(preview->route.target, deviceID))
                preview->route.diagnostic = "Shot route unavailable or executor conflicts with declaration";
            else preview->route.target = deviceID;
            preview->shot = item.shotID;
            preview->ordinal = item.identity.ordinal;
            preview->key = item.identity.key;
            auto& state = preview->state;
            state.owner = item.shotOwnerID;
            state.requestId = item.identity.requestId;
            state.targetName = item.targetName;
            state.analysis = status == PostProcessingStatus::Success ? "success" : "failed";
            state.results = mess->results;
            state.errorMessage = mess->errorMessage;
            dispatcher->addMessage(preview);
        }
        catch (...) {
            // Broadcast is optional. Keep the recorded terminal outcome.
        }
    }
}

namespace STI::Device {

void LocalPostProcessingManager::monitor(const DeviceID& device, Check check)
{
    std::unique_lock lock(registryMutex);
    if (!stopped) {
        auto& poller = pollers[device];
        try {
            if (!poller.worker.joinable())
                poller.worker = std::thread(managerWorker(this, [this, &poller] { pollPartners(poller); }));
            poller.checks.push_back(std::move(check));
            pollChanged.notify_all();
            return;
        } catch (const std::system_error&) {
            // Settle and release an admitted request even if thread creation fails.
        }
    }
    lock.unlock();
    check(false);
}

void LocalPostProcessingManager::pollPartners(Poller& poller)
{
    auto& checks = poller.checks;
    std::deque<Check> batch;
    auto delay = std::chrono::milliseconds(1);
    for (;;) {
        std::unique_lock lock(registryMutex);
        if (batch.empty()) pollChanged.wait(lock, [&] { return stopped || !checks.empty(); });
        else pollChanged.wait_for(lock, delay, [&] { return stopped || !checks.empty(); });
        // Pick up short callbacks promptly, then back off for longer jobs.
        delay = checks.empty() ? std::min(delay * 2, std::chrono::milliseconds(10))
                               : std::chrono::milliseconds(1);
        while (!checks.empty()) {
            batch.push_back(std::move(checks.front()));
            checks.pop_front();
        }
        bool active = !stopped;
        lock.unlock();
        std::erase_if(batch, [active](auto& check) { return check(active); });
        if (!active) return;
    }
}

bool LocalPostProcessingManager::supportsSequences() const { return true; }

PostProcessAdmission LocalPostProcessingManager::forwardCollected(std::shared_ptr<SequencePeer> peer,
    const ShotID& shot, const DeviceID& owner, Engine::PostProcessRequest request)
{
    auto weak = request.identity.collection;
    auto id = request.identity.requestId;
    auto fresh = request.identity.freshRoute;
    auto delivery = request.identity.delivery.lock();
    request.identity.collection.reset();
    request.identity.delivery.reset();
    const auto target = request.target();
    CollectionAdmission route;
    auto admission = peer->admitCollected(shot, owner, std::move(request), &route);
    if (admission == Admission::Unreachable || (fresh && admission == Admission::Duplicate))
        return admission;

    if (route.original) {
        const auto& original = *route.original;
        bool matches = original.target() == target;
        if (delivery) {
            PostProcessWorkItem item{original.target().name(), shot, owner, original.options(), original.identity};
            auto prior = std::make_shared<Engine::LocalPostProcessDelivery>(
                target.device().deviceID(), item, &original);
            // A mismatched attempt withdraws its own match. Track the
            // original receipt for a later correct retry without replay.
            prior->local = route.reserved;
            if (!matches) {
                if (auto ledger = weak.lock()) weak = ledger->forTarget(original.target());
            }
            delivery->follow(shot, prior);
            delivery = std::move(prior);
        } else if (auto ledger = weak.lock()) {
            ledger->reconcile(shot, id, matches ? &original : nullptr);
        }
    }
    if (!route.reserved) {
        const char* error = "Partner collection resource limit";
        if (delivery) {
            auto receipt = std::make_shared<PostProcessingCompleteMessage>(DeviceTrace{});
            receipt->shotID = shot;
            receipt->identity.requestId = id;
            receipt->status = PostProcessingStatus::Failed;
            receipt->errorMessage = error;
            delivery->complete(receipt, false);
        } else if (auto ledger = weak.lock()) {
            ledger->settle(shot, id, nullptr, error);
        }
        return admission;
    }
    // Only poll or release an acknowledged reservation. Never resubmit a
    // shot after a transport error, even when the admission reply was lost.
    if (delivery) delivery->local = true;
    monitor(target.device().deviceID(), [peer, shot, id, owner, weak, delivery, done = false](bool active) mutable {
        auto finish = [&](const std::string& error) {
            if (!delivery) return;
            auto receipt = std::make_shared<PostProcessingCompleteMessage>(DeviceTrace{});
            receipt->shotID = shot;
            receipt->identity.requestId = id;
            if (!error.empty()) {
                receipt->status = PostProcessingStatus::Failed;
                receipt->errorMessage = error;
            }
            delivery->complete(receipt, false);
            delivery.reset();
        };
        auto ledger = weak.lock();
        if (active && ledger) {
            if (done) return false;
            try {
                if (!peer->settled(shot, id, owner, false)) return false;
                // Only receipt on the owner's steady clock counts.
                if (delivery) finish({});
                else {
                    MetaData receipt;
                    ledger->settle(shot, id, &receipt, {});
                }
                done = true;
                return false;
            } catch (...) {
                finish("Remote collection route lost");
                ledger->settle(shot, id, nullptr, "Remote collection route lost");
            }
        } else {
            finish("Sequence collection released");
            if (ledger) ledger->settle(shot, id, nullptr, "Sequence routing stopped");
        }
        for (int attempt = 0; attempt < 3; ++attempt) {
            try {
                if (peer->settled(shot, id, owner, true)) return true;
            } catch (...) {
                // Release is idempotent, including a lost acknowledgement.
            }
        }
        std::cerr << "Partner collection release failed for " << id << std::endl;
        return true;
    });
    return admission;
}

PostProcessAdmission LocalPostProcessingManager::admitCollected(const ShotID& shot,
    const DeviceID& owner, Engine::PostProcessRequest request, CollectionAdmission* route)
{
    if (owner.empty() || shot.parseID.shotType != Engine::ShotType::SequenceEntry || request.identity.requestId.empty())
        return Admission::Unreachable;
    if (route) *route = {};
    const auto seqid = shot.parseID.sequenceEntryID.seqID;
    const auto name = request.target().name();
    Engine::PostProcessRequest local(Engine::PostProcessTarget(Engine::RawEventTargetDevice(deviceID), name),
                                     request.options());
    local.identity = request.identity;
    local.identity.collection.reset();
    local.identity.delivery.reset();
    local.typedOptions = request.typedOptions;
    PostProcessWorkItem item{name, shot, owner, local.options(), local.identity};
    item.partnerFetch = true;
    {
        std::lock_guard lock(partnerMutex);
        Invocation key{shot, local.identity.requestId, owner};
        if (auto it = reservations.find(key); it != reservations.end()) {
            if (route) {
                route->original = it->second.original;
                route->reserved = !request.identity.freshRoute;
            }
            return Admission::Duplicate;
        }
        std::erase_if(partnerRuns, [](auto& entry) { return entry.second.expired(); });
        FinalKey runKey{seqid, {}, owner};
        auto inputs = partnerRuns[runKey].lock();
        if (!inputs && partnerRetention->usage().maxBytes) {
            Engine::SequenceResult run;
            // Only the accounting registry sees this private ID. It has a
            // single timestamp namespace shared by all partner owners.
            run.seqid = Engine::SequenceID::generateUniqueID(seqid.jobSourceID);
            inputs = partnerRetention->begin(run, {});
            if (inputs) partnerRuns[runKey] = inputs;
        }
        // A direct reservation request can fail before admission. Scheduler
        // traffic always takes the ordinary admission path exactly once.
        if (!inputs && !route) return Admission::Rejected;
        std::shared_ptr<Engine::LocalPostProcessDelivery> original;
        bool fresh = prepare(item, false, &local, &original);
        if (!fresh && route) route->original = original->original;
        if (!fresh && request.identity.freshRoute) return Admission::Duplicate;
        if (inputs && (route || original->original.target() == local.target())) {
            // Charge each invocation to the shared run, but release its bytes
            // independently and isolate oversized options from earlier IDs.
            auto ledger = std::make_shared<Engine::SequenceCollection>(inputs);
            original->observe(shot, ledger, original->original.target(), false);
            if (ledger->hasCapacity()) {
                reservations.emplace(key, Reservation{inputs, ledger, original->original});
                if (route) route->reserved = true;
            }
        }
        if (!fresh) return Admission::Duplicate;
    }
    return enqueueShot(std::move(item));
}

bool LocalPostProcessingManager::settled(const ShotID& shot, const std::string& id, const DeviceID& owner, bool release)
{
    Reservation reservation;
    {
        std::lock_guard lock(partnerMutex);
        auto it = reservations.find({shot, id, owner});
        if (it == reservations.end()) {
            if (release) return true;
            throw std::runtime_error("Collection reservation unavailable");
        }
        reservation = it->second;
        if (release) reservations.erase(it);
    }
    if (release) return true;
    return reservation.ledger->receipt(shot, id, false).has_value();
}

void LocalPostProcessingManager::receiveProgress(const Engine::SequenceProgress& event,
                                                  const Engine::SequenceInvocation& invocation)
{
    if (invocation.request.target.device().deviceID() != deviceID ||
        (event.shotID && !Engine::detail::belongsTo(*event.shotID, event.seqid, event.index)))
        throw std::invalid_argument("Inconsistent partner progress");
    enqueueProgress(event, invocation);
}

void LocalPostProcessingManager::receiveFinal(std::shared_ptr<Engine::SequenceResult> view,
    const DeviceID& owner, const Engine::SequenceInvocation& invocation)
{
    if (!view || owner.empty() || invocation.request.target.device().deviceID() != deviceID)
        throw std::runtime_error("Wrong sequence destination");
    Engine::detail::validatePartnerRows(*view);
    if (view->rows) {
        for (auto& row : *view->rows) {
            for (auto& match : row.matches) {
                if (match.status != "ok") continue;
                Reservation reservation;
                if (row.shotID) {
                    std::lock_guard lock(partnerMutex);
                    auto it = reservations.find({*row.shotID, match.requestId, owner});
                    if (it != reservations.end() && invocation.request.collect &&
                        it->second.original.target() == *invocation.request.collect)
                        reservation = it->second;
                }
                auto actual = reservation.ledger ?
                    reservation.ledger->receipt(*row.shotID, match.requestId, true) : std::nullopt;
                if (actual) match = std::move(*actual);
                else {
                    match.result.reset();
                    match.status = "failed";
                    match.error = "Partner result unavailable";
                }
            }
        }
    }
    auto inputs = Engine::SequenceRetention::bindPartner(*view,
        [devices = std::weak_ptr(deviceCollection), owner](const ShotID& shot) {
            auto collection = devices.lock();
            std::shared_ptr<Device> device;
            if (!collection || !collection->get(owner, device) || !device || ownerKey(device->getID()) != ownerKey(owner))
                throw std::runtime_error("Shot owner unreachable");
            auto result = sequencePeer(device)->readEntry(shot);
            if (result && !result->jobOwner.empty() && ownerKey(result->jobOwner) != ownerKey(owner))
                throw std::runtime_error("Unexpected shot owner");
            return result;
        });
    // The coordinating manager relays the authoritative outcome, including route failures.
    enqueueSequence(view, owner, invocation, {}, false);
}

std::optional<SequenceReply> LocalPostProcessingManager::reply(const Engine::SequenceID& id,
                                                               const std::string& request, const DeviceID& owner)
{
    std::lock_guard lock(registryMutex);
    auto it = finalRecords.find({id, request, owner});
    if (it == finalRecords.end()) throw std::runtime_error("Sequence request unavailable");
    if (!it->second) return {};
    const auto& message = *it->second;
    if (message.status == PostProcessingStatus::Failed && message.errorMessage.empty())
        return SequenceReply{{}, "Partner analysis failed", deviceID};
    return SequenceReply{message.results, message.errorMessage, deviceID};
}

static void verifyPartnerShot(const ShotResult& shot)
{
    if (shot.loadedFromXml && !shot.verifiedXmlContext)
        throw std::runtime_error("Measurement context unavailable after XML reload");
    if (!Engine::detail::partnerShotContext(shot))
        throw std::runtime_error("Partner measurement context unavailable (invalid data or embedded NUL)");
}

// A collected callback can run before the owner has a final snapshot.
// Use the same live persistence lookup as ordinary shot processing, with
// the full V3 identity and measurement encoding.
std::shared_ptr<ShotResult> LocalPostProcessingManager::fetchCollected(const ShotID& shot)
{
    std::shared_ptr<ShotResult> result;
    if (shot.parseID.shotType != Engine::ShotType::SequenceEntry || !persistenceManager ||
        !persistenceManager->getShotResult(shot, result) || !result ||
        Engine::detail::partnerIdentity(result->sid) != Engine::detail::partnerIdentity(shot) ||
        (!result->jobOwner.empty() && ownerKey(result->jobOwner) != ownerKey(deviceID)))
        throw std::runtime_error("Collected shot unavailable");
    verifyPartnerShot(*result);
    return result;
}

std::shared_ptr<ShotResult> LocalPostProcessingManager::readEntry(const ShotID& shot)
{
    const auto& entry = shot.parseID.sequenceEntryID;
    std::shared_ptr<Engine::SequenceResult> view;
    if (shot.parseID.shotType != Engine::ShotType::SequenceEntry || !persistenceManager ||
        !persistenceManager->getSequenceResult(entry.seqID, view) || !view ||
        Engine::detail::partnerIdentity(view->seqid) != Engine::detail::partnerIdentity(entry.seqID) ||
        !view->shots.contains(entry.seqIndex) ||
        Engine::detail::partnerIdentity(view->shots.at(entry.seqIndex)) != Engine::detail::partnerIdentity(shot))
        throw std::runtime_error("Sequence shot unavailable");
    auto result = view->loadShot(entry.seqIndex);
    if (!result || Engine::detail::partnerIdentity(result->sid) != Engine::detail::partnerIdentity(shot) ||
        (!result->jobOwner.empty() && ownerKey(result->jobOwner) != ownerKey(deviceID)))
        throw std::runtime_error("Sequence shot identity mismatch");
    verifyPartnerShot(*result);
    return result;
}

}
