#ifndef STI_ENGINE_PARTNERSHOTCONTEXT_H
#define STI_ENGINE_PARTNERSHOTCONTEXT_H

#include <string>

namespace STI::Engine {
class ShotResult;

namespace detail {
// With an output buffer, require XML-safe measurements and record the exact
// plain-text context for comparison on reload. Otherwise check a live read.
bool partnerShotContext(const ShotResult& shot, std::string* xml = nullptr);
}
}

#endif
