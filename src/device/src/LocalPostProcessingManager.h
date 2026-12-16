#ifndef STI_DEVICE_LOCALPOSTPROCESSINGMANAGER_H
#define STI_DEVICE_LOCALPOSTPROCESSINGMANAGER_H

#include "SequenceCollection.h"
#include <sti/device/PostProcessingManager.h>
#include <sti/device/PostProcessingControl.h>
#include <sti/device/DeviceID.h>
#include <sti/device/DeviceCollection.h>
#include <sti/engine/ShotID.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/EventQueue.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>


namespace STI
{
namespace Device
{

class PostProcessingCompleteMessage;
class SequencePostProcessingCompleteMessage;
class DeviceMessageDispatcher;
class PersistenceManager;
class Logger;

enum class PostProcessingStatus;   //defined in DeviceMessage.h


struct PostProcessWorkItem
{
    std::string targetName;
    STI::Engine::ShotID shotID;
    STI::Device::DeviceID shotOwnerID;
    STI::Utils::MetaData options;
    STI::Engine::PostProcessIdentity identity;
    std::shared_ptr<const Engine::AnalysisValue::Map> typedOptions;
};


// One serial fetch/fit worker per device. Admission, dequeue and watchdog
// transitions share registryMutex. Forwarding has its own EventQueue.
class LocalPostProcessingManager : public PostProcessingManager, public PostProcessingControl
{
public:

    LocalPostProcessingManager(const STI::Device::DeviceID& deviceID,
                               const std::shared_ptr<DeviceMessageDispatcher>& dispatcher,
                               const std::shared_ptr<DeviceCollection>& deviceCollection,
                               const std::shared_ptr<PersistenceManager>& persistenceManager,
                               Logger* logger = nullptr);

    ~LocalPostProcessingManager() override;

    //Register a named target and its callback, returning a chainable builder for
    //declaring the target's supported options. Local-only (not part of the abstract
    //PostProcessingManager interface): a callback cannot be registered remotely.
    PostProcessingTargetBuilder addPostProcessingTarget(const std::string& name,
                                                        PostProcessingFunction function,
                                                        const std::string& description = "");

    // The local Python bridge also needs the container types lost in MetaData.
    using TypedFunction = std::function<Utils::MetaData(
        const std::shared_ptr<Engine::ShotResult>&, const Utils::MetaData&,
        const Engine::AnalysisValue::Map*)>;
    PostProcessingTargetBuilder addTypedTarget(const std::string& name,
        TypedFunction function, const std::string& description);

    std::vector<PostProcessingTargetInfo> getPostProcessingTargets() const override;

    PostProcessingTargetBuilder addPostProcessingSequenceTarget(const std::string& name,
        SequenceProcessingFunction function, const std::string& description = "",
        SequenceProgressFunction onEntry = {});
    std::vector<PostProcessingTargetInfo> getPostProcessingSequenceTargets() const override;
    void enqueueProgress(const STI::Engine::SequenceProgress& event,
                         const STI::Engine::SequenceInvocation& invocation);
    void enqueueSequence(const std::shared_ptr<const STI::Engine::SequenceResult>& snapshot,
                         const DeviceID& owner, const STI::Engine::SequenceInvocation& invocation);
    std::shared_ptr<const SequencePostProcessingCompleteMessage> sequenceOutcome(
        const STI::Engine::SequenceID& id, const std::string& requestId) const;

    static Engine::PostProcessRequest routedRequest(const Engine::PostProcessRequest& request,
                                                    const Engine::PostProcessIdentity& identity);

    bool requestPostProcessing(const std::string& name,
                               const STI::Engine::ShotID& shotID,
                               const STI::Device::DeviceID& shotOwnerID,
                               const STI::Utils::MetaData& options) override;

    STI::Engine::PostProcessAdmission admit(const std::string& name,
        const STI::Engine::ShotID& shotID, const STI::Device::DeviceID& owner,
        const STI::Utils::MetaData& options, const STI::Engine::PostProcessIdentity& identity) override;

    // Only the shot owner queues forwarding. Intermediate hops return the
    // destination admission to this worker, never to a waiting play thread.
    using Admission = STI::Engine::PostProcessAdmission;
    using Delivery = std::function<Admission(const STI::Engine::PostProcessIdentity&)>;
    Admission admit(PostProcessWorkItem item, Engine::PostProcessRequest* request);
    Admission forward(PostProcessWorkItem item, Delivery deliver,
                      Engine::PostProcessRequest* request = nullptr);
    std::optional<Admission> forwardedAdmission(const STI::Engine::ShotID& shotID,
                                                const std::string& requestId) const;
    std::shared_ptr<const PostProcessingCompleteMessage> outcome(
        const STI::Engine::ShotID& shotID, const std::string& requestId) const;

    void configure(std::size_t capacity, unsigned fetchTimeoutMs, unsigned fitTimeoutMs) override;
    PostProcessingState state() const override;
    std::vector<PendingCollection> pendingCollections() const override;
    bool cancelCollection(const Engine::SequenceID& id, const std::string& requestId) override;
    bool cancel(std::uint64_t run) override;
    void stop() override;

private:

    void deliverRoute(PostProcessWorkItem& item, const Delivery& deliver, bool generated, bool active);

    using Clock = std::chrono::steady_clock;
    void work();
    void watch();
    void beginPhase(const char* phase, unsigned timeoutMs);
    bool finishPhase(std::unique_lock<std::mutex>& lock);
    STI::Utils::MetaData execute(const PostProcessWorkItem& item);

    std::condition_variable changed;
    std::thread worker, watchdog;
    std::deque<PostProcessWorkItem> pending;
    std::shared_ptr<PostProcessWorkItem> active;
    PostProcessingState current;
    Clock::time_point started, deadline;
    bool canceled = false;
    bool reportingStall = false;
    std::size_t outstandingRoutes = 0;

    //One registered target: its callback plus the discovery info (name, description,
    //option hints). Stored in a node-stable std::map so a returned builder's pointer
    //into `info` stays valid across later registrations.
    struct TargetEntry
    {
        std::shared_ptr<const TypedFunction> function;
        PostProcessingTargetInfo info;
    };

    std::shared_ptr<const TypedFunction> getTarget(const std::string& name) const;

    //Resolve the owning device's PersistenceManager (self, or a partner reference
    //in the collection). Returns false if the owner is unreachable.
    bool resolveOwnerPersistenceManager(const STI::Device::DeviceID& shotOwnerID,
                                        std::shared_ptr<PersistenceManager>& ownerPM) const;

    void dispatchComplete(const PostProcessWorkItem& item,
                          PostProcessingStatus status,
                          const STI::Utils::MetaData& results,
                          const std::string& errorMessage);

    STI::Device::DeviceID deviceID;
    std::shared_ptr<DeviceMessageDispatcher> dispatcher;
    std::shared_ptr<DeviceCollection> deviceCollection;
    std::shared_ptr<PersistenceManager> persistenceManager;
    Logger* logger;

    mutable std::mutex registryMutex;
    std::map<std::string, TargetEntry> targets;
    bool stopped = false;
    const std::string issuer;
    std::uint64_t nextNumber = 0;
    bool prepare(PostProcessWorkItem& item, bool route, Engine::PostProcessRequest* request);
    // Called under history->mutex. Never replace an explicit retry ID.
    bool reserve(PostProcessWorkItem& item, const char* prefix);
    std::once_flag closeOnce, joinOnce;
    using Invocation = std::pair<STI::Engine::ShotID, std::string>;
    struct Record
    {
        std::shared_ptr<Engine::LocalPostProcessDelivery> delivery;
        bool route = false;
        bool runningAfterTimeout = false;
        bool expired = false;
        std::optional<Admission> forwarded;
        std::shared_ptr<const PostProcessingCompleteMessage> outcome;
    };
    // A partner can settle after the routing manager has shut down.
    // Partner notifications hold only a weak reference to this history.
    struct History {
        std::mutex mutex;
        std::map<Invocation, Record> records;
        std::deque<Invocation> completed;
        void remember(const Invocation& key, bool running = false);
        void retire(const Invocation& key);
    };
    const std::shared_ptr<History> history = std::make_shared<History>();

    virtual std::thread launchRoutingWorker(std::function<void()> run)
    {
        return std::thread(std::move(run));
    }

    using Route = std::function<void(bool)>;
    class RoutingQueue : public STI::Utils::EventQueue<Route>
    {
    public:
        using EventQueue::closeAndTakePending;
        using EventQueue::startWith;
        void handleEvent(const Route& route) override { route(true); }
    } routes;

    RoutingQueue finals;
    RoutingQueue progress;
    struct SequenceTarget {
        std::shared_ptr<const SequenceProcessingFunction> function;
        std::shared_ptr<const SequenceProgressFunction> onEntry;
        PostProcessingTargetInfo info;
    };
    std::map<std::string, SequenceTarget> sequenceTargets;
    using FinalKey = std::pair<STI::Engine::SequenceID, std::string>;
    std::map<FinalKey, std::shared_ptr<const SequencePostProcessingCompleteMessage>> finalRecords;
    struct Wait {
        std::shared_ptr<Engine::SequenceCollection> collection;
        Clock::time_point cutoff;
        std::shared_ptr<SequencePostProcessingCompleteMessage> message;
        Route finish;
    };
    std::map<FinalKey, Wait> waiting;
    std::shared_ptr<Engine::CollectionSignal> signal = std::make_shared<Engine::CollectionSignal>();
    std::thread coordinator;
    void coordinate();
    std::deque<FinalKey> finalHistory;
    void publishSequence(const std::shared_ptr<SequencePostProcessingCompleteMessage>& message);

};


} //Device
} //STI

#endif
