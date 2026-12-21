#ifndef STI_ENGINE_POSTPROCESSIDENTITY_H
#define STI_ENGINE_POSTPROCESSIDENTITY_H

#include <sti/device/DeviceID.h>
#include <cstdint>
#include <memory>
#include <string>

namespace STI::Engine
{

class ShotResult;
class SequenceCollection;
class LocalPostProcessDelivery;

struct AnalysisCursor
{
    std::string incarnation;
    std::uint64_t order = 0;
};

struct AnalysisRoute
{
    AnalysisCursor cursor;
    Device::DeviceID target;
    std::string diagnostic;
};

// Scoped by the actual ShotID. A key is a user label, never a deduplication key.
struct PostProcessIdentity
{
    std::string requestId;
    std::uint32_t ordinal = 0;
    std::string key;
    // Local handoffs only. A late worker must never pin a sealed sequence.
    std::weak_ptr<SequenceCollection> collection;
    // A collision on a freshly generated route is not a retry of that work.
    bool freshRoute = false;
    // Connect the two local retry records without retaining either manager.
    std::weak_ptr<LocalPostProcessDelivery> delivery;
    AnalysisRoute preview;
    // Local dispatch only. Replay records and notices must never own shot data.
    std::weak_ptr<ShotResult> localShot;
};

enum class PostProcessAdmission { Accepted, Duplicate, Rejected, Unreachable };

}
#endif
