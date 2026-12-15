#ifndef STI_ENGINE_SEQUENCEOVERRIDES_H
#define STI_ENGINE_SEQUENCEOVERRIDES_H

#include <sti/engine/ParsedVar.h>
#include <sti/utils/MetaData.h>
#include <set>

namespace STI::Engine
{
Utils::MetaData copySequenceMetadata(const Utils::MetaData& data);
std::set<ParsedVar> copySequenceOverrides(const std::set<ParsedVar>& overrides);
}

#endif
