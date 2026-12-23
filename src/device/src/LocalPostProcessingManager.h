#ifndef STI_DEVICE_LOCALPOSTPROCESSINGMANAGER_H
#define STI_DEVICE_LOCALPOSTPROCESSINGMANAGER_H

#include "SequenceCollection.h"
#include <sti/device/PostProcessingManager.h>
#include <sti/device/SequencePeer.h>
#include <sti/device/PostProcessingControl.h>
#include <sti/device/DeviceID.h>
#include <sti/device/DeviceCollection.h>
#include <sti/engine/ShotID.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/EventQueue.h>

#include <atomic>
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
#include <tuple>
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
    bool partnerFetch = false;
    std::shared_ptr<Engine::ShotResult> localShot;
};


// One bounded fetch/callback pool per device. Admission, dequeue and watchdog
// transitions share registryMutex. Forwarding has its own EventQueue.
class LocalPostProcessingManager : public STI::Device::SequencePeer, public STI::Device::PostProcessingManager, public PostProcessingControl
{
public:

    LocalPostProcessingManager(const STI::Device::DeviceID& deviceID,
                               const std::shared_ptr<DeviceMessageDispatcher>& dispatcher,
                               const std::shared_ptr<DeviceCollection>& deviceCollection,
                               const std::shared_ptr<PersistenceManager>& persistenceManager,
                               Logger* logger = nullptr);

    ~LocalPostProcessingManager() override;

    Engine::AnalysisCursor analysisCursor() const override { return {issuer, admission.load()}; }
    Engine::AnalysisCursor nextAdmission() { return {issuer, ++admission}; }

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
    bool isIsolatedTarget(const std::string& name) const;
    PostProcessingTargetBuilder addTypedTarget(const std::string& name,
        TypedFunction function, const std::string& description, bool isolated = false);

    std::vector<PostProcessingTargetInfo> getPostProcessingTargets() const override;

    PostProcessingTargetBuilder addPostProcessingSequenceTarget(const std::string& name,
        SequenceProcessingFunction function, const std::string& description = "",
        SequenceProgressFunction onEntry = {});
    std::vector<PostProcessingTargetInfo> getPostProcessingSequenceTargets() const override;
    void enqueueProgress(const STI::Engine::SequenceProgress& event,
                         const STI::Engine::SequenceInvocation& invocation,
                         std::shared_ptr<Device> partner = {});
    Engine::PostProcessAdmission forwardCollected(std::shared_ptr<SequencePeer> peer,
        const Engine::ShotID&, const DeviceID&, Engine::PostProcessRequest);
    void enqueueSequence(const std::shared_ptr<const STI::Engine::SequenceResult>& snapshot,
                         const DeviceID& owner, const STI::Engine::SequenceInvocation& invocation,
                         std::shared_ptr<Device> partner = {}, bool relay = true);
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

    void setPostProcessingWorkers(int n) override;
    void configure(std::size_t capacity, unsigned fetchTimeoutMs, unsigned fitTimeoutMs) override;
    PostProcessingState state() const override;
    std::vector<PendingCollection> pendingCollections() const override;
    bool cancelCollection(const Engine::SequenceID& id, const std::string& requestId) override;
    bool cancel(std::uint64_t run) override;
    void recordIsolatedTimeout(std::uint64_t run, const std::string& reason);
    bool supportsSequences() const override;
    Engine::PostProcessAdmission admitCollected(const Engine::ShotID&, const STI::Device::DeviceID&,
                                                Engine::PostProcessRequest, STI::Device::CollectionAdmission* route = nullptr) override;
    bool settled(const Engine::ShotID&, const std::string&, const STI::Device::DeviceID&, bool) override;
    void receiveProgress(const Engine::SequenceProgress&, const Engine::SequenceInvocation&) override;
    void receiveFinal(std::shared_ptr<Engine::SequenceResult>, const STI::Device::DeviceID&,
                      const Engine::SequenceInvocation&) override;
    std::optional<STI::Device::SequenceReply> reply(const Engine::SequenceID&, const std::string&, const STI::Device::DeviceID&) override;
    std::shared_ptr<Engine::ShotResult> readEntry(const Engine::ShotID&) override;
    std::shared_ptr<Engine::ShotResult> fetchCollected(const Engine::ShotID&) override;

    void stop() override;

private:

    void deliverRoute(PostProcessWorkItem& item, const Delivery& deliver, bool generated, bool active);

    using Clock = std::chrono::steady_clock;
    struct Slot {
        std::thread worker;
        std::thread::id threadId;
        std::shared_ptr<PostProcessWorkItem> active;
        PostProcessingRun state;
        Clock::time_point started, deadline;
        std::string isolatedTimeout;
        bool reportingStall = false;
    };
    void work(Slot& slot);
    void watch();
    void beginPhase(Slot& slot, const char* phase, unsigned timeoutMs);
    bool finishPhase(Slot& slot, std::unique_lock<std::mutex>& lock);
    STI::Utils::MetaData execute(Slot& slot, const PostProcessWorkItem& item);

    std::condition_variable changed;
    std::thread watchdog;
    std::vector<Slot> slots;
    std::size_t launched = 0;
    std::size_t stalled = 0;
    std::mutex fetchMutex;
    std::deque<PostProcessWorkItem> pending;
    PostProcessingState current;
    std::size_t outstandingRoutes = 0;

    //One registered target: its callback plus the discovery info (name, description,
    //option hints). Stored in a node-stable std::map so a returned builder's pointer
    //into `info` stays valid across later registrations.
    struct TargetEntry
    {
        std::shared_ptr<const TypedFunction> function;
        bool isolated = false;
        PostProcessingTargetInfo info;
    };


    //Resolve the owning device's PersistenceManager (self, or a partner reference
    //in the collection). Returns false if the owner is unreachable.
    bool resolveOwnerPersistenceManager(const STI::Device::DeviceID& shotOwnerID,
                                        std::shared_ptr<PersistenceManager>& ownerPM) const;

    void dispatchComplete(const PostProcessWorkItem& item,
                          PostProcessingStatus status,
                          const STI::Utils::MetaData& results,
                          const std::string& errorMessage, bool running = false);

    STI::Device::DeviceID deviceID;
    std::shared_ptr<DeviceMessageDispatcher> dispatcher;
    std::shared_ptr<DeviceCollection> deviceCollection;
    std::shared_ptr<PersistenceManager> persistenceManager;
    Logger* logger;

    mutable std::mutex registryMutex;
    std::map<std::string, TargetEntry> targets;
    bool stopped = false;
    std::atomic<std::uint64_t> admission{0};
    const std::string issuer;
    std::uint64_t nextNumber = 0;
    bool prepare(PostProcessWorkItem& item, bool route, Engine::PostProcessRequest* request,
                 std::shared_ptr<Engine::LocalPostProcessDelivery>* resolved = nullptr);
    Admission enqueueShot(PostProcessWorkItem item);
    // Called under history->mutex. Never replace an explicit retry ID.
    bool reserve(PostProcessWorkItem& item, const char* prefix);
    std::once_flag closeOnce, joinOnce;
    // Engine IDs intentionally compare timestamps. Partner managers also
    // distinguish job sources and owners, even for identical request IDs.
    using OwnerKey = std::tuple<std::string, std::string, unsigned short, std::string>;
    static OwnerKey ownerKey(const DeviceID& device) {
        return {device.getName(), device.getAddress(), device.getModule(), device.getTargetServerID()};
    }

    template<class ID>
    struct RequestKey {
        ID id;
        std::string request;
        OwnerKey owner;

        RequestKey(const ID& id, const std::string& request, const DeviceID& device)
            : id(id), request(request), owner(ownerKey(device)) {}

        auto identity() const {
            return std::tuple_cat(Engine::detail::partnerIdentity(id), std::tie(request));
        }
        bool operator<(const RequestKey& other) const {
            if (identity() != other.identity()) return identity() < other.identity();
            return owner < other.owner;
        }
    };
    using Invocation = RequestKey<Engine::ShotID>;
    using FinalKey = RequestKey<Engine::SequenceID>;

    // The existing local diagnostics and cancellation API have no owner
    // argument. Refuse ambiguous lookups instead of selecting a random run.
    template<class Map, class ID>
    static auto uniqueRequest(Map& records, const ID& id, const std::string& request) {
        typename Map::key_type key{id, request, {}};
        key.owner = {};
        auto it = records.lower_bound(key);
        if (it == records.end() || it->first.identity() != key.identity()) return records.end();
        auto next = std::next(it);
        return next != records.end() && next->first.identity() == key.identity() ? records.end() : it;
    }
    // Receipts are polled independently of acquisition and the callback workers.
    using Check = std::function<bool(bool)>;
    struct Poller {
        std::thread worker;
        std::deque<Check> checks;
    };
    void monitor(const DeviceID& device, Check check);
    void pollPartners(Poller& poller);
    std::condition_variable pollChanged;
    std::map<DeviceID, Poller> pollers;
    struct Reservation {
        std::shared_ptr<Engine::SequenceInputs> inputs;
        std::shared_ptr<Engine::SequenceCollection> ledger;
        Engine::PostProcessRequest original;
    };
    std::mutex partnerMutex;
    std::map<Invocation, Reservation> reservations;
    std::map<FinalKey, std::weak_ptr<Engine::SequenceInputs>> partnerRuns;
    std::shared_ptr<Engine::SequenceRetention> partnerRetention;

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
    };
    struct PartnerQueues {
        RoutingQueue shots, progress, finals;
    };
    std::map<DeviceID, PartnerQueues> partners;
    RoutingQueue routes;

    RoutingQueue finals;
    RoutingQueue progress;
    struct SequenceTarget {
        std::shared_ptr<const SequenceProcessingFunction> function;
        std::shared_ptr<const SequenceProgressFunction> onEntry;
        PostProcessingTargetInfo info;
    };
    std::map<std::string, SequenceTarget> sequenceTargets;
    std::map<FinalKey, std::shared_ptr<const SequencePostProcessingCompleteMessage>> finalRecords;
    struct Wait {
        std::shared_ptr<Engine::SequenceCollection> collection;
        Clock::time_point cutoff;
        std::shared_ptr<SequencePostProcessingCompleteMessage> message;
        RoutingQueue& queue;
        std::function<void()> publishPending;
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
