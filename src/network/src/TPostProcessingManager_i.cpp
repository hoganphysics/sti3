#include "TPostProcessingManager_i.h"
#include "convert/Convert_SequenceAnalysis.h"
#include "convert/Convert_SequenceResult.h"
#include "convert/Convert_ShotResult.h"
#include <sti/device/SequencePeer.h>
#include <sti/engine/ShotResult.h>

#include "NetworkConvert.h"
#include "convert/Convert_EventEngine.h"
#include "convert/Convert_PostProcessing.h"

#include <sti/device/PostProcessingManager.h>
#include <sti/engine/ShotID.h>
#include <sti/device/DeviceID.h>
#include <sti/utils/MetaData.h>
#include <sti/utils/MixedValue.h>

#include <string>
#include <vector>

using STI::TNetwork::TPostProcessingManager_i;
using STI::Network::convert;
using STI::Device::PostProcessingTargetInfo;
using STI::Engine::ShotID;
using STI::Device::DeviceID;
using STI::Utils::MetaData;
using STI::Utils::MixedValue;
using STI::TNetwork::TShotID;
using STI::TNetwork::TDeviceID;
using STI::TNetwork::TMixedValue;
using STI::TNetwork::TPostProcessingTargetInfo;
using STI::TNetwork::TPostProcessingTargetInfoSeq;


TPostProcessingManager_i::TPostProcessingManager_i(const std::shared_ptr<STI::Device::Device>& device)
{
    if (device != 0) {
        device->getPostProcessingManager(postProcessingManager);
    }
}

TPostProcessingManager_i::~TPostProcessingManager_i()
{
}

STI::TNetwork::TPostProcessAdmission TPostProcessingManager_i::admitV2(const char* name, const TShotID& shotID,
                                                                const TDeviceID& shotOwnerID, const TMixedValue& options, const TPostProcessIdentity& identity)
{
    if (postProcessingManager == 0) {
        return PostUnreachable;
    }

    return STI::Network::toWire(postProcessingManager->admit(
        std::string(name),
        convert<TShotID, ShotID>(shotID),
        convert<TDeviceID, DeviceID>(shotOwnerID),
        MetaData(convert<TMixedValue, MixedValue>(options)), STI::Network::fromWire(identity)));
}

void TPostProcessingManager_i::getTargets(TPostProcessingTargetInfoSeq_out targets)
{
    targets = new TPostProcessingTargetInfoSeq();

    if (postProcessingManager == 0) {
        return;
    }

    auto localTargets = postProcessingManager->getPostProcessingTargets();

    TPostProcessingTargetInfoSeq_var tTargets(new TPostProcessingTargetInfoSeq());
    convert<STI::Device::PostProcessingTargetInfo, TPostProcessingTargetInfo>(localTargets, tTargets.inout());   //vector -> seq

    (*targets) = tTargets;
}

::CORBA::Boolean TPostProcessingManager_i::ping()
{
    return true;
}

namespace STI::TNetwork {
using Network::fromWire;
using Network::sequenceText;
using Network::validateSequenceID;
using Network::toWire;

static Device::SequencePeer& peer(const std::shared_ptr<Device::PostProcessingManager>& manager)
{
    auto p = dynamic_cast<Device::SequencePeer*>(manager.get());
    if (!p) throw CORBA::BAD_OPERATION();
    return *p;
}

TAnalysisCursor* TPostProcessingManager_i::analysisCursor()
{
    if (!postProcessingManager) throw CORBA::OBJECT_NOT_EXIST();
    auto cursor = postProcessingManager->analysisCursor();
    TAnalysisCursor_var result = new TAnalysisCursor{};
    result->incarnation = cursor.incarnation.c_str();
    result->runOrder = cursor.order;
    return result._retn();
}

TPostProcessAdmission TPostProcessingManager_i::admitShotV5(const char* name, const TShotID& sid,
    const TDeviceID& owner, const TMixedValue& options, const TPostProcessIdentity& identity,
    const TAnalysisRoute& preview)
{
    if (!postProcessingManager) return PostUnreachable;
    auto id = fromWire(identity);
    id.preview = fromWire(preview);
    return toWire(postProcessingManager->admit(name, convert<TShotID, ShotID>(sid),
        convert<TDeviceID, DeviceID>(owner), MetaData(convert<TMixedValue, MixedValue>(options)), id));
}

CORBA::UShort TPostProcessingManager_i::sequenceVersion()
{
    return peer(postProcessingManager).supportsSequences() ? 5 : 0;
}

void TPostProcessingManager_i::sequenceTargetsV3(TPostProcessingTargetInfoSeq_out targets)
{
    targets = new TPostProcessingTargetInfoSeq();
    if (!postProcessingManager) return;
    auto info = postProcessingManager->getPostProcessingSequenceTargets();
    for (const auto& target : info) {
        sequenceText(target.name);
        sequenceText(target.description);
        for (const auto& option : target.options) {
            sequenceText(option.name);
            sequenceText(option.description);
        }
    }
    convert<PostProcessingTargetInfo, TPostProcessingTargetInfo>(info, *targets);
}

TAdmissionV3* TPostProcessingManager_i::admitV3(const char* name, const TShotID& sid,
    const TDeviceID& owner, const TMixedValue& options, const TPostProcessIdentity& identity,
    const TAnalysisValue& typed, CORBA::Boolean route, CORBA::Boolean freshRoute)
{
    return admitCollectedV5(name, sid, owner, options, identity, typed, route, freshRoute, toWire(Engine::AnalysisRoute{}));
}

TAdmissionV3* TPostProcessingManager_i::admitCollectedV5(const char* name, const TShotID& sid,
    const TDeviceID& owner, const TMixedValue& options, const TPostProcessIdentity& identity,
    const TAnalysisValue& typed, CORBA::Boolean route, CORBA::Boolean freshRoute, const TAnalysisRoute& preview)
{
    auto data = convert<TMixedValue, MixedValue>(options);
    Network::decodeSequenceValue(options, data);
    Engine::PostProcessRequest request(Engine::PostProcessTarget("", name), MetaData(data));
    request.identity = fromWire(identity);
    request.identity.preview = fromWire(preview);
    request.identity.freshRoute = freshRoute;
    if (typed.kind)
        request.typedOptions = std::make_shared<const Engine::AnalysisValue::Map>(
            std::get<Engine::AnalysisValue::Map>(fromWire(typed).value));
    STI::Device::CollectionAdmission details;
    TAdmissionV3_var reply = new TAdmissionV3{};
    reply->status = toWire(peer(postProcessingManager).admitCollected(convert<TShotID, ShotID>(sid),
        convert<TDeviceID, DeviceID>(owner), std::move(request), route ? &details : nullptr));
    reply->reserved = details.reserved;
    if (auto& original = details.original) {
        reply->originalName = sequenceText(original->target().name());
        sequenceText(original->identity.requestId);
        sequenceText(original->identity.key);
        reply->identity = toWire(original->identity);
        reply->options = convert<MixedValue, TMixedValue>(original->options().getMetaData());
        Network::encodeSequenceStrings(original->options().getMetaData(), reply->options);
        if (original->typedOptions)
            reply->typedOptions = toWire(Engine::AnalysisValue{*original->typedOptions});
    }
    return reply._retn();
}

CORBA::Boolean TPostProcessingManager_i::settledV3(const TShotID& sid, const char* id, const TDeviceID& owner, CORBA::Boolean release)
{
    try {
        return peer(postProcessingManager).settled(convert<TShotID, ShotID>(sid), id,
                                                   convert<TDeviceID, DeviceID>(owner), release);
    } catch (const std::runtime_error&) {
        throw CORBA::OBJECT_NOT_EXIST();
    }
}

void TPostProcessingManager_i::progressV3(const TProgressV3& event, const TAnalysisRequest& request)
{
    peer(postProcessingManager).receiveProgress(fromWire(event), fromWire(request));
}

void TPostProcessingManager_i::finalV3(const TFinalV3& view, const TDeviceID& owner,
                                       const TAnalysisRequest& request)
{
    peer(postProcessingManager).receiveFinal(fromWire(view, request.collect),
        convert<TDeviceID, DeviceID>(owner), fromWire(request));
}

CORBA::Boolean TPostProcessingManager_i::replyV3(const TSequenceID& seqid, const char* id, const TDeviceID& owner,
                                                 TMixedValue_out results, CORBA::String_out error)
{
    TDeviceID_var ignored;
    return replyV5(seqid, id, owner, results, error, ignored.out());
}

CORBA::Boolean TPostProcessingManager_i::replyV5(const TSequenceID& seqid, const char* id, const TDeviceID& owner,
    TMixedValue_out results, CORBA::String_out error, TDeviceID_out executor)
{
    auto reply = peer(postProcessingManager).reply(convert<TSequenceID, Engine::SequenceID>(seqid), id, convert<TDeviceID, DeviceID>(owner));
    TMixedValue_var wire = new TMixedValue{};
    if (reply) {
        const auto& data = reply->results.getMetaData();
        convert<MixedValue, TMixedValue>(data, wire.inout());
        STI::Network::encodeSequenceStrings(data, wire.inout());
    }
    else wire->empty();
    executor = new TDeviceID(convert<DeviceID, TDeviceID>(reply ? reply->executor : DeviceID{}));
    results = wire._retn();
    error = CORBA::string_dup(reply ? sequenceText(reply->error) : "");
    return bool(reply);
}

static void validatePairs(const std::map<std::string, std::string>& pairs)
{
    for (const auto& [key, value] : pairs) {
        sequenceText(key);
        sequenceText(value);
    }
}

static void validateRecord(const Engine::ShotResultRecord& record)
{
    validateSequenceID(record.deviceID);
    for (const auto& child : record.dependencies) validateRecord(child);
}

static void encodeEntry(const Engine::ShotResult& result, TShotResult& wire)
{
    validateSequenceID(result.jobOwner);
    validateRecord(result.shotResultRecord);
    for (const auto& [device, attributes] : result.attributes) {
        validateSequenceID(device);
        validatePairs(attributes);
    }
    for (const auto& [device, versions] : result.versions) {
        validateSequenceID(device);
        for (const auto& version : versions) {
            sequenceText(version.component);
            sequenceText(version.version);
            sequenceText(version.buildString);
            sequenceText(version.gitCommit);
            validatePairs(version.metadata);
        }
    }
    for (const auto& message : result.messages) {
        validateSequenceID(message.getSourceID());
        sequenceText(message.getName());
        sequenceText(message.getMessage());
    }

    // The legacy map converter reuses slot zero. Encode each V3 device
    // separately so the string leaves always correspond to its own data.
    auto header = std::make_shared<Engine::ShotResult>(result);
    header->measurements.reset();
    if (!convert<std::shared_ptr<Engine::ShotResult>, TShotResult>(header, wire) || !result.measurements)
        throw std::runtime_error("Shot conversion failed");
    wire.measurements.length(result.measurements->size());
    unsigned i = 0;
    for (const auto& [device, values] : *result.measurements) {
        validateSequenceID(device);
        auto& group = wire.measurements[i++];
        group.id = convert<DeviceID, TDeviceID>(device);
        group.measurements.length(values.size());
        unsigned j = 0;
        for (const auto& value : values) {
            auto& measurement = group.measurements[j++];
            if (!value || !convert<std::shared_ptr<Engine::Measurement>, TMeasurement>(value, measurement))
                throw std::runtime_error("Measurement conversion failed");
            sequenceText(value->groupName());
            validateSequenceID(value->device());
            Network::encodeSequenceStrings(value->data(), measurement.measurementResult);
        }
    }
}

static char* readPartnerShot(Device::SequencePeer& source, const TShotID& sid, TShotResult_out shot,
                             bool collected)
{
    TShotResult_var wire = new TShotResult{};
    try {
        auto requested = convert<TShotID, ShotID>(sid);
        auto result = collected ? source.fetchCollected(requested) : source.readEntry(requested);
        if (!result || Engine::detail::partnerIdentity(result->sid) != Engine::detail::partnerIdentity(requested))
            throw std::runtime_error("Unexpected partner shot identity");
        encodeEntry(*result, wire.inout());
        shot = wire._retn();
        return CORBA::string_dup("");
    } catch (const std::exception& e) {
        shot = new TShotResult{};
        return CORBA::string_dup(e.what());
    }
}

char* TPostProcessingManager_i::readEntryV3(const TShotID& sid, TShotResult_out shot)
{
    return readPartnerShot(peer(postProcessingManager), sid, shot, false);
}

char* TPostProcessingManager_i::fetchCollectedV3(const TShotID& sid, TShotResult_out shot)
{
    return readPartnerShot(peer(postProcessingManager), sid, shot, true);
}
}
