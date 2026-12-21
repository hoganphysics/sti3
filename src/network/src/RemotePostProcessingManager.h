#ifndef STI_NETWORK_REMOTEPOSTPROCESSINGMANAGER_H
#define STI_NETWORK_REMOTEPOSTPROCESSINGMANAGER_H

#include "generated/deviceNet.h"
#include <sti/device/PostProcessingManager.h>
#include <sti/device/SequencePeer.h>
#include "TReferenceHolder.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace STI
{
namespace Network
{

//Client-side proxy: forwards requestPostProcessing()/getPostProcessingTargets()
//to a remote device's TPostProcessingManager over CORBA. Target registration is
//local-only (a callback cannot be registered remotely), so it is not part of this
//proxy; completion results arrive as broadcast PostProcessingCompleteMessages.
class RemotePostProcessingManager : public STI::Device::SequencePeer, public STI::Device::PostProcessingManager,
                                    public STI::TNetwork::TReferenceHolder<STI::TNetwork::TPostProcessingManager>	//mixin
{
public:

    RemotePostProcessingManager(::STI::TNetwork::TPostProcessingManager_var manager, const std::string& originID);
    ~RemotePostProcessingManager();

    std::vector<STI::Device::PostProcessingTargetInfo> getPostProcessingTargets() const override;

    bool requestPostProcessing(const std::string& name,
                               const STI::Engine::ShotID& shotID,
                               const STI::Device::DeviceID& shotOwnerID,
                               const STI::Utils::MetaData& options) override;

    STI::Engine::PostProcessAdmission admit(const std::string& name,
        const STI::Engine::ShotID& shotID, const STI::Device::DeviceID& owner,
        const STI::Utils::MetaData& options, const STI::Engine::PostProcessIdentity& identity) override;

    bool supportsSequences() const override;
    Engine::PostProcessAdmission admitCollected(const Engine::ShotID&, const STI::Device::DeviceID&,
                                                Engine::PostProcessRequest, STI::Device::CollectionAdmission* route = nullptr) override;
    bool settled(const Engine::ShotID&, const std::string&, const STI::Device::DeviceID&, bool) override;
    void receiveProgress(const Engine::SequenceProgress&, const Engine::SequenceInvocation&) override;
    void receiveFinal(std::shared_ptr<Engine::SequenceResult>, const STI::Device::DeviceID&,
                      const Engine::SequenceInvocation&) override;
    std::optional<STI::Device::SequenceReply> reply(const Engine::SequenceID&, const std::string&, const STI::Device::DeviceID&) override;
    std::shared_ptr<Engine::ShotResult> readEntry(const Engine::ShotID&) override;
    std::shared_ptr<Engine::ShotResult> fetchCollected(const Engine::ShotID&) override;

    void stop() override;

    bool ping() const;
    Engine::AnalysisCursor analysisCursor() const override;
    std::vector<STI::Device::PostProcessingTargetInfo> getPostProcessingSequenceTargets() const override;

private:

    STI::TNetwork::TPostProcessingManager_var sequenceRef() const;
    mutable std::mutex postProcessingMutex;
};


} //Network
} //STI

#endif
