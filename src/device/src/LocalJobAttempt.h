#ifndef STI_ENGINE_LOCALJOBATTEMPT_H
#define STI_ENGINE_LOCALJOBATTEMPT_H

#include "LocalEventEngineJob.h"
#include <stop_token>

namespace STI::Engine
{
// Shared only by a sequence job and its local descendants. Keep stop
// tokens out of declarations compiled by the network library.
struct LocalEventEngineJob::Attempt {
    enum class Cause { Pending, Failure, Withdrawal };
    struct Decision {
        Cause cause = Cause::Pending;
        std::string reason;
    };

    void withdraw(EventEngineJobType type)
    {
        record({}, Cause::Withdrawal);
        if (type == EventEngineJobType::Play) playWithdrawal.request_stop();
    }
    void record(const std::string& reason, Cause cause = Cause::Failure);
    Decision decision() const;
    void recordTargetSaveFailure(const std::string& reason);
    std::string targetSaveFailure() const;

    // Only preparation waits subscribe. No device callbacks run on stop.
    std::stop_source playWithdrawal;
private:
    mutable std::mutex mutex;
    Decision first;
    std::string saveError;
};
}

#endif
