#ifndef STI_DEVICE_POSTPROCESSINGCONTROL_H
#define STI_DEVICE_POSTPROCESSINGCONTROL_H

#include <sti/engine/SequenceID.h>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <string>

namespace STI::Device
{

struct PendingCollection
{
    Engine::SequenceID seqid;
    std::string requestId;
    std::size_t pending;
};

struct PostProcessingRun
{
    std::string phase = "idle";
    std::uint64_t run = 0;
    std::uint64_t elapsedMs = 0;
    bool stalled = false;
    bool cancellationRequested = false;
};

struct PostProcessingState : PostProcessingRun
{
    std::size_t capacity = 64;
    unsigned fetchTimeoutMs = 30000;
    unsigned fitTimeoutMs = 300000;
    std::size_t queueDepth = 0;
    std::size_t outstandingRoutes = 0;
    std::size_t records = 0;
    std::size_t workers = 1;
    std::vector<PostProcessingRun> activeRuns;
    bool stopped = false;
};

// Local analysis controls. Obtain by dynamic_pointer_cast from a local
// device's PostProcessingManager. No network control surface is implied.
class PostProcessingControl
{
public:
    virtual ~PostProcessingControl() = default;
    virtual void setPostProcessingWorkers(int n) = 0;
    virtual void configure(std::size_t capacity, unsigned fetchTimeoutMs, unsigned fitTimeoutMs) = 0;
    virtual PostProcessingState state() const = 0;
    virtual std::vector<PendingCollection> pendingCollections() const = 0;
    virtual bool cancelCollection(const Engine::SequenceID& id, const std::string& requestId) = 0;
    // Use the run number from state() to avoid canceling a subsequent fit.
    virtual bool cancel(std::uint64_t run) = 0;
};

}

#endif
