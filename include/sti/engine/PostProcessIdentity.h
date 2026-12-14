#ifndef STI_ENGINE_POSTPROCESSIDENTITY_H
#define STI_ENGINE_POSTPROCESSIDENTITY_H

#include <cstdint>
#include <string>

namespace STI::Engine
{

// Scoped by the actual ShotID. A key is a user label, never a deduplication key.
struct PostProcessIdentity
{
    std::string requestId;
    std::uint32_t ordinal = 0;
    std::string key;
};

enum class PostProcessAdmission { Accepted, Duplicate, Rejected, Unreachable };

}
#endif
