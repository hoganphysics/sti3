#ifndef STI_ENGINE_SEQUENCERESULT_H
#define STI_ENGINE_SEQUENCERESULT_H

#include <sti/engine/Sequence.h>
#include <sti/engine/ParsedVar.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/EngineJobStatus.h>


#include <sti/engine/ShotID.h>
#include <sti/utils/MetaData.h>
#include <chrono>
#include <memory>
#include <map>
#include <stdexcept>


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


struct SequenceProgress
{
    SequenceID seqid;
    std::string requestId;
    SequenceIndex index;
    std::optional<ShotID> shotID;
    SequenceExecution entryStatus;
    SequenceSave saveStatus;
    std::size_t finished;
    std::optional<std::size_t> total;
};

struct SequenceMatch
{
    std::string requestId;
    std::optional<std::string> key;
    std::shared_ptr<const AnalysisValue::Map> typedOptions;
    STI::Utils::MetaData options;
    std::string status;
    std::optional<STI::Utils::MetaData> result;
    std::string error;
};

struct SequenceRow
{
    SequenceIndex index;
    std::optional<ShotID> shotID;
    SequenceOutcome outcome;
    std::vector<SequenceMatch> matches;
    std::string reason;
};

class SequenceInputs;
class SequenceRetention;
class ShotResult;
struct SequenceAccess;

class ShotUnavailableError : public std::runtime_error
{
public:
    ShotUnavailableError(const SequenceIndex& index, const std::string& reason)
        : std::runtime_error(index.print() + " " + reason), index(index), reason(reason) {}
    SequenceIndex index;
    std::string reason;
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
    // Only the private final callback copy gets collected rows.
    std::optional<std::vector<SequenceRow>> rows;
    std::chrono::steady_clock::time_point finalizedAt;
    bool finalized = false;
    bool canceled = false;

    std::shared_ptr<ShotResult> loadShot(const SequenceIndex& index) const;
    [[nodiscard]] std::shared_ptr<SequenceInputs> retainInputs() const;
    std::string inputError() const;

    std::shared_ptr<SequenceResult> copy() const;

    bool addShotResult(const SequenceIndex& index, const ShotID& shotID, const EngineJobStatus& shotStatus);
    SequenceIndex append(const EngineJobStatus& shotStatus, const std::set<ParsedVar>& overrides = {});

    template<class Archive>
    void serialize(Archive& archive);

private:
    friend class SequenceRetention;
    std::shared_ptr<SequenceAccess> access; // local only, excluded from archives
};


} //Engine
} //STI

#endif

