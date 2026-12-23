#ifndef STI_TNETWORK_TPOSTPROCESSINGMANAGER_I_H
#define STI_TNETWORK_TPOSTPROCESSINGMANAGER_I_H

#include <sti/device/PostProcessingManager.h>
#include <sti/device/Device.h>

#include "generated/deviceNet.h"

#include <memory>

namespace STI
{
namespace TNetwork
{


class TPostProcessingManager_i : public POA_STI::TNetwork::TPostProcessingManager,
                                 public PortableServer::RefCountServantBase
{
public:

    TPostProcessingManager_i(const std::shared_ptr<STI::Device::Device>& device);
    ~TPostProcessingManager_i();

    TAnalysisCursor* analysisCursor() override;
    TPostProcessAdmission admitShotV5(const char* name, const TShotID& sid, const TDeviceID& owner, const TMixedValue& options, const TPostProcessIdentity& identity, const TAnalysisRoute& preview) override;
    TAdmissionV3* admitCollectedV5(const char* name, const TShotID& sid, const TDeviceID& owner, const TMixedValue& options, const TPostProcessIdentity& identity, const TAnalysisValue& typedOptions, ::CORBA::Boolean route, ::CORBA::Boolean freshRoute, const TAnalysisRoute& preview) override;
    ::CORBA::Boolean replyV5(const TSequenceID& seqid, const char* requestId, const TDeviceID& owner, TMixedValue_out results, ::CORBA::String_out error, TDeviceID_out executor) override;
    ::CORBA::UShort sequenceVersion() override;
    TAdmissionV3* admitV3(const char* name, const ::STI::TNetwork::TShotID& sid, const ::STI::TNetwork::TDeviceID& owner, const ::STI::TNetwork::TMixedValue& options, const ::STI::TNetwork::TPostProcessIdentity& identity, const ::STI::TNetwork::TAnalysisValue& typedOptions, CORBA::Boolean route, CORBA::Boolean freshRoute) override;
    ::CORBA::Boolean settledV3(const ::STI::TNetwork::TShotID& sid, const char* requestId, const ::STI::TNetwork::TDeviceID& owner, ::CORBA::Boolean release) override;
    void progressV3(const ::STI::TNetwork::TProgressV3& update, const ::STI::TNetwork::TAnalysisRequest& request) override;
    void finalV3(const ::STI::TNetwork::TFinalV3& snapshot, const ::STI::TNetwork::TDeviceID& owner, const ::STI::TNetwork::TAnalysisRequest& request) override;
    ::CORBA::Boolean replyV3(const ::STI::TNetwork::TSequenceID& seqid, const char* requestId, const ::STI::TNetwork::TDeviceID& owner, ::STI::TNetwork::TMixedValue_out results, ::CORBA::String_out error) override;
    char* readEntryV3(const ::STI::TNetwork::TShotID& sid, ::STI::TNetwork::TShotResult_out shot) override;
    char* fetchCollectedV3(const ::STI::TNetwork::TShotID& sid, ::STI::TNetwork::TShotResult_out shot) override;
    void sequenceTargetsV3(::STI::TNetwork::TPostProcessingTargetInfoSeq_out targets) override;
    TPostProcessAdmission admitV2(const char* name, const ::STI::TNetwork::TShotID& shotID,
                                           const ::STI::TNetwork::TDeviceID& shotOwnerID,
                                           const ::STI::TNetwork::TMixedValue& options, const TPostProcessIdentity& identity);
    void getTargets(::STI::TNetwork::TPostProcessingTargetInfoSeq_out targets);
    ::CORBA::Boolean ping();

private:

    std::shared_ptr<STI::Device::PostProcessingManager> postProcessingManager;
};


} //TNetwork
} //STI

#endif
