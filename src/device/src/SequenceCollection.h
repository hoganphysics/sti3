#ifndef STI_ENGINE_SEQUENCECOLLECTION_H
#define STI_ENGINE_SEQUENCECOLLECTION_H

#include <sti/device/SequencePeer.h>
#include <sti/engine/PostProcessRequest.h>
#include <condition_variable>
#include <mutex>

namespace STI::Engine {

struct CollectionSignal {
    std::mutex mutex;
    std::condition_variable changed;
    uint64_t revision = 0;

    void notify()
    {
        std::lock_guard lock(mutex);
        ++revision;
        changed.notify_one();
    }
};

// One local ledger per sequence and resolved analysis target. The scheduler
// owns it until seal, then only consumers of this particular target keep it.
class SequenceCollection {
public:
    using Clock = std::chrono::steady_clock;
    explicit SequenceCollection(const std::shared_ptr<SequenceInputs>& inputs) : inputs(inputs) {}
    ~SequenceCollection();

    void expect(const ShotID& shot, const PostProcessRequest& request);
    // Replace or withdraw a pending route atomically at one cutoff.
    void reconcile(const ShotID& shot, const std::string& id, const PostProcessRequest* replacement);
    void settle(const ShotID& shot, const std::string& id, const Utils::MetaData* result,
                const std::string& error);
    std::shared_ptr<SequenceCollection> forTarget(const PostProcessTarget& target) const;
    bool hasCapacity() const;
    std::optional<SequenceMatch> receipt(const ShotID& shot, const std::string& id, bool copyResult) const;
    size_t pending(const std::shared_ptr<CollectionSignal>& signal);
    std::string availability(const SequenceResult& snapshot, Clock::time_point cutoff) const;
    std::vector<SequenceRow> rows(const SequenceResult& snapshot, Clock::time_point cutoff) const;

private:
    struct Slot {
        // Public scheduler calls may leave every ordinal at zero.
        std::pair<uint32_t, size_t> order;
        SequenceMatch match;
        Clock::time_point admitted;
        Clock::time_point settled = Clock::time_point::max();
    };
    std::vector<const Slot*> slotsAtLocked(const ShotID& shot, Clock::time_point cutoff) const;
    void expectLocked(const ShotID& shot, const PostProcessRequest& request, size_t order,
                      Clock::time_point admitted);
    mutable std::mutex mutex;
    std::weak_ptr<SequenceInputs> inputs;
    std::weak_ptr<CollectionSignal> listener;
    struct ShotLess {
        bool operator()(const ShotID& a, const ShotID& b) const {
            return detail::partnerIdentity(a) < detail::partnerIdentity(b);
        }
    };
    std::map<ShotID, std::map<std::string, Slot>, ShotLess> entries;
    // Only superseded pending routes need history. Their original byte
    // reservations stay with this ledger until its last consumer releases it.
    std::map<ShotID, std::vector<std::pair<Clock::time_point, Slot>>, ShotLess> retired;
    size_t outstanding = 0;
    size_t nextOrder = 0;
    uint64_t bytes = 0;
    std::optional<Clock::time_point> exceeded;
};

} // namespace STI::Engine
#endif
