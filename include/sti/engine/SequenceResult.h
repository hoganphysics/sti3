#ifndef STI_ENGINE_SEQUENCERESULT_H
#define STI_ENGINE_SEQUENCERESULT_H

#include <sti/engine/Sequence.h>
#include <sti/engine/ParsedVar.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/EngineJobStatus.h>


#include <sti/engine/ShotID.h>
#include <memory>
#include <map>


namespace STI
{
namespace Engine
{

enum class SequenceExecution { Pending, Completed, ParseFailed, PlayFailed, Skipped, Canceled };
enum class SequenceSave { NotAttempted, Saved, Partial, Failed };

struct SequenceOutcome
{
    SequenceExecution execution = SequenceExecution::Pending;
    SequenceSave save = SequenceSave::NotAttempted;
    std::string reason;
    std::string saveReason;
};


class SequenceResult
{
public:

    SequenceResult();
    SequenceResult(const SequenceID& id, const std::shared_ptr<Sequence>& sequence);

    SequenceID seqid;
    std::shared_ptr<Sequence> sequence;

    std::map<SequenceIndex, EngineJobStatus> status;
    std::map<SequenceIndex, ShotID> shots;

    // Local owner metadata. Legacy XML and remote results may lack these fields.
    std::map<SequenceIndex, SequenceOutcome> outcomes;
    bool finalized = false;
    bool canceled = false;

    std::shared_ptr<SequenceResult> copy() const;

    bool addShotResult(const SequenceIndex& index, const ShotID& shotID, const EngineJobStatus& shotStatus);
    SequenceIndex append(const EngineJobStatus& shotStatus, const std::set<ParsedVar>& overrides = {});

    template<class Archive>
    void serialize(Archive& archive);
};


} //Engine
} //STI

#endif

