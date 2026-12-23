
#include "Convert_SequenceResult.h"
#include "Convert_SequenceAnalysis.h"

#include "Convert_EventEngine.h"
#include "Convert_ShotResult.h"

#include <sti/engine/ParsedVar.h>
#include <sti/engine/Sequence.h>
#include <sti/engine/SequenceID.h>
#include <sti/engine/SequenceResult.h>
#include <sti/engine/ShotID.h>

#include <sti/device/SequencePeer.h>
#include <sti/utils/Image.h>
#include <sti/utils/BinaryData.h>
#include <algorithm>
#include <boost/predef/other/endian.h>
#include <cstring>
#include <limits>
#include <string_view>
#include <memory>

using STI::Engine::SequenceResult;
using STI::TNetwork::TSequenceResult;
using STI::Engine::SequenceID;
using STI::TNetwork::TSequenceID;
using STI::Engine::SequenceEntryID;
using STI::TNetwork::TSequenceEntryID;
using STI::Engine::Sequence;
using STI::TNetwork::TSequence;
using STI::Utils::TimeStamp;
using STI::TNetwork::TTimeStamp;
using STI::Engine::EngineJobSourceID;
using STI::TNetwork::TEngineJobSourceID;
using STI::Engine::SequenceIndex;
using STI::TNetwork::TSequenceIndex;
using STI::Engine::SequenceType;
using STI::TNetwork::TSequenceType;
using STI::TNetwork::TSequenceEntry;
using STI::Engine::SequenceEntry;
using STI::Engine::ParsedVar;
using STI::TNetwork::TParsedVar;
using STI::Engine::ShotID;
using STI::TNetwork::TShotID;
using STI::Engine::EngineJobStatus;
using STI::TNetwork::TEngineJobStatus;


//SequenceResult
template<>
bool STI::Network::convert<TSequenceResult, std::shared_ptr<SequenceResult>>(
        const TSequenceResult& tSequenceResult, std::shared_ptr<SequenceResult>& sequenceResult)
{
    std::shared_ptr<Sequence> sequence;

    convert<TSequence, std::shared_ptr<Sequence>>(tSequenceResult.sequenceData, sequence);

    sequenceResult = std::make_shared<SequenceResult>(
        convert<TSequenceID, SequenceID>(tSequenceResult.seqid), 
        sequence);

    for (unsigned i = 0; i < tSequenceResult.shots.length(); ++i) {
        auto seqIndex = convert<TSequenceIndex, SequenceIndex>(tSequenceResult.shots[i].index);
        sequenceResult->shots[seqIndex] = convert<TShotID, ShotID>(tSequenceResult.shots[i].sid);
    }

    for (unsigned i = 0; i < tSequenceResult.status.length(); ++i) {
        auto seqIndex = convert<TSequenceIndex, SequenceIndex>(tSequenceResult.status[i].index);
        sequenceResult->status[seqIndex] = convert<TEngineJobStatus, EngineJobStatus>(tSequenceResult.status[i].status);
    }

    return (sequenceResult != 0);
}

template<>
bool STI::Network::convert<std::shared_ptr<SequenceResult>, TSequenceResult>(
        const std::shared_ptr<SequenceResult>& sequenceResult, TSequenceResult& tSequenceResult)
{
    if (sequenceResult == 0) return false;

    bool success = convert<SequenceID, TSequenceID>(sequenceResult->seqid, tSequenceResult.seqid);

    if (sequenceResult->sequence != 0) {
        success &= convert<std::shared_ptr<Sequence>, TSequence>(sequenceResult->sequence, tSequenceResult.sequenceData);
    }

    tSequenceResult.shots.length(sequenceResult->shots.size());
    unsigned i = 0;
    for (auto& tuple : sequenceResult->shots) {
        tSequenceResult.shots[i].index = convert<SequenceIndex, TSequenceIndex>(tuple.first);
        tSequenceResult.shots[i].sid = convert<ShotID, TShotID>(tuple.second);
        i++;
    }

    tSequenceResult.status.length(sequenceResult->status.size());
    unsigned j = 0;
    for (auto& tuple : sequenceResult->status) {
        tSequenceResult.status[j].index = convert<SequenceIndex, TSequenceIndex>(tuple.first);
        tSequenceResult.status[j].status = convert<EngineJobStatus, TEngineJobStatus>(tuple.second);
        j++;
    }

    return success;
}


//SequenceID
template<>
SequenceID STI::Network::convert<TSequenceID, SequenceID>(const TSequenceID& tSequenceID)
{
    SequenceID sequenceID;
    convert<TSequenceID, SequenceID>(tSequenceID, sequenceID);
    return sequenceID;
}

template<>
TSequenceID STI::Network::convert<SequenceID, TSequenceID>(const SequenceID& sequenceID)
{
    TSequenceID tSequenceID;
    convert<SequenceID, TSequenceID>(sequenceID, tSequenceID);
    return tSequenceID;
}

template<>
bool STI::Network::convert<TSequenceID, SequenceID>(const TSequenceID& tSequenceID, SequenceID& sequenceID)
{
    sequenceID.timestamp = convert<TTimeStamp, TimeStamp>(tSequenceID.timestamp);
    sequenceID.jobSourceID = convert<TEngineJobSourceID, EngineJobSourceID>(tSequenceID.jobSourceID);
    return true;
}

template<>
bool STI::Network::convert<SequenceID, TSequenceID>(const SequenceID& sequenceID, TSequenceID& tSequenceID)
{
    tSequenceID.timestamp = convert<TimeStamp, TTimeStamp>(sequenceID.timestamp);
    tSequenceID.jobSourceID = convert<EngineJobSourceID, TEngineJobSourceID>(sequenceID.jobSourceID);
    return true;
}


//SequenceEntryID
template<>
SequenceEntryID STI::Network::convert<TSequenceEntryID, SequenceEntryID>(const TSequenceEntryID& tSequenceEntryID)
{
    SequenceEntryID sequenceEntryID;

    STI::Network::convert<TSequenceID, SequenceID>(tSequenceEntryID.seqID, sequenceEntryID.seqID);
    sequenceEntryID.seqIndex = convert<TSequenceIndex, SequenceIndex>(tSequenceEntryID.seqIndex);

    return sequenceEntryID;
}

template<>
TSequenceEntryID STI::Network::convert<SequenceEntryID, TSequenceEntryID>(const SequenceEntryID& sequenceEntryID)
{
    TSequenceEntryID tSequenceEntryID;

    STI::Network::convert<SequenceID, TSequenceID>(sequenceEntryID.seqID, tSequenceEntryID.seqID);
    tSequenceEntryID.seqIndex = convert<SequenceIndex, TSequenceIndex>(sequenceEntryID.seqIndex);

    return tSequenceEntryID;
}



//SequenceType
template<>
SequenceType STI::Network::convert<TSequenceType, SequenceType>(const TSequenceType& tSequenceType)
{
    //{ SequenceTypeOpen, SequenceTypeClosed };

    SequenceType type;

    switch(tSequenceType) {
        case TSequenceType::SequenceTypeOpen:
            type = SequenceType::Open;
            break;
        case TSequenceType::SequenceTypeClosed:
            type = SequenceType::Closed;
            break;
        default:
            type = SequenceType::Open;
            break;
    }
    return type;
}

template<>
TSequenceType STI::Network::convert<SequenceType, TSequenceType>(const SequenceType& sequenceType)
{
    //{ Open, Closed }

    TSequenceType tType;

    switch(sequenceType) {
        case SequenceType::Open:
            tType = TSequenceType::SequenceTypeOpen;
            break;
        case SequenceType::Closed:
            tType = TSequenceType::SequenceTypeClosed;
            break;
        default:
            tType = TSequenceType::SequenceTypeOpen;
            break;
    }
    return tType;
}


//SequenceEntry
template<>
bool STI::Network::convert<TSequenceEntry, SequenceEntry>(const TSequenceEntry& tSequenceEntry, SequenceEntry& sequenceEntry)
{
    // sequenceEntry.index = static_cast<int>(tSequenceEntry.index);
    
    convert<TSequenceIndex, SequenceIndex>(tSequenceEntry.index, sequenceEntry.index);
    bool success = convert<TParsedVar, ParsedVar>(tSequenceEntry.overwritten, sequenceEntry.overwritten);
    return success;
}

template<>
bool STI::Network::convert<SequenceEntry, TSequenceEntry>(const SequenceEntry& sequenceEntry, TSequenceEntry& tSequenceEntry)
{
    // tSequenceEntry.index = static_cast<CORBA::Long>(sequenceEntry.index);
    convert<SequenceIndex, TSequenceIndex>(sequenceEntry.index, tSequenceEntry.index);
    bool success = convert<ParsedVar, TParsedVar>(sequenceEntry.overwritten, tSequenceEntry.overwritten);
    return success;
}


//Sequence
template<>
bool STI::Network::convert<TSequence, std::shared_ptr<Sequence>>(const TSequence& tSequence, std::shared_ptr<Sequence>& sequence)
{
    sequence = std::make_shared<Sequence>(convert<TSequenceType, SequenceType>(tSequence.type));

    sequence->repeats = static_cast<unsigned>(tSequence.repeats);

    auto len = tSequence.sequenceTable.length();

    for (unsigned i = 0; i < len; ++i) {
        // unsigned index = static_cast<unsigned>(tSequence.sequenceTable[i].index);
        SequenceIndex index = convert<TSequenceIndex, SequenceIndex>(tSequence.sequenceTable[i].index);
        convert<TSequenceEntry, SequenceEntry>(tSequence.sequenceTable[i].entry, sequence->sequenceTable[index]);
    }

    return true;
}

template<>
bool STI::Network::convert<std::shared_ptr<Sequence>, TSequence>(const std::shared_ptr<Sequence>& sequence, TSequence& tSequence)
{
    if (sequence == 0) return false;

    tSequence.type = convert<SequenceType, TSequenceType>(sequence->type);
    tSequence.repeats = static_cast<CORBA::Long>(sequence->repeats);
    
    tSequence.sequenceTable.length(sequence->sequenceTable.size());

    unsigned i = 0;
    for (auto& tuple : sequence->sequenceTable) {
        // tSequence.sequenceTable[i].index = static_cast<CORBA::Long>(tuple.first);
        tSequence.sequenceTable[i].index = convert<SequenceIndex, TSequenceIndex>(tuple.first);
        convert<SequenceEntry, TSequenceEntry>(tuple.second, tSequence.sequenceTable[i].entry);
        i++;
    }

    return true;
}


//SequenceIndex
template<>
SequenceIndex STI::Network::convert<TSequenceIndex, SequenceIndex>(const TSequenceIndex& tSequenceIndex)
{
    SequenceIndex sequenceIndex;

    sequenceIndex.index = static_cast<int>(tSequenceIndex.index);
    sequenceIndex.repeat = static_cast<int>(tSequenceIndex.repeat);

    return sequenceIndex;
}

template<>
TSequenceIndex STI::Network::convert<SequenceIndex, TSequenceIndex>(const SequenceIndex& sequenceIndex)
{
    TSequenceIndex tSequenceIndex;

    tSequenceIndex.index = static_cast<CORBA::Long>(sequenceIndex.index);
    tSequenceIndex.repeat = static_cast<CORBA::Long>(sequenceIndex.repeat);

    return tSequenceIndex;
}

template<>
bool STI::Network::convert<TSequenceIndex, SequenceIndex>(
        const TSequenceIndex& tSequenceIndex, SequenceIndex& sequenceIndex)
{
    sequenceIndex.index = static_cast<int>(tSequenceIndex.index);
    sequenceIndex.repeat = static_cast<int>(tSequenceIndex.repeat);
    return true;
}

template<>
bool STI::Network::convert<SequenceIndex, TSequenceIndex>(
        const SequenceIndex& sequenceIndex, TSequenceIndex& tSequenceIndex)
{
    tSequenceIndex.index = static_cast<CORBA::Long>(sequenceIndex.index);
    tSequenceIndex.repeat = static_cast<CORBA::Long>(sequenceIndex.repeat);
    return true;
}

namespace STI::Network {
using namespace TNetwork;
using namespace Engine;
using Utils::MixedValue;

const char* sequenceText(const std::string& value)
{
    if (value.find('\0') != std::string::npos)
        throw std::invalid_argument("Embedded NUL in partner protocol text");
    return value.c_str();
}

void validateSequenceID(const Device::DeviceID& id)
{
    sequenceText(id.getName());
    sequenceText(id.getAddress());
    sequenceText(id.getTargetServerID());
}

static void validateSource(const EngineJobSourceID& source)
{
    sequenceText(source.user);
    sequenceText(source.machine);
}

void validateSequenceID(const SequenceID& id)
{
    validateSource(id.jobSourceID);
}

void validateSequenceID(const ShotID& id)
{
    validateSource(id.jobSourceID);
    validateSource(id.parseID.jobSourceID);
    validateSequenceID(id.parseID.sequenceEntryID.seqID);
}

static void validateFile(const Utils::FileID& file)
{
    sequenceText(file.filename);
    sequenceText(file.path);
    sequenceText(file.origin);
    sequenceText(file.persistenceLocation);
}

// IDL strings terminate at NUL. These application strings are length-delimited.
static OctetSeq analysisBytes(const std::string& value)
{
    if (value.size() > (std::numeric_limits<CORBA::ULong>::max)()) throw CORBA::BAD_PARAM();
    OctetSeq bytes;
    bytes.length(value.size());
    if (!value.empty()) std::copy(value.begin(), value.end(), bytes.get_buffer());
    return bytes;
}

static std::string analysisText(const OctetSeq& bytes)
{
    if (!bytes.length()) return {};
    return {reinterpret_cast<const char*>(bytes.get_buffer()), bytes.length()};
}

// Ordinary V3 strings escape every backslash, so this single-backslash
// marker cannot collide with the first element of a user vector.
static constexpr char imageMarker[] = "\\image";

// BinaryStream carries raw native bytes. Its word size alone cannot
// distinguish float from int, or signed from unsigned samples.
static constexpr char streamMarker[] = "\\stream";

static TBinaryType sampleType(const std::shared_ptr<Utils::BinaryData>& data)
{
    if (!data || data->isType<signed char*>())
        throw std::invalid_argument("Unsupported V3 binary data (null or signed char)");
    if (data->isType<char*>() && data->wordsize() == 1) return BinaryChar;
    if (data->isType<unsigned char*>()) return BinaryUChar;
    if (data->isType<short*>()) return BinaryShort;
    if (data->isType<unsigned short*>()) return BinaryUShort;
    if (data->isType<int*>()) return BinaryLong;
    if (data->isType<unsigned int*>()) return BinaryULong;
    if (data->isType<float*>()) return BinaryFloat;
    if (data->isType<double*>()) return BinaryDouble;
    throw std::invalid_argument("Unsupported V3 binary element type");
}

static void encodeBinary(const std::shared_ptr<Utils::BinaryData>& data, TMixedValue& wire)
{
    auto type = sampleType(data);
    if (wire._d() != MixedValueBinary || wire.valueBin().bytes != data->bytes() ||
        wire.valueBin().length != data->length() || wire.valueBin().wordsize != data->wordsize())
        throw std::invalid_argument("Unsupported V3 binary representation");
    if (wire.valueBin().data._d() == type) return;
    if (wire.valueBin().data._d() != BinaryStream)
        throw std::invalid_argument("Unexpected V3 binary element type");
    TMixedValueSeq parts;
    parts.length(4);
    parts[0].value_s(streamMarker);
    parts[1].value_i(type);
    parts[2].value_b(BOOST_ENDIAN_LITTLE_BYTE != 0);
    parts[3] = wire;
    wire.values(parts);
}

static std::shared_ptr<Utils::BinaryData> decodeStream(const TMixedValueSeq& parts, const MixedValue& value)
{
    if (parts.length() != 4 || parts[1]._d() != MixedValueInt ||
        parts[2]._d() != MixedValueBoolean || parts[3]._d() != MixedValueBinary ||
        parts[3].valueBin().data._d() != BinaryStream)
        throw std::runtime_error("Unsupported V3 stream representation");
    const auto& wire = parts[3].valueBin();
    auto data = value.getVector()[3].getBinary();
    char* bytes = nullptr;
    if (!data || !data->get(bytes) || data->bytes() != wire.bytes || !wire.length ||
        (wire.wordsize > 1 && parts[2].value_b() != (BOOST_ENDIAN_LITTLE_BYTE != 0)))
        throw std::runtime_error("Incomplete or incompatible V3 stream");

    // The eager stream target merges chunks into char storage. Allocate
    // properly aligned objects of the declared type before exposing them.
    auto restore = [&](auto sample) {
        using T = decltype(sample);
        if (wire.wordsize != sizeof(T) || wire.length != wire.bytes / sizeof(T) ||
            wire.bytes % sizeof(T) != 0)
            throw std::runtime_error("Inconsistent V3 stream dimensions");
        auto typed = std::make_shared<Utils::BinaryData>();
        std::memcpy(typed->allocate<T>(wire.length), bytes, wire.bytes);
        return typed;
    };
    switch (parts[1].value_i()) {
        case BinaryChar: return restore(char{});
        case BinaryUChar: return restore(static_cast<unsigned char>(0));
        case BinaryShort: return restore(short{});
        case BinaryUShort: return restore(static_cast<unsigned short>(0));
        case BinaryLong: return restore(int{});
        case BinaryULong: return restore(unsigned{});
        case BinaryFloat: return restore(float{});
        case BinaryDouble: return restore(double{});
        default: throw std::runtime_error("Unsupported V3 stream element type");
    }
}

void encodeSequenceStrings(const MixedValue& value, TMixedValue& wire)
{
    if (value.getType() == Utils::MixedValueType::Empty) {
        // Legacy empty() is a getter and leaves the union at its default tag.
        wire.empty(true);
    } else if (value.getType() == Utils::MixedValueType::String) {
        std::string encoded;
        for (char c : value.getString()) {
            if (c == '\0') encoded += "\\0";
            else if (c == '\\') encoded += "\\\\";
            else encoded += c;
        }
        wire.value_s(encoded.c_str());
    } else if (value.getType() == Utils::MixedValueType::File) {
        validateFile(value.getFileID());
    } else if (value.getType() == Utils::MixedValueType::Image) {
        auto image = value.getImage();
        if (!image || wire._d() != TMixedValueType::MixedValueImage)
            throw std::invalid_argument("Invalid V3 image");
        validateFile(image->getFileID());
        std::shared_ptr<Utils::BinaryData> pixels;
        bool cached = image->getData(pixels);
        auto& payload = wire.value_image();
        if (!cached && image->getFileID().filename.empty())
            throw std::invalid_argument("V3 image unavailable without pixels or file");

        // TImage's string tuples have already lost precision and type. Keep
        // only its pixels and geometry and carry the original typed tuples
        // alongside it, using the same recursive encoding as measurements.
        TMixedValueSeq parts;
        parts.length(cached ? 4 : 3);
        parts[0].value_s(imageMarker);
        if (cached) {
            // Persistence can attach a file holder even with pixels cached.
            if (payload.imageData._d() == ImageDataBinary)
                parts[3].valueBin(payload.imageData.binary());
            else if (!convert<MixedValue, TMixedValue>(MixedValue(pixels), parts[3]))
                throw std::invalid_argument("Unsupported V3 image pixels");
            encodeBinary(pixels, parts[3]);
        }
        // The default image converter invents an empty binary for a bare
        // FileID. Leave the cache unset so readers can transfer the file.
        payload.imageData.file(payload.fileID);
        payload.metaData.length(0);
        parts[1] = wire;
        const auto& metadata = image->metaData.getMetaData();
        if (!convert<MixedValue, TMixedValue>(metadata, parts[2]))
            throw std::invalid_argument("Unsupported V3 image metadata");
        encodeSequenceStrings(metadata, parts[2]);
        wire.values(parts);
    } else if (value.getType() == Utils::MixedValueType::Binary) {
        encodeBinary(value.getBinary(), wire);
    } else if (value.getType() == Utils::MixedValueType::VectorInt) {
        // The legacy encoder borrows storage which can expire before the
        // servant reply is marshalled. Give the wire sequence its own copy.
        auto owned = wire.valuesInt();
        wire.valuesInt(owned);
    } else if (value.getType() == Utils::MixedValueType::Number ||
               value.getType() == Utils::MixedValueType::Any) {
        throw std::invalid_argument("V3 requires a concrete measurement type");
    } else if (value.getType() == Utils::MixedValueType::Vector) {
        unsigned i = 0;
        for (const auto& child : value.getVector()) encodeSequenceStrings(child, wire.values()[i++]);
    }
}

// The legacy decoder builds vectors by appending children, leaving an empty
// vector indistinguishable from Empty. Use the V3 wire tag at every depth.
void decodeSequenceValue(const TMixedValue& wire, MixedValue& value)
{
    if (wire._d() == TMixedValueType::MixedValueVector) {
        const auto& children = wire.values();
        if (!children.length()) {
            value.setValue(std::vector<MixedValue>{});
            return;
        }
        if (value.getType() != Utils::MixedValueType::Vector || value.getVector().size() != children.length())
            throw CORBA::BAD_PARAM();
        if (children[0]._d() == MixedValueString && std::string_view(children[0].value_s()) == streamMarker) {
            value.setValue(decodeStream(children, value));
            return;
        }
        if (children[0]._d() == TMixedValueType::MixedValueString &&
            std::string_view(children[0].value_s()) == imageMarker) {
            if ((children.length() != 3 && children.length() != 4) || children[1]._d() != TMixedValueType::MixedValueImage ||
                children[1].value_image().metaData.length() != 0 ||
                (children[2]._d() != TMixedValueType::MixedValueVector &&
                 children[2]._d() != TMixedValueType::MixedValueEmpty))
                throw CORBA::BAD_PARAM();
            auto image = value.vec()[1].getImage();
            if (!image) throw CORBA::BAD_PARAM();
            const auto& payload = children[1].value_image().imageData;
            if (children.length() == 4) {
                if (payload._d() != ImageDataFile) throw CORBA::BAD_PARAM();
                auto& pixels = value.vec()[3];
                decodeSequenceValue(children[3], pixels);
                if (!pixels.getBinary()) throw CORBA::BAD_PARAM();
                image->setImageData(pixels.getBinary());
            } else if (payload._d() == ImageDataBinary) {
                throw std::runtime_error("Unsupported V3 image with unverified pixels");
            } else if (image->getFileID().filename.empty()) {
                throw std::runtime_error("V3 image file unavailable");
            }
            auto& metadata = value.vec()[2];
            decodeSequenceValue(children[2], metadata);
            if (metadata.getType() == Utils::MixedValueType::Empty)
                image->metaData.clear();
            else
                image->metaData = Utils::MetaData(metadata);
            if (image->metaData.getMetaData().getVector().size() != metadata.getVector().size())
                throw CORBA::BAD_PARAM();
            value.setValue(image);
            return;
        }
        for (unsigned i = 0; i < children.length(); ++i)
            decodeSequenceValue(children[i], value.vec()[i]);
    } else if (wire._d() == TMixedValueType::MixedValueBinary) {
        const auto data = value.getBinary();
        if (!data || data->bytes() != wire.valueBin().bytes ||
            wire.valueBin().data._d() == BinaryStream || sampleType(data) != wire.valueBin().data._d())
            throw std::runtime_error("Incomplete V3 binary measurement");
    } else if (wire._d() == TMixedValueType::MixedValueImage) {
        throw std::invalid_argument("V3 image missing typed metadata");
    } else if (wire._d() == TMixedValueType::MixedValueString) {
        auto text = value.getString();
        std::string decoded;
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] != '\\') decoded += text[i];
            else {
                if (++i == text.size() || (text[i] != '0' && text[i] != '\\')) throw CORBA::BAD_PARAM();
                decoded += text[i] == '0' ? '\0' : '\\';
            }
        }
        value.setValue(decoded);
    }
}

// Keep typed containers distinct, even for [] and {}. V3 kind tags follow
// the original AnalysisValue variant order.
TAnalysisValue toWire(const AnalysisValue& v)
{
    TAnalysisValue w{};
    w.kind = v.value.index();
    if (auto b = std::get_if<bool>(&v.value)) w.integerValue = *b;
    if (auto i = std::get_if<int64_t>(&v.value)) w.integerValue = *i;
    if (auto d = std::get_if<double>(&v.value)) w.realValue = *d;
    if (auto s = std::get_if<std::string>(&v.value)) w.textValue = analysisBytes(*s);
    if (auto map = std::get_if<AnalysisValue::Map>(&v.value)) {
        w.children.length(map->size());
        unsigned i = 0;
        for (auto& [key, child] : *map) {
            w.children[i] = toWire(child);
            w.children[i++].label = analysisBytes(key);
        }
    }
    if (auto list = std::get_if<AnalysisValue::List>(&v.value)) {
        w.children.length(list->size());
        for (unsigned i = 0; i < list->size(); ++i) w.children[i] = toWire(list->at(i));
    }
    return w;
}

AnalysisValue fromWire(const TAnalysisValue& w)
{
    switch (w.kind) {
    case 0: return {};
    case 1: return {bool(w.integerValue)};
    case 2: return {int64_t(w.integerValue)};
    case 3: return {double(w.realValue)};
    case 4: return {analysisText(w.textValue)};
    case 5: {
        AnalysisValue::Map map;
        for (unsigned i = 0; i < w.children.length(); ++i)
            map.emplace(analysisText(w.children[i].label), fromWire(w.children[i]));
        return {std::move(map)};
    }
    case 6: {
        AnalysisValue::List list;
        for (unsigned i = 0; i < w.children.length(); ++i) list.push_back(fromWire(w.children[i]));
        return {std::move(list)};
    }
    default: throw CORBA::BAD_PARAM();
    }
}

TAnalysisRequest toWire(const SequenceInvocation& invocation)
{
    TAnalysisRequest w{};
    const auto& r = invocation.request;
    validateSequenceID(r.target.device().deviceID());
    if (r.collect && (r.collect->isAbstract() || r.collect->device().deviceID() != r.target.device().deviceID()))
        throw std::invalid_argument("Collection must use the analysis device");
    w.targetDevice = convert<Device::DeviceID, TDeviceID>(r.target.device().deviceID());
    w.targetName = sequenceText(r.target.name());
    w.requestId = sequenceText(invocation.requestId);
    w.hasKey = bool(r.key);
    if (r.key) w.key = analysisBytes(*r.key);
    w.options = toWire(AnalysisValue{r.options});
    w.collect = bool(r.collect);
    if (r.collect) w.sourceName = sequenceText(r.collect->name());
    return w;
}

SequenceInvocation fromWire(const TAnalysisRequest& w)
{
    SequenceInvocation invocation;
    invocation.requestId = w.requestId.in();
    auto& r = invocation.request;
    RawEventTargetDevice target(convert<TDeviceID, Device::DeviceID>(w.targetDevice));
    r.target = PostProcessTarget(target, w.targetName.in());
    r.options = std::get<AnalysisValue::Map>(fromWire(w.options).value);
    if (w.hasKey) r.key = analysisText(w.key);
    if (w.collect) r.collect = PostProcessTarget(target, w.sourceName.in());
    return invocation;
}

TSequenceDeclarations toWire(const std::vector<SequenceAnalysis>& declarations)
{
    auto encode = [](const PostProcessTarget& target, TPostProcessTarget& wire) {
        wire.device.targetDeviceID.moduleNum = 0;
        wire.isAbstract = target.isAbstract();
        wire.name = sequenceText(target.name());
        convert<RawEventTargetDevice, TRawEventTargetDevice>(target.device(), wire.device);
    };
    TSequenceDeclarations result;
    result.length(declarations.size());
    for (unsigned i = 0; i < result.length(); ++i) {
        const auto& request = declarations[i];
        auto& wire = result[i];
        encode(request.target, wire.target);
        wire.options = toWire(AnalysisValue{request.options});
        wire.hasKey = request.key.has_value();
        if (request.key) wire.key = analysisBytes(*request.key);
        wire.collect = request.collect.has_value();
        encode(request.collect.value_or(request.target), wire.source);
        wire.hasWait = request.wait.has_value();
        wire.waitSeconds = request.wait.value_or(0);
    }
    return result;
}

std::vector<SequenceAnalysis> fromWire(const TSequenceDeclarations& declarations)
{
    auto decode = [](const TPostProcessTarget& wire) {
        return PostProcessTarget(convert<TRawEventTargetDevice, RawEventTargetDevice>(wire.device),
                                 wire.name.in());
    };
    std::vector<SequenceAnalysis> result(declarations.length());
    for (unsigned i = 0; i < declarations.length(); ++i) {
        const auto& wire = declarations[i];
        auto& request = result[i];
        request.target = decode(wire.target);
        request.options = std::get<AnalysisValue::Map>(fromWire(wire.options).value);
        if (wire.hasKey) request.key = analysisText(wire.key);
        if (wire.collect) request.collect = decode(wire.source);
        if (wire.hasWait) request.wait = wire.waitSeconds;
    }
    return result;
}

TProgressV3 toWire(const SequenceProgress& event)
{
    validateSequenceID(event.seqid);
    if (event.shotID) {
        validateSequenceID(*event.shotID);
        if (!Engine::detail::belongsTo(*event.shotID, event.seqid, event.index))
            throw std::invalid_argument("Inconsistent partner progress");
    }
    TProgressV3 w{};
    convert<SequenceID, TSequenceID>(event.seqid, w.seqid);
    w.idx = convert<SequenceIndex, TSequenceIndex>(event.index);
    if (event.shotID) {
        w.shot.length(1);
        w.shot[0].index = w.idx;
        w.shot[0].sid = convert<ShotID, TShotID>(*event.shotID);
    }
    w.execution = static_cast<unsigned>(event.entryStatus);
    w.saved = static_cast<unsigned>(event.saveStatus);
    w.finished = event.finished;
    w.hasTotal = bool(event.total);
    w.total = event.total.value_or(0);
    return w;
}

SequenceProgress fromWire(const TProgressV3& w)
{
    SequenceProgress event{};
    event.seqid = convert<TSequenceID, SequenceID>(w.seqid);
    event.index = convert<TSequenceIndex, SequenceIndex>(w.idx);
    if (w.shot.length()) {
        if (w.shot.length() != 1 || convert<TSequenceIndex, SequenceIndex>(w.shot[0].index) != event.index)
            throw CORBA::BAD_PARAM();
        event.shotID = convert<TShotID, ShotID>(w.shot[0].sid);
        if (!Engine::detail::belongsTo(*event.shotID, event.seqid, event.index)) throw CORBA::BAD_PARAM();
    }
    event.entryStatus = static_cast<SequenceExecution>(w.execution);
    event.saveStatus = static_cast<SequenceSave>(w.saved);
    event.finished = w.finished;
    if (w.hasTotal) event.total = w.total;
    return event;
}

TFinalV3 toWire(const std::shared_ptr<SequenceResult>& view)
{
    if (!view) throw CORBA::BAD_PARAM();
    Engine::detail::validatePartnerRows(*view);
    validateSequenceID(view->seqid);
    for (const auto& [index, shot] : view->shots) validateSequenceID(shot);
    TFinalV3 w{};
    if (!convert<std::shared_ptr<SequenceResult>, TSequenceResult>(view, w.snapshot))
        throw CORBA::BAD_PARAM();
    if (view->sequence) {
        unsigned row = 0;
        for (const auto& [index, entry] : view->sequence->sequenceTable) {
            auto& vars = w.snapshot.sequenceData.sequenceTable[row++].entry.overwritten;
            unsigned j = 0;
            for (const auto& var : entry.overwritten) {
                if (var.name.find('\0') != std::string::npos || var.getGroupName().find('\0') != std::string::npos)
                    throw std::invalid_argument("Embedded NUL in scan variable name or group");
                encodeSequenceStrings(var.value, vars[j++].value);
            }
        }
    }
    w.canceled = view->canceled;
    w.rows.length(view->outcomes.size());
    unsigned i = 0;
    for (auto& [index, outcome] : view->outcomes) {
        auto& row = w.rows[i++];
        row.idx = convert<SequenceIndex, TSequenceIndex>(index);
        row.execution = static_cast<unsigned>(outcome.execution);
        row.saved = static_cast<unsigned>(outcome.save);
        row.reason = sequenceText(outcome.reason);
        row.saveReason = sequenceText(outcome.saveReason);
        if (!view->rows) continue;
        auto& collected = view->rows->at(i - 1);
        if (collected.index != index) throw CORBA::BAD_PARAM();
        row.missing = sequenceText(collected.reason);
        row.matches.length(collected.matches.size());
        unsigned j = 0;
        for (auto& match : collected.matches) {
            auto& m = row.matches[j++];
            m.requestId = sequenceText(match.requestId);
            m.hasKey = bool(match.key);
            if (match.key) m.key = analysisBytes(*match.key);
            m.status = sequenceText(match.status);
            m.error = sequenceText(match.error);
            m.options = convert<MixedValue, TMixedValue>(match.options.getMetaData());
            encodeSequenceStrings(match.options.getMetaData(), m.options);
            m.typedOptions = toWire(match.typedOptions ? AnalysisValue{*match.typedOptions} : AnalysisValue{});
        }
    }
    return w;
}

std::shared_ptr<SequenceResult> fromWire(const TFinalV3& w, bool collect)
{
    std::shared_ptr<SequenceResult> view;
    if (!convert<TSequenceResult, std::shared_ptr<SequenceResult>>(w.snapshot, view))
        throw CORBA::BAD_PARAM();
    const auto& table = w.snapshot.sequenceData.sequenceTable;
    for (unsigned i = 0; i < table.length(); ++i) {
        auto index = convert<TSequenceIndex, SequenceIndex>(table[i].index);
        auto& overrides = view->sequence->sequenceTable.at(index).overwritten;
        const auto& vars = table[i].entry.overwritten;
        for (unsigned j = 0; j < vars.length(); ++j) {
            ParsedVar key(vars[j].name.in(), nullptr, {}, {});
            key.setGroupName(vars[j].groupName.in());
            auto var = overrides.extract(key);
            if (var.empty()) throw CORBA::BAD_PARAM();
            decodeSequenceValue(vars[j].value, var.value().value);
            overrides.insert(std::move(var));
        }
    }
    view->canceled = w.canceled;
    view->finalized = true;
    if (collect) view->rows.emplace();
    for (unsigned i = 0; i < w.rows.length(); ++i) {
        auto& row = w.rows[i];
        auto index = convert<TSequenceIndex, SequenceIndex>(row.idx);
        if (view->outcomes.count(index)) throw CORBA::BAD_PARAM();
        auto& outcome = view->outcomes[index];
        outcome = {static_cast<SequenceExecution>(row.execution), static_cast<SequenceSave>(row.saved),
                   row.reason.in(), row.saveReason.in()};
        if (!collect) continue;
        SequenceRow collected{index, {}, outcome, {}, row.missing.in()};
        auto shot = view->shots.find(index);
        if (shot != view->shots.end()) collected.shotID = shot->second;
        for (unsigned j = 0; j < row.matches.length(); ++j) {
            auto& m = row.matches[j];
            auto& match = collected.matches.emplace_back();
            match.requestId = m.requestId.in();
            if (m.hasKey) match.key = analysisText(m.key);
            match.status = m.status.in();
            match.error = m.error.in();
            auto options = convert<TMixedValue, MixedValue>(m.options);
            decodeSequenceValue(m.options, options);
            match.options = Utils::MetaData(options);
            if (m.typedOptions.kind)
                match.typedOptions = std::make_shared<const AnalysisValue::Map>(
                    std::get<AnalysisValue::Map>(fromWire(m.typedOptions).value));
        }
        view->rows->push_back(std::move(collected));
    }
    if (view->shots.size() != w.snapshot.shots.length()) throw CORBA::BAD_PARAM();
    Engine::detail::validatePartnerRows(*view);
    return view;
}
}
