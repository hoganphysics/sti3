#include "SequenceRetention.h"

#include <sti/engine/ShotRepository.h>
#include <sti/engine/ShotResult.h>
#include <sti/utils/BinaryData.h>
#include <sti/utils/Image.h>
#include <filesystem>
#include <limits>

namespace STI::Engine {
namespace {

// Local collection converts file, image and large binary measurements to
// owner files. Count a shared file once per shot, without reading its pixels.
struct Payload {
    uint64_t bytes = 0;
    FileSizes files;

    void add(uint64_t n)
    {
        if (n > std::numeric_limits<uint64_t>::max() - bytes)
            throw std::overflow_error("Measurement size overflow");
        bytes += n;
    }

    void file(const Utils::FileID& id)
    {
        auto path = id.getFullFilename();
        if (!files.contains(path)) {
            std::error_code ec;
            auto size = std::filesystem::file_size(path, ec);
            if (ec) throw std::runtime_error("Missing measurement file");
            files.emplace(path, size);
            add(size);
        }
    }

    void inspect(const Utils::MixedValue& value)
    {
        using Utils::MixedValueType;
        add(sizeof(value));
        switch (value.getType()) {
        case MixedValueType::Vector:
            for (const auto& item : value.getVector()) inspect(item);
            break;
        case MixedValueType::File:
            file(value.getFileID());
            break;
        case MixedValueType::Image:
            if (!value.getImage()) throw std::runtime_error("Missing image");
            file(value.getImage()->getFileID());
            break;
        case MixedValueType::Binary:
            if (auto binary = value.getBinary()) add(binary->bytes());
            break;
        case MixedValueType::String:
            add(value.getString().size());
            break;
        case MixedValueType::VectorInt: {
            const std::vector<int>* values = nullptr;
            if (value.getFlatVector(values)) add(values->size() * sizeof(int));
            break;
        }
        default:
            break;
        }
    }

    explicit Payload(const ShotResult& shot)
    {
        add(sizeof(shot));
        if (!shot.measurements) throw std::runtime_error("Missing measurements");
        for (const auto& [device, values] : *shot.measurements) {
            for (const auto& measurement : values) {
                if (!measurement) throw std::runtime_error("Missing measurement");
                inspect(measurement->data());
            }
        }
    }
};

void detachImages(Utils::MixedValue& value)
{
    if (value.getType() == Utils::MixedValueType::Vector) {
        for (auto& item : value.vec()) detachImages(item);
    } else if (value.getType() == Utils::MixedValueType::Image) {
        auto source = value.getImage();
        if (!source) return;
        // Reused FileIDs can leave pixels cached on the second image. The
        // Image copy constructor would keep those pixels alive with the pin.
        auto image = std::make_shared<Utils::Image>(source->getFileID());
        std::shared_ptr<Utils::FileHolder> file;
        if (source->getFile(file)) image->setImageData(file);
        image->setWidth(source->getWidth()).setHeight(source->getHeight());
        image->metaData = source->metaData;
        value.setValue(image);
    }
}

} // namespace

std::shared_ptr<ShotResult> copySequenceShot(const ShotResult& source)
{
    auto result = std::make_shared<ShotResult>(source);
    if (!source.measurements) return result;
    result->measurements = std::make_shared<MeasurementMap>(*source.measurements);
    for (auto& [device, values] : *result->measurements) {
        for (auto& measurement : values) {
            if (!measurement) continue;
            // Measurement's copy constructor intentionally resets its result.
            auto copy = std::make_shared<Measurement>(*measurement);
            if (measurement->dataReady()) {
                auto data = measurement->data();
                detachImages(data);
                copy->setMeasurementResult(std::move(data));
            }
            measurement = std::move(copy);
        }
    }
    return result;
}

SequenceInputs::~SequenceInputs()
{
    registry->release(id);
}

std::shared_ptr<SequenceInputs> SequenceRetention::begin(SequenceResult& result,
    const std::shared_ptr<Device::PersistenceManager>& owner)
{
    auto access = std::make_shared<SequenceAccess>();
    access->owner = owner;
    result.access = access;
    auto submission = result.copy();
    std::lock_guard lock(mutex);
    if (runs.size() >= maxRuns || runs.contains(result.seqid)) {
        access->failure = SequenceAccess::Failure::Runs;
        ++rejected;
        return {};
    }
    runs.emplace(result.seqid, Run{access, std::move(submission)});
    auto inputs = std::make_shared<SequenceInputs>(shared_from_this(), result.seqid);
    access->inputs = inputs;
    return inputs;
}

void SequenceRetention::record(const ShotID& id, const std::shared_ptr<ShotResult>& shot,
    const std::shared_ptr<ShotRepository>& repository, const std::shared_ptr<ShotResult>& pin)
{
    if (!shot || id.parseID.shotType != ShotType::SequenceEntry ||
        shot->shotResultRecord.isPartialRecord()) return;

    const auto& seqid = id.parseID.sequenceEntryID.seqID;
    std::shared_ptr<SequenceInputs> guard;
    {
        std::lock_guard lock(mutex);
        auto it = runs.find(seqid);
        if (it == runs.end() || it->second.access->failure != SequenceAccess::Failure::None) return;
        guard = it->second.access->inputs.lock();
    }
    if (!guard) return;

    auto snapshot = pin ? pin : copySequenceShot(*shot);
    uint64_t bytes;
    FileSizes files;
    try {
        Payload payload(*snapshot);
        bytes = payload.bytes;
        files = std::move(payload.files);
    } catch (const std::exception&) {
        // An unreadable row does not invalidate the other entries.
        return;
    }

    std::lock_guard lock(mutex);
    auto& run = runs.at(seqid);
    if (run.shots.contains(id) || run.access->failure != SequenceAccess::Failure::None) return;
    if (bytes > maxBytes - retained) {
        run.access->failure = SequenceAccess::Failure::Bytes;
        ++rejected;
        return;
    }
    {
        std::lock_guard sizesLock(run.access->sizesMutex);
        run.access->savedSizes.emplace(id, std::move(files));
    }
    run.shots.emplace(id, Entry{repository, snapshot});
    run.bytes += bytes;
    retained += bytes;
}

bool SequenceRetention::contains(const ShotID& id)
{
    std::lock_guard lock(mutex);
    auto run = runs.find(id.parseID.sequenceEntryID.seqID);
    return run != runs.end() && run->second.shots.contains(id);
}

std::shared_ptr<ShotResult> SequenceRetention::find(const ShotID& id)
{
    std::shared_ptr<const ShotResult> snapshot;
    {
        std::lock_guard lock(mutex);
        auto run = runs.find(id.parseID.sequenceEntryID.seqID);
        if (run == runs.end()) return {};
        auto shot = run->second.shots.find(id);
        if (shot == run->second.shots.end()) return {};
        snapshot = shot->second.shot;
    }
    return copySequenceShot(*snapshot);
}

void SequenceAccess::verify(const ShotID& id, const FileSizes& files)
{
    std::lock_guard lock(sizesMutex);
    auto it = savedSizes.find(id);
    if (it == savedSizes.end()) throw std::runtime_error("Shot was unavailable at save");
    if (files != it->second) throw std::runtime_error("Measurement file size changed");
}

void SequenceRetention::publish(const std::shared_ptr<const SequenceResult>& result)
{
    std::lock_guard lock(mutex);
    auto run = runs.find(result->seqid);
    if (run != runs.end() && run->second.access == result->access && !run->second.frozen)
        run->second.frozen = result;
}

std::shared_ptr<const SequenceResult> SequenceRetention::snapshot(const SequenceID& id)
{
    std::lock_guard lock(mutex);
    auto run = runs.find(id);
    if (run == runs.end()) return {};
    return run->second.frozen ? run->second.frozen : run->second.submission;
}

void SequenceRetention::release(const SequenceID& id)
{
    // Destructors may delete files or invoke user code.
    decltype(runs)::node_type retired;
    {
        std::lock_guard lock(mutex);
        retired = runs.extract(id);
        retained -= retired.mapped().bytes;
    }
}

Device::SequenceRetentionUsage SequenceRetention::usage()
{
    std::lock_guard lock(mutex);
    return {runs.size(), retained, rejected, maxRuns, maxBytes};
}

std::string SequenceResult::inputError() const
{
    if (!access) return "Shot owner unreachable";
    switch (access->failure.load()) {
    case SequenceAccess::Failure::Runs: return "Sequence input resource limit: pending runs";
    case SequenceAccess::Failure::Bytes: return "Sequence input resource limit: retained bytes";
    default: return {};
    }
}

std::shared_ptr<SequenceInputs> SequenceResult::retainInputs() const
{
    return access && inputError().empty() ? access->inputs.lock() : nullptr;
}

std::shared_ptr<ShotResult> SequenceResult::loadShot(const SequenceIndex& index) const
{
    auto reader = retainInputs();
    // The submission view predates the scheduler's outcome and ShotID maps.
    if (!finalized && reader) {
        auto frozen = reader->registry->snapshot(seqid);
        if (frozen && frozen->finalized) return frozen->loadShot(index);
    }
    auto row = outcomes.find(index);
    if (row == outcomes.end()) throw ShotUnavailableError(index, "Unknown sequence entry");
    const auto& outcome = row->second;
    if (outcome.save != SequenceSave::Saved) {
        auto reason = outcome.save == SequenceSave::Partial ? "Partial save" : "Shot not saved";
        auto detail = outcome.saveReason.empty() ? outcome.reason : outcome.saveReason;
        throw ShotUnavailableError(index, detail.empty() ? reason : reason + std::string(": ") + detail);
    }
    auto shot = shots.find(index);
    if (shot == shots.end()) throw ShotUnavailableError(index, "Missing ShotID");
    if (auto error = inputError(); !error.empty()) throw ShotUnavailableError(index, error);
    auto owner = access->owner.lock();
    if (!owner) throw ShotUnavailableError(index, "Shot owner unreachable");
    try {
        std::shared_ptr<ShotResult> result;
        if (!owner->getShotResult(shot->second, result) || !result || result->sid != shot->second)
            throw std::runtime_error("Shot missing or expired");
        if (result->shotResultRecord.isPartialRecord()) throw std::runtime_error("Partial save");
        Payload check(*result);
        access->verify(shot->second, check.files);
        // Active reads already get a private copy from SequenceRetention::find.
        // After release the repository may return its own eviction record.
        return reader ? result : copySequenceShot(*result);
    } catch (const std::exception& error) {
        throw ShotUnavailableError(index, error.what());
    } catch (...) {
        throw ShotUnavailableError(index, "Shot retrieval failed");
    }
}

} // namespace STI::Engine
