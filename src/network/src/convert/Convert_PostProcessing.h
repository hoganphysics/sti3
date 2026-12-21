#ifndef STI_NETWORK_CONVERT_POSTPROCESSING_H
#define STI_NETWORK_CONVERT_POSTPROCESSING_H

#include "NetworkConvert.h"
#include "generated/orbTypes.h"

#include <sti/device/PostProcessingManager.h>


namespace STI
{

namespace Network
{
inline TNetwork::TAnalysisRoute toWire(const Engine::AnalysisRoute& route)
{
    TNetwork::TAnalysisRoute wire;
    wire.cursor.incarnation = route.cursor.incarnation.c_str();
    wire.cursor.runOrder = route.cursor.order;
    wire.target = convert<Device::DeviceID, TNetwork::TDeviceID>(route.target);
    wire.diagnostic = route.diagnostic.c_str();
    return wire;
}

inline Engine::AnalysisRoute fromWire(const TNetwork::TAnalysisRoute& wire)
{
    return {{wire.cursor.incarnation.in(), wire.cursor.runOrder},
        convert<TNetwork::TDeviceID, Device::DeviceID>(wire.target), wire.diagnostic.in()};
}

inline TNetwork::TPostProcessIdentity toWire(const Engine::PostProcessIdentity& id)
{
    TNetwork::TPostProcessIdentity wire;
    wire.requestId = id.requestId.c_str();
    wire.ordinal = id.ordinal;
    wire.key = id.key.c_str();
    return wire;
}

inline Engine::PostProcessIdentity fromWire(const TNetwork::TPostProcessIdentity& id)
{
    return {id.requestId.in(), id.ordinal, id.key.in()};
}

inline TNetwork::TPostProcessAdmission toWire(Engine::PostProcessAdmission admission)
{
    switch (admission) {
        case Engine::PostProcessAdmission::Accepted: return TNetwork::PostAccepted;
        case Engine::PostProcessAdmission::Duplicate: return TNetwork::PostDuplicate;
        case Engine::PostProcessAdmission::Rejected: return TNetwork::PostRejected;
        default: return TNetwork::PostUnreachable;
    }
}

inline Engine::PostProcessAdmission fromWire(TNetwork::TPostProcessAdmission admission)
{
    switch (admission) {
        case TNetwork::PostAccepted: return Engine::PostProcessAdmission::Accepted;
        case TNetwork::PostDuplicate: return Engine::PostProcessAdmission::Duplicate;
        case TNetwork::PostRejected: return Engine::PostProcessAdmission::Rejected;
        default: return Engine::PostProcessAdmission::Unreachable;
    }
}
}

//PostProcessingOptionInfo (single element; seq<->vector handled by the generic
//list converters in NetworkConvert.h once these single-element forms exist).
template<>
bool Network::convert<Device::PostProcessingOptionInfo, TNetwork::TPostProcessingOptionInfo>(
        const Device::PostProcessingOptionInfo& option, TNetwork::TPostProcessingOptionInfo& tOption);
template<>
bool Network::convert<TNetwork::TPostProcessingOptionInfo, Device::PostProcessingOptionInfo>(
        const TNetwork::TPostProcessingOptionInfo& tOption, Device::PostProcessingOptionInfo& option);
template<>
Device::PostProcessingOptionInfo Network::convert<TNetwork::TPostProcessingOptionInfo, Device::PostProcessingOptionInfo>(
        const TNetwork::TPostProcessingOptionInfo& tOption);


//PostProcessingTargetInfo
template<>
bool Network::convert<Device::PostProcessingTargetInfo, TNetwork::TPostProcessingTargetInfo>(
        const Device::PostProcessingTargetInfo& info, TNetwork::TPostProcessingTargetInfo& tInfo);
template<>
bool Network::convert<TNetwork::TPostProcessingTargetInfo, Device::PostProcessingTargetInfo>(
        const TNetwork::TPostProcessingTargetInfo& tInfo, Device::PostProcessingTargetInfo& info);
template<>
Device::PostProcessingTargetInfo Network::convert<TNetwork::TPostProcessingTargetInfo, Device::PostProcessingTargetInfo>(
        const TNetwork::TPostProcessingTargetInfo& tInfo);


} //STI

#endif
