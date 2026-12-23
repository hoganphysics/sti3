#ifndef STI_DEVICE_SEQUENCEPEER_H
#define STI_DEVICE_SEQUENCEPEER_H

#include <sti/engine/PostProcessRequest.h>
#include <sti/engine/SequenceResult.h>

#include <tuple>

namespace STI::Engine::detail {

// Scheduler comparisons intentionally ignore provenance. A partner lookup
// must additionally identify the exact producer and sequence entry.
inline auto partnerIdentity(const SequenceID& id)
{
    return std::tie(id.timestamp, id.jobSourceID.user, id.jobSourceID.machine);
}

inline auto partnerIdentity(const ShotID& id)
{
    const auto& parse = id.parseID;
    static const SequenceEntryID standalone;
    const auto& entry = parse.shotType == ShotType::SequenceEntry ? parse.sequenceEntryID : standalone;
    return std::tuple_cat(std::tie(id.submissionTime, id.jobSourceID.user, id.jobSourceID.machine,
        parse.parseTimestamp, parse.jobSourceID.user, parse.jobSourceID.machine, parse.shotType),
        partnerIdentity(entry.seqID), std::tie(entry.seqIndex));
}

inline bool belongsTo(const ShotID& shot, const SequenceID& sequence, const SequenceIndex& index)
{
    const auto& entry = shot.parseID.sequenceEntryID;
    return shot.parseID.shotType == ShotType::SequenceEntry && entry.seqIndex == index &&
        partnerIdentity(entry.seqID) == partnerIdentity(sequence);
}

inline void validatePartnerRows(const SequenceResult& view)
{
    for (const auto& [index, shot] : view.shots)
        if (!belongsTo(shot, view.seqid, index))
            throw std::invalid_argument("Shot does not belong to sequence entry");
    if (!view.rows) return;
    if (view.rows->size() != view.outcomes.size())
        throw std::invalid_argument("Missing sequence rows");
    auto outcome = view.outcomes.begin();
    for (const auto& row : *view.rows) {
        auto shot = view.shots.find(row.index);
        if (row.index != (outcome++)->first || bool(row.shotID) != (shot != view.shots.end()) ||
            (row.shotID && partnerIdentity(*row.shotID) != partnerIdentity(shot->second)))
            throw std::invalid_argument("Inconsistent sequence row identity");
    }
}

}

namespace STI::Device {

// Optional partner protocol. Only the final dictionary crosses this interface.
// A missing receipt means pending. A lost route throws.
struct SequenceReply {
    Utils::MetaData results;
    std::string error;
    DeviceID executor;
};

// A scheduler may still submit ordinary shot work when retention is full.
// On a duplicate, reconcile the owner against the actual first admission.
struct CollectionAdmission {
    bool reserved = false;
    std::optional<Engine::PostProcessRequest> original;
};

class SequencePeer {
public:
    virtual ~SequencePeer() = default;
    virtual bool supportsSequences() const = 0;
    virtual Engine::PostProcessAdmission admitCollected(const Engine::ShotID&,
        const DeviceID&, Engine::PostProcessRequest, CollectionAdmission* route = nullptr) = 0;
    virtual bool settled(const Engine::ShotID&, const std::string& id, const DeviceID& owner, bool release) = 0;
    virtual void receiveProgress(const Engine::SequenceProgress&, const Engine::SequenceInvocation&) = 0;
    virtual void receiveFinal(std::shared_ptr<Engine::SequenceResult>, const DeviceID&,
                              const Engine::SequenceInvocation&) = 0;
    virtual std::optional<SequenceReply> reply(const Engine::SequenceID&, const std::string& id, const DeviceID& owner) = 0;
    virtual std::shared_ptr<Engine::ShotResult> readEntry(const Engine::ShotID&) = 0;
    virtual std::shared_ptr<Engine::ShotResult> fetchCollected(const Engine::ShotID&) = 0;
};

}
#endif
