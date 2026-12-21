#include "SequenceCollection.h"
#include "SequenceOverrides.h"
#include "SequenceRetention.h"

#include <algorithm>

#include <sti/engine/ShotRepository.h>
#include <sti/engine/ShotResult.h>
#include <sti/utils/BinaryData.h>
#include <sti/utils/Image.h>
#include <set>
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

    void inspect(const Utils::MixedValue& value, bool metadata = false)
    {
        using Utils::MixedValueType;
        add(sizeof(value));
        switch (value.getType()) {
        case MixedValueType::Vector:
            for (const auto& item : value.getVector()) inspect(item, metadata);
            break;
        case MixedValueType::File:
            if (metadata) add(value.getFileID().getFullFilename().size());
            else file(value.getFileID());
            break;
        case MixedValueType::Image:
            if (!value.getImage()) throw std::runtime_error("Missing image");
            if (metadata) throw std::runtime_error("Cannot retain mutable image metadata");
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

    void inspect(const AnalysisValue& value)
    {
        add(sizeof(value));
        if (auto text = std::get_if<std::string>(&value.value)) add(text->size());
        if (auto list = std::get_if<AnalysisValue::List>(&value.value))
            for (const auto& item : *list) inspect(item);
        if (auto map = std::get_if<AnalysisValue::Map>(&value.value))
            for (const auto& [key, item] : *map) {
                add(key.size());
                inspect(item);
            }
    }

    Payload() = default;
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

void detachData(Utils::MixedValue& value, bool privatePayload,
                std::set<const Utils::Image*>& ancestors)
{
    if (value.getType() == Utils::MixedValueType::Vector) {
        for (auto& item : value.vec()) detachData(item, privatePayload, ancestors);
    } else if (privatePayload && value.getType() == Utils::MixedValueType::Binary) {
        if (auto data = value.getBinary()) value.setValue(data->clone());
    } else if (value.getType() == Utils::MixedValueType::Image) {
        auto source = value.getImage();
        if (!source) return;
        if (privatePayload) {
            if (!ancestors.insert(source.get()).second)
                throw std::runtime_error("Cyclic image metadata");
            auto image = std::make_shared<Utils::Image>(*source);
            std::shared_ptr<Utils::BinaryData> pixels;
            if (source->getData(pixels)) image->setImageData(pixels->clone());
            auto metadata = source->metaData.getMetaData();
            detachData(metadata, true, ancestors);
            image->metaData = Utils::MetaData(metadata);
            ancestors.erase(source.get());
            value.setValue(image);
            return;
        }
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

std::shared_ptr<ShotResult> copySequenceShot(const ShotResult& source, bool privatePayload)
{
    auto result = std::make_shared<ShotResult>(source);
    if (!source.measurements) return result;
    result->measurements = std::make_shared<MeasurementMap>(*source.measurements);
    for (auto& [device, values] : *result->measurements) {
        for (auto& measurement : values) {
            if (!measurement) continue;
            // The playback copy constructor drops both the result and its file
            // server. Only parallel callbacks need the live attachment source.
            std::shared_ptr<Measurement> copy;
            Utils::MixedValue data;
            if (privatePayload) {
                copy = std::make_shared<Measurement>();
                *copy = *measurement;
                copy->extractMeasurementResult(data);
            } else {
                copy = std::make_shared<Measurement>(*measurement);
                if (measurement->dataReady()) data = measurement->data();
            }
            if (measurement->dataReady()) {
                std::set<const Utils::Image*> ancestors;
                detachData(data, privatePayload, ancestors);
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

std::shared_ptr<SequenceCollection> SequenceInputs::collection(const PostProcessTarget& target)
{
    std::lock_guard lock(collectionMutex);
    auto& ledger = collections[target];
    if (!ledger) ledger = std::make_shared<SequenceCollection>(shared_from_this());
    return ledger;
}

void SequenceInputs::sealCollections()
{
    decltype(collections) retired;
    std::lock_guard lock(collectionMutex);
    retired.swap(collections);
}

void SequenceInputs::releaseCollection(uint64_t bytes)
{
    std::lock_guard lock(registry->mutex);
    registry->runs.at(id).bytes -= bytes;
    registry->retained -= bytes;
}

std::shared_ptr<SequenceCollection> SequenceCollection::forTarget(const PostProcessTarget& target) const
{
    auto guard = inputs.lock();
    return guard ? guard->collection(target) : nullptr;
}

SequenceCollection::~SequenceCollection()
{
    if (auto guard = inputs.lock()) guard->releaseCollection(bytes);
}

void SequenceCollection::expect(const ShotID& shot, const PostProcessRequest& request)
{
    std::lock_guard lock(mutex);
    expectLocked(shot, request, nextOrder++, Clock::now());
}

void SequenceCollection::reconcile(const ShotID& shot, const std::string& id,
                                   const PostProcessRequest* replacement)
{
    std::unique_lock lock(mutex);
    auto& row = entries[shot];
    auto slot = row.find(id);
    const auto now = Clock::now();
    auto order = nextOrder++;
    if (slot != row.end()) {
        // A retained result remains authoritative even after manager eviction.
        if (!slot->second.match.status.empty()) return;
        order = slot->second.order.second;
        retired[shot].emplace_back(now, std::move(slot->second));
        row.erase(slot);
        --outstanding;
    }
    if (replacement) expectLocked(shot, *replacement, order, now);
    auto signal = exceeded || !outstanding ? listener.lock() : nullptr;
    lock.unlock();
    if (signal) signal->notify();
}

void SequenceCollection::expectLocked(const ShotID& shot, const PostProcessRequest& request,
                                      size_t order, Clock::time_point admitted)
{
    const auto& identity = request.identity;
    if (exceeded || entries[shot].contains(identity.requestId)) return;
    Payload cost;
    cost.add(sizeof(Slot) + identity.requestId.size() + identity.key.size());
    try {
        cost.inspect(request.options().getMetaData(), true);
        if (request.typedOptions)
            for (const auto& [key, value] : *request.typedOptions) {
                cost.add(key.size());
                cost.inspect(value);
            }
    } catch (const std::exception&) {
        exceeded = admitted;
        return;
    }
    auto guard = inputs.lock();
    if (!guard || !guard->reserveCollection(cost.bytes)) {
        exceeded = admitted;
        return;
    }
    bytes += cost.bytes;
    SequenceMatch match;
    match.requestId = identity.requestId;
    if (!identity.key.empty()) match.key = identity.key;
    if (request.typedOptions)
        match.typedOptions = std::make_shared<const AnalysisValue::Map>(*request.typedOptions);
    try {
        match.options = copySequenceMetadata(request.options());
    } catch (const std::invalid_argument&) {
        exceeded = admitted;
        return;
    }
    auto& row = entries[shot];
    row.emplace(identity.requestId, Slot{{identity.ordinal, order}, std::move(match), admitted});
    ++outstanding;
}

void SequenceCollection::settle(const ShotID& shot, const std::string& id,
                                const Utils::MetaData* result, const std::string& error)
{
    std::shared_ptr<CollectionSignal> signal;
    {
        std::lock_guard lock(mutex);
        auto row = entries.find(shot);
        if (row == entries.end() || !row->second.contains(id)) return;
        auto& slot = row->second.at(id);
        if (!slot.match.status.empty()) return;
        Payload cost;
        cost.add(error.size());
        try {
            if (result) cost.inspect(result->getMetaData(), true);
        } catch (const std::exception&) {
            cost.bytes = std::numeric_limits<uint64_t>::max();
        }
        auto guard = inputs.lock();
        slot.match.status = "failed";
        if (!guard || !guard->reserveCollection(cost.bytes)) {
            slot.match.error = "Collection result resource limit";
        } else {
            bytes += cost.bytes;
            if (result) {
                try {
                    slot.match.result = copySequenceMetadata(*result);
                    slot.match.status = "ok";
                } catch (const std::invalid_argument&) {
                    slot.match.error = "Collection result requires local data";
                }
            } else slot.match.error = error;
        }
        slot.settled = Clock::now();
        if (--outstanding == 0) signal = listener.lock();
    }
    if (signal) signal->notify();
}

bool SequenceCollection::hasCapacity() const
{
    std::lock_guard lock(mutex);
    return !exceeded;
}

std::optional<SequenceMatch> SequenceCollection::receipt(const ShotID& shot, const std::string& id,
                                                         bool copyResult) const
{
    std::lock_guard lock(mutex);
    if (exceeded) throw std::runtime_error("Collection options resource limit");
    auto row = entries.find(shot);
    if (row == entries.end() || !row->second.contains(id))
        throw std::runtime_error("Remote collection ID unavailable");
    auto& match = row->second.at(id).match;
    if (match.status.empty()) return {};
    SequenceMatch result;
    if (copyResult) {
        result = match;
        if (match.result) result.result = copySequenceMetadata(*match.result);
    }
    return result;
}

size_t SequenceCollection::pending(const std::shared_ptr<CollectionSignal>& signal)
{
    std::lock_guard lock(mutex);
    listener = signal;
    return exceeded ? 0 : outstanding;
}

std::vector<const SequenceCollection::Slot*> SequenceCollection::slotsAtLocked(
    const ShotID& shot, Clock::time_point cutoff) const
{
    std::vector<const Slot*> slots;
    if (auto entry = entries.find(shot); entry != entries.end()) {
        for (const auto& [id, slot] : entry->second)
            if (slot.admitted <= cutoff) slots.push_back(&slot);
    }
    if (auto history = retired.find(shot); history != retired.end()) {
        for (const auto& [end, slot] : history->second)
            if (slot.admitted <= cutoff && cutoff < end) slots.push_back(&slot);
    }
    return slots;
}

// Inspect the same slots as rows() without copying result payloads on the
// scheduler or wait coordinator. Each consumer has its own deadline.
std::string SequenceCollection::availability(const SequenceResult& snapshot, Clock::time_point cutoff) const
{
    std::lock_guard lock(mutex);
    if (exceeded && *exceeded <= cutoff) return "unavailable";
    for (const auto& [index, outcome] : snapshot.outcomes) {
        auto shot = snapshot.shots.find(index);
        if (shot == snapshot.shots.end()) return "partial";
        auto slots = slotsAtLocked(shot->second, cutoff);
        if (slots.empty()) return "partial";
        for (auto slot : slots)
            if (slot->settled > cutoff || slot->match.status != "ok") return "partial";
    }
    return "ready";
}

std::vector<SequenceRow> SequenceCollection::rows(const SequenceResult& snapshot,
                                                   Clock::time_point cutoff) const
{
    std::lock_guard lock(mutex);
    if (exceeded && *exceeded <= cutoff) throw std::runtime_error("Collection options resource limit");
    std::vector<SequenceRow> rows;
    for (const auto& [index, outcome] : snapshot.outcomes) {
        SequenceRow row{index, {}, outcome};
        if (auto shot = snapshot.shots.find(index); shot != snapshot.shots.end()) {
            row.shotID = shot->second;
            auto ordered = slotsAtLocked(shot->second, cutoff);
            std::sort(ordered.begin(), ordered.end(), [](auto a, auto b) {
                return a->order < b->order;
            });
            for (auto slot : ordered) {
                auto& match = row.matches.emplace_back(slot->match);
                match.options = copySequenceMetadata(match.options);
                if (slot->settled > cutoff || match.status.empty()) {
                    match.status = "timeout";
                    match.result.reset();
                    match.error = "Collection deadline elapsed";
                } else if (match.result) {
                    match.result = copySequenceMetadata(*match.result);
                }
            }
        }
        if (row.matches.empty())
            row.reason = outcome.execution == SequenceExecution::Completed ? "missing" : "skipped";
        rows.push_back(std::move(row));
    }
    return rows;
}

bool SequenceInputs::reserveCollection(uint64_t bytes)
{
    std::lock_guard lock(registry->mutex);
    auto& run = registry->runs.at(id);
    if (bytes > registry->maxBytes - registry->retained) {
        ++registry->rejected;
        return false;
    }
    registry->retained += bytes;
    run.bytes += bytes;
    return true;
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

std::shared_ptr<SequenceInputs> SequenceRetention::bindPartner(SequenceResult& view,
    std::function<std::shared_ptr<ShotResult>(const ShotID&)> read)
{
    // Each callback owns one view. The owner keeps the actual reservation
    // until completion, and performs the normal file integrity checks there.
    auto inputs = std::make_shared<SequenceRetention>(1, 0)->begin(view, {});
    view.access->partnerRead = std::move(read);
    return inputs;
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
    if (access->partnerRead) {
        if (!reader) throw ShotUnavailableError(index, "Partner reader expired");
        if (!detail::belongsTo(shot->second, seqid, index))
            throw ShotUnavailableError(index, "Partner shot identity mismatch");
        try {
            auto result = access->partnerRead(shot->second);
            if (!result || detail::partnerIdentity(result->sid) != detail::partnerIdentity(shot->second)) throw std::runtime_error("Partner shot unavailable");
            return result;
        } catch (const std::exception& e) { throw ShotUnavailableError(index, e.what()); }
        catch (...) { throw ShotUnavailableError(index, "Shot owner unreachable"); }
    }
    auto owner = access->owner.lock();
    if (!owner) throw ShotUnavailableError(index, "Shot owner unreachable");
    try {
        std::shared_ptr<ShotResult> result;
        if (!owner->getShotResult(shot->second, result) || !result || detail::partnerIdentity(result->sid) != detail::partnerIdentity(shot->second))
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
