#include "RemotePostProcessingManager.h"
#include "convert/Convert_SequenceAnalysis.h"
#include "convert/Convert_SequenceResult.h"
#include "convert/Convert_ShotResult.h"
#include <sti/engine/ShotResult.h>

#include "NetworkConvert.h"
#include "convert/Convert_EventEngine.h"
#include "convert/Convert_PostProcessing.h"

#include <sti/engine/ShotID.h>
#include <sti/device/DeviceID.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/MixedValue.h>

#include <string>

using STI::Network::RemotePostProcessingManager;
using STI::Network::convert;
using STI::TNetwork::TReferenceHolder;
using STI::TNetwork::TPostProcessingManager;
using STI::TNetwork::TPostProcessingTargetInfoSeq;
using STI::TNetwork::TShotID;
using STI::TNetwork::TDeviceID;
using STI::TNetwork::TMixedValue;
using STI::Device::PostProcessingTargetInfo;
using STI::Engine::ShotID;
using STI::Device::DeviceID;
using STI::Utils::MetaData;
using STI::Utils::MixedValue;


namespace {
void validateShotOptions(const MixedValue& value)
{
    if (value.getType() == STI::Utils::MixedValueType::String &&
        value.getString().find('\0') != std::string::npos)
        throw std::invalid_argument("Embedded NUL in partner shot options");
    if (value.getType() == STI::Utils::MixedValueType::Vector)
        for (const auto& child : value.getVector()) validateShotOptions(child);
}

void validateShot(const std::string& name, const STI::Engine::PostProcessIdentity& identity,
                  const MetaData& options)
{
    if (identity.key.find('\0') != std::string::npos ||
        identity.requestId.find('\0') != std::string::npos || name.find('\0') != std::string::npos)
        throw std::invalid_argument("Embedded NUL in partner shot identity");
    validateShotOptions(options.getMetaData());
}
}

RemotePostProcessingManager::RemotePostProcessingManager(::STI::TNetwork::TPostProcessingManager_var manager, const std::string& originID)
: TReferenceHolder<TPostProcessingManager>(manager)
{
}

RemotePostProcessingManager::~RemotePostProcessingManager()
{
}

std::vector<PostProcessingTargetInfo> RemotePostProcessingManager::getPostProcessingTargets() const
{
    std::unique_lock<std::mutex> lock(postProcessingMutex);

    std::vector<PostProcessingTargetInfo> result;

    if (isDisabled()) return result;

    try {
        STI::TNetwork::TPostProcessingTargetInfoSeq_var tTargets(new TPostProcessingTargetInfoSeq());
        getTRef()->getTargets(tTargets);	//remote call

        convert<STI::TNetwork::TPostProcessingTargetInfo, PostProcessingTargetInfo>(tTargets.in(), result);   //seq -> vector
    }
    catch (CORBA::TRANSIENT&) {
    }
    catch (CORBA::SystemException&) {
    }
    catch (CORBA::Exception&) {
    }

    return result;
}

bool RemotePostProcessingManager::requestPostProcessing(const std::string& name,
                                                        const ShotID& shotID,
                                                        const DeviceID& shotOwnerID,
                                                        const MetaData& options)
{
    return admit(name, shotID, shotOwnerID, options, {}) == STI::Engine::PostProcessAdmission::Accepted;
}

STI::Engine::PostProcessAdmission RemotePostProcessingManager::admit(const std::string& name,
    const ShotID& shotID, const DeviceID& owner, const MetaData& options,
    const STI::Engine::PostProcessIdentity& identity)
{
    auto remote = getTRef();
    if (!CORBA::is_nil(remote)) {
        try {
            validateShot(name, identity, options);
            if (identity.preview.cursor.order) {
                try {
                    return fromWire(remote->admitShotV5(name.c_str(), convert<ShotID, TShotID>(shotID),
                        convert<DeviceID, TDeviceID>(owner), convert<MixedValue, TMixedValue>(options.getMetaData()),
                        toWire(identity), toWire(identity.preview)));
                } catch (const CORBA::BAD_OPERATION&) {} // Legacy peer, no preview.
            }
            return fromWire(remote->admitV2(name.c_str(), convert<ShotID, TShotID>(shotID),
                convert<DeviceID, TDeviceID>(owner), convert<MixedValue, TMixedValue>(options.getMetaData()),
                toWire(identity)));
        }
        catch (const CORBA::Exception&) {
        }
    }
    return STI::Engine::PostProcessAdmission::Unreachable;
}

void RemotePostProcessingManager::stop()
{
    //Worker thread lives on the device that owns the manager; nothing to stop here.
}

bool RemotePostProcessingManager::ping() const
{
    if (isDisabled()) return false;

    try {
        return getTRef()->ping();
    }
    catch (CORBA::Exception&) {
    }
    return false;
}

namespace STI::Network {
using namespace TNetwork;

TPostProcessingManager_var RemotePostProcessingManager::sequenceRef() const
{
    auto remote = getTRef();
    if (CORBA::is_nil(remote)) throw std::runtime_error("Sequence route lost");
    return remote;
}

Engine::AnalysisCursor RemotePostProcessingManager::analysisCursor() const
{
    try {
        TAnalysisCursor_var cursor = sequenceRef()->analysisCursor();
        return {cursor->incarnation.in(), cursor->runOrder};
    } catch (const CORBA::Exception&) { return {}; }
}

bool RemotePostProcessingManager::supportsSequences() const
{
    auto remote = sequenceRef();
    try { return remote->sequenceVersion() >= 3; }
    catch (const CORBA::BAD_OPERATION&) { return false; }
}

std::vector<PostProcessingTargetInfo> RemotePostProcessingManager::getPostProcessingSequenceTargets() const
{
    std::vector<PostProcessingTargetInfo> targets;
    try {
        if (supportsSequences()) {
            TPostProcessingTargetInfoSeq_var wire;
            sequenceRef()->sequenceTargetsV3(wire.out());
            convert<TPostProcessingTargetInfo, PostProcessingTargetInfo>(wire.in(), targets);
        }
    } catch (const CORBA::Exception&) {}
    return targets;
}

Engine::PostProcessAdmission RemotePostProcessingManager::admitCollected(
    const ShotID& sid, const DeviceID& owner, Engine::PostProcessRequest r,
    Device::CollectionAdmission* route)
{
    validateSequenceID(sid);
    validateSequenceID(owner);
    validateShot(r.target().name(), r.identity, r.options());
    auto options = r.typedOptions ? Engine::AnalysisValue{*r.typedOptions} : Engine::AnalysisValue{};
    auto metadata = convert<MixedValue, TMixedValue>(r.options().getMetaData());
    encodeSequenceStrings(r.options().getMetaData(), metadata);
    auto remote = sequenceRef();
    TAdmissionV3_var reply;
    if (r.identity.preview.cursor.order && remote->sequenceVersion() >= 5)
        reply = remote->admitCollectedV5(r.target().name().c_str(), convert<ShotID, TShotID>(sid),
            convert<DeviceID, TDeviceID>(owner), metadata, toWire(r.identity), toWire(options),
            route != nullptr, r.identity.freshRoute, toWire(r.identity.preview));
    else reply = remote->admitV3(r.target().name().c_str(), convert<ShotID, TShotID>(sid),
        convert<DeviceID, TDeviceID>(owner), metadata,
        toWire(r.identity), toWire(options), route != nullptr, r.identity.freshRoute);
    if (route) {
        route->original.reset();
        route->reserved = reply->reserved;
        if (reply->status == PostDuplicate) {
            if (r.identity.requestId != reply->identity.requestId.in())
                throw std::runtime_error("Unexpected partner admission identity");
            auto options = convert<TMixedValue, MixedValue>(reply->options);
            decodeSequenceValue(reply->options, options);
            auto& original = route->original.emplace(
                Engine::PostProcessTarget(r.target().device(), reply->originalName.in()),
                MetaData(options));
            original.identity = fromWire(reply->identity);
            if (reply->typedOptions.kind)
                original.typedOptions = std::make_shared<const Engine::AnalysisValue::Map>(
                    std::get<Engine::AnalysisValue::Map>(fromWire(reply->typedOptions).value));
        }
    }
    return fromWire(reply->status);
}

bool RemotePostProcessingManager::settled(const ShotID& sid, const std::string& id, const DeviceID& owner, bool release)
{
    try {
        validateSequenceID(sid);
        validateSequenceID(owner);
        sequenceText(id);
    } catch (const std::invalid_argument&) {
        if (release) return true; // No such wire identity can have been admitted.
        throw;
    }
    auto remote = sequenceRef();
    return remote->settledV3(convert<ShotID, TShotID>(sid), id.c_str(), convert<DeviceID, TDeviceID>(owner), release);
}

void RemotePostProcessingManager::receiveProgress(const Engine::SequenceProgress& event,
                                                   const Engine::SequenceInvocation& request)
{
    sequenceRef()->progressV3(toWire(event), toWire(request));
}

void RemotePostProcessingManager::receiveFinal(std::shared_ptr<Engine::SequenceResult> view,
    const DeviceID& owner, const Engine::SequenceInvocation& request)
{
    validateSequenceID(owner);
    sequenceRef()->finalV3(toWire(view), convert<DeviceID, TDeviceID>(owner), toWire(request));
}

std::optional<Device::SequenceReply> RemotePostProcessingManager::reply(
    const Engine::SequenceID& seqid, const std::string& id, const DeviceID& owner)
{
    auto remote = sequenceRef();
    validateSequenceID(seqid);
    validateSequenceID(owner);
    sequenceText(id);
    TMixedValue_var results;
    CORBA::String_var error;
    DeviceID executor;
    if (remote->sequenceVersion() >= 5) {
        TDeviceID_var actual;
        if (!remote->replyV5(convert<Engine::SequenceID, TSequenceID>(seqid), id.c_str(),
            convert<DeviceID, TDeviceID>(owner), results.out(), error.out(), actual.out())) return {};
        executor = convert<TDeviceID, DeviceID>(actual.in());
    } else if (!remote->replyV3(convert<Engine::SequenceID, TSequenceID>(seqid), id.c_str(), convert<DeviceID, TDeviceID>(owner),
                         results.out(), error.out())) return {};
    auto data = convert<TMixedValue, MixedValue>(results.in());
    decodeSequenceValue(results.in(), data);
    return Device::SequenceReply{MetaData(data), error.in(), executor};
}

static std::shared_ptr<Engine::ShotResult> readPartnerShot(TPostProcessingManager_ptr remote,
                                                          const ShotID& sid, bool collected)
{
    validateSequenceID(sid);
    TShotResult_var wire;
    auto id = convert<ShotID, TShotID>(sid);
    CORBA::String_var error = collected ? remote->fetchCollectedV3(id, wire.out())
                                        : remote->readEntryV3(id, wire.out());
    if (*error.in()) throw std::runtime_error(error.in());
    std::shared_ptr<Engine::ShotResult> shot;
    if (!convert<TShotResult, std::shared_ptr<Engine::ShotResult>>(wire.in(), shot))
        throw std::runtime_error("Invalid partner shot");
    if (!shot || Engine::detail::partnerIdentity(shot->sid) != Engine::detail::partnerIdentity(sid))
        throw std::runtime_error("Unexpected partner shot identity");
    for (unsigned i = 0; i < wire->measurements.length(); ++i) {
        const auto& group = wire->measurements[i];
        auto& measurements = shot->measurements->at(convert<TDeviceID, DeviceID>(group.id));
        if (measurements.size() != group.measurements.length()) throw CORBA::BAD_PARAM();
        for (unsigned j = 0; j < group.measurements.length(); ++j) {
            auto& measurement = measurements[j];
            MixedValue data;
            measurement->extractMeasurementResult(data);
            decodeSequenceValue(group.measurements[j].measurementResult, data);
            measurement->setMeasurementResult(std::move(data));
        }
    }
    return shot;
}

std::shared_ptr<Engine::ShotResult> RemotePostProcessingManager::readEntry(const ShotID& sid)
{
    return readPartnerShot(sequenceRef(), sid, false);
}

std::shared_ptr<Engine::ShotResult> RemotePostProcessingManager::fetchCollected(const ShotID& sid)
{
    return readPartnerShot(sequenceRef(), sid, true);
}
}
