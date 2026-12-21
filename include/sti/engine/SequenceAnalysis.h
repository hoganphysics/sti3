#ifndef STI_ENGINE_SEQUENCEANALYSIS_H
#define STI_ENGINE_SEQUENCEANALYSIS_H

#include <sti/engine/PostProcessTarget.h>
#include <sti/engine/PostProcessIdentity.h>
#include <cstdint>
#include <map>
#include <optional>
#include <variant>
#include <vector>

namespace STI::Engine
{
// MixedValue encodes dictionaries as vectors of pairs. Keep the distinction
// here, including empty containers and integer versus floating point options.
struct AnalysisValue
{
    using Map = std::map<std::string, AnalysisValue>;
    using List = std::vector<AnalysisValue>;
    std::variant<std::monostate, bool, std::int64_t, double, std::string, Map, List> value;
    bool operator==(const AnalysisValue& other) const { return value == other.value; }
};

struct SequenceAnalysis
{
    PostProcessTarget target;
    AnalysisValue::Map options;
    std::optional<std::string> key;
    std::optional<PostProcessTarget> collect;
    std::optional<double> wait;
    bool operator==(const SequenceAnalysis& other) const
    {
        return target == other.target && options == other.options && key == other.key &&
               collect == other.collect && wait == other.wait;
    }
};

struct SequenceInvocation
{
    SequenceAnalysis request;
    std::string requestId;
    std::string source;
    std::string error;
    AnalysisRoute preview;
};
}

#endif
