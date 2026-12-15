#ifndef STI_ENGINE_SEQUENCEOVERRIDES_H
#define STI_ENGINE_SEQUENCEOVERRIDES_H

#include <sti/engine/ParsedVar.h>
#include <set>

namespace STI::Engine
{
std::set<ParsedVar> copySequenceOverrides(const std::set<ParsedVar>& overrides);
}

#endif
