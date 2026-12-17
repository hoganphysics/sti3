#include <sti/engine/ShotResult.h>

#include <sti/engine/Measurement.h>
#include <sti/engine/RawEvent.h>
#include <sti/engine/ShotID.h>
#include <sti/utils/FileHolder.h>
#include <sti/utils/FileServer.h>
#include <sti/utils/Image.h>

#include "PartnerShotContext.h"
#include "CerealArchives.h"
#include <cereal/types/map.hpp>
#include <cereal/types/string.hpp>
#include <cereal/types/memory.hpp>
#include <cereal/types/vector.hpp>

using STI::Engine::ShotResult;
using STI::Engine::ShotResultStatus;

namespace
{
void deleteValueFiles(const STI::Utils::MixedValue& value,
    const std::shared_ptr<STI::Utils::FileServer>& fileServer)
{
    if (fileServer == nullptr) {
        return;
    }

    if (value.isType(STI::Utils::MixedValueType::Vector)) {
        for (const auto& item : value.getVector()) {
            deleteValueFiles(item, fileServer);
        }
    }
    else if (value.isType(STI::Utils::MixedValueType::File)) {
        fileServer->deleteFile(value.getFileID());
    }
    else if (value.isType(STI::Utils::MixedValueType::Image)) {
        auto image = value.getImage();
        if (image != nullptr) {
            auto fileID = image->getFileID();
            if (!fileID.filename.empty()) {
                fileServer->deleteFile(fileID);
            }
        }
    }
}
} // namespace


namespace STI::Engine::detail {

bool partnerShotContext(const ShotResult& shot, std::string* xml)
{
    // NUL is a safe separator only after rejecting it in plain IDL fields.
    // Retained measurements use length-delimited strings and typed buffers.
    if (xml) xml->clear();
    auto text = [xml](const std::string& value) {
        if (value.find('\0') != std::string::npos) return false;
        if (xml) {
            if (value.size() >= 4096 - xml->size()) return false;
            xml->append(value).push_back('\0');
        }
        return true;
    };
    auto device = [&](const Device::DeviceID& id) {
        return text(id.getName()) && text(id.getAddress()) && text(id.getTargetServerID());
    };
    auto file = [&](const Utils::FileID& id) {
        return text(id.filename) && text(id.path) && text(id.origin) && text(id.persistenceLocation);
    };
    auto pairs = [&](const auto& fields) {
        for (const auto& [key, value] : fields)
            if (!text(key) || !text(value)) return false;
        return true;
    };
    auto record = [&](auto& self, const ShotResultRecord& r) -> bool {
        if (!device(r.deviceID)) return false;
        for (const auto& child : r.dependencies)
            if (!self(self, child)) return false;
        return true;
    };
    auto payload = [&](auto& self, const Utils::MixedValue& value) -> bool {
        using Utils::MixedValueType;
        switch (value.getType()) {
        case MixedValueType::String:
        case MixedValueType::Binary:
            return !xml;
        case MixedValueType::File:
            return file(value.getFileID());
        case MixedValueType::Image: {
            auto image = value.getImage();
            return image && file(image->getFileID()) && self(self, image->metaData.getMetaData());
        }
        case MixedValueType::Vector:
            for (const auto& item : value.getVector())
                if (!self(self, item)) return false;
            break;
        default:
            break;
        }
        return true;
    };

    auto source = [&](const EngineJobSourceID& id) {
        return text(id.user) && text(id.machine);
    };
    const auto& parse = shot.sid.parseID;
    if (!source(shot.sid.jobSourceID) || !source(parse.jobSourceID) ||
        !source(parse.sequenceEntryID.seqID.jobSourceID)) return false;
    if (!device(shot.jobOwner) || !record(record, shot.shotResultRecord)) return false;
    for (const auto& [id, fields] : shot.attributes)
        if (!device(id) || !pairs(fields)) return false;
    for (const auto& [id, versions] : shot.versions) {
        if (!device(id)) return false;
        for (const auto& v : versions)
            if (!text(v.component) || !text(v.version) || !text(v.buildString) ||
                !text(v.gitCommit) || !pairs(v.metadata)) return false;
    }
    for (const auto& m : shot.messages)
        if (!device(m.getSourceID()) || !text(m.getName()) || !text(m.getMessage())) return false;

    if (!shot.measurements) return false;
    for (const auto& [id, measurements] : *shot.measurements) {
        if (!device(id)) return false;
        for (const auto& m : measurements) {
            // Measurement::serialize omits the group entirely.
            if (!m || !device(m->device()) || !text(m->groupName()) ||
                (xml && !m->groupName().empty()) || !payload(payload, m->data())) return false;
        }
    }
    return true;
}

} // namespace STI::Engine::detail

ShotResult::ShotResult()
: status(ShotResultStatus::Unknown)
{
    measurements = std::make_shared<STI::Engine::MeasurementMap>();
}

ShotResult::ShotResult(const STI::Device::DeviceID& deviceID, std::set<STI::Device::DeviceID>& ownedIDs)
: status(ShotResultStatus::Unknown)
{
    measurements = std::make_shared<STI::Engine::MeasurementMap>();

    jobOwner = deviceID;
    shotResultRecord.deviceID = deviceID;
    for (auto& id : ownedIDs) {
        shotResultRecord.dependencies.push_back(id);    
    }
}

void ShotResult::deleteFiles(ShotResult& shot, const std::shared_ptr<STI::Utils::FileServer>& fileServer)
{
    if (shot.measurements == 0) return;
    if (fileServer == 0) return;

    for (auto& tuple : *shot.measurements) {            
        for (auto& meas : tuple.second) {
            if (meas != 0) {
                deleteValueFiles(meas->data(), fileServer);
            }
        }
    }
}

template<class Archive>
void ShotResult::save(Archive& archive) const
{
    archive( 
        cereal::make_nvp("ShotID", sid),
        cereal::make_nvp("playTime", playTime),
        cereal::make_nvp("attributes", attributes), 
        cereal::make_nvp("measurements", measurements),
        cereal::make_nvp("messages", messages),
        cereal::make_nvp("status", status),
        cereal::make_nvp("versions", versions),
        cereal::make_nvp("shotResultRecord", shotResultRecord),
        cereal::make_nvp("jobOwner", jobOwner)
        );
}

template<class Archive>
void ShotResult::load(Archive& archive)
{
    loadedFromXml = true;
    verifiedXmlContext = false;
    archive( 
        cereal::make_nvp("ShotID", sid),
        cereal::make_nvp("playTime", playTime),
        cereal::make_nvp("attributes", attributes), 
        cereal::make_nvp("measurements", measurements),
        cereal::make_nvp("messages", messages)
        );

    status = ShotResultStatus::Unknown;
    try {
        archive(cereal::make_nvp("status", status));
    }
    catch (const cereal::Exception&) {
        status = ShotResultStatus::Unknown;
    }

    versions.clear();
    try {
        archive(cereal::make_nvp("versions", versions));
    }
    catch (const cereal::Exception&) {
        versions.clear();
    }

    archive(cereal::make_nvp("shotResultRecord", shotResultRecord));

    jobOwner = shotResultRecord.deviceID;
    try {
        archive(cereal::make_nvp("jobOwner", jobOwner));
    }
    catch (const cereal::Exception&) {
        jobOwner = shotResultRecord.deviceID;
    }
}

std::string STI::Engine::ShotResultStatusToString(const ShotResultStatus& status)
{
    switch (status) {
    case ShotResultStatus::Success:
        return "Success";
    case ShotResultStatus::CompletedWithErrors:
        return "CompletedWithErrors";
    case ShotResultStatus::CanceledByUser:
        return "CanceledByUser";
    case ShotResultStatus::AbortedByError:
        return "AbortedByError";
    case ShotResultStatus::AbortedByTimeout:
        return "AbortedByTimeout";
    case ShotResultStatus::Unknown:
    default:
        return "Unknown";
    }
}

ShotResultStatus STI::Engine::ShotResultStatusFromString(const std::string& status)
{
    if (status == "Success") {
        return ShotResultStatus::Success;
    }
    if (status == "CompletedWithErrors") {
        return ShotResultStatus::CompletedWithErrors;
    }
    if (status == "CanceledByUser") {
        return ShotResultStatus::CanceledByUser;
    }
    if (status == "AbortedByError") {
        return ShotResultStatus::AbortedByError;
    }
    if (status == "AbortedByTimeout") {
        return ShotResultStatus::AbortedByTimeout;
    }
    return ShotResultStatus::Unknown;
}


template void ShotResult::save<cereal::XMLOutputArchive>( cereal::XMLOutputArchive& ) const;
template void ShotResult::load<cereal::XMLInputArchive>( cereal::XMLInputArchive& );
