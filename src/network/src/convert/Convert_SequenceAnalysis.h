#ifndef STI_NETWORK_CONVERT_SEQUENCEANALYSIS_H
#define STI_NETWORK_CONVERT_SEQUENCEANALYSIS_H

#include "generated/orbTypes.h"
#include <sti/engine/SequenceResult.h>

namespace STI::Network {
// Reject text which a legacy IDL string cannot carry, before dispatch.
const char* sequenceText(const std::string& value);
void validateSequenceID(const Device::DeviceID& id);
void validateSequenceID(const Engine::SequenceID& id);
void validateSequenceID(const Engine::ShotID& id);
void encodeSequenceStrings(const Utils::MixedValue& value, TNetwork::TMixedValue& wire);
void decodeSequenceValue(const TNetwork::TMixedValue& wire, Utils::MixedValue& value);
TNetwork::TAnalysisValue toWire(const Engine::AnalysisValue& value);
Engine::AnalysisValue fromWire(const TNetwork::TAnalysisValue& value);
TNetwork::TAnalysisRequest toWire(const Engine::SequenceInvocation& request);
Engine::SequenceInvocation fromWire(const TNetwork::TAnalysisRequest& request);
TNetwork::TSequenceDeclarations toWire(const std::vector<Engine::SequenceAnalysis>& declarations);
std::vector<Engine::SequenceAnalysis> fromWire(const TNetwork::TSequenceDeclarations& declarations);
TNetwork::TProgressV3 toWire(const Engine::SequenceProgress& event);
Engine::SequenceProgress fromWire(const TNetwork::TProgressV3& event);
TNetwork::TFinalV3 toWire(const std::shared_ptr<Engine::SequenceResult>& snapshot);
std::shared_ptr<Engine::SequenceResult> fromWire(const TNetwork::TFinalV3& snapshot, bool collect);
}
#endif
