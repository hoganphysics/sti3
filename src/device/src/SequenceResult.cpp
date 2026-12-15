
#include <sti/engine/SequenceResult.h>

#include "SequenceOverrides.h"
#include <sti/engine/StackTraceData.h>
#include <sti/utils/BinaryData.h>
#include <cstring>
#include <stdexcept>
#include <limits>
#include <sti/engine/Sequence.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/ShotID.h>

#include "CerealArchives.h"
#include <cereal/types/map.hpp>
#include <cereal/types/string.hpp>
#include <cereal/types/memory.hpp>
#include <cereal/types/vector.hpp>

using STI::Engine::SequenceResult;
using STI::Engine::Sequence;
using STI::Engine::SequenceID;
using STI::Engine::SequenceIndex;
using STI::Engine::ShotID;


SequenceResult::SequenceResult()
: sequence(std::make_shared<Sequence>())
{
}

SequenceResult::SequenceResult(const SequenceID& id, const std::shared_ptr<Sequence>& sequence)
: seqid(id), sequence(sequence)
{
    if (sequence == 0) {
        this->sequence = std::make_shared<Sequence>();
    }
}

bool SequenceResult::addShotResult(const SequenceIndex& index, const ShotID& shotID, const EngineJobStatus& shotStatus)
{
    if (finalized || !sequence) return false;

    if (sequence->type == STI::Engine::SequenceType::Closed && 
        sequence->sequenceTable.count(index) == 0) {
        //sequence entry not found
        return false;
    }
    
    status[index] = shotStatus;
    shots[index] = shotID;

    return true;
}

namespace
{
void detachValue(STI::Utils::MixedValue& value)
{
    using namespace STI::Utils;
    if (value.getType() == MixedValueType::Vector) {
        for (auto& item : value.vec()) detachValue(item);
    }
    else if (value.getType() == MixedValueType::Image) {
        throw std::invalid_argument("Image overrides cannot be frozen");
    }
    else if (value.getType() == MixedValueType::Binary) {
        const auto source = value.getBinary();
        if (!source) return;
        // Never materialize a stream while accepting a scan coordinate.
        if (!source->hasLocalData() && (source->hasStream() || source->bytes() != 0)) {
            throw std::invalid_argument("Binary overrides require local data");
        }
        auto copy = std::make_shared<BinaryData>();
        if (source->bytes() != 0) {
            char* bytes = nullptr;
            source->getBytes(bytes);
            std::memcpy(copy->allocate<char>(source->bytes()), bytes, source->bytes());
        }
        copy->setMetadata(source->length(), source->wordsize());
        value.setValue(copy);
    }
}
}

STI::Utils::MetaData STI::Engine::copySequenceMetadata(const Utils::MetaData& data)
{
    auto value = data.getMetaData();
    detachValue(value);
    return Utils::MetaData(value);
}

std::set<STI::Engine::ParsedVar> STI::Engine::copySequenceOverrides(const std::set<ParsedVar>& overrides)
{
    std::set<ParsedVar> result;
    for (auto var : overrides) {
        var.setParentGroup(nullptr);
        if (auto trace = var.stackTraceData) {
            var.stackTraceData = std::make_shared<StackTraceData>(trace->getTimingFiles(), trace->getFunctionNames());
        }
        detachValue(var.value);
        result.insert(std::move(var));
    }
    return result;
}

std::shared_ptr<SequenceResult> SequenceResult::copy() const
{
    auto result = std::make_shared<SequenceResult>(*this);
    if (sequence) {
        result->sequence = std::make_shared<Sequence>(sequence->type);
        result->sequence->shotConfig = sequence->shotConfig;
        result->sequence->repeats = sequence->repeats;
        for (const auto& [index, entry] : sequence->sequenceTable) {
            result->sequence->addEntry(index, copySequenceOverrides(entry.overwritten));
        }
    }
    return result;
}

SequenceIndex SequenceResult::append(const EngineJobStatus& shotStatus, const std::set<ParsedVar>& overrides)
{
    if (!sequence || sequence->type != SequenceType::Open || finalized) {
        return SequenceIndex(-1, 0);
    }
    SequenceIndex index(0, 0);
    if (!sequence->sequenceTable.empty()) {
        index = sequence->sequenceTable.rbegin()->first;
        if (index.index == std::numeric_limits<int>::max()) {
            throw std::invalid_argument("No remaining sequence index in this repeat");
        }
        ++index.index;
    }
    sequence->addEntry(index, copySequenceOverrides(overrides));
    status[index] = shotStatus;
    outcomes.try_emplace(index);
    return index;
}

template<class Archive>
void SequenceResult::serialize(Archive& archive)
{
    archive( 
        cereal::make_nvp("SequenceID", seqid),
        cereal::make_nvp("Sequence", sequence),
        cereal::make_nvp("status", status)
        );
}


template void SequenceResult::serialize<cereal::XMLOutputArchive>( cereal::XMLOutputArchive& );
template void SequenceResult::serialize<cereal::XMLInputArchive>( cereal::XMLInputArchive& );
